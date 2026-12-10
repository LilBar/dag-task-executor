#include "dag/graph_run.hpp"

#include <utility>

namespace dag {

// The graph must already be validated, because successors() needs that.
// The graph is shared and read-only. Everything that changes lives in this
// object, so two runs of the same graph never affect each other.
GraphRun::GraphRun(RunId run_id, std::shared_ptr<const Graph> g)
    : id(run_id),
      graph(std::move(g)),
      nodes(graph->nodes().size()),
      outputs(graph->nodes().size()),
      remaining_nodes(graph->nodes().size()) {
    for (NodeId n = 0; n < nodes.size(); ++n) {
        nodes[n].remaining_predecessors = graph->nodes()[n].predecessors.size();
        nodes[n].remaining_consumers = graph->successors(n).size();
    }
}

// Call once. A second call to promise::get_future throws, which is correct.
std::future<Result> GraphRun::get_future() {
    return completion.get_future();
}

}  // namespace dag