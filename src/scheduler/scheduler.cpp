#include "dag/scheduler.hpp"

#include <chrono>
#include <stdexcept>
#include <thread>
#include <utility>

namespace dag {

Scheduler::Scheduler(FairQueue& ready, EventLogger& events) : ready_(ready), events_(events) {}

void Scheduler::start_locked(GraphRun& run) {
    const auto& graph = *run.graph;
    const auto& definitions = graph.nodes();
    run.nodes.assign(definitions.size(), NodeExecution{});
    run.remaining_nodes = run.nodes.size();

    for (NodeId node = 0; node < definitions.size(); ++node) {
        auto& execution = run.nodes[node];
        execution.remaining_predecessors = definitions[node].predecessors.size();
        execution.remaining_consumers = graph.successors(node).size();

        if (execution.remaining_predecessors == 0) {
            make_ready_locked(run, node, std::nullopt);
        }
    }
}

std::optional<Inputs> Scheduler::claim_locked(GraphRun& run, NodeId node) {
    if (run.state != RunState::Active || run.nodes[node].state != NodeState::Ready) {
        return std::nullopt;
    }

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
    auto& execution = run.nodes[node];
    if (execution.state != NodeState::Running) {
        return;
    }

    const auto worker_id = std::this_thread::get_id();
    if (error) {
        execution.error = error;
        finish_node_locked(run, node, NodeState::Failed, worker_id, release_after_unlock);

        // Mark each dependent when it is discovered so converging paths queue it once.
        std::vector<NodeId> work{node};
        while (!work.empty()) {
            const NodeId failed_dependency = work.back();
            work.pop_back();
            for (NodeId successor : run.graph->successors(failed_dependency)) {
                if (run.nodes[successor].state == NodeState::Pending) {
                    work.push_back(successor);
                    finish_node_locked(run, successor, NodeState::Skipped, worker_id,
                                       release_after_unlock);
                }
            }
        }
        return;
    }

    if (!output) {
        throw std::logic_error("Successful task is missing its output handle");
    }
    const auto& successors = run.graph->successors(node);
    // Pending professor approval: retain sinks and outputs with live direct consumers.
    if (successors.empty() || execution.remaining_consumers != 0) {
        run.outputs.put_locked(node, output);
    }
    finish_node_locked(run, node, NodeState::Succeeded, worker_id, release_after_unlock);

    if (run.state == RunState::Active) {
        for (NodeId successor : successors) {
            auto& dependent = run.nodes[successor];
            if (dependent.state == NodeState::Pending && --dependent.remaining_predecessors == 0) {
                make_ready_locked(run, successor, worker_id);
            }
        }
    }
}

void Scheduler::cancel_pending_locked(GraphRun& run,
                                      std::vector<OutputHandle>& release_after_unlock) {
    for (NodeId node = 0; node < run.nodes.size(); ++node) {
        const auto state = run.nodes[node].state;
        if (state == NodeState::Pending || state == NodeState::Ready) {
            finish_node_locked(run, node, NodeState::Cancelled, std::nullopt, release_after_unlock);
        }
    }
}

void Scheduler::make_ready_locked(GraphRun& run, NodeId node,
                                  std::optional<std::thread::id> worker_id) {
    const WorkItem work{run.id, node};
    ready_.push_locked(work);
    run.nodes[node].state = NodeState::Ready;
    events_.record_locked({work, NodeState::Ready, std::chrono::steady_clock::now(), worker_id});
}

void Scheduler::finish_node_locked(GraphRun& run, NodeId node, NodeState state,
                                   std::optional<std::thread::id> worker_id,
                                   std::vector<OutputHandle>& release_after_unlock) {
    run.nodes[node].state = state;
    --run.remaining_nodes;

    for (NodeId predecessor : run.graph->nodes()[node].predecessors) {
        auto& remaining_consumers = run.nodes[predecessor].remaining_consumers;
        // A predecessor has a successor, so its output is intermediate.
        if (--remaining_consumers == 0 && run.outputs.get_locked(predecessor)) {
            // Allocate before detaching the stored reference. The vector outlives the lock.
            release_after_unlock.emplace_back();
            release_after_unlock.back() = run.outputs.take_locked(predecessor);
        }
    }

    events_.record_locked({{run.id, node}, state, std::chrono::steady_clock::now(), worker_id});
}

}  // namespace dag
