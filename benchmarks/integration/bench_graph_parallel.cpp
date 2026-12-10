// Compares execute_sequential() with DAGExecutor. Run the release build.
//
// Not built automatically: DAGExecutor cannot link until Scheduler (Member 2) and GraphRun,
// OutputStore and EventLogger (Member 4) are merged. Then move this file to benchmarks/.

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

#include "dag/executor.hpp"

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

// A failed run skips most of its work and would look fast, so it must not be reported.
void require_success(const Result& result, std::size_t node_count) {
    const bool succeeded =
        result.nodes.size() == node_count &&
        std::all_of(result.nodes.begin(), result.nodes.end(),
                    [](const NodeResult& node) { return node.state == NodeState::Succeeded; });
    if (!succeeded) {
        std::cerr << "FAILED: a benchmarked run did not succeed\n";
        std::exit(EXIT_FAILURE);
    }
}

// Times an action that returns a Result. The result is checked outside the timed section.
template <typename Action>
double median_ms(int repeats, std::size_t node_count, Action action) {
    std::vector<double> samples;
    for (int i = 0; i < repeats; ++i) {
        const auto start = Clock::now();
        const Result result = action();
        samples.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
        require_success(result, node_count);
    }
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];
}

}  // namespace

int main() {
    constexpr int repeats = 9;
    constexpr std::uint64_t steps = 20000;
    const auto task = busy_task(steps);
    std::cout << std::fixed << "1000 nodes, median of " << repeats
              << ", hardware threads: " << std::thread::hardware_concurrency() << '\n'
              << "shape          workers         ms    speedup\n";
    for (const auto& [name, make] : shapes) {
        const auto graph = make_graph(make(1000), task);
        const auto count = graph.nodes().size();
        const double sequential_ms =
            median_ms(repeats, count, [&] { return execute_sequential(graph); });
        std::cout << std::left << std::setw(14) << name << std::right << std::setw(8) << "seq"
                  << std::setprecision(3) << std::setw(11) << sequential_ms << '\n';
        for (std::size_t workers : {1, 2, 4, 8}) {
            DAGExecutor executor(workers, false);
            const double ms =
                median_ms(repeats, count, [&] { return executor.run(graph).result.get(); });
            std::cout << std::left << std::setw(14) << name << std::right << std::setw(8) << workers
                      << std::setprecision(3) << std::setw(11) << ms << std::setprecision(2)
                      << std::setw(11) << sequential_ms / ms << '\n';
        }
    }
    return EXIT_SUCCESS;
}
