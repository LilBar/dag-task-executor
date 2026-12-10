
#include "dag/fair_queue.hpp"

#include <cstdlib>
#include <iostream>
#include <mutex>
#include <new>
#include <vector>
#include <utility>

namespace {

thread_local long allocations_before_failure = -1;

void* allocate(std::size_t size) {
    if (allocations_before_failure == 0) {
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

}  // namespace

// Allocation overrides apply only to this test executable.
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

void operator delete(void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

void operator delete[](void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

using dag::FairQueue;
using dag::NodeId;
using dag::RunId;

static_assert(
    noexcept(std::declval<FairQueue&>().pop_locked()),
    "FairQueue::pop_locked must be noexcept"
);

static_assert(
    noexcept(std::declval<FairQueue&>().erase_run_locked(RunId{})),
    "FairQueue::erase_run_locked must be noexcept"
);

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void expect_pop(FairQueue& queue, RunId run, NodeId node) {
    auto work = queue.pop_locked();

    check(work.has_value(), "Expected queued task");
    check(work->run == run, "Incorrect run ID");
    check(work->node == node, "Incorrect node ID");
}

void test_batch_rollback(bool existing_run) {
    std::vector<NodeId> batch;

    for (NodeId node = 100; node < 8292; ++node) {
        batch.push_back(node);
    }

    const RunId target = existing_run ? 1 : 3;

    std::size_t failures = 0;
    bool success = false;

    for (long budget = 0; budget < 4096; ++budget) {
        FairQueue queue;

        queue.push_locked({1, 10});
        queue.push_locked({1, 11});
        queue.push_locked({2, 20});
        queue.push_locked({2, 21});

        bool threw = false;

        allocations_before_failure = budget;

        try {
            queue.push_batch_locked(target, batch);
        } catch (const std::bad_alloc&) {
            threw = true;
        } catch (...) {
            allocations_before_failure = -1;
            throw;
        }

        allocations_before_failure = -1;

        if (threw) {
            ++failures;

            // The original queue must be unchanged.
            expect_pop(queue, 1, 10);
            expect_pop(queue, 2, 20);
            expect_pop(queue, 1, 11);
            expect_pop(queue, 2, 21);

            check(queue.empty_locked(),
                  "Failed batch left unexpected tasks");

            // The queue must remain usable after rollback.
            queue.push_batch_locked(target, {90, 91});

            expect_pop(queue, target, 90);
            expect_pop(queue, target, 91);

            check(queue.empty_locked(),
                  "Queue unusable after rollback");
        } else {
            success = true;

            expect_pop(queue, 1, 10);
            expect_pop(queue, 2, 20);

            if (!existing_run) {
                expect_pop(queue, 3, batch.front());
            }

            expect_pop(queue, 1, 11);
            expect_pop(queue, 2, 21);

            const std::size_t start = existing_run ? 0 : 1;

            for (std::size_t i = start; i < batch.size(); ++i) {
                expect_pop(queue, target, batch[i]);
            }

            check(queue.empty_locked(),
                  "Successful batch left unexpected tasks");

            break;
        }
    }

    check(failures > 1,
          "Expected multiple allocation failures");

    check(success,
          "Batch never succeeded");

    std::cout << "PASS: "
              << (existing_run ? "Existing run" : "New run")
              << " rollback across "
              << failures
              << " allocation failure points\n";
}


void test_allocation_free_pop() {
    FairQueue queue;

    constexpr NodeId task_count = 4096;

    std::vector<NodeId> batch;

    for (NodeId node = 0; node < task_count; ++node) {
        batch.push_back(node);
    }

    queue.push_batch_locked(1, batch);
    queue.push_batch_locked(2, batch);
    queue.push_batch_locked(3, batch);

    bool threw = false;
    bool correct_order = true;

    // Disable all ordinary heap allocations.
    allocations_before_failure = 0;

    try {
        for (NodeId node = 0; node < task_count; ++node) {
            for (RunId run = 1; run <= 3; ++run) {
                auto work = queue.pop_locked();

                if (!work ||
                    work->run != run ||
                    work->node != node) {
                    correct_order = false;
                }
            }
        }

        if (!queue.empty_locked()) {
            correct_order = false;
        }

        if (queue.pop_locked().has_value()) {
            correct_order = false;
        }

    } catch (...) {
        threw = true;
    }

    // Restore normal allocation before reporting results.
    allocations_before_failure = -1;

    check(!threw, "Queue pop attempted allocation");
    check(correct_order, "Incorrect round-robin order");

    std::cout
        << "PASS: Allocation-free pop of "
        << task_count * 3
        << " tasks\n";
}

void test_allocation_free_erase() {
    FairQueue queue;

    constexpr NodeId task_count = 4096;

    std::vector<NodeId> batch;

    for (NodeId node = 0; node < task_count; ++node) {
        batch.push_back(node);
    }

    queue.push_batch_locked(1, batch);
    queue.push_batch_locked(2, batch);
    queue.push_batch_locked(3, batch);

    bool correct_order = true;
    bool empty_after_removal = false;

    // Disable ordinary heap allocations throughout
    // emergency removal and subsequent queue operations.
    allocations_before_failure = 0;

    // Remove an existing run containing many queued tasks.
    queue.erase_run_locked(2);

    // Repeated removal must be harmless.
    queue.erase_run_locked(2);

    // Removing an unknown run must also be harmless.
    queue.erase_run_locked(999);

    // Remaining runs must preserve FIFO and
    // round-robin ordering.
    for (NodeId node = 0; node < task_count; ++node) {
        auto first = queue.pop_locked();
        auto second = queue.pop_locked();

        if (!first ||
            first->run != 1 ||
            first->node != node) {
            correct_order = false;
        }

        if (!second ||
            second->run != 3 ||
            second->node != node) {
            correct_order = false;
        }
    }

    empty_after_removal =
        queue.empty_locked() &&
        !queue.pop_locked().has_value();

    // Removing from an empty queue must be harmless.
    queue.erase_run_locked(1);
    queue.erase_run_locked(3);

    // Restore normal allocation.
    allocations_before_failure = -1;

    check(correct_order,
          "Emergency removal corrupted queue ordering");

    check(empty_after_removal,
          "Emergency removal left unexpected tasks");

    check(queue.empty_locked(),
          "Removal from empty queue changed its state");

    // Verify removal of the final remaining run.
    queue.push_batch_locked(4, batch);

    allocations_before_failure = 0;

    queue.erase_run_locked(4);

    const bool final_run_removed =
        queue.empty_locked() &&
        !queue.pop_locked().has_value();

    allocations_before_failure = -1;

    check(final_run_removed,
          "Final run removal failed");

    // Verify that the queue remains reusable.
    queue.push_locked({5, 50});

    expect_pop(queue, 5, 50);

    check(queue.empty_locked(),
          "Queue unusable after emergency removal");

    std::cout
        << "PASS: Allocation-free emergency run removal\n";
}


int main() {
    std::mutex executor_mutex;
    std::lock_guard<std::mutex> lock(executor_mutex);

    test_batch_rollback(true);
    test_batch_rollback(false);
    test_allocation_free_pop();
    test_allocation_free_erase();

    std::cout << "\nAll FairQueue fault tests passed!\n";

    return EXIT_SUCCESS;
}
