// Measures Graph::validate() scaling and execute_sequential(). Run the release build.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "dag/graph.hpp"

using namespace dag;

namespace {

using Clock = std::chrono::steady_clock;
using Edges = std::vector<std::vector<NodeId>>;  // Predecessors of each node.

Edges chain(std::size_t count) {
    Edges edges(count);
    for (NodeId node = 1; node < count; ++node) {
        edges[node] = {node - 1};
    }
    return edges;
}

// One source and count - 1 sinks.
Edges fan_out(std::size_t count) {
    Edges edges(count);
    for (NodeId node = 1; node < count; ++node) {
        edges[node] = {0};
    }
    return edges;
}

// One source, count - 2 parallel nodes, one sink.
Edges diamond(std::size_t count) {
    Edges edges = fan_out(count);
    edges.back().clear();
    for (NodeId node = 1; node + 1 < count; ++node) {
        edges.back().push_back(node);
    }
    return edges;
}

// Four-node diamonds (source, two middles, sink) connected end to end.
Edges diamond_chain(std::size_t count) {
    Edges edges(count / 4 * 4);
    for (NodeId base = 0; base < edges.size(); base += 4) {
        if (base != 0) {
            edges[base] = {base - 1};
        }
        edges[base + 1] = {base};
        edges[base + 2] = {base};
        edges[base + 3] = {base + 1, base + 2};
    }
    return edges;
}

const std::vector<std::pair<const char*, Edges (*)(std::size_t)>> shapes{
    {"chain", chain}, {"fan-out", fan_out}, {"diamond", diamond}, {"diamond-chain", diamond_chain}};

Graph make_graph(const Edges& edges, const TaskFunction& task) {
    std::vector<NodeDefinition> nodes;
    nodes.reserve(edges.size());
    for (const auto& predecessors : edges) {
        nodes.push_back({task, predecessors, ""});
    }
    return Graph(std::move(nodes));
}

// Deterministic CPU work that the optimizer cannot remove. steps == 0 is an empty task.
TaskFunction busy_task(std::uint64_t steps) {
    return [steps](const Inputs& inputs) -> Output {
        std::uint64_t value = inputs.size() + 1;
        for (std::uint64_t i = 0; i < steps; ++i) {
            value ^= value << 13;
            value ^= value >> 7;
            value ^= value << 17;
        }
        return value;
    };
}

template <typename Action>
double median_ms(int repeats, Action action) {
    std::vector<double> samples;
    for (int i = 0; i < repeats; ++i) {
        const auto start = Clock::now();
        action();
        samples.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
    }
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];
}

struct Shape {
    std::size_t edges = 0;
    std::size_t critical_path = 0;  // Nodes on the longest path; every task costs the same.
};

Shape measure_shape(Graph& graph) {
    graph.validate();
    Shape shape;
    std::vector<std::size_t> longest_path(graph.nodes().size(), 1);
    for (NodeId node : graph.topological_order()) {
        for (NodeId predecessor : graph.nodes()[node].predecessors) {
            ++shape.edges;
            longest_path[node] = std::max(longest_path[node], longest_path[predecessor] + 1);
        }
        shape.critical_path = std::max(shape.critical_path, longest_path[node]);
    }
    return shape;
}

}  // namespace

int main() {
    constexpr int repeats = 9;
    constexpr std::uint64_t steps = 20000;
    const auto task = busy_task(steps);
    std::cout << std::fixed;

    std::cout << "Hardware threads: " << std::thread::hardware_concurrency() << "\n\n"
              << "validate(), median of " << repeats << "\n"
              << "shape             nodes     edges         ms   ns/(V+E)\n";
    for (const auto& [name, make] : shapes) {
        for (std::size_t count : {1000, 10000, 100000, 1000000}) {
            auto graph = make_graph(make(count), busy_task(0));
            const auto shape = measure_shape(graph);
            const auto nodes = graph.nodes().size();
            const double ms = median_ms(repeats, [&] { graph.validate(); });
            std::cout << std::left << std::setw(14) << name << std::right << std::setw(9) << nodes
                      << std::setw(10) << shape.edges << std::setprecision(3) << std::setw(11) << ms
                      << std::setprecision(1) << std::setw(11)
                      << ms * 1e6 / static_cast<double>(nodes + shape.edges) << '\n';
        }
    }

    const double task_us = median_ms(1001, [&] { task({}); }) * 1000;
    std::cout
        << "\nexecute_sequential(), 1000 nodes, median of " << repeats
        << ", one task = " << std::setprecision(2) << task_us << " us\n"
        << "Bound columns are the theoretical limit min(P, nodes/critical path), NOT "
           "measurements.\n"
        << "shape           empty ms    busy ms  critical path  bound P=2  bound P=4  bound P=8\n";
    for (const auto& [name, make] : shapes) {
        const auto edges = make(1000);
        auto empty = make_graph(edges, busy_task(0));
        auto busy = make_graph(edges, task);
        const auto shape = measure_shape(busy);
        const double empty_ms = median_ms(repeats, [&] { execute_sequential(empty); });
        const double busy_ms = median_ms(repeats, [&] { execute_sequential(busy); });
        const double parallelism =
            static_cast<double>(busy.nodes().size()) / static_cast<double>(shape.critical_path);
        std::cout << std::left << std::setw(14) << name << std::right << std::setprecision(3)
                  << std::setw(10) << empty_ms << std::setw(11) << busy_ms << std::setw(15)
                  << shape.critical_path << std::setprecision(2);
        for (double workers : {2.0, 4.0, 8.0}) {
            std::cout << std::setw(11) << std::min(workers, parallelism);
        }
        std::cout << '\n';
    }
    return EXIT_SUCCESS;
}
