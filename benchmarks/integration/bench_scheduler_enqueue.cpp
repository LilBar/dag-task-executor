#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "dag/scheduler.hpp"

namespace {

using namespace dag;

constexpr std::size_t warmups = 5;
constexpr std::size_t sample_count = 101;

void check(bool condition, const char* failure) {
    if (!condition) {
        std::cerr << "FAILED: " << failure << '\n';
        std::exit(EXIT_FAILURE);
    }
}

std::shared_ptr<const Graph> make_graph(std::size_t roots, std::size_t successors) {
    std::vector<NodeDefinition> definitions;
    definitions.reserve(roots + successors);
    for (NodeId node = 0; node < roots + successors; ++node) {
        auto predecessors = node < roots ? std::vector<NodeId>{} : std::vector<NodeId>{0};
        definitions.push_back({[](const Inputs&) -> Output { return 1; }, std::move(predecessors),
                               std::to_string(node)});
    }
    auto graph = std::make_shared<Graph>(std::move(definitions));
    graph->validate();
    return graph;
}

double measure_completion(const std::shared_ptr<const Graph>& producer_graph,
                          const std::shared_ptr<const Graph>& backlog_graph,
                          const OutputHandle& output, bool verify_queue) {
    GraphRun producer(1, producer_graph);
    GraphRun backlog(2, backlog_graph);
    const auto successors = producer_graph->successors(0).size();
    const auto queued_tasks = backlog_graph->nodes().size();
    std::vector<OutputHandle> detached;
    std::mutex mutex;
    FairQueue queue;
    EventLogger events(false);
    Scheduler scheduler(queue, events);

    std::lock_guard lock(mutex);
    scheduler.start_locked(producer);
    const auto root = queue.pop_locked();
    check(
        root && root->run == producer.id && root->node == 0 && scheduler.claim_locked(producer, 0),
        "Expected the producer to be running before loading the queue");
    scheduler.start_locked(backlog);

    const auto start = std::chrono::steady_clock::now();
    scheduler.complete_locked(producer, 0, output, {}, detached);
    const std::chrono::duration<double, std::micro> elapsed =
        std::chrono::steady_clock::now() - start;

    check(producer.nodes[0].state == NodeState::Succeeded && producer.remaining_nodes == successors,
          "Producer completion must leave exactly its successors outstanding");
    for (NodeId node = 1; node <= successors; ++node) {
        check(producer.nodes[node].state == NodeState::Ready &&
                  producer.nodes[node].remaining_predecessors == 0,
              "Completion must make every successor ready");
    }

    if (verify_queue) {
        for (NodeId node = 0; node < queued_tasks; ++node) {
            const auto existing = queue.pop_locked();
            check(existing && existing->run == backlog.id && existing->node == node,
                  "The unrelated run must retain its turn and FIFO order");
            if (node < successors) {
                const auto inserted = queue.pop_locked();
                check(inserted && inserted->run == producer.id && inserted->node == node + 1,
                      "New successors must alternate with the existing run in FIFO order");
            }
        }
        check(!queue.pop_locked(), "The queue must contain exactly the backlog and new successors");
    }
    return elapsed.count();
}

}  // namespace

int main() {
    const auto output = std::make_shared<const dag::Output>(1);
    std::cout << "queued_tasks,new_successors,samples,median_us,p95_us\n";
    for (std::size_t queued_tasks : {1000, 4000, 16000, 32000}) {
        const auto backlog = make_graph(queued_tasks, 0);
        for (std::size_t successors : {1, 4}) {
            const auto producer = make_graph(1, successors);
            for (std::size_t sample = 0; sample < warmups; ++sample) {
                measure_completion(producer, backlog, output, sample == 0);
            }
            std::vector<double> timings;
            timings.reserve(sample_count);
            for (std::size_t sample = 0; sample < sample_count; ++sample) {
                timings.push_back(measure_completion(producer, backlog, output, false));
            }
            std::sort(timings.begin(), timings.end());
            const auto p95 = (95 * timings.size() + 99) / 100 - 1;
            std::cout << queued_tasks << ',' << successors << ',' << timings.size() << ','
                      << std::fixed << std::setprecision(3) << timings[timings.size() / 2] << ','
                      << timings[p95] << '\n';
        }
    }
}
