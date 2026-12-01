#pragma once
#include <vector>

#include "dag/result.hpp"
#include "dag/types.hpp"

namespace dag {

struct NodeDefinition {
    TaskFunction task;
    std::vector<NodeId> predecessors;
};

// Node IDs index the node vector. Predecessor order defines task input order.
class Graph {
public:
    explicit Graph(std::vector<NodeDefinition> nodes);
    Graph(const Graph&) = default;
    Graph& operator=(const Graph&) = delete;
    const std::vector<NodeDefinition>& nodes() const noexcept;
    const std::vector<NodeId>& successors(NodeId node) const;
    const std::vector<NodeId>& topological_order() const noexcept;

private:
    std::vector<NodeDefinition> nodes_;
    std::vector<std::vector<NodeId>> successors_;
    std::vector<NodeId> topological_order_;
};

Result execute_sequential(const Graph& graph);

}  // namespace dag
