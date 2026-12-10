
#include "dag/executor.hpp"
#include <algorithm>
#include <future>
#include <mutex>
#include <set>
#include <thread>
#include <vector>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

using namespace dag;
using namespace std::chrono_literals;

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

Result await_result(RunHandle& handle) {
    check(
        handle.result.wait_for(5s) ==
            std::future_status::ready,
        "Run did not finish within five seconds"
    );

    auto result = handle.result.get();

    check(result.run == handle.id, "Wrong run ID");

    return result;
}

void test_zero_workers() {
    bool rejected = false;

    try {
        DAGExecutor executor(0);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }

    check(rejected, "Zero workers must be rejected");

    std::cout << "PASS: Zero-worker rejection\n";
}

void test_empty_graph() {
    DAGExecutor executor(2);
    Graph graph;

    auto handle = executor.run(graph);

    check(
        handle.result.wait_for(0s) ==
            std::future_status::ready,
        "Empty graph must finish immediately"
    );

    auto result = await_result(handle);

    check(result.nodes.empty(), "Expected empty result");

    std::cout << "PASS: Empty graph\n";
}

void test_single_task() {
    DAGExecutor executor(2);
    Graph graph;

    graph.add("task", [](const Inputs&) -> Output {
        return 42;
    });

    auto handle = executor.run(graph);
    auto result = await_result(handle);

    check(result.nodes.size() == 1, "Wrong node count");

    const auto& node = result.nodes[0];

    check(
        node.state == NodeState::Succeeded,
        "Task did not succeed"
    );

    check(bool(node.output), "Missing task output");

    check(
        std::any_cast<int>(*node.output) == 42,
        "Incorrect task output"
    );

    std::cout << "PASS: Single task execution\n";
}

void test_task_exception() {
    DAGExecutor executor(2);
    Graph graph;

    graph.add("failure", [](const Inputs&) -> Output {
        throw std::runtime_error("Expected failure");
    });

    auto handle = executor.run(graph);
    auto result = await_result(handle);

    check(
        result.nodes[0].state == NodeState::Failed,
        "Throwing task must fail"
    );

    check(
        bool(result.nodes[0].error),
        "Missing exception"
    );

    bool correct_exception = false;

    try {
        std::rethrow_exception(result.nodes[0].error);
    } catch (const std::runtime_error& error) {
        correct_exception =
            std::string(error.what()) == "Expected failure";
    }

    check(correct_exception, "Wrong exception");

    std::cout << "PASS: Task exception handling\n";
}

void test_multiple_runs() {
    DAGExecutor executor(4);
    Graph graph;

    std::atomic<int> executions{0};

    graph.add("task", [&](const Inputs&) -> Output {
        return ++executions;
    });

    std::vector<RunHandle> handles;

    for (int i = 0; i < 100; ++i) {
        handles.push_back(executor.run(graph));
    }

    for (auto& handle : handles) {
        auto result = await_result(handle);

        check(
            result.nodes[0].state == NodeState::Succeeded,
            "Run failed"
        );
    }

    check(executions == 100, "Incorrect execution count");

    std::cout << "PASS: 100 graph runs\n";
}

void test_shutdown() {
    DAGExecutor executor(4);
    Graph graph;

    std::atomic<int> executions{0};

    for (int i = 0; i < 50; ++i) {
        graph.add(
            "task_" + std::to_string(i),
            [&](const Inputs&) -> Output {
                ++executions;
                return 1;
            }
        );
    }

    auto handle = executor.run(graph);

    executor.shutdown();

    check(
        executions == 50,
        "Shutdown did not drain accepted work"
    );

    auto result = await_result(handle);

    check(result.nodes.size() == 50, "Incomplete result");

    for (const auto& node : result.nodes) {
        check(
            node.state == NodeState::Succeeded,
            "Shutdown interrupted accepted work"
        );
    }

    // Sequential repeated shutdown must be safe.
    executor.shutdown();

    std::cout << "PASS: Graceful and repeated shutdown\n";
}

void test_submission_after_shutdown() {
    DAGExecutor executor(2);
    Graph graph;

    executor.shutdown();

    bool rejected = false;

    try {
        executor.run(graph);
    } catch (const std::runtime_error&) {
        rejected = true;
    }

    check(rejected, "Closed executor accepted a run");

    std::cout << "PASS: Submission after shutdown\n";
}

