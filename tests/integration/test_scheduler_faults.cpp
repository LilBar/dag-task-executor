#include <cstdlib>
#include <iostream>
#include <limits>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>

#include "dag/scheduler.hpp"

namespace {

constexpr auto unarmed = std::numeric_limits<std::size_t>::max();
thread_local std::size_t allocations_before_failure = unarmed;

struct AllocationFault {
    explicit AllocationFault(std::size_t count) { allocations_before_failure = count; }
    ~AllocationFault() { allocations_before_failure = unarmed; }
};

}  // namespace

// Keep the matched malloc/free hook in this executable and out of allocator call sites.
[[gnu::noinline]] void* operator new(std::size_t size) {
    if (allocations_before_failure != unarmed) {
        if (allocations_before_failure == 0) {
            allocations_before_failure = unarmed;
            throw std::bad_alloc{};
        }
        --allocations_before_failure;
    }
    if (auto* result = std::malloc(size == 0 ? 1 : size)) {
        return result;
    }
    throw std::bad_alloc{};
}

[[gnu::noinline]] void operator delete(void* address) noexcept {
    std::free(address);
}
[[gnu::noinline]] void operator delete(void* address, std::size_t) noexcept {
    std::free(address);
}

namespace {

using namespace dag;

void check(bool condition, const char* failure) {
    if (!condition) {
        std::cerr << "FAILED: " << failure << '\n';
        std::exit(EXIT_FAILURE);
    }
}

template <class Operation>
bool fails_after(std::size_t count, Operation operation) {
    try {
        const AllocationFault fault(count);
        operation();
    } catch (const std::bad_alloc&) {
        return true;
    }
    return false;
}

std::shared_ptr<const Graph> make_graph(const std::vector<std::vector<NodeId>>& dependencies) {
    std::vector<NodeDefinition> definitions;
    definitions.reserve(dependencies.size());
    for (const auto& predecessors : dependencies) {
        definitions.push_back({[](const Inputs&) -> Output { return 1; }, predecessors,
                               std::to_string(definitions.size())});
    }
    auto graph = std::make_shared<Graph>(std::move(definitions));
    graph->validate();
    return graph;
}

struct Fixture {
    explicit Fixture(const std::vector<std::vector<NodeId>>& dependencies, bool log = false)
        : events(log), run(1, make_graph(dependencies)) {
        std::lock_guard lock(mutex);
        scheduler.start_locked(run);
    }

    void claim(NodeId node) {
        const auto work = queue.pop_locked();
        check(work && work->run == run.id && work->node == node, "Expected work item before claim");
        check(scheduler.claim_locked(run, node).has_value(), "Expected claim to succeed");
    }

    void succeed(NodeId node) { scheduler.complete_locked(run, node, output, {}, detached); }

    void begin_cancellation() {
        run.state = RunState::Cancelling;
        queue.erase_run_locked(run.id);
    }

    void cancel_waiting() { scheduler.cancel_pending_locked(run, detached); }

