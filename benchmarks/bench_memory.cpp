
#include <algorithm>
#include <atomic>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>

#include "dag/executor.hpp"

using namespace dag;

constexpr std::size_t MiB = 1024 * 1024;
constexpr std::size_t payload_size = MiB;
constexpr std::size_t node_count = 1000;

struct MemoryStats {
    std::atomic<std::size_t> live_bytes{0};
    std::atomic<std::size_t> peak_bytes{0};
    std::atomic<std::size_t> created{0};
};

struct Payload {
    MemoryStats& stats;
    std::unique_ptr<unsigned char[]> data;

    Payload(MemoryStats& stats, unsigned char value)
        : stats(stats),
          data(std::make_unique<unsigned char[]>(payload_size))
    {
        // Record the newly created payload.
        auto current =
            stats.live_bytes.fetch_add(payload_size)
            + payload_size;

        // Update the maximum safely.
        auto peak = stats.peak_bytes.load();

        while (current > peak &&
               !stats.peak_bytes.compare_exchange_weak(
                   peak, current)) {
        }

        stats.created.fetch_add(1);

        // Populate the allocated memory.
        std::fill_n(data.get(), payload_size, value);
    }

    ~Payload() {
        data.reset();
        stats.live_bytes.fetch_sub(payload_size);
    }

    Payload(const Payload&) = delete;
    Payload& operator=(const Payload&) = delete;
};

using PayloadPtr = std::shared_ptr<const Payload>;

int main() {
    MemoryStats stats;

    // Each task creates a unique 1 MiB payload.
    TaskFunction task = [&stats](const Inputs& inputs)
        -> Output
    {
        unsigned char value = 1;

        if (!inputs.empty()) {
            const auto& previous =
                std::any_cast<const PayloadPtr&>(
                    *inputs.at(0));

            value = static_cast<unsigned char>(
                previous->data[0] + 1);
        }

        PayloadPtr payload =
            std::make_shared<Payload>(stats, value);

        return payload;
    };

    // Construct a chain of 1000 nodes.
    std::vector<NodeDefinition> nodes;
    nodes.reserve(node_count);

    for (NodeId i = 0; i < node_count; ++i) {
        std::vector<NodeId> predecessors;

        if (i > 0) {
            predecessors.push_back(i - 1);
        }

        nodes.push_back({task, predecessors, ""});
    }

    Graph graph(std::move(nodes));

    {
        // Two workers, event logging disabled.
        DAGExecutor executor(2, false);

        Result result = executor.run(graph).result.get();

        // Ensure all worker-local references are released.
        executor.shutdown();

        if (result.nodes.size() != node_count) {
            throw std::runtime_error("Incorrect node count");
        }

        // Verify successful execution and output retention.
        for (NodeId i = 0; i < node_count; ++i) {
            const auto& node = result.nodes[i];

            if (node.state != NodeState::Succeeded) {
                throw std::runtime_error("Task failed");
            }

            if (i < node_count - 1 && node.output) {
                throw std::runtime_error(
                    "Intermediate output retained");
            }
        }

        if (!result.nodes.back().output) {
            throw std::runtime_error("Missing sink output");
        }

        const auto& sink =
            std::any_cast<const PayloadPtr&>(
                *result.nodes.back().output);

        if (sink->data[0] !=
            static_cast<unsigned char>(node_count)) {
            throw std::runtime_error("Incorrect sink value");
        }

        std::cout << "Live memory while retaining result: "
                  << stats.live_bytes.load() / double(MiB)
                  << " MiB\n";
    }

    // The executor and Result have now been destroyed.
    const auto peak = stats.peak_bytes.load();

    bool passed =
        stats.created.load() == node_count &&
        peak <= 8 * MiB &&
        stats.live_bytes.load() == 0;

    std::cout << "Nodes: " << node_count << '\n';
    std::cout << "Workers: 2\n";
    std::cout << "Payloads created: "
              << stats.created.load() << '\n';

    std::cout << "Peak live payload memory: "
              << peak / double(MiB) << " MiB\n";

    std::cout << "Live memory after cleanup: "
              << stats.live_bytes.load() / double(MiB)
              << " MiB\n";

    std::cout << "Target: <= 8 MiB\n";
    std::cout << "Result: "
              << (passed ? "PASS" : "FAIL") << '\n';

    return passed ? 0 : 1;
}
