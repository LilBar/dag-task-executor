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
    constexpr int repeats = 10;
    constexpr std::size_t count = 64;
    constexpr double target_task_ms = 10.0;

    std::uint64_t steps = 20000;

    // Calibrate the computational workload.
    DAGExecutor calibration_executor(1, false);

    Edges independent(count);

    for (int i = 0; i < 3; ++i) {
        auto graph =
            make_graph(independent, busy_task(steps));

        double total_ms = median_ms(
            3, count, [&] {
                return calibration_executor
                    .run(graph).result.get();
            });

        double task_ms = total_ms / count;

        steps = std::max<std::uint64_t>(
            1, static_cast<std::uint64_t>(
                steps * target_task_ms / task_ms));
    }

    calibration_executor.shutdown();

    auto task = busy_task(steps);

    std::cout << std::fixed << std::setprecision(3);
    std::cout << "Nodes: " << count << '\n';
    std::cout << "Iterations per task: " << steps << '\n';
    std::cout << "Trials: " << repeats << '\n';

    for (bool is_chain : {false, true}) {
        auto graph = make_graph(
            is_chain ? chain(count) : independent,
            task);

        std::cout << "\nGraph: "
                  << (is_chain ? "Chain" : "Independent")
                  << '\n';

        double t1 = 0;
        double t8 = 0;

        for (std::size_t workers : {1, 2, 4, 8}) {
            DAGExecutor executor(workers, false);

            // Warm-up execution.
            require_success(
                executor.run(graph).result.get(), count);

            std::vector<double> times;

            for (int i = 0; i < repeats; ++i) {
                auto start = Clock::now();

                auto result =
                    executor.run(graph).result.get();

                auto end = Clock::now();

                require_success(result, count);

                times.push_back(
                    std::chrono::duration<double, std::milli>(
                        end - start).count());
            }

            std::sort(times.begin(), times.end());

            double ms =
                (times[4] + times[5]) / 2.0;

            // Nearest-rank p95 for ten samples.
            double p95 = times.back();

            if (workers == 1) t1 = ms;
            if (workers == 8) t8 = ms;

            std::cout << "Workers: " << workers
                      << ", median: " << ms << " ms"
                      << ", p95: " << p95 << " ms"
                      << ", speedup: " << t1 / ms
                      << "x\n";
        }

        std::cout << "Average baseline time per node: "
                  << t1 / count << " ms\n";

        if (is_chain) {
            double overhead = (t8 / t1 - 1) * 100;

            std::cout << "Chain overhead: "
                      << overhead << " %\n";

            std::cout << "Target: <= 20 %\n";
            std::cout << "Result: "
                      << (overhead <= 20 ? "PASS" : "FAIL")
                      << '\n';
        } else {
            double speedup = t1 / t8;

            std::cout << "Speedup: "
                      << speedup << "x\n";

            std::cout << "Target: >= 5x\n";
            std::cout << "Result: "
                      << (speedup >= 5 ? "PASS" : "FAIL")
                      << '\n';
        }
    }

    return 0;
}
