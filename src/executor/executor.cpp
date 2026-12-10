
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

            inputs = scheduler_.claim_locked(
                *current_run, node
            );
        }

        // Stale or cancelled work must not execute.
        if (!inputs) {
            continue;
        }

        OutputHandle output;
        std::exception_ptr error;

        // Execute user code WITHOUT the executor mutex.
        try {
            const auto& definition =
                current_run->graph->nodes().at(node);

            output = std::make_shared<const Output>(
                definition.task(*inputs)
            );
        } catch (...) {
            error = std::current_exception();
        }

        // Detached outputs remain alive until after unlock.
        std::vector<OutputHandle> release_after_unlock;
        bool finalize = false;

        {
            std::lock_guard<std::mutex> lock(mutex_);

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
    std::exception_ptr diagnostic_error;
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
        } catch (...) {
            // Under the current Scheduler contract and
            // with sufficient release storage, diagnostic
            // failures are reported after bookkeeping.
            diagnostic_error = std::current_exception();
        }

        // Always check finalization, even when event
        // recording failed after cancellation committed.
        finalize = begin_finalization_locked(
            *current_run
        );
    }

    work_available_.notify_all();

    if (finalize) {
        finish_run(current_run);
    }

    // Report diagnostic failures only after completing
    // the required lifecycle operations.
    if (diagnostic_error) {
        std::rethrow_exception(diagnostic_error);
    }

    return true;
}


bool DAGExecutor::begin_finalization_locked(
    GraphRun& run
) {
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
    // The finalizer exclusively owns the frozen run state.
    // Assemble and publish the result outside the mutex.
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

    {
        std::lock_guard<std::mutex> lock(mutex_);

        run->state = RunState::Finished;

        ready_.erase_run_locked(run->id);
        runs_.erase(run->id);
    }

    work_available_.notify_all();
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
