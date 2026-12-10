#include "dag/graph.hpp"

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace dag {
namespace {

// Unnamed nodes from the bulk constructor are identified by their numeric ID.
std::string display_name(const std::vector<NodeDefinition>& nodes, NodeId node) {
    return nodes[node].name.empty() ? std::to_string(node) : nodes[node].name;
}

std::string quoted(const std::string& name) {
    return "'" + name + "'";
}

// Every node Kahn's algorithm could not order still has an unordered predecessor, so walking
// backwards through those predecessors must revisit a node, and that closes a cycle.
// Requires at least one node with remaining_predecessors != 0.
std::string describe_cycle(const std::vector<NodeDefinition>& nodes,
                           const std::vector<std::size_t>& remaining_predecessors) {
    const auto is_unordered = [&](NodeId node) { return remaining_predecessors[node] != 0; };
    constexpr auto unvisited = static_cast<std::size_t>(-1);

    NodeId current = 0;
    while (!is_unordered(current)) {
        ++current;
    }

    std::vector<std::size_t> position(nodes.size(), unvisited);
    std::vector<NodeId> walk;
    while (position[current] == unvisited) {
        position[current] = walk.size();
        walk.push_back(current);
        const auto& predecessors = nodes[current].predecessors;
        current = *std::find_if(predecessors.begin(), predecessors.end(), is_unordered);
    }

    // Reverse into producer -> consumer direction, then start at the smallest ID.
    std::vector<NodeId> cycle(walk.begin() + static_cast<std::ptrdiff_t>(position[current]),
                              walk.end());
    std::reverse(cycle.begin(), cycle.end());
    std::rotate(cycle.begin(), std::min_element(cycle.begin(), cycle.end()), cycle.end());

    std::string path;
    for (NodeId node : cycle) {
        path += display_name(nodes, node) + " -> ";
    }
    return path + display_name(nodes, cycle.front());
}

}  // namespace

// Definitions are checked by validate(). On a name collision the first node keeps the name.
Graph::Graph(std::vector<NodeDefinition> nodes) : nodes_(std::move(nodes)) {
    ids_by_name_.reserve(nodes_.size());
    for (NodeId node = 0; node < nodes_.size(); ++node) {
        ids_by_name_.emplace(display_name(nodes_, node), node);
    }
}

NodeId Graph::add(std::string name, TaskFunction function, std::vector<std::string> dependsOn) {
    // Strong guarantee: check everything before modifying the graph, so a call that throws
    // leaves it unchanged and can be retried.
    if (name.empty()) {
        throw std::invalid_argument("Task name must not be empty");
    }
    if (!function) {
        throw std::invalid_argument("Task " + quoted(name) + " has an empty function");
    }
    // A slot without a function was only reserved by a forward reference.
    const auto existing = ids_by_name_.find(name);
    if (existing != ids_by_name_.end() && nodes_[existing->second].task) {
        throw std::invalid_argument("Duplicate task name " + quoted(name));
    }
    std::unordered_set<std::string_view> unique;
    for (const auto& dependency : dependsOn) {
        if (dependency.empty()) {
            throw std::invalid_argument("Task " + quoted(name) + " has an empty dependency name");
        }
        if (!unique.insert(dependency).second) {
            throw std::invalid_argument("Task " + quoted(name) + " depends on " +
                                        quoted(dependency) + " more than once");
        }
    }

    const auto find_or_reserve = [this](const std::string& key) {
        const auto found = ids_by_name_.find(key);
        if (found != ids_by_name_.end()) {
            return found->second;
        }
        const NodeId node = nodes_.size();
        nodes_.push_back({nullptr, {}, key});
        ids_by_name_.emplace(key, node);
        return node;
    };

    const auto original_size = nodes_.size();
    NodeId id = 0;
    std::vector<NodeId> predecessors;
    try {
        predecessors.reserve(dependsOn.size());
        id = find_or_reserve(name);
        for (const auto& dependency : dependsOn) {
            predecessors.push_back(find_or_reserve(dependency));
        }
    } catch (...) {
        // Out of memory: remove the slots reserved by this call.
        while (nodes_.size() > original_size) {
            ids_by_name_.erase(nodes_.back().name);
            nodes_.pop_back();
        }
        throw;
    }

    nodes_[id].task = std::move(function);
    nodes_[id].predecessors = std::move(predecessors);
    successors_.clear();
    topological_order_.clear();
    return id;
}

// Expected O(V + E): each node and edge is visited a constant number of times, and name lookups
// are hash lookups. Idempotent. A rejected graph keeps its definitions, so it can be completed
// with add() and validated again.
void Graph::validate() {
    // A failed validation must not leave lists that describe an older definition.
    successors_.clear();
    topological_order_.clear();

    const auto count = nodes_.size();
    std::vector<std::vector<NodeId>> successors(count);
    std::vector<std::size_t> remaining_predecessors(count);
    // last_consumer[p] == node means this node has already listed p.
    std::vector<NodeId> last_consumer(count, count);

    for (NodeId node = 0; node < count; ++node) {
        const auto& definition = nodes_[node];
        const auto name = display_name(nodes_, node);
        const auto owner = ids_by_name_.find(name);
        if (owner == ids_by_name_.end() || owner->second != node) {
            throw std::invalid_argument("Duplicate task name " + quoted(name));
        }
        if (!definition.task) {
            throw std::invalid_argument("Task " + quoted(name) + " has no function");
        }
        for (NodeId predecessor : definition.predecessors) {
            if (predecessor >= count) {
                throw std::invalid_argument("Task " + quoted(name) +
                                            " depends on invalid node ID " +
                                            std::to_string(predecessor));
            }
            // A forward reference that was never defined.
            if (!nodes_[predecessor].task) {
                throw std::invalid_argument("Task " + quoted(name) + " depends on unknown task " +
                                            quoted(display_name(nodes_, predecessor)));
            }
            if (last_consumer[predecessor] == node) {
                throw std::invalid_argument("Task " + quoted(name) + " depends on " +
                                            quoted(display_name(nodes_, predecessor)) +
                                            " more than once");
            }
            last_consumer[predecessor] = node;
            successors[predecessor].push_back(node);
        }
        remaining_predecessors[node] = definition.predecessors.size();
    }

    // Kahn's algorithm. The order doubles as a FIFO queue seeded by increasing ID, which
    // makes the result deterministic.
    std::vector<NodeId> order;
    order.reserve(count);
    for (NodeId node = 0; node < count; ++node) {
        if (remaining_predecessors[node] == 0) {
            order.push_back(node);
        }
    }
    for (std::size_t next = 0; next < order.size(); ++next) {
        for (NodeId successor : successors[order[next]]) {
            if (--remaining_predecessors[successor] == 0) {
                order.push_back(successor);
            }
        }
    }
    if (order.size() != count) {
        throw std::invalid_argument("Graph contains a cycle: " +
                                    describe_cycle(nodes_, remaining_predecessors));
    }

    successors_ = std::move(successors);
    topological_order_ = std::move(order);
}

const std::vector<NodeDefinition>& Graph::nodes() const noexcept {
    return nodes_;
}

const std::vector<NodeId>& Graph::successors(NodeId node) const {
    return successors_.at(node);
}

const std::vector<NodeId>& Graph::topological_order() const noexcept {
    return topological_order_;
}

// O(V + E) plus the cost of the tasks. The caller's graph is never modified, and a task that
// throws is reported in its NodeResult instead of propagating.
Result execute_sequential(const Graph& graph) {
    // Same admission rule as DAGExecutor::run(): execute a private validated copy.
    Graph snapshot(graph);
    snapshot.validate();
    const auto& definitions = snapshot.nodes();

    // No executor assigns an ID here, so run is always 0.
    Result result{0, std::vector<NodeResult>(definitions.size())};
    std::vector<std::size_t> remaining_consumers(definitions.size());
    for (NodeId node = 0; node < definitions.size(); ++node) {
        remaining_consumers[node] = snapshot.successors(node).size();
    }

    // Project brief (projects.md L62): release an output once all its consumers finished. A
    // failed or skipped consumer counts as finished. Called exactly once per node.
    // Open question for the professor: L53 asks for an output for every node, while L62 releases
    // outputs. For now only successful sinks keep theirs.
    const auto finish = [&](NodeId node, NodeState state) {
        result.nodes[node].state = state;
        for (NodeId predecessor : definitions[node].predecessors) {
            if (--remaining_consumers[predecessor] == 0) {
                result.nodes[predecessor].output.reset();
            }
        }
    };

    for (NodeId node : snapshot.topological_order()) {
        auto& current = result.nodes[node];
        if (current.state == NodeState::Skipped) {
            continue;
        }

        const auto& definition = definitions[node];
        Inputs inputs;
        inputs.reserve(definition.predecessors.size());
        for (NodeId predecessor : definition.predecessors) {
            inputs.push_back(result.nodes[predecessor].output);
        }

        OutputHandle output;
        current.state = NodeState::Running;
        try {
            output = std::make_shared<const Output>(definition.task(inputs));
        } catch (...) {
            current.error = std::current_exception();
        }

        if (!current.error) {
            // All consumers of a non-sink may already have been skipped.
            if (snapshot.successors(node).empty() || remaining_consumers[node] != 0) {
                current.output = std::move(output);
            }
            finish(node, NodeState::Succeeded);
            continue;
        }

        // Skip every transitive dependent immediately, as the scheduler does.
        finish(node, NodeState::Failed);
        std::vector<NodeId> affected{node};
        for (std::size_t next = 0; next < affected.size(); ++next) {
            for (NodeId successor : snapshot.successors(affected[next])) {
                if (result.nodes[successor].state == NodeState::Pending) {
                    finish(successor, NodeState::Skipped);
                    affected.push_back(successor);
                }
            }
        }
    }
    return result;
}

}  // namespace dag
