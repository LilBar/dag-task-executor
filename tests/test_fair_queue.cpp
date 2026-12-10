
#include "dag/fair_queue.hpp"

#include <cstdlib>
#include <iostream>
#include <mutex>

using dag::FairQueue;
using dag::NodeId;
using dag::RunId;

// Unlike assert(), this check also works in Release builds.
void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void expect_pop(FairQueue& queue, RunId run, NodeId node) {
    auto work = queue.pop_locked();

    check(work.has_value(), "Expected a ready task");
    check(work->run == run, "Unexpected run ID");
    check(work->node == node, "Unexpected node ID");
}

void test_empty_queue() {
    FairQueue queue;

    check(queue.empty_locked(), "New queue must be empty");
    check(!queue.pop_locked().has_value(),
          "Empty queue must return nullopt");

    std::cout << "PASS: Empty queue\n";
}

void test_fifo_single_run() {
    FairQueue queue;

    queue.push_locked({1, 10});
    queue.push_locked({1, 11});
    queue.push_locked({1, 12});

    expect_pop(queue, 1, 10);
    expect_pop(queue, 1, 11);
    expect_pop(queue, 1, 12);

    check(queue.empty_locked(), "Queue must be empty");

    std::cout << "PASS: FIFO within one run\n";
}

void test_round_robin() {
    FairQueue queue;

    queue.push_locked({1, 10});
    queue.push_locked({1, 11});
    queue.push_locked({2, 20});
    queue.push_locked({2, 21});
    queue.push_locked({3, 30});
    queue.push_locked({3, 31});

    expect_pop(queue, 1, 10);
    expect_pop(queue, 2, 20);
    expect_pop(queue, 3, 30);
    expect_pop(queue, 1, 11);
    expect_pop(queue, 2, 21);
    expect_pop(queue, 3, 31);

    check(queue.empty_locked(), "Queue must be empty");

    std::cout << "PASS: Round-robin scheduling\n";
}

void test_unequal_runs() {
    FairQueue queue;

    queue.push_locked({1, 10});
    queue.push_locked({1, 11});
    queue.push_locked({1, 12});
    queue.push_locked({1, 13});
    queue.push_locked({2, 20});

    expect_pop(queue, 1, 10);
    expect_pop(queue, 2, 20);
    expect_pop(queue, 1, 11);
    expect_pop(queue, 1, 12);
    expect_pop(queue, 1, 13);

    check(queue.empty_locked(), "Queue must be empty");

    std::cout << "PASS: Unequal run sizes\n";
}

void test_push_existing_run() {
    FairQueue queue;

    queue.push_locked({1, 10});
    queue.push_locked({2, 20});
    queue.push_locked({1, 11});
    queue.push_locked({1, 12});

    expect_pop(queue, 1, 10);
    expect_pop(queue, 2, 20);
    expect_pop(queue, 1, 11);
    expect_pop(queue, 1, 12);

    check(queue.empty_locked(), "Queue must be empty");

    std::cout << "PASS: Push into existing run\n";
}

void test_reactivate_run() {
    FairQueue queue;

    queue.push_locked({1, 10});
    queue.push_locked({2, 20});

    expect_pop(queue, 1, 10);

    // Run 1 was exhausted but now has new ready work.
    queue.push_locked({1, 11});

    expect_pop(queue, 2, 20);
    expect_pop(queue, 1, 11);

    check(queue.empty_locked(), "Queue must be empty");

    std::cout << "PASS: Reactivate exhausted run\n";
}

void test_erase_run() {
    for (RunId removed : {1, 2, 3}) {
        FairQueue queue;

        for (RunId run : {1, 2, 3}) {
            queue.push_locked({run, 10});
            queue.push_locked({run, 11});
        }

        queue.erase_run_locked(removed);

        for (NodeId node : {10, 11}) {
            for (RunId run : {1, 2, 3}) {
                if (run != removed) {
                    expect_pop(queue, run, node);
                }
            }
        }

        check(queue.empty_locked(), "Queue must be empty");
    }

    std::cout << "PASS: Erase front, middle and back runs\n";
}

void test_erase_nonexistent_run() {
    FairQueue queue;

    queue.push_locked({1, 10});
    queue.erase_run_locked(999);

    expect_pop(queue, 1, 10);

    check(queue.empty_locked(), "Queue must be empty");

    std::cout << "PASS: Erase nonexistent run\n";
}