    std::mutex mutex;
    FairQueue queue;
    EventLogger events;
    Scheduler scheduler{queue, events};
    GraphRun run;
    const OutputHandle output = std::make_shared<const Output>(1);
    std::vector<OutputHandle> detached;
};

void test_terminal_release_allocation() {
    Fixture fixture({{}, {}, {0, 1}});
    std::lock_guard lock(fixture.mutex);
    fixture.claim(0);
    fixture.claim(1);
    fixture.succeed(0);
    fixture.succeed(1);
    fixture.claim(2);
    check(fails_after(0, [&] { fixture.succeed(2); }), "Release capacity allocation must fail");
    check(fixture.run.nodes[2].state == NodeState::Running && fixture.run.remaining_nodes == 1 &&
              !fixture.run.outputs.get_locked(2) && fixture.detached.empty(),
          "Terminal allocation failure must leave the completion uncommitted");
    for (NodeId node : {0, 1}) {
        check(fixture.run.nodes[node].remaining_consumers == 1 &&
                  fixture.run.outputs.get_locked(node),
              "Each producer must retain its counter and output after failed completion");
    }
    fixture.succeed(2);
    fixture.succeed(2);
    check(fixture.run.remaining_nodes == 0 && fixture.detached.size() == 2 &&
              fixture.run.outputs.get_locked(2) == fixture.output,
          "Retry commits the join once and detaches both inputs");
}

void test_cancellation_release_allocation() {
    Fixture fixture({{}, {0}, {0}});
    std::lock_guard lock(fixture.mutex);
    fixture.claim(0);
    fixture.succeed(0);
    fixture.begin_cancellation();
    check(fails_after(0, [&] { fixture.cancel_waiting(); }),
          "Cancellation must reserve release slots");
    check(fixture.run.remaining_nodes == 2 && fixture.run.nodes[1].state == NodeState::Ready &&
              fixture.run.nodes[2].state == NodeState::Ready &&
              fixture.run.nodes[0].remaining_consumers == 2 && fixture.run.outputs.get_locked(0),
          "Cancellation capacity failure must leave all nodes and counters intact");
    fixture.cancel_waiting();
    check(fixture.run.remaining_nodes == 0 && fixture.detached.size() == 1,
          "A cancellation retry must complete all waiting nodes and detach their last input once");
}

void test_failure_planning_allocations() {
    const auto error = std::make_exception_ptr(std::runtime_error("root failed"));
    for (std::size_t index = 0; index < 128; ++index) {
        Fixture fixture({{}, {}, {0, 1}, {2}});
        std::lock_guard lock(fixture.mutex);
        fixture.claim(0);
        fixture.claim(1);
        fixture.succeed(0);
        auto fail = [&] {
            fixture.scheduler.complete_locked(fixture.run, 1, {}, error, fixture.detached);
        };
        const bool threw = fails_after(index, fail);
        if (threw) {
            check(fixture.run.remaining_nodes == 3 &&
                      fixture.run.nodes[1].state == NodeState::Running &&
                      !fixture.run.nodes[1].error &&
                      fixture.run.nodes[2].state == NodeState::Pending &&
                      fixture.run.nodes[3].state == NodeState::Pending &&
                      fixture.detached.empty() && fixture.run.nodes[0].remaining_consumers == 1 &&
                      fixture.run.outputs.get_locked(0),
                  "Failure preparation must leave every affected node unchanged on allocation "
                  "failure");
            fail();
        }
        check(fixture.run.remaining_nodes == 0 && fixture.run.nodes[1].error == error &&
                  fixture.run.nodes[2].state == NodeState::Skipped &&
                  fixture.run.nodes[3].state == NodeState::Skipped && fixture.detached.size() == 1,
              "Failure must propagate and release the intermediate exactly once");
        if (!threw) {
            check(index > 0, "Injected at least one failure-planning allocation fault");
            return;
        }
    }
    check(false, "Failure-planning allocation sweep must reach a successful attempt");
}

void test_enqueue_allocations(std::size_t fan_out, bool already_queued) {
    const NodeId first_dependent = already_queued ? 2 : 1;
    std::vector<std::vector<NodeId>> dependencies(first_dependent + fan_out);
    for (NodeId node = first_dependent; node < dependencies.size(); ++node) {
        dependencies[node].push_back(0);
    }
    const auto other_graph = make_graph({{}, {}});
    for (std::size_t index = 0; index < 128; ++index) {
        Fixture fixture(dependencies);
        GraphRun other(2, other_graph);
        std::lock_guard lock(fixture.mutex);
        fixture.claim(0);
        fixture.scheduler.start_locked(other);
        const auto expect_pop = [&](RunId run, NodeId node) {
            const auto work = fixture.queue.pop_locked();
            check(work && work->run == run && work->node == node, "Unexpected queue order");
        };
        const bool threw = fails_after(index, [&] { fixture.succeed(0); });
        if (threw) {
            check(fixture.run.nodes[0].state == NodeState::Running &&
                      !fixture.run.outputs.get_locked(0) &&
                      fixture.run.remaining_nodes == dependencies.size(),
                  "Failed enqueue must leave the producer running with an empty output slot");
            for (NodeId node = first_dependent; node < dependencies.size(); ++node) {
                check(fixture.run.nodes[node].state == NodeState::Pending &&
                          fixture.run.nodes[node].remaining_predecessors == 1,
                      "Failed enqueue must preserve each dependent's state and counter");
            }
            if (already_queued) {
                expect_pop(fixture.run.id, 1);
            }
            expect_pop(other.id, 0);
            expect_pop(other.id, 1);
            check(!fixture.queue.pop_locked(),
                  "Rollback must leave no partially queued successors");

            if (already_queued) {
                fixture.queue.push_locked({fixture.run.id, 1});
            }
            fixture.queue.push_locked({other.id, 0});
            fixture.queue.push_locked({other.id, 1});
            fixture.succeed(0);
        }
        if (already_queued) {
            expect_pop(fixture.run.id, 1);
        }
        expect_pop(other.id, 0);
        expect_pop(fixture.run.id, first_dependent);
        expect_pop(other.id, 1);
        for (NodeId node = first_dependent + 1; node < dependencies.size(); ++node) {
            expect_pop(fixture.run.id, node);
        }
        check(!fixture.queue.pop_locked(), "Queue itself must contain no duplicates after retry");
        if (!threw) {
            check(index >= (fan_out == 1 ? 1u : 2u),
                  "Sweep must reach queue allocation faults beyond batch preparation");
            std::cout << "PASS: enqueue rollback, " << fan_out << " successors, "
                      << (already_queued ? "existing" : "new") << " ready run, " << index
                      << " allocation failure points\n";
            return;
        }
    }
    check(false, "Enqueue allocation sweep must reach a successful attempt");
}

void test_claim_diagnostic_allocation() {
    // Search logger capacities without assuming a particular vector growth factor.
    for (std::size_t padding = 0; padding <= 128; ++padding) {
        Fixture candidate({{}}, true);
        std::lock_guard candidate_lock(candidate.mutex);
        const auto item = candidate.queue.pop_locked();
        check(item && item->node == 0, "Expected a root for the claim fault");
        for (std::size_t index = 0; index < padding; ++index) {
            candidate.events.record_locked({{candidate.run.id, 0}, NodeState::Ready, {}});
        }
        if (fails_after(0, [&] { (void)candidate.scheduler.claim_locked(candidate.run, 0); })) {
            check(candidate.run.nodes[0].state == NodeState::Ready &&
                      candidate.run.remaining_nodes == 1,
                  "A failed claim diagnostic leaves the popped node unclaimed");
            check(candidate.scheduler.claim_locked(candidate.run, 0).has_value(),
                  "Claim retry succeeds");
            return;
        }
    }
    check(false, "Could not inject an allocation fault while logging Running");
}

void test_cancellation_diagnostic_allocation(bool root_running) {
    for (std::size_t padding = 0; padding <= 128; ++padding) {
        Fixture fixture({{}, {0}, {0}, {0}}, true);
        std::lock_guard lock(fixture.mutex);
        if (root_running) {
            fixture.claim(0);
        }
        for (std::size_t index = 0; index < padding; ++index) {
            const auto state = root_running ? NodeState::Running : NodeState::Ready;
            fixture.events.record_locked({{fixture.run.id, 0}, state, {}});
        }
        fixture.begin_cancellation();
        if (fails_after(0, [&] { fixture.cancel_waiting(); })) {
            const auto expected_running = root_running ? 1u : 0u;
            check(fixture.run.remaining_nodes == expected_running &&
                      fixture.run.nodes[0].remaining_consumers == 0,
                  "A cancellation diagnostic fault must still account for all waiting consumers");
            for (NodeId node = 0; node < fixture.run.nodes.size(); ++node) {
                const auto expected =
                    node == 0 && root_running ? NodeState::Running : NodeState::Cancelled;
                check(fixture.run.nodes[node].state == expected,
                      "Cancellation must settle every waiting task and preserve running tasks");
            }
            fixture.cancel_waiting();
            if (root_running) {
                fixture.succeed(0);
            }
            check(fixture.run.remaining_nodes == 0 && fixture.run.state == RunState::Cancelling &&
                      !fixture.run.outputs.get_locked(0) && fixture.queue.empty_locked(),
                  "The executor can claim finalization once cancellation has settled every node");
            return;
        }
    }
    check(false, "Could not inject an allocation fault while logging cancellation");
}

void test_completion_diagnostic_allocation() {
    for (std::size_t padding = 0; padding <= 128; ++padding) {
        Fixture fixture({{}, {}, {0, 1}}, true);
        std::lock_guard lock(fixture.mutex);
        fixture.claim(0);
        fixture.detached.reserve(1);
        for (std::size_t index = 0; index < padding; ++index) {
            fixture.events.record_locked({{fixture.run.id, 0}, NodeState::Running, {}});
        }
        if (fails_after(0, [&] { fixture.succeed(0); })) {
            check(fixture.run.remaining_nodes == 2 &&
                      fixture.run.nodes[0].state == NodeState::Succeeded &&
                      fixture.run.nodes[2].remaining_predecessors == 1,
                  "A completion diagnostic fault must still decrement successor counters");
            fixture.claim(1);
            fixture.succeed(1);
            fixture.claim(2);
            fixture.succeed(2);
            check(fixture.run.remaining_nodes == 0 && fixture.detached.size() == 2,
                  "The join must complete and release its inputs despite a diagnostic failure");
            return;
        }
    }
    check(false, "Could not inject an allocation fault while logging successful completion");
}

void test_failure_diagnostic_allocation() {
    const auto error = std::make_exception_ptr(std::runtime_error("root failed"));
    for (std::size_t padding = 0; padding <= 128; ++padding) {
        for (std::size_t index = 0; index < 128; ++index) {
            Fixture fixture({{}, {}, {0, 1}, {2}}, true);
            std::lock_guard lock(fixture.mutex);
            fixture.claim(0);
            fixture.claim(1);
            fixture.succeed(0);
            for (std::size_t event = 0; event < padding; ++event) {
                fixture.events.record_locked({{fixture.run.id, 1}, NodeState::Running, {}});
            }
            const auto before = fixture.events.snapshot_locked().size();
            const bool threw = fails_after(index, [&] {
                fixture.scheduler.complete_locked(fixture.run, 1, {}, error, fixture.detached);
            });
            if (!threw) {
                break;
            }
            if (fixture.run.nodes[1].state == NodeState::Failed) {
                check(fixture.run.nodes[1].error == error && fixture.run.remaining_nodes == 0 &&
                          fixture.run.nodes[2].state == NodeState::Skipped &&
                          fixture.run.nodes[3].state == NodeState::Skipped &&
                          fixture.detached.size() == 1,
                      "A failed diagnostic must leave complete failure and release bookkeeping");
                if (fixture.events.snapshot_locked().size() == before) {
                    return;
                }
            }
        }
    }
    check(false, "Could not inject an allocation fault at the first failure event");
}

}  // namespace

int main() {
    test_terminal_release_allocation();
    test_cancellation_release_allocation();
    test_failure_planning_allocations();
    test_enqueue_allocations(1, false);
    // Span queue blocks so fault injection exercises a partially inserted batch.
    test_enqueue_allocations(1024, false);
    test_enqueue_allocations(1024, true);
    test_claim_diagnostic_allocation();
    test_cancellation_diagnostic_allocation(false);
    test_cancellation_diagnostic_allocation(true);
    test_completion_diagnostic_allocation();
    test_failure_diagnostic_allocation();
    std::cout << "PASS: 11 scheduler fault scenarios\n";
}
