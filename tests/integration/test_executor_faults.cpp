#include "dag/executor.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <new>
#include <stdexcept>
#include <memory>
#include <vector>

namespace {

// -1: normal allocation
//  0: fail the next allocation
// >0: allow this many allocations before failure
thread_local long allocations_before_failure = -1;

thread_local bool persistent_failure = false;

void* allocate(std::size_t size) {
    if (allocations_before_failure == 0) {
        if (!persistent_failure) {
            allocations_before_failure = -1;
        }

        throw std::bad_alloc();
    }

    if (allocations_before_failure > 0) {
        --allocations_before_failure;
    }

    if (void* ptr = std::malloc(size == 0 ? 1 : size)) {
        return ptr;
    }

    throw std::bad_alloc();
}

void arm_failure(bool persistent = false) noexcept {
    persistent_failure = persistent;
    allocations_before_failure = 0;
}

void arm_failure_after(
    long successful_allocations
) noexcept {
    persistent_failure = false;
    allocations_before_failure =
        successful_allocations;
}

void reset_failure() noexcept {
    allocations_before_failure = -1;
    persistent_failure = false;
}

}  // namespace

// Allocation overrides are isolated to this executable.

void* operator new(std::size_t size) {
    return allocate(size);
}

void* operator new[](std::size_t size) {
    return allocate(size);
}

void operator delete(void* ptr) noexcept {
    std::free(ptr);
}

void operator delete[](void* ptr) noexcept {
    std::free(ptr);
}

void operator delete(
    void* ptr,
    std::size_t
) noexcept {
    std::free(ptr);
}

void operator delete[](
    void* ptr,
    std::size_t
) noexcept {
    std::free(ptr);
}

using namespace dag;
using namespace std::chrono_literals;

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void await_ready(RunHandle& handle) {
    check(
        handle.result.wait_for(5s) ==
            std::future_status::ready,
        "Run did not finish within five seconds"
    );
}

Result await_result(RunHandle& handle) {
    await_ready(handle);

    auto result = handle.result.get();

    check(result.run == handle.id, "Wrong run ID");

    return result;
}

void expect_bad_alloc(RunHandle& handle) {
    await_ready(handle);

    bool correct_exception = false;

    try {
        handle.result.get();
    } catch (const std::bad_alloc&) {
        correct_exception = true;
    } catch (...) {
        check(false, "Unexpected infrastructure exception");
    }

    check(
        correct_exception,
        "Expected exceptional future with bad_alloc"
    );
}

void verify_healthy_run(DAGExecutor& executor) {
    Graph graph;

    graph.add("healthy", [](const Inputs&) -> Output {
        return 42;
    });

    auto handle = executor.run(graph);
    auto result = await_result(handle);

    check(result.nodes.size() == 1,
          "Incorrect healthy result size");

    check(result.nodes[0].state == NodeState::Succeeded,
          "Healthy task did not succeed");

    check(bool(result.nodes[0].output),
          "Healthy task output missing");

    check(
        std::any_cast<int>(*result.nodes[0].output) == 42,
        "Incorrect healthy task output"
    );
}


// TEST 1: User bad_alloc is an ordinary task failure.

void test_user_bad_alloc() {
    DAGExecutor executor(1, false);

    Graph graph;

    graph.add("failure", [](const Inputs&) -> Output {
        throw std::bad_alloc();
    });

    auto handle = executor.run(graph);
    auto result = await_result(handle);

    check(result.nodes.size() == 1,
          "Incorrect result size");

    check(result.nodes[0].state == NodeState::Failed,
          "User bad_alloc must be an ordinary task failure");

    check(bool(result.nodes[0].error),
          "User exception missing");

    bool correct_exception = false;

    try {
        std::rethrow_exception(result.nodes[0].error);
    } catch (const std::bad_alloc&) {
        correct_exception = true;
    }

    check(correct_exception,
          "Incorrect user exception type");

    verify_healthy_run(executor);

    executor.shutdown();

    std::cout
        << "PASS: User bad_alloc remains a task failure\n";
}


// TEST 2: Output handle allocation failure.

void test_output_allocation_failure() {
    std::atomic<int> executions{0};
    std::atomic<int> unexpected_executions{0};

    DAGExecutor executor(1, false);

    Graph graph;

    graph.add("failure", [&](const Inputs&) -> Output {
        ++executions;

        // Construct the user output before arming failure.
        Output value = 42;

        // The next allocation should be the Executor's
        // shared output handle.
        arm_failure();

        return value;
    });

    graph.add("dependent", [&](const Inputs&) -> Output {
        ++unexpected_executions;
        return 0;
    }, {"failure"});

    auto handle = executor.run(graph);

    expect_bad_alloc(handle);

    check(executions.load() == 1,
          "Failed task was retried");

    check(unexpected_executions.load() == 0,
          "Dependent task executed after abort");

    verify_healthy_run(executor);

    executor.shutdown();

    std::cout
        << "PASS: Output allocation failure and worker reuse\n";
}


