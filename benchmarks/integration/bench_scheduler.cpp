#include <any>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "dag/executor.hpp"

namespace {

using namespace dag;

constexpr std::size_t width = 8;
constexpr std::size_t layers = 16;
constexpr std::size_t node_count = width * layers;
constexpr std::size_t run_count = 64;
using Dependencies = std::vector<std::vector<NodeId>>;
using Executions = std::vector<std::atomic<int>>;

Dependencies make_dependencies() {
    Dependencies dependencies(node_count);
    for (NodeId node = width; node < node_count; ++node) {
        const NodeId column = node % width;
        const NodeId previous_layer = node - column - width;
        dependencies[node] = {previous_layer + column, previous_layer + (column + 1) % width};
    }
    return dependencies;
}

Graph make_graph(const Dependencies& dependencies, const std::shared_ptr<Executions>& executions) {
    std::vector<NodeDefinition> definitions;
    definitions.reserve(node_count);
    for (NodeId node = 0; node < node_count; ++node) {
        auto task = [executions, node, predecessors = dependencies[node]](const Inputs& inputs) {
            (*executions)[node].fetch_add(1, std::memory_order_relaxed);
            if (inputs.size() != predecessors.size()) {
                throw std::logic_error("Stress task got the wrong input count");
            }
            for (std::size_t index = 0; index < inputs.size(); ++index) {
                const auto* value = std::any_cast<NodeId>(inputs[index].get());
                if (!value || *value != predecessors[index]) {
                    throw std::logic_error("Stress task got a predecessor out of order");
                }
            }
            return Output{node};
        };
        definitions.push_back({std::move(task), dependencies[node], std::to_string(node)});
    }
    return Graph(std::move(definitions));
}

struct Metrics {
    std::size_t duplicate_executions = 0;
    std::size_t missing_executions = 0;
    std::size_t dependency_violations = 0;
    std::size_t transition_violations = 0;
    std::size_t result_violations = 0;

    bool passed() const {
        return duplicate_executions == 0 && missing_executions == 0 && dependency_violations == 0 &&
               transition_violations == 0 && result_violations == 0;
    }
};

struct NodeTrace {
    NodeState state = NodeState::Pending;
    std::optional<std::thread::id> worker_id;
};

void audit_events(const std::vector<Event>& events,
                  const std::unordered_map<RunId, std::size_t>& run_indices,
                  const Dependencies& dependencies, Metrics& metrics) {
    std::vector<std::vector<NodeTrace>> traces(run_count, std::vector<NodeTrace>(node_count));
    for (const auto& event : events) {
        const auto run = run_indices.find(event.work.run);
        if (run == run_indices.end() || event.work.node >= node_count) {
            ++metrics.transition_violations;
            continue;
        }

        auto& nodes = traces[run->second];
        auto& trace = nodes[event.work.node];
        const auto& predecessors = dependencies[event.work.node];
        if (event.state == NodeState::Ready || event.state == NodeState::Running) {
            for (NodeId predecessor : predecessors) {
                metrics.dependency_violations += nodes[predecessor].state != NodeState::Succeeded;
            }
        }
        switch (event.state) {
            case NodeState::Ready:
                metrics.transition_violations +=
                    trace.state != NodeState::Pending ||
                    event.worker_id.has_value() != !predecessors.empty();
                break;
            case NodeState::Running:
                metrics.transition_violations +=
                    trace.state != NodeState::Ready || !event.worker_id;
                trace.worker_id = event.worker_id;
                break;
            case NodeState::Succeeded:
                metrics.transition_violations += trace.state != NodeState::Running ||
                                                 !event.worker_id ||
                                                 event.worker_id != trace.worker_id;
                break;
            default:
                // Every task in this workload is expected to succeed.
                ++metrics.transition_violations;
                break;
        }
        trace.state = event.state;
    }

    for (const auto& run : traces) {
        for (const auto& trace : run) {
            metrics.transition_violations += trace.state != NodeState::Succeeded;
        }
    }
}

bool run_stress(std::size_t worker_count, const Dependencies& dependencies) {
    DAGExecutor executor(worker_count);
    std::vector<RunHandle> runs;
    std::vector<std::shared_ptr<Executions>> execution_counts;
    std::unordered_map<RunId, std::size_t> run_indices;
    runs.reserve(run_count);
    execution_counts.reserve(run_count);
    run_indices.reserve(run_count);

    const auto start = std::chrono::steady_clock::now();
    for (std::size_t run = 0; run < run_count; ++run) {
        auto counts = std::make_shared<Executions>(node_count);
        for (auto& count : *counts) {
            count.store(0, std::memory_order_relaxed);
        }
        auto graph = make_graph(dependencies, counts);
        runs.push_back(executor.run(graph));
        run_indices.emplace(runs.back().id, run);
        execution_counts.push_back(std::move(counts));
    }

    for (auto& run : runs) {
        if (run.result.wait_for(std::chrono::seconds(30)) != std::future_status::ready) {
            std::cerr << "Timed out waiting for run " << run.id << " with " << worker_count
                      << " workers\n";
            std::exit(EXIT_FAILURE);
        }
    }
    const std::chrono::duration<double, std::milli> elapsed =
        std::chrono::steady_clock::now() - start;
    executor.shutdown();

    Metrics metrics;
    for (std::size_t run = 0; run < runs.size(); ++run) {
        const auto result = runs[run].result.get();
        if (result.run != runs[run].id || result.nodes.size() != node_count) {
            ++metrics.result_violations;
        }
        for (NodeId node = 0; node < node_count; ++node) {
            const int count = (*execution_counts[run])[node].load(std::memory_order_relaxed);
            metrics.missing_executions += count == 0;
            if (count > 1) {
                metrics.duplicate_executions += count - 1;
            }
        }
        for (NodeId node = 0; node < result.nodes.size(); ++node) {
            const auto& value = result.nodes[node];
            const bool sink = node >= node_count - width;
            const auto* retained =
                value.output ? std::any_cast<NodeId>(value.output.get()) : nullptr;
            metrics.result_violations +=
                value.state != NodeState::Succeeded || value.error ||
                (sink ? !retained || *retained != node : bool(value.output));
        }
    }
    audit_events(executor.events(), run_indices, dependencies, metrics);

    std::cout << worker_count << ',' << run_count << ',' << run_count * node_count << ','
              << std::fixed << std::setprecision(2) << elapsed.count() << ','
              << metrics.duplicate_executions << ',' << metrics.missing_executions << ','
              << metrics.dependency_violations << ',' << metrics.transition_violations << ','
              << metrics.result_violations << '\n';
    return metrics.passed();
}

}  // namespace

int main() {
    const auto dependencies = make_dependencies();
    std::cout << "workers,runs,tasks,elapsed_ms,duplicates,missing,dependency_violations,"
                 "transition_violations,result_violations\n";
    bool passed = true;
    for (std::size_t workers : {1u, 2u, 4u, 8u}) {
        if (!run_stress(workers, dependencies)) {
            passed = false;
        }
    }
    return passed ? EXIT_SUCCESS : EXIT_FAILURE;
}
