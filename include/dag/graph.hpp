#pragma once
#include <string>
#include <unordered_map>
#include <vector>

#include "dag/result.hpp"
#include "dag/types.hpp"

namespace dag {

struct NodeDefinition {
    TaskFunction task;
    std::vector<NodeId> predecessors;
    std::string name;
};

// Node IDs index the node vector. Predecessor order defines task input order.
class Graph {
public:
    Graph() = default;
    explicit Graph(std::vector<NodeDefinition> nodes);
    Graph(const Graph&) = default;
    Graph& operator=(const Graph&) = delete;

    // Names in dependsOn may refer to nodes added later. IDs remain stable across additions.
    NodeId add(std::string name, TaskFunction function, std::vector<std::string> dependsOn = {});
    // Build the successor lists and topological order. Throw std::invalid_argument for
    // invalid definitions, including a cycle path expressed in node names.
    void validate();

    const std::vector<NodeDefinition>& nodes() const noexcept;
    // Call after successful validation and before the next add().
    const std::vector<NodeId>& successors(NodeId node) const;
    const std::vector<NodeId>& topological_order() const noexcept;

private:
    std::unordered_map<std::string, NodeId> ids_by_name_;
    std::vector<NodeDefinition> nodes_;
    std::vector<std::vector<NodeId>> successors_;
    std::vector<NodeId> topological_order_;
};

Result execute_sequential(const Graph& graph);

}  // namespace dag