// TEST 3: Persistent allocation failure.

void test_persistent_allocation_failure() {
    std::atomic<int> executions{0};
    std::atomic<int> unexpected_executions{0};

    DAGExecutor executor(1, false);

    Graph graph;

    graph.add("failure", [&](const Inputs&) -> Output {
        ++executions;

        Output value = 42;

        // Every intercepted allocation on this worker
        // will now fail until the worker exits.
        arm_failure(true);

        return value;
    });

    graph.add("dependent", [&](const Inputs&) -> Output {
        ++unexpected_executions;
        return 0;
    }, {"failure"});

    auto handle = executor.run(graph);

    expect_bad_alloc(handle);

    check(executions.load() == 1,
          "Infrastructure-failed task was retried");

    check(unexpected_executions.load() == 0,
          "Dependent task executed after emergency abort");

    // Shutdown must work even while the worker's
    // allocation failure remains armed.
    executor.shutdown();

    executor.shutdown();

    std::cout
        << "PASS: Persistent allocation failure and shutdown\n";
}


// TEST 4: Infrastructure failure must not affect
// an unrelated accepted graph run.

void test_unrelated_run_isolation() {
    std::promise<void> started;
    auto started_future = started.get_future();

    std::promise<void> release;
    auto gate = release.get_future().share();

    std::atomic<int> failed_executions{0};
    std::atomic<int> healthy_executions{0};

    DAGExecutor executor(1, false);

    Graph failing_graph;

    failing_graph.add(
        "failure",
        [&](const Inputs&) -> Output {
            ++failed_executions;

            started.set_value();
            gate.wait();

            Output value = 42;

            arm_failure();

            return value;
        }
    );

    Graph healthy_graph;

    healthy_graph.add(
        "healthy",
        [&](const Inputs&) -> Output {
            ++healthy_executions;
            return 100;
        }
    );

    auto failed_handle = executor.run(failing_graph);

    check(
        started_future.wait_for(5s) ==
            std::future_status::ready,
        "Failing task did not start"
    );

    // Submit another run before allowing failure.
    auto healthy_handle = executor.run(healthy_graph);

    release.set_value();

    expect_bad_alloc(failed_handle);

    auto result = await_result(healthy_handle);

    check(failed_executions.load() == 1,
          "Failing task was retried");

    check(healthy_executions.load() == 1,
          "Unrelated task did not execute exactly once");

    check(result.nodes.size() == 1,
          "Incorrect unrelated result size");

    check(result.nodes[0].state == NodeState::Succeeded,
          "Infrastructure failure affected unrelated run");

    check(bool(result.nodes[0].output),
          "Unrelated output missing");

    check(
        std::any_cast<int>(*result.nodes[0].output) == 100,
        "Incorrect unrelated output"
    );

    executor.shutdown();

    std::cout
        << "PASS: Infrastructure failure isolation\n";
}


// TEST 5: Allocation failure before cancellation
// commits must leave the run unchanged.

void test_cancellation_reservation_failure() {
    std::promise<void> started;
    auto started_future = started.get_future();

    std::promise<void> release;
    auto gate = release.get_future().share();

    std::atomic<int> executions{0};

    DAGExecutor executor(1, false);

    Graph graph;

    graph.add("running", [&](const Inputs&) -> Output {
        ++executions;

        started.set_value();
        gate.wait();

        return 42;
    });

    graph.add("queued", [&](const Inputs&) -> Output {
        ++executions;
        return 100;
    });

    auto handle = executor.run(graph);

    check(
        started_future.wait_for(5s) ==
            std::future_status::ready,
        "Running task did not start"
    );

    bool threw = false;

    // This failure is armed on the calling thread,
    // not the worker thread.
    arm_failure();

    try {
        executor.cancel(handle.id);
    } catch (const std::bad_alloc&) {
        threw = true;
    } catch (...) {
        reset_failure();
        throw;
    }

    reset_failure();

    release.set_value();

    auto result = await_result(handle);

    check(threw,
          "Cancellation reservation should have failed");

    check(result.nodes.size() == 2,
          "Incorrect result size");

    check(executions.load() == 2,
          "Failed cancellation changed queued work");

    for (const auto& node : result.nodes) {
        check(node.state == NodeState::Succeeded,
              "Failed cancellation changed node state");
    }

    verify_healthy_run(executor);

    executor.shutdown();

    std::cout
        << "PASS: Cancellation reservation rollback\n";
}

