#include <atomic>
#include <future>
#include <iostream>
#include <utility>
#include <vector>

#include "dag/executor.hpp"

using namespace dag;

int main() {
    constexpr std::size_t large_size = 1000;

    std::atomic<std::size_t> large_started{0};

    std::promise<void> first_started;
    auto first_started_future = first_started.get_future();

    std::promise<void> release_first;
    auto gate = release_first.get_future().share();

    // Large graph with 1000 independent tasks.
    TaskFunction large_task = [&](const Inputs&) -> Output {
        auto previous = large_started.fetch_add(1);

        // Pause the first task until the small graph is submitted.
        if (previous == 0) {
            first_started.set_value();
            gate.wait();
        }

        return 1;
    };

    std::vector<NodeDefinition> large_nodes;

    for (std::size_t i = 0; i < large_size; ++i) {
        large_nodes.push_back({large_task, {}, ""});
    }

    Graph large_graph(std::move(large_nodes));

    // Small graph records how many large tasks have started.
    TaskFunction small_task = [&](const Inputs&) -> Output {
        return large_started.load();
    };

    std::vector<NodeDefinition> small_nodes;
    small_nodes.push_back({small_task, {}, ""});

    Graph small_graph(std::move(small_nodes));

    // One worker makes the dispatch order unambiguous.
    DAGExecutor executor(1, false);

    auto large_run = executor.run(large_graph);

    first_started_future.get();

    // Submit the small graph while the large graph is active.
    auto small_run = [&] {
        try {
            return executor.run(small_graph);
        } catch (...) {
            release_first.set_value();
            throw;
        }
    }();

    // Allow the worker to continue.
    release_first.set_value();

    Result small_result = small_run.result.get();
    Result large_result = large_run.result.get();

    executor.shutdown();

    if (small_result.nodes.size() != 1 ||
        small_result.nodes[0].state != NodeState::Succeeded ||
        !small_result.nodes[0].output) {
        std::cerr << "Small graph failed\n";
        return 1;
    }

    auto started_before_small =
        std::any_cast<std::size_t>(
            *small_result.nodes[0].output);

    // Exclude the already-running task and count the
    // small task's own dispatch opportunity.
    auto dispatch_position = started_before_small;

    std::size_t succeeded = 0;

    for (const auto& node : large_result.nodes) {
        if (node.state == NodeState::Succeeded) {
            ++succeeded;
        }
    }

    bool passed =
        dispatch_position >= 1 &&
        dispatch_position <= 2 &&
        large_started.load() == large_size &&
        succeeded == large_size;

    std::cout << "Workers: 1\n";
    std::cout << "Large graph nodes: " << large_size << '\n';
    std::cout << "Small graph nodes: 1\n";

    std::cout << "Large tasks started before small task: "
              << started_before_small << '\n';

    std::cout << "Small task dispatch position after submission: "
              << dispatch_position << '\n';

    std::cout << "Large graph succeeded tasks: "
              << succeeded << '\n';

    std::cout << "Target dispatch position: <= 2\n";

    std::cout << "Result: "
              << (passed ? "PASS" : "FAIL") << '\n';

    return passed ? 0 : 1;
}