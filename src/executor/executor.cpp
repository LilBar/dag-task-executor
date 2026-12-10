
#include "dag/executor.hpp"

#include <limits>
#include <stdexcept>
#include <utility>
#include <exception>

namespace dag {

DAGExecutor::DAGExecutor(
    std::size_t worker_count,
    bool record_events
)
    : events_(record_events),
      scheduler_(ready_, events_),
      pool_(*this) {

    if (worker_count == 0) {
        throw std::invalid_argument(
            "DAGExecutor requires at least one worker"
        );
    }

    pool_.start(worker_count);
}

DAGExecutor::~DAGExecutor() {
    shutdown();
}

RunHandle DAGExecutor::run(const Graph& graph) {
    // Copy and validate outside the executor mutex.
    auto snapshot = std::make_shared<Graph>(graph);
    snapshot->validate();

    std::shared_ptr<GraphRun> current_run;
    std::future<Result> future;

    RunId id;
    bool finalize = false;

    {
        std::lock_guard<std::mutex> lock(mutex_);

        if (stopping_) {
            throw std::runtime_error(
                "Executor is shutting down"
            );
        }

        if (next_run_ == std::numeric_limits<RunId>::max()) {
            throw std::overflow_error("Run ID exhausted");
        }

        id = next_run_++;

        current_run = std::make_shared<GraphRun>(
            id, snapshot
        );

        future = current_run->get_future();

        runs_.emplace(id, current_run);

        try {
            scheduler_.start_locked(*current_run);
        } catch (...) {
            ready_.erase_run_locked(id);
            runs_.erase(id);
            throw;
        }

        finalize = begin_finalization_locked(
            *current_run
        );
    }

    work_available_.notify_all();

    // Empty graphs use the normal finalization path.
    if (finalize) {
        finish_run(current_run);
    }

    return RunHandle{id, std::move(future)};
}

RunHandle DAGExecutor::submit(
    std::shared_ptr<const Graph> graph
) {
    if (!graph) {
        throw std::invalid_argument(
            "Cannot submit a null graph"
        );
    }

    return run(*graph);
}

void DAGExecutor::worker_loop() {
    while (true) {
        std::shared_ptr<GraphRun> current_run;
        std::optional<Inputs> inputs;
        NodeId node = 0;
        std::exception_ptr claim_error;
        bool claim_finalize = false;

        {
            std::unique_lock<std::mutex> lock(mutex_);

            work_available_.wait(lock, [this]() {
                return !ready_.empty_locked()
                    || (stopping_ && runs_.empty());
            });

            if (stopping_ && runs_.empty()) {
                return;
            }

            auto work = ready_.pop_locked();

            if (!work) {
                continue;
            }

            auto it = runs_.find(work->run);

            if (it == runs_.end()) {
                continue;
            }

            current_run = it->second;
            node = work->node;

            try {
                inputs = scheduler_.claim_locked(
                    *current_run,
                    node
                );
            } catch (...) {
                claim_error = std::current_exception();

                claim_finalize = recover_run_locked(
                    *current_run,
                    node,
                    claim_error
                );
            }
        }

        if (claim_error) {
            work_available_.notify_all();

            if (claim_finalize) {
                finish_run(current_run);
            }

            continue;
        }

        // Stale or cancelled work must not execute.
        if (!inputs) {
            continue;
        }

        OutputHandle output;
        std::exception_ptr error;
        std::exception_ptr infrastructure_error;
        Output value;

        // Execute user code WITHOUT the executor mutex.
        try {
            const auto& definition =
                current_run->graph->nodes().at(node);

            try {
                value = definition.task(*inputs);
            } catch (...) {
                // User exceptions are ordinary task failures.
                error = std::current_exception();
            }

            // Allocate the output handle separately.
            if (!error) {
                output = std::make_shared<const Output>(
                    std::move(value)
                );
            }
        } catch (...) {
            // Internal execution or allocation failure.
            infrastructure_error = std::current_exception();
        }

        // Detached outputs and exceptions remain alive
        // until after unlocking.
        std::vector<OutputHandle> release_after_unlock;
        std::exception_ptr completion_error;
        bool finalize = false;

        {
            std::lock_guard<std::mutex> lock(mutex_);

            if (infrastructure_error) {
                finalize = recover_run_locked(
                    *current_run,
                    node,
                    infrastructure_error
                );
            } else {
                try {
                    scheduler_.complete_locked(
                        *current_run,
                        node,
                        output,
                        error,
                        release_after_unlock
                    );

                    finalize = begin_finalization_locked(
                        *current_run
                    );
                } catch (...) {
                    completion_error =
                        std::current_exception();

                    finalize = recover_run_locked(
                        *current_run,
                        node,
                        completion_error
                    );
                }
            }
        }

        work_available_.notify_all();

        if (finalize) {
            finish_run(current_run);
        }

        // Inputs, outputs, exceptions and owning run
        // references are destroyed outside the mutex.
    }
}


bool DAGExecutor::cancel(RunId run) {
    std::shared_ptr<GraphRun> current_run;
    std::vector<OutputHandle> release_after_unlock;
    std::exception_ptr infrastructure_error;
    bool finalize = false;

    {
        std::lock_guard<std::mutex> lock(mutex_);

        auto it = runs_.find(run);

        if (it == runs_.end()) {
            return false;
        }

        current_run = it->second;

        if (current_run->state != RunState::Active) {
            return false;
        }

        // Reserve before committing cancellation.
        // At most one stored output per node can be detached.
        // If allocation fails, the run remains Active
        // and its queued work remains untouched.
        release_after_unlock.reserve(
            current_run->nodes.size()
        );

        current_run->state = RunState::Cancelling;

        ready_.erase_run_locked(run);

        try {
            scheduler_.cancel_pending_locked(
                *current_run,
                release_after_unlock
            );

            finalize = begin_finalization_locked(
                *current_run
            );

        } catch (...) {
            infrastructure_error =
                std::current_exception();

            // Cancellation has already committed.
            // Recover the entire run without identifying
            // a specific failed worker node.
            finalize = recover_run_locked(
                *current_run,
                std::nullopt,
                infrastructure_error
            );
        }
    }

    work_available_.notify_all();

    if (finalize) {
        finish_run(current_run);
    }

    // Preserve synchronous exception reporting,
    // but only after recovery and lifecycle handling.
    if (infrastructure_error) {
        std::rethrow_exception(infrastructure_error);
    }

    return true;
}

bool DAGExecutor::recover_run_locked(
    GraphRun& run,
    std::optional<NodeId> failed_node,
    const std::exception_ptr& error
) noexcept {
    scheduler_.abort_run_locked(
        run,
        failed_node,
        error
    );

    return begin_finalization_locked(run);
}

bool DAGExecutor::begin_finalization_locked(
    GraphRun& run
) noexcept {
    if (run.remaining_nodes != 0) {
        return false;
    }

    if (run.state != RunState::Active &&
        run.state != RunState::Cancelling) {
        return false;
    }

    // Exactly one caller can claim finalization.
    run.state = RunState::Finalizing;

    return true;
}

void DAGExecutor::finish_run(
    std::shared_ptr<GraphRun> run
) {
    // The sole finalizer owns the frozen run.
    // Promise fulfillment happens outside the mutex.

    if (run->infrastructure_error) {
        // Emergency finalization must not construct
        // or allocate a normal Result.
        run->completion.set_exception(
            run->infrastructure_error
        );
    } else {
        try {
            Result result;
            result.run = run->id;
            result.nodes.resize(run->nodes.size());

            for (NodeId node = 0;
                 node < run->nodes.size();
                 ++node) {

                const auto& execution = run->nodes[node];
                auto& destination = result.nodes[node];

                destination.state = execution.state;
                destination.error = execution.error;

                if (execution.state == NodeState::Succeeded) {
                    destination.output =
                        run->outputs.take_locked(node);
                }
            }

            run->completion.set_value(std::move(result));

        } catch (...) {
            run->completion.set_exception(
                std::current_exception()
            );
        }
    }

    // Retire the run only after its future is fulfilled.
    {
        std::lock_guard<std::mutex> lock(mutex_);

        run->state = RunState::Finished;

        ready_.erase_run_locked(run->id);
        runs_.erase(run->id);
    }

    work_available_.notify_all();

    // The owning run reference and any retained outputs
    // are released outside the executor mutex.
}

std::vector<Event> DAGExecutor::events() const {
    std::lock_guard<std::mutex> lock(mutex_);

    return events_.snapshot_locked();
}

void DAGExecutor::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);

        // Close admission but do not cancel accepted runs.
        stopping_ = true;
    }

    work_available_.notify_all();

    // Workers drain accepted runs before exiting.
    // Joining must happen outside the mutex.
    pool_.join();
}

}  // namespace dag
