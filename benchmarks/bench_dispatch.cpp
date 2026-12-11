#include <algorithm>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

#include "dag/executor.hpp"

using namespace dag;
using Clock = std::chrono::steady_clock;

struct TaskTrace {
    Clock::time_point ready;
    Clock::time_point running;
    int stage = 0;
    bool measured = false;
};

int main() {
    constexpr std::size_t workers = 8;
    constexpr std::size_t samples = 1000;
    constexpr std::size_t warmups = 20;
    constexpr double target_ms = 1.0;

    // Construct a graph containing one simple task.
    TaskFunction task = [](const Inputs&) -> Output {
        return 42;
    };

    std::vector<NodeDefinition> nodes;
    nodes.push_back({task, {}, ""});

    Graph graph(std::move(nodes));

    // Enable event logging.
    DAGExecutor executor(workers, true);

    std::unordered_map<RunId, TaskTrace> traces;

    // Submit one graph at a time.
    for (std::size_t i = 0; i < warmups + samples; ++i) {
        auto handle = executor.run(graph);

        const RunId id = handle.id;
        Result result = handle.result.get();

        if (result.nodes.size() != 1 ||
            result.nodes[0].state != NodeState::Succeeded) {
            throw std::runtime_error("Graph execution failed");
        }

        TaskTrace trace;
        trace.measured = i >= warmups;

        if (!traces.emplace(id, trace).second) {
            throw std::runtime_error("Duplicate run ID");
        }
    }

    executor.shutdown();

    // Retrieve the recorded execution events.
    const auto events = executor.events();

    for (const auto& event : events) {
        auto it = traces.find(event.work.run);

        if (it == traces.end() || event.work.node != 0) {
            throw std::runtime_error("Unexpected event");
        }

        auto& trace = it->second;

        if (event.state == NodeState::Pending &&
            trace.stage == 0) {
            continue;
        }

        if (event.state == NodeState::Ready &&
            trace.stage == 0) {

            trace.ready = event.time;
            trace.stage = 1;

        } else if (event.state == NodeState::Running &&
                   trace.stage == 1) {

            trace.running = event.time;
            trace.stage = 2;

        } else if (event.state == NodeState::Succeeded &&
                   trace.stage == 2) {

            trace.stage = 3;

        } else {
            throw std::runtime_error(
                "Invalid or duplicate event transition"
            );
        }
    }

    std::vector<double> delays;
    delays.reserve(samples);

    for (const auto& entry : traces) {
        const auto& trace = entry.second;

        // Reject incomplete event histories.
        if (trace.stage != 3) {
            throw std::runtime_error(
                "Incomplete event trace"
            );
        }

        if (trace.running < trace.ready) {
            throw std::runtime_error(
                "Invalid event timestamps"
            );
        }

        if (!trace.measured) {
            continue;
        }

        double delay_ms =
            std::chrono::duration<double, std::milli>(
                trace.running - trace.ready
            ).count();

        delays.push_back(delay_ms);
    }

    if (delays.size() != samples) {
        throw std::runtime_error(
            "Incorrect number of latency samples"
        );
    }

    std::sort(delays.begin(), delays.end());

    const double minimum = delays.front();
    const double maximum = delays.back();

    const double average =
        std::accumulate(delays.begin(), delays.end(), 0.0)
        / delays.size();

    const double median =
        (delays[(delays.size() - 1) / 2] +
         delays[delays.size() / 2]) / 2.0;

    // Nearest-rank 95th percentile.
    const std::size_t rank95 =
        (95 * delays.size() + 99) / 100;

    const double p95 = delays[rank95 - 1];

    const bool passed = p95 <= target_ms;

    std::cout << std::fixed << std::setprecision(6);

    std::cout << "Workers: " << workers << '\n';
    std::cout << "Warm-up runs: " << warmups << '\n';
    std::cout << "Measured samples: " << delays.size() << '\n';

    std::cout << "Minimum latency: " << minimum << " ms\n";
    std::cout << "Average latency: " << average << " ms\n";
    std::cout << "Median latency: " << median << " ms\n";
    std::cout << "P95 latency: " << p95 << " ms\n";
    std::cout << "Maximum latency: " << maximum << " ms\n";

    std::cout << "Target: <= " << target_ms << " ms\n";
    std::cout << "Result: "
              << (passed ? "PASS" : "FAIL") << '\n';

    return passed ? 0 : 1;
}
