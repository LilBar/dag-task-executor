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
thread_local bool persistent_failure = false;
thread_local std::size_t rejected_allocations = 0;

struct AllocationFault {
    explicit AllocationFault(std::size_t count, bool persistent = false) {
        allocations_before_failure = count;
        persistent_failure = persistent;
        rejected_allocations = 0;
    }
    ~AllocationFault() {
        allocations_before_failure = unarmed;
        persistent_failure = false;
    }
};

}  // namespace

// Keep the matched malloc/free hook in this executable and out of allocator call sites.
[[gnu::noinline]] void* operator new(std::size_t size) {
    if (allocations_before_failure != unarmed) {
        if (allocations_before_failure == 0) {
            ++rejected_allocations;
            if (!persistent_failure) {
                allocations_before_failure = unarmed;
            }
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
        bool claimed;
        {
            const AllocationFault fault(0);
            claimed = candidate.scheduler.claim_locked(candidate.run, 0).has_value();
        }
        if (candidate.events.incomplete_locked()) {
            check(claimed && candidate.run.nodes[0].state == NodeState::Running &&
                      candidate.run.remaining_nodes == 1,
                  "A dropped claim event must still commit the claim");
            candidate.succeed(0);
            check(candidate.events.incomplete_locked() && !candidate.run.infrastructure_error,
                  "Logger incompleteness is sticky and does not abort the run");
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
        {
            const AllocationFault fault(0);
            fixture.cancel_waiting();
        }
        if (fixture.events.incomplete_locked()) {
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
        {
            const AllocationFault fault(0);
            fixture.succeed(0);
        }
        if (fixture.events.incomplete_locked()) {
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
            if (!threw && !fixture.events.incomplete_locked()) {
                break;
            }
            if (fixture.events.incomplete_locked()) {
                check(!threw && !fixture.run.infrastructure_error &&
                          fixture.run.nodes[1].state == NodeState::Failed,
                      "Only the task failure is reported when a diagnostic is dropped");
                check(fixture.run.nodes[1].error == error && fixture.run.remaining_nodes == 0 &&
                          fixture.run.nodes[2].state == NodeState::Skipped &&
                          fixture.run.nodes[3].state == NodeState::Skipped &&
                          fixture.detached.size() == 1,
                      "A failed diagnostic must leave complete failure and release bookkeeping");
                if (fixture.events.snapshot_locked().size() < before + 3) {
                    return;
                }
            }
        }
    }
    check(false, "Could not inject an allocation fault at the first failure event");
}

// Independently count live nodes and direct consumers from the graph after each report.
void check_recovery_counts(const GraphRun& run) {
    std::size_t live = 0;
    for (NodeId node = 0; node < run.nodes.size(); ++node) {
        const auto state = run.nodes[node].state;
        check(state != NodeState::Pending && state != NodeState::Ready, "Waiting node after abort");
        live += state == NodeState::Running;
        std::size_t consumers = 0;
        for (NodeId successor : run.graph->successors(node)) {
            consumers += run.nodes[successor].state == NodeState::Running;
        }
        check(run.nodes[node].remaining_consumers == consumers, "Incorrect live consumer count");
    }
    check(run.remaining_nodes == live, "Incorrect live node count");
}

template <class Operation>
void recover_from_fault(Fixture& fixture, NodeId node, NodeState expected, Operation operation,
                        std::size_t successful_allocations = 0) {
    {
        const AllocationFault fault(successful_allocations, true);
        try {
            operation();
            check(false, "Expected scheduler operation to throw");
        } catch (const std::bad_alloc&) {
            const auto error = std::current_exception();
            fixture.scheduler.abort_run_locked(fixture.run, node, error);
            check(fixture.run.infrastructure_error == error, "Lost triggering infrastructure error");
        }
        check(rejected_allocations == 1, "Recovery attempted allocation after triggering fault");
    }
    check(fixture.run.state == RunState::Cancelling && fixture.run.nodes[node].state == expected &&
              fixture.queue.empty_locked(), "Fault recovery left work behind");
    check_recovery_counts(fixture.run);
}

void test_abort_at_scheduler_faults() {
    {
        Fixture f({{}, {0}, {0}});
        std::lock_guard lock(f.mutex);
        f.claim(0);
        f.succeed(0);
        const auto work = f.queue.pop_locked();
        check(work && work->node == 1, "Expected a popped consumer");
        recover_from_fault(f, 1, NodeState::Cancelled, [&] { f.scheduler.claim_locked(f.run, 1); });
        check(f.run.nodes[2].state == NodeState::Cancelled && f.run.outputs.get_locked(0),
              "Claim fault must cancel both consumers and retain their input");
    }
    {
        Fixture f(std::vector<std::vector<NodeId>>{{}, {0}});
        std::lock_guard lock(f.mutex);
        f.claim(0);
        f.succeed(0);
        f.claim(1);
        recover_from_fault(f, 1, NodeState::Failed, [&] { f.succeed(1); });
        check(f.detached.empty() && f.run.outputs.get_locked(0) && !f.run.outputs.get_locked(1),
              "Release reservation fault must preserve the stored input");
    }
    {
        Fixture f({{}, {0}, {1}});
        const auto task_error = std::make_exception_ptr(std::runtime_error("task"));
        std::lock_guard lock(f.mutex);
        f.claim(0);
        recover_from_fault(f, 0, NodeState::Failed, [&] {
            f.scheduler.complete_locked(f.run, 0, {}, task_error, f.detached);
        });
        check(f.run.nodes[0].error == f.run.infrastructure_error &&
                  f.run.nodes[1].state == NodeState::Cancelled, "Failure planning abort outcome");
    }
    {
        Fixture f({{}, {0}, {0}});
        std::lock_guard lock(f.mutex);
        f.claim(0);
        // Allow the ready-vector reserve, then fail inside push_batch_locked.
        recover_from_fault(f, 0, NodeState::Failed, [&] { f.succeed(0); }, 1);
        check(!f.run.outputs.get_locked(0) && f.run.nodes[1].remaining_predecessors == 1 &&
                  f.run.nodes[2].remaining_predecessors == 1, "Enqueue rollback before abort");
    }
}

void test_abort_and_late_completions(bool logging) {
    std::weak_ptr<const Output> stored;
    {
        Fixture f({{}, {0}, {0}, {0}, {1, 3}, {0}}, logging);
        const auto infra = std::make_exception_ptr(std::runtime_error("first"));
        const auto later = std::make_exception_ptr(std::runtime_error("later"));
        auto producer = std::make_shared<const Output>(17);
        stored = producer;
        std::lock_guard lock(f.mutex);
        f.claim(0);
        f.scheduler.complete_locked(f.run, 0, producer, {}, f.detached);
        producer.reset();  // The store is now the only owner.
        f.claim(1);
        f.claim(2);
        f.claim(3);
        const auto before = f.events.snapshot_locked().size();
        {
            const AllocationFault fault(0, true);
            // Report an already successful node. Three running consumers must keep their claims.
            f.scheduler.abort_run_locked(f.run, 0, infra);
            check(f.run.nodes[0].state == NodeState::Succeeded && !f.run.nodes[0].error &&
                      f.run.remaining_nodes == 3 && f.run.nodes[4].remaining_predecessors == 2 &&
                      f.run.nodes[4].state == NodeState::Cancelled &&
                      f.run.nodes[5].state == NodeState::Cancelled, "First abort damaged run state");
            check_recovery_counts(f.run);
            f.scheduler.abort_run_locked(f.run, 1, later);
            f.scheduler.abort_run_locked(f.run, 1, infra);
            check_recovery_counts(f.run);
            f.succeed(2);
            f.scheduler.complete_locked(f.run, 3, {}, later, f.detached);
            f.succeed(3);
            f.scheduler.abort_run_locked(f.run, std::nullopt, later);
            check_recovery_counts(f.run);
            check(rejected_allocations == 0, "Abort or late completion attempted allocation");
        }
        check(f.events.incomplete_locked() == logging && f.events.snapshot_locked().size() == before,
              "Only enabled emergency diagnostics should mark the log incomplete");
        check(f.run.infrastructure_error == infra && f.run.nodes[1].error == later &&
                  f.run.nodes[2].state == NodeState::Succeeded && !f.run.nodes[2].error &&
                  f.run.nodes[3].state == NodeState::Failed && f.run.nodes[3].error == later,
              "Late task outcomes and first infrastructure error must survive duplicate reports");
        check(f.queue.empty_locked() && f.detached.empty() && !f.run.outputs.get_locked(2) &&
                  !f.run.outputs.get_locked(3) && f.run.outputs.get_locked(0) && !stored.expired(),
              "Aborted run must retain its store and never publish late outputs");
    }
    check(stored.expired(), "Last stored output must be released by run destruction after unlock");
}

void test_abort_after_task_failure() {
    enum : NodeId { producer, faulty, join, descendant, running, ready, pending };
    Fixture fixture({{}, {}, {producer, faulty}, {producer, join}, {producer},
                     {producer}, {producer, ready}}, true);
    const auto task_error = std::make_exception_ptr(std::runtime_error("task failed"));
    const auto infra_error = std::make_exception_ptr(std::bad_alloc{});
    const auto later_error = std::make_exception_ptr(std::runtime_error("second report"));
    std::lock_guard lock(fixture.mutex);
    auto& run = fixture.run;
    const auto& nodes = run.nodes;

    fixture.claim(producer);
    fixture.succeed(producer);
    fixture.claim(faulty);
    fixture.scheduler.complete_locked(run, faulty, {}, task_error, fixture.detached);
    fixture.claim(running);

    const auto check_failed_branch = [&] {
        check(nodes[faulty].state == NodeState::Failed && nodes[faulty].error == task_error,
              "Ordinary task failure must keep its original exception");
        for (NodeId node : {join, descendant}) {
            check(nodes[node].state == NodeState::Skipped && !nodes[node].error &&
                      nodes[node].remaining_predecessors == 1,
                  "Skipped descendants must keep their states and dependency counts");
        }
    };
    check_failed_branch();
    check(run.state == RunState::Active && !run.infrastructure_error && run.remaining_nodes == 3 &&
              nodes[ready].state == NodeState::Ready && nodes[pending].state == NodeState::Pending &&
              nodes[producer].remaining_consumers == 3 && nodes[ready].remaining_consumers == 1,
          "Only the running, ready and pending consumers should survive the task failure");

    const AllocationFault fault(0, true);
    auto abort_and_check = [&](NodeId reported, const std::exception_ptr& error) {
        fixture.scheduler.abort_run_locked(run, reported, error);
        check_failed_branch();
        check(run.state == RunState::Cancelling && run.infrastructure_error == infra_error &&
                  run.remaining_nodes == 1 && nodes[running].state == NodeState::Running,
              "First infrastructure error and surviving worker must be preserved");
        check(nodes[producer].state == NodeState::Succeeded &&
                  nodes[producer].remaining_consumers == 1 && fixture.queue.empty_locked(),
              "Only the running consumer should remain on the shared producer");
        check(nodes[ready].state == NodeState::Cancelled &&
                  nodes[ready].remaining_predecessors == 0 &&
                  nodes[pending].state == NodeState::Cancelled &&
                  nodes[pending].remaining_predecessors == 1,
              "Cancel waiting consumers and preserve their dependency counts");
        check_recovery_counts(run);
    };
    abort_and_check(faulty, infra_error);
    abort_and_check(faulty, later_error);
    abort_and_check(descendant, later_error);
    fixture.succeed(running);
    check_recovery_counts(run);
    check(run.remaining_nodes == 0 && nodes[running].state == NodeState::Succeeded &&
              nodes[producer].remaining_consumers == 0 && run.outputs.get_locked(producer),
          "Only late completion may account for the last consumer of the shared output");
    check(rejected_allocations == 0, "Recovery after an ordinary task failure attempted allocation");
}

void test_abort_after_cancellation() {
    Fixture f({{}, {0}}, true);
    const auto error = std::make_exception_ptr(std::bad_alloc{});
    std::lock_guard lock(f.mutex);
    f.claim(0);
    f.begin_cancellation();
    f.cancel_waiting();
    const AllocationFault fault(0, true);
    f.scheduler.abort_run_locked(f.run, std::nullopt, error);
    check(f.run.infrastructure_error == error && f.run.remaining_nodes == 1 &&
              !f.events.incomplete_locked(), "Escalation without a node transition drops no event");
    f.succeed(0);
    check_recovery_counts(f.run);
    check(f.events.incomplete_locked() && rejected_allocations == 0,
          "Late completion alone must mark omitted diagnostics without allocating");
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
    test_abort_at_scheduler_faults();
    test_abort_and_late_completions(true);
    test_abort_and_late_completions(false);
    test_abort_after_task_failure();
    test_abort_after_cancellation();
    std::cout << "PASS: scheduler allocation, diagnostic and recovery regressions\n";
}
