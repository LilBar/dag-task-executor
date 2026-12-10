// Compares execute_sequential() with DAGExecutor on random graphs with fixed seeds.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <future>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "dag/executor.hpp"

using namespace dag;

namespace {

void check(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << std::endl;
        // Skip destructors: a stuck executor would block here while joining its workers.
        std::_Exit(EXIT_FAILURE);
    }
}

// std distributions and std::shuffle differ between standard libraries. Raw mt19937_64 output
// does not, so these graphs are identical on every platform. Keep this generator in sync with
// tests/test_graph.cpp.
struct RandomDag {
    std::vector<std::vector<NodeId>> predecessors;
    std::vector<bool> fails;
};

RandomDag random_dag(std::uint64_t seed) {
    std::mt19937_64 random(seed);
    const std::size_t count = 1 + random() % 60;
    const std::uint64_t edge_percent = 2 + random() % 30;
    std::vector<NodeId> rank(count);
    for (NodeId node = 0; node < count; ++node) {
        rank[node] = node;
    }
    for (std::size_t i = count; i > 1; --i) {
        std::swap(rank[i - 1], rank[random() % i]);
    }
    RandomDag dag;
    dag.predecessors.resize(count);
    dag.fails.resize(count);
    // Edges only go from lower to higher rank, so no cycle is possible.
    for (std::size_t to = 0; to < count; ++to) {
        for (std::size_t from = 0; from < to; ++from) {
            if (random() % 100 < edge_percent) {
                dag.predecessors[rank[to]].push_back(rank[from]);
            }
        }
        dag.fails[rank[to]] = random() % 100 < 5;
    }
    return dag;
}

std::uint64_t mix(std::uint64_t hash, std::uint64_t value) {
    return (hash ^ value) * 1099511628211ULL;
}

// Every node has up to two predecessors, so the graph is wide and no task fails.
RandomDag large_dag(std::size_t count) {
    RandomDag dag;
    dag.predecessors.resize(count);
    dag.fails.resize(count);
    for (NodeId node = 1; node < count; ++node) {
        const NodeId first = (node - 1) / 2;
        const NodeId second = node / 3;
        dag.predecessors[node].push_back(first);
        if (second != first) {
            dag.predecessors[node].push_back(second);
        }
    }
    return dag;
}

// Returns the error that a failing node throws. Called only by the main thread.
// The errors are kept until the program exits, so a worker never frees one. Otherwise
// ThreadSanitizer reports a false race between reading an error's message and freeing it: it
// cannot see the reference count of std::exception_ptr, which is updated inside libstdc++.
std::exception_ptr error_of(NodeId node) {
    static std::vector<std::exception_ptr> errors;
    while (errors.size() <= node) {
        errors.push_back(
            std::make_exception_ptr(std::runtime_error("node " + std::to_string(errors.size()))));
    }
    return errors[node];
}

using RunCounts = std::vector<std::atomic<int>>;

// If runs is given, each task counts its own executions there. It must outlive every run.
Graph build(const RandomDag& dag, RunCounts* runs = nullptr) {
    std::vector<NodeDefinition> nodes;
    for (NodeId node = 0; node < dag.predecessors.size(); ++node) {
        const auto error = dag.fails[node] ? error_of(node) : nullptr;
        auto task = [node, runs, error](const Inputs& inputs) -> Output {
            if (runs) {
                ++(*runs)[node];
            }
            if (error) {
                std::rethrow_exception(error);
            }
            std::uint64_t hash = node + 1;
            for (const auto& input : inputs) {
                hash = mix(hash, std::any_cast<std::uint64_t>(*input));
            }
            return hash;
        };
        nodes.push_back({std::move(task), dag.predecessors[node], ""});
    }
    return Graph(std::move(nodes));
}

std::string message_of(const std::exception_ptr& error) {
    if (!error) {
        return "";
    }
    try {
        std::rethrow_exception(error);
    } catch (const std::exception& caught) {
        return caught.what();
    }
}

void compare(const Result& expected, const Result& actual, const std::string& where) {
    check(expected.nodes.size() == actual.nodes.size(), "node count" + where);
    for (NodeId node = 0; node < expected.nodes.size(); ++node) {
        const auto& left = expected.nodes[node];
        const auto& right = actual.nodes[node];
        const auto at = where + ", node " + std::to_string(node);
        check(left.state == right.state, "state" + at);
        check(message_of(left.error) == message_of(right.error), "error" + at);
        check(bool(left.output) == bool(right.output), "retained output" + at);
        check(!left.output || std::any_cast<std::uint64_t>(*left.output) ==
                                  std::any_cast<std::uint64_t>(*right.output),
              "value" + at);
    }
}

void run_and_compare(DAGExecutor& executor, const RandomDag& dag, const std::string& where) {
    RunCounts runs(dag.predecessors.size());
    for (auto& count : runs) {
        count = 0;
    }
    auto handle = executor.run(build(dag, &runs));
    check(handle.result.wait_for(std::chrono::seconds(30)) == std::future_status::ready,
          "timeout" + where);
    const auto result = handle.result.get();
    compare(execute_sequential(build(dag)), result, where);
    for (NodeId node = 0; node < runs.size(); ++node) {
        const int expected = result.nodes[node].state == NodeState::Skipped ? 0 : 1;
        check(runs[node] == expected,
              "runs exactly once, or never if skipped" + where + ", node " + std::to_string(node));
    }
}

}  // namespace

int main() {
    for (std::size_t workers : {1, 2, 4, 8}) {
        DAGExecutor executor(workers);
        for (std::uint64_t seed = 1; seed <= 500; ++seed) {
            const auto where =
                ": workers " + std::to_string(workers) + ", seed " + std::to_string(seed);
            run_and_compare(executor, random_dag(seed), where);
        }
        std::cout << "PASS: 500 random DAGs, " << workers << " workers\n";
    }

    // Workers must never wait for each other: 1,000 nodes have to finish on 2 workers.
    DAGExecutor executor(2);
    run_and_compare(executor, large_dag(1000), ": 1000 nodes, 2 workers");
    std::cout << "PASS: 1000 nodes, 2 workers\n";
    return EXIT_SUCCESS;
}