void test_null_submission() {
    DAGExecutor executor(2);

    bool rejected = false;

    try {
        executor.submit(nullptr);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }

    check(rejected, "Null graph must be rejected");

    std::cout << "PASS: Null graph rejection\n";
}


void test_parallel_execution() {
    std::atomic<int> started{0};
    std::atomic<int> active{0};
    std::atomic<int> peak{0};

    std::promise<void> release;
    auto gate = release.get_future().share();

    DAGExecutor executor(4);
    Graph graph;

    for (int i = 0; i < 4; ++i) {
        graph.add(
            "parallel_" + std::to_string(i),
            [&](const Inputs&) -> Output {
                int current = active.fetch_add(1) + 1;

                int previous = peak.load();

                while (current > previous &&
                       !peak.compare_exchange_weak(
                           previous, current)) {
                }

                ++started;

                gate.wait();

                --active;

                return 1;
            }
        );
    }

    auto handle = executor.run(graph);

    auto deadline =
        std::chrono::steady_clock::now() + 5s;

    while (started.load() < 4 &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }

    bool all_started = started.load() == 4;

    release.set_value();

    auto result = await_result(handle);

    check(all_started, "Four workers did not run concurrently");
    check(peak.load() == 4, "Expected four simultaneous tasks");

    for (const auto& node : result.nodes) {
        check(node.state == NodeState::Succeeded,
              "Parallel task failed");
    }

    std::cout << "PASS: Actual parallel execution (peak = "
              << peak.load() << ")\n";
}

void test_worker_reuse() {
    std::mutex ids_mutex;
    std::set<std::thread::id> worker_ids;

    DAGExecutor executor(4);
    Graph graph;

    for (int i = 0; i < 200; ++i) {
        graph.add(
            "reuse_" + std::to_string(i),
            [&](const Inputs&) -> Output {
                std::lock_guard<std::mutex> lock(ids_mutex);

                worker_ids.insert(
                    std::this_thread::get_id()
                );

                return 1;
            }
        );
    }

    auto handle = executor.run(graph);
    auto result = await_result(handle);

    executor.shutdown();

    check(result.nodes.size() == 200,
          "Incorrect number of tasks");

    check(!worker_ids.empty(),
          "No workers recorded");

    check(worker_ids.size() <= 4,
          "Executor exceeded worker pool size");

    for (const auto& node : result.nodes) {
        check(node.state == NodeState::Succeeded,
              "Worker reuse task failed");
    }

    std::cout << "PASS: Worker reuse (200 tasks, "
              << worker_ids.size()
              << " worker IDs)\n";
}

void test_concurrent_submissions() {
    std::atomic<int> executions{0};

    DAGExecutor executor(4);
    Graph graph;

    graph.add("task", [&](const Inputs&) -> Output {
        ++executions;
        return 42;
    });

    constexpr int submitters = 8;
    constexpr int runs_per_thread = 50;

    std::mutex ids_mutex;
    std::set<RunId> run_ids;

    std::vector<std::thread> threads;

    for (int i = 0; i < submitters; ++i) {
        threads.emplace_back([&]() {
            for (int j = 0; j < runs_per_thread; ++j) {
                auto handle = executor.run(graph);

                {
                    std::lock_guard<std::mutex> lock(ids_mutex);

                    check(
                        run_ids.insert(handle.id).second,
                        "Duplicate run ID"
                    );
                }

                auto result = await_result(handle);

                check(
                    result.nodes[0].state ==
                        NodeState::Succeeded,
                    "Concurrent submission failed"
                );
            }
        });
    }

    for (auto& thread : threads) {
        thread.join();
    }

    executor.shutdown();

    check(executions.load() == 400,
          "Incorrect execution count");

    check(run_ids.size() == 400,
          "Incorrect number of unique run IDs");

    std::cout
        << "PASS: Concurrent submissions (400 runs)\n";
}