void test_repeated_erase() {
    FairQueue queue;

    queue.push_locked({1, 10});
    queue.push_locked({1, 11});

    queue.erase_run_locked(1);
    queue.erase_run_locked(1);

    check(queue.empty_locked(), "Queue must be empty");
    check(!queue.pop_locked().has_value(),
          "Removed tasks must not be returned");

    std::cout << "PASS: Repeated run removal\n";
}

void test_interleaved_operations() {
    FairQueue queue;

    queue.push_locked({1, 10});
    queue.push_locked({1, 11});
    queue.push_locked({2, 20});

    expect_pop(queue, 1, 10);

    queue.push_locked({3, 30});
    queue.push_locked({1, 12});

    expect_pop(queue, 2, 20);

    queue.erase_run_locked(3);

    expect_pop(queue, 1, 11);
    expect_pop(queue, 1, 12);

    check(queue.empty_locked(), "Queue must be empty");

    std::cout << "PASS: Interleaved operations\n";
}


void test_batch_empty() {
    FairQueue queue;

    queue.push_batch_locked(1, {});
    check(queue.empty_locked(),
          "Empty batch must not register a run");

    queue.push_locked({2, 20});
    queue.push_batch_locked(2, {});

    expect_pop(queue, 2, 20);
    check(queue.empty_locked(), "Queue must be empty");

    std::cout << "PASS: Empty batch\n";
}

void test_batch_new_run() {
    FairQueue queue;

    queue.push_batch_locked(1, {10, 11, 12});

    expect_pop(queue, 1, 10);
    expect_pop(queue, 1, 11);
    expect_pop(queue, 1, 12);

    check(queue.empty_locked(), "Queue must be empty");

    std::cout << "PASS: Batch into new run\n";
}

void test_batch_existing_run() {
    FairQueue queue;

    queue.push_locked({1, 10});
    queue.push_batch_locked(1, {11, 12, 13});

    expect_pop(queue, 1, 10);
    expect_pop(queue, 1, 11);
    expect_pop(queue, 1, 12);
    expect_pop(queue, 1, 13);

    check(queue.empty_locked(), "Queue must be empty");

    std::cout << "PASS: Batch into existing run\n";
}

void test_batch_round_robin() {
    FairQueue queue;

    queue.push_batch_locked(1, {10, 11, 12});
    queue.push_batch_locked(2, {20, 21});
    queue.push_batch_locked(3, {30, 31});

    expect_pop(queue, 1, 10);
    expect_pop(queue, 2, 20);
    expect_pop(queue, 3, 30);
    expect_pop(queue, 1, 11);
    expect_pop(queue, 2, 21);
    expect_pop(queue, 3, 31);
    expect_pop(queue, 1, 12);

    check(queue.empty_locked(), "Queue must be empty");

    std::cout << "PASS: Batch round-robin\n";
}

void test_batch_preserves_run_position() {
    FairQueue queue;

    queue.push_batch_locked(1, {10, 11});
    queue.push_batch_locked(2, {20, 21});

    expect_pop(queue, 1, 10);

    // Run 2 is now first. Appending to run 1
    // must not move it ahead of run 2.
    queue.push_batch_locked(1, {12, 13});

    expect_pop(queue, 2, 20);
    expect_pop(queue, 1, 11);
    expect_pop(queue, 2, 21);
    expect_pop(queue, 1, 12);
    expect_pop(queue, 1, 13);

    check(queue.empty_locked(), "Queue must be empty");

    std::cout << "PASS: Batch preserves run position\n";
}

void test_batch_erase_run() {
    FairQueue queue;

    queue.push_batch_locked(1, {10, 11, 12});
    queue.push_batch_locked(2, {20, 21});

    queue.erase_run_locked(1);

    expect_pop(queue, 2, 20);
    expect_pop(queue, 2, 21);

    check(queue.empty_locked(), "Queue must be empty");

    std::cout << "PASS: Erase batch-inserted run\n";
}

int main() {
    // Simulate the executor's external mutex.
    std::mutex executor_mutex;
    std::lock_guard<std::mutex> lock(executor_mutex);

    test_empty_queue();
    test_fifo_single_run();
    test_round_robin();
    test_unequal_runs();
    test_push_existing_run();
    test_reactivate_run();
    test_erase_run();
    test_erase_nonexistent_run();
    test_repeated_erase();
    test_interleaved_operations();
    test_batch_empty();
    test_batch_new_run();
    test_batch_existing_run();
    test_batch_round_robin();
    test_batch_preserves_run_position();
    test_batch_erase_run();

    std::cout << "\nAll FairQueue tests passed!\n";

    return EXIT_SUCCESS;
}