// TEST 6: Allocation failures during output handling
// and finalization must not strand the run.

void test_finalization_allocation_sweep() {
    constexpr long allocation_points = 2;

    for (long budget = 0;
         budget < allocation_points;
         ++budget) {

        std::atomic<int> executions{0};

        DAGExecutor executor(1, false);

        Graph graph;

        graph.add(
            "task",
            [&](const Inputs&) -> Output {
                ++executions;

                Output value = 42;

                arm_failure_after(budget);

                return value;
            }
        );

        auto handle = executor.run(graph);

        expect_bad_alloc(handle);

        check(
            executions.load() == 1,
            "Task was retried after allocation failure"
        );

        // The same worker must remain usable.
        verify_healthy_run(executor);

        // No failed run may remain in the registry
        // and prevent shutdown.
        executor.shutdown();
        executor.shutdown();

        std::cout
            << "PASS: Allocation failure at budget "
            << budget << '\n';
    }

    std::cout
        << "PASS: Output and finalization allocation sweep\n";
}

// TEST 7: Allocation failures across a dependency chain.

void test_dependency_allocation_sweep() {
    constexpr long max_budget = 64;

    int failed_runs = 0;
    bool successful_run = false;

    for (long budget = 0;
         budget < max_budget;
         ++budget) {

        std::atomic<int> root_executions{0};
        std::atomic<int> child_executions{0};

        DAGExecutor executor(1, false);

        Graph graph;

        graph.add(
            "root",
            [&](const Inputs&) -> Output {
                ++root_executions;

                Output value = 42;

                arm_failure_after(budget);

                return value;
            }
        );

        graph.add(
            "child",
            [&](const Inputs& inputs) -> Output {
                ++child_executions;

                check(inputs.size() == 1,
                      "Incorrect predecessor input count");

                check(bool(inputs[0]),
                      "Missing predecessor output");

                return std::any_cast<int>(*inputs[0]) + 1;
            },
            {"root"}
        );

        auto handle = executor.run(graph);

        await_ready(handle);

        bool infrastructure_failed = false;

        try {
            auto result = handle.result.get();

            check(result.run == handle.id,
                  "Incorrect run ID");

            check(result.nodes.size() == 2,
                  "Incorrect result size");

            check(
                result.nodes[0].state ==
                    NodeState::Succeeded,
                "Root did not succeed"
            );

            check(
                result.nodes[1].state ==
                    NodeState::Succeeded,
                "Child did not succeed"
            );

            check(bool(result.nodes[1].output),
                  "Missing child output");

            check(
                std::any_cast<int>(
                    *result.nodes[1].output
                ) == 43,
                "Incorrect child output"
            );

            successful_run = true;

        } catch (const std::bad_alloc&) {
            infrastructure_failed = true;
            ++failed_runs;
        }

        check(root_executions.load() == 1,
              "Root task was retried");

        check(child_executions.load() <= 1,
              "Child task was retried");

        if (infrastructure_failed) {
            // A one-shot failure has already disarmed.
            verify_healthy_run(executor);
        }

        executor.shutdown();

        if (successful_run) {
            check(child_executions.load() == 1,
                  "Successful run missed child execution");

            break;
        }
    }

    check(failed_runs > 0,
          "No allocation failures were exercised");

    check(successful_run,
          "Allocation sweep never reached success");

    std::cout
        << "PASS: Dependency allocation sweep ("
        << failed_runs
        << " failure points)\n";
}

// TEST 8: Infrastructure failure must not finalize
// a run while another task is still executing.