void test_cancellation() {
    std::promise<void> started;
    auto started_future = started.get_future();

    std::promise<void> release;
    auto gate = release.get_future().share();

    std::atomic<int> unexpected_executions{0};

    DAGExecutor executor(1);
    Graph graph;

    graph.add("running", [&](const Inputs&) -> Output {
        started.set_value();

        gate.wait();

        return 42;
    });

    for (int i = 0; i < 10; ++i) {
        graph.add(
            "queued_" + std::to_string(i),
            [&](const Inputs&) -> Output {
                ++unexpected_executions;
                return 0;
            }
        );
    }

    auto handle = executor.run(graph);

    check(
        started_future.wait_for(5s) ==
            std::future_status::ready,
        "First task did not start"
    );

    bool cancelled = executor.cancel(handle.id);
    bool repeated = executor.cancel(handle.id);

    release.set_value();

    auto result = await_result(handle);

    check(cancelled, "Cancellation was rejected");
    check(!repeated, "Repeated cancellation accepted");

    check(result.nodes.size() == 11,
          "Incorrect cancellation result size");

    check(result.nodes[0].state == NodeState::Succeeded,
          "Running task was incorrectly cancelled");

    for (NodeId id = 1; id < result.nodes.size(); ++id) {
        check(
            result.nodes[id].state == NodeState::Cancelled,
            "Queued task was not cancelled"
        );
    }

    check(unexpected_executions.load() == 0,
          "Cancelled task was executed");

    std::cout << "PASS: Cancellation during execution\n";
}


void test_snapshot_isolation() {
    std::promise<void> release;
    auto gate = release.get_future().share();

    std::atomic<int> added_task_executions{0};

    DAGExecutor executor(2);
    Graph graph;

    graph.add("original", [&](const Inputs&) -> Output {
        gate.wait();
        return 42;
    });

    auto first = executor.run(graph);

    graph.add("added_later", [&](const Inputs&) -> Output {
        ++added_task_executions;
        return 100;
    });

    release.set_value();

    auto first_result = await_result(first);

    check(first_result.nodes.size() == 1,
          "Original snapshot was modified");

    check(added_task_executions.load() == 0,
          "New task leaked into original run");

    auto second = executor.run(graph);
    auto second_result = await_result(second);

    check(second_result.nodes.size() == 2,
          "New run did not see updated graph");

    check(added_task_executions.load() == 1,
          "New task execution count is incorrect");

    std::cout << "PASS: Graph snapshot isolation\n";
}


void test_fair_scheduling() {
    std::promise<void> started;
    auto started_future = started.get_future();

    std::promise<void> release;
    auto gate = release.get_future().share();

    std::vector<int> order;

    DAGExecutor executor(1);

    Graph a;
    Graph b;

    a.add("A0", [&](const Inputs&) -> Output {
        order.push_back(10);
        started.set_value();
        gate.wait();
        return 0;
    });

    a.add("A1", [&](const Inputs&) -> Output {
        order.push_back(11);
        return 0;
    });

    a.add("A2", [&](const Inputs&) -> Output {
        order.push_back(12);
        return 0;
    });

    b.add("B0", [&](const Inputs&) -> Output {
        order.push_back(20);
        return 0;
    });

    b.add("B1", [&](const Inputs&) -> Output {
        order.push_back(21);
        return 0;
    });

    auto first = executor.run(a);

    check(
        started_future.wait_for(5s) ==
            std::future_status::ready,
        "First task did not start"
    );

    auto second = executor.run(b);

    release.set_value();

    await_result(first);
    await_result(second);

    executor.shutdown();

    const std::vector<int> expected{
        10, 11, 20, 12, 21
    };

    check(order == expected,
          "Executor violated round-robin ordering");

    std::cout << "PASS: Fair scheduling integration\n";
}



int main() {
    // Basic runtime tests
    test_zero_workers();
    test_empty_graph();
    test_single_task();
    test_task_exception();
    test_multiple_runs();
    test_shutdown();
    test_submission_after_shutdown();
    test_null_submission();

    // Advanced concurrency tests
    test_parallel_execution();
    test_worker_reuse();
    test_concurrent_submissions();
    test_cancellation();
    test_snapshot_isolation();
    test_fair_scheduling();

    std::cout << "\nAll independent tests passed!\n";

    return EXIT_SUCCESS;
}