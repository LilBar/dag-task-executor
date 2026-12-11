#include <atomic>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <utility>
#include <vector>

#include "dag/executor.hpp"

using namespace dag;
using Clock = std::chrono::steady_clock;

constexpr std::size_t node_count = 10000;
constexpr std::size_t workers = 2;
constexpr double target_seconds = 10.0;

bool benchmark(bool diamond) {
    // Track how many times each task executes.
    std::vector<std::atomic<unsigned int>> calls(node_count);

    for (auto& count : calls) {
        count.store(0);
    }

    std::vector<NodeDefinition> nodes;
    nodes.reserve(node_count);

    for (NodeId i = 0; i < node_count; ++i) {
        std::vector<NodeId> predecessors;

        if (i > 0) {
            if (!diamond) {
                // Chain: depend on previous task.
                predecessors.push_back(i - 1);
            } else if (i == node_count - 1) {
                // Diamond sink: depend on all middle tasks.
                for (NodeId j = 1; j < node_count - 1; ++j) {
                    predecessors.push_back(j);
                }
            } else {
                // Diamond middle task: depend on source.
                predecessors.push_back(0);
            }
        }

        TaskFunction task =
            [&calls, i](const Inputs& inputs) -> Output {
                calls[i].fetch_add(1);

                std::uint64_t value = 1;

                for (const auto& input : inputs) {
                    value +=
                        std::any_cast<std::uint64_t>(*input);
                }

                return value;
            };

        nodes.push_back({task, predecessors, ""});
    }

    Graph graph(std::move(nodes));
    DAGExecutor executor(workers, false);

    // Measure graph submission and execution.
    const auto start = Clock::now();

    Result result = executor.run(graph).result.get();

    const auto end = Clock::now();

    const double elapsed =
        std::chrono::duration<double>(end - start).count();

    executor.shutdown();

    // Check successful task executions.
    std::size_t succeeded = 0;

    for (const auto& node : result.nodes) {
        if (node.state == NodeState::Succeeded) {
            ++succeeded;
        }
    }

    // Check for duplicate or missing executions.
    std::size_t violations = 0;

    for (const auto& count : calls) {
        if (count.load() != 1) {
            ++violations;
        }
    }

    // Verify the final numerical result.
    const std::uint64_t expected =
        diamond ? 1 + 2 * (node_count - 2) : node_count;

    std::uint64_t actual = 0;
    bool has_output = false;

    if (!result.nodes.empty() &&
        result.nodes.back().output) {

        actual = std::any_cast<std::uint64_t>(
            *result.nodes.back().output);

        has_output = true;
    }

    const bool passed =
        result.nodes.size() == node_count &&
        succeeded == node_count &&
        violations == 0 &&
        has_output &&
        actual == expected &&
        elapsed <= target_seconds;

    std::cout << std::fixed << std::setprecision(6);

    std::cout << "Graph: "
              << (diamond ? "Wide diamond" : "Chain")
              << '\n';

    std::cout << "Nodes: " << node_count << '\n';
    std::cout << "Workers: " << workers << '\n';
    std::cout << "Succeeded tasks: " << succeeded << '\n';
    std::cout << "Execution count violations: "
              << violations << '\n';
    std::cout << "Expected output: " << expected << '\n';
    std::cout << "Actual output: " << actual << '\n';
    std::cout << "Execution time: " << elapsed << " s\n";
    std::cout << "Target: <= " << target_seconds << " s\n";
    std::cout << "Result: "
              << (passed ? "PASS" : "FAIL") << "\n\n";

    return passed;
}

int main() {
    const bool chain_passed = benchmark(false);
    const bool diamond_passed = benchmark(true);

    return chain_passed && diamond_passed ? 0 : 1;
}
