#pragma once
#include <exception>
#include <future>
#include <memory>
#include <vector>

#include "dag/graph.hpp"
#include "dag/output_store.hpp"
#include "dag/result.hpp"

namespace dag {

struct NodeExecution {
    NodeState state = NodeState::Pending;
    std::size_t remaining_predecessors = 0;
    // Scheduler owns this count. Each direct consumer's first terminal transition
    // subtracts one, including when the producer is still running.
    std::size_t remaining_consumers = 0;
    std::exception_ptr error;
};

struct GraphRun {
    GraphRun(RunId id, std::shared_ptr<const Graph> graph);
    // Call once before publishing the run to workers.
    std::future<Result> get_future();

    const RunId id;
    const std::shared_ptr<const Graph> graph;

    // Mutable fields require the executor mutex after publication.
    std::vector<NodeExecution> nodes;
    OutputStore outputs;
    std::size_t remaining_nodes;
    RunState state = RunState::Active;
    std::exception_ptr infrastructure_error;
    // A single finalizer claims this under the mutex and fulfills it after unlocking.
    std::promise<Result> completion;
};

}  // namespace dag