void test_concurrent_emergency_recovery() {
    std::atomic<int> failing_executions{0};
    std::atomic<int> running_executions{0};
    std::atomic<int> dependent_executions{0};

    std::promise<void> running_started;
    auto started = running_started.get_future();

    std::promise<void> release_running;
    auto running_gate =
        release_running.get_future().share();

    std::promise<void> failing_started;
    auto failure_started =
        failing_started.get_future();

    std::promise<void> release_failure;
    auto failure_gate =
        release_failure.get_future().share();

    DAGExecutor executor(2, false);

    Graph graph;

    graph.add(
        "failing",
        [&](const Inputs&) -> Output {
            ++failing_executions;

            failing_started.set_value();
            failure_gate.wait();

            Output value = 42;

            arm_failure();

            return value;
        }
    );

    graph.add(
        "running",
        [&](const Inputs&) -> Output {
            ++running_executions;

            running_started.set_value();
            running_gate.wait();

            return 100;
        }
    );

    graph.add(
        "dependent",
        [&](const Inputs&) -> Output {
            ++dependent_executions;
            return 200;
        },
        {"failing", "running"}
    );

    auto handle = executor.run(graph);

    check(
        started.wait_for(std::chrono::seconds(5)) ==
            std::future_status::ready,
        "Second worker did not start"
    );

    check(
        failure_started.wait_for(
            std::chrono::seconds(5)
        ) == std::future_status::ready,
        "Failing worker did not start"
    );

    // Allow the first worker to encounter
    // its infrastructure failure.
    release_failure.set_value();

    // Submit independent work. Only the failing
    // worker is available to execute it.
    Graph probe;

    probe.add(
        "probe",
        [](const Inputs&) -> Output {
            return 123;
        }
    );

    auto probe_handle = executor.run(probe);
    auto probe_result = await_result(probe_handle);

    check(
        probe_result.nodes[0].state ==
            NodeState::Succeeded,
        "Recovering worker could not execute probe"
    );

    // Recovery has progressed, but the second
    // worker remains blocked.
    check(
        handle.result.wait_for(
            std::chrono::seconds(0)
        ) == std::future_status::timeout,
        "Run finalized while a task was still running"
    );

    check(
        dependent_executions.load() == 0,
        "Dependent executed after infrastructure failure"
    );

    // Let the remaining running task finish.
    release_running.set_value();

    expect_bad_alloc(handle);

    check(
        failing_executions.load() == 1,
        "Failing task executed more than once"
    );

    check(
        running_executions.load() == 1,
        "Running task executed more than once"
    );

    check(
        dependent_executions.load() == 0,
        "Cancelled dependent was executed"
    );

    verify_healthy_run(executor);

    executor.shutdown();

    std::cout
        << "PASS: Concurrent emergency recovery\n";
}

struct ReentrantOutput {
    DAGExecutor& executor;
    std::atomic<int>& destructions;

    ReentrantOutput(
        DAGExecutor& executor_ref,
        std::atomic<int>& destruction_count
    )
        : executor(executor_ref),
          destructions(destruction_count) {}

    ~ReentrantOutput() {
        // Acquires the executor mutex.
        // Must execute outside that mutex.
        (void)executor.events();

        ++destructions;
    }
};


// TEST 9: Stored outputs must be destroyed
// outside the executor mutex during recovery.

void test_output_destruction_during_recovery() {
    std::atomic<int> destructions{0};
    std::atomic<int> producer_executions{0};
    std::atomic<int> consumer_executions{0};
    std::atomic<int> dependent_executions{0};

    DAGExecutor executor(1, false);

    Graph graph;

    graph.add(
        "producer",
        [&](const Inputs&) -> Output {
            ++producer_executions;

            return std::make_shared<ReentrantOutput>(
                executor,
                destructions
            );
        }
    );

    graph.add(
        "consumer",
        [&](const Inputs& inputs) -> Output {
            ++consumer_executions;

            check(
                inputs.size() == 1,
                "Incorrect consumer input count"
            );

            check(
                bool(inputs[0]),
                "Missing producer output"
            );

            Output value = 42;

            arm_failure();

            return value;
        },
        {"producer"}
    );

    graph.add(
        "dependent",
        [&](const Inputs&) -> Output {
            ++dependent_executions;
            return 100;
        },
        {"consumer"}
    );

    auto handle = executor.run(graph);

    expect_bad_alloc(handle);

    verify_healthy_run(executor);

    executor.shutdown();

    check(
        producer_executions.load() == 1,
        "Producer execution count incorrect"
    );

    check(
        consumer_executions.load() == 1,
        "Consumer execution count incorrect"
    );

    check(
        dependent_executions.load() == 0,
        "Dependent executed after emergency abort"
    );

    check(
        destructions.load() == 1,
        "Output was not destroyed exactly once"
    );

    std::cout
        << "PASS: Output destruction during recovery\n";
}

int main() {
    test_user_bad_alloc();
    test_output_allocation_failure();
    test_persistent_allocation_failure();
    test_unrelated_run_isolation();
    test_cancellation_reservation_failure();
    test_finalization_allocation_sweep();
    test_dependency_allocation_sweep();
    test_concurrent_emergency_recovery();
    test_output_destruction_during_recovery();

    std::cout
        << "\nAll Executor fault-injection tests passed!\n";

    return EXIT_SUCCESS;
}