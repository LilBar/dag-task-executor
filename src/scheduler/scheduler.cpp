#include "dag/scheduler.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dag {
namespace {

bool is_waiting(NodeState state) {
    return state == NodeState::Pending || state == NodeState::Ready;
}

void reserve_releases(std::vector<OutputHandle>& releases, std::size_t count) {
    if (count > releases.max_size() - releases.size()) {
        throw std::length_error("Too many detached task outputs");
    }
    releases.reserve(releases.size() + count);
}

std::vector<NodeId> failure_order(const GraphRun& run, NodeId failed) {
    std::vector<NodeId> affected{failed};
    std::unordered_set<NodeId> seen;
    for (std::size_t index = 0; index < affected.size(); ++index) {
        for (NodeId successor : run.graph->successors(affected[index])) {
            const auto state = run.nodes[successor].state;
            assert(state == NodeState::Pending || state == NodeState::Skipped ||
                   state == NodeState::Cancelled);
            if (state == NodeState::Pending && seen.insert(successor).second) {
                affected.push_back(successor);
            }
        }
    }
    return affected;
}

std::size_t count_failure_releases(const GraphRun& run, const std::vector<NodeId>& affected) {
    std::unordered_map<NodeId, std::size_t> consumers_left;
    std::size_t releases = 0;
    for (NodeId node : affected) {
        for (NodeId predecessor : run.graph->nodes()[node].predecessors) {
            if (run.outputs.get_locked(predecessor)) {
                auto entry = consumers_left.try_emplace(predecessor,
                                                        run.nodes[predecessor].remaining_consumers);
                assert(entry.first->second > 0);
                if (--entry.first->second == 0) {
                    ++releases;
                }
            }
        }
    }
    return releases;
}

void enqueue_successors(FairQueue& queue, const GraphRun& run,
                        const std::vector<NodeId>& successors) {
    auto becomes_ready = [&run](NodeId successor) {
        const auto& execution = run.nodes[successor];
        return execution.state == NodeState::Pending && execution.remaining_predecessors == 1;
    };
    const auto first = std::find_if(successors.begin(), successors.end(), becomes_ready);
    if (first == successors.end()) {
        return;
    }
    const auto additional = std::count_if(first + 1, successors.end(), becomes_ready);
    if (additional == 0) {
        queue.push_locked({run.id, *first});
        return;
    }

    std::vector<NodeId> ready_nodes;
    ready_nodes.reserve(static_cast<std::size_t>(additional) + 1);
    ready_nodes.push_back(*first);
    for (auto it = first + 1; it != successors.end(); ++it) {
        if (becomes_ready(*it)) {
            ready_nodes.push_back(*it);
        }
    }
    queue.push_batch_locked(run.id, ready_nodes);
}

}  // namespace

Scheduler::Scheduler(FairQueue& ready, EventLogger& events) : ready_(ready), events_(events) {}

void Scheduler::start_locked(GraphRun& run) {
    assert(run.graph && run.state == RunState::Active);
    assert(std::all_of(run.nodes.begin(), run.nodes.end(), [](const NodeExecution& node) {
        return node.state == NodeState::Pending && !node.error;
    }));
    const auto& graph = *run.graph;
    const auto& definitions = graph.nodes();
    run.nodes.assign(definitions.size(), NodeExecution{});
    run.remaining_nodes = run.nodes.size();

    for (NodeId node = 0; node < definitions.size(); ++node) {
        auto& execution = run.nodes[node];
        execution.remaining_predecessors = definitions[node].predecessors.size();
        execution.remaining_consumers = graph.successors(node).size();
    }

    for (NodeId node = 0; node < definitions.size(); ++node) {
        auto& execution = run.nodes[node];
        if (execution.remaining_predecessors == 0) {
            const WorkItem work{run.id, node};
            ready_.push_locked(work);
            execution.state = NodeState::Ready;
            events_.record_locked({work, NodeState::Ready, std::chrono::steady_clock::now()});
        }
    }
}

std::optional<Inputs> Scheduler::claim_locked(GraphRun& run, NodeId node) {
    assert(node < run.nodes.size());
    if (run.state != RunState::Active || run.nodes[node].state != NodeState::Ready) {
        return std::nullopt;
    }

    assert(run.nodes[node].remaining_predecessors == 0 && !run.nodes[node].error);
    const auto& predecessors = run.graph->nodes()[node].predecessors;
    Inputs inputs;
    inputs.reserve(predecessors.size());
    for (NodeId predecessor : predecessors) {
        auto output = run.outputs.get_locked(predecessor);
        if (!output) {
            throw std::logic_error("Ready task is missing a predecessor output");
        }
        inputs.push_back(std::move(output));
    }

    events_.record_locked({{run.id, node},
                           NodeState::Running,
                           std::chrono::steady_clock::now(),
                           std::this_thread::get_id()});
    run.nodes[node].state = NodeState::Running;
    return inputs;
}

void Scheduler::complete_locked(GraphRun& run, NodeId node, const OutputHandle& output,
                                const std::exception_ptr& error,
                                std::vector<OutputHandle>& release_after_unlock) {
    assert(node < run.nodes.size());
    auto& execution = run.nodes[node];
    if (execution.state != NodeState::Running) {
        return;
    }

    assert(run.state == RunState::Active || run.state == RunState::Cancelling);
    assert(execution.remaining_predecessors == 0 && !execution.error);
    if (run.infrastructure_error) {
        execution.error = error;
        finish_node_locked(run, node, error ? NodeState::Failed : NodeState::Succeeded, nullptr);
        return;
    }

    const auto worker_id = std::this_thread::get_id();
    auto record = [&](NodeId id, NodeState state) {
        events_.record_locked({{run.id, id}, state, std::chrono::steady_clock::now(), worker_id});
    };

    if (error) {
        const auto affected = failure_order(run, node);
        reserve_releases(release_after_unlock, count_failure_releases(run, affected));
        execution.error = error;
        for (NodeId affected_node : affected) {
            const auto state = affected_node == node ? NodeState::Failed : NodeState::Skipped;
            finish_node_locked(run, affected_node, state, &release_after_unlock);
            record(affected_node, state);
        }
        return;
    }

    if (!output) {
        throw std::logic_error("Successful task is missing its output handle");
    }
    const auto& predecessors = run.graph->nodes()[node].predecessors;
    const auto releases = std::count_if(predecessors.begin(), predecessors.end(), [&](NodeId id) {
        return run.nodes[id].remaining_consumers == 1 && run.outputs.get_locked(id);
    });
    reserve_releases(release_after_unlock, releases);

    const auto& successors = run.graph->successors(node);
    // Pending professor approval: retain sinks and outputs with live direct consumers.
    const bool publish = successors.empty() || execution.remaining_consumers != 0;
    if (publish) {
        run.outputs.put_locked(node, output);
    }
    if (run.state == RunState::Active) {
        try {
            enqueue_successors(ready_, run, successors);
        } catch (...) {
            if (publish) {
                // The caller still owns output through unlock.
                (void)run.outputs.take_locked(node);
            }
            throw;
        }
    }

    finish_node_locked(run, node, NodeState::Succeeded, &release_after_unlock);
    record(node, NodeState::Succeeded);
    if (run.state == RunState::Active) {
        for (NodeId successor : successors) {
            auto& dependent = run.nodes[successor];
            assert(dependent.state == NodeState::Pending || dependent.state == NodeState::Skipped);
            if (dependent.state == NodeState::Pending) {
                assert(dependent.remaining_predecessors > 0);
                if (--dependent.remaining_predecessors == 0) {
                    dependent.state = NodeState::Ready;
                    record(successor, NodeState::Ready);
                }
            }
        }
    }
}

void Scheduler::cancel_pending_locked(GraphRun& run,
                                      std::vector<OutputHandle>& release_after_unlock) {
    assert(run.state == RunState::Cancelling);
    std::size_t releases = 0;
    for (NodeId node = 0; node < run.nodes.size(); ++node) {
        const auto& execution = run.nodes[node];
        if (execution.state == NodeState::Succeeded && execution.remaining_consumers != 0 &&
            run.outputs.get_locked(node)) {
            const auto& successors = run.graph->successors(node);
            if (std::none_of(successors.begin(), successors.end(), [&run](NodeId id) {
                    return run.nodes[id].state == NodeState::Running;
                })) {
                ++releases;
            }
        }
    }
    reserve_releases(release_after_unlock, releases);

    for (NodeId node = 0; node < run.nodes.size(); ++node) {
        if (is_waiting(run.nodes[node].state)) {
            finish_node_locked(run, node, NodeState::Cancelled, &release_after_unlock);
            events_.record_locked({{run.id, node}, NodeState::Cancelled,
                                   std::chrono::steady_clock::now()});
        }
    }
}

void Scheduler::abort_run_locked(GraphRun& run, std::optional<NodeId> failed_node,
                                 const std::exception_ptr& error) noexcept {
    if (run.state == RunState::Finalizing || run.state == RunState::Finished) {
        return;
    }
    assert(error && (!failed_node || *failed_node < run.nodes.size()));
    if (!run.infrastructure_error) {
        run.infrastructure_error = error;
        run.state = RunState::Cancelling;
        ready_.erase_run_locked(run.id);
        for (NodeId node = 0; node < run.nodes.size(); ++node) {
            if (is_waiting(run.nodes[node].state)) {
                finish_node_locked(run, node, NodeState::Cancelled, nullptr);
            }
        }
    }

    // Subsequent reports may abandon another running node after the waiting nodes are gone.
    if (failed_node && run.nodes[*failed_node].state == NodeState::Running) {
        run.nodes[*failed_node].error = error;
        finish_node_locked(run, *failed_node, NodeState::Failed, nullptr);
    }
}

void Scheduler::finish_node_locked(GraphRun& run, NodeId node, NodeState state,
                                   std::vector<OutputHandle>* release_after_unlock) noexcept {
    auto& execution = run.nodes[node];
    assert(run.remaining_nodes > 0);
    assert((execution.state == NodeState::Running &&
            (state == NodeState::Succeeded || state == NodeState::Failed)) ||
           (execution.state == NodeState::Pending && state == NodeState::Skipped) ||
           (is_waiting(execution.state) && state == NodeState::Cancelled));
    execution.state = state;
    --run.remaining_nodes;

    for (NodeId predecessor : run.graph->nodes()[node].predecessors) {
        auto& remaining_consumers = run.nodes[predecessor].remaining_consumers;
        assert(remaining_consumers > 0);
        // A predecessor has a successor, so its output is intermediate.
        if (--remaining_consumers == 0 && release_after_unlock && run.outputs.get_locked(predecessor)) {
            assert(release_after_unlock->size() < release_after_unlock->capacity());
            release_after_unlock->push_back(run.outputs.take_locked(predecessor));
        }
    }
    if (!release_after_unlock) {
        events_.mark_incomplete_locked();
    }
}

}  // namespace dag
