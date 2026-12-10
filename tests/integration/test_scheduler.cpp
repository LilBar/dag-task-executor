#include <array>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <future>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "dag/scheduler.hpp"

namespace {

using namespace dag;

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

template <class Future>
void await(const Future& future, const char* message) {
    check(future.wait_for(std::chrono::seconds(5)) == std::future_status::ready, message);
}

std::shared_ptr<const Graph> snapshot(const std::vector<std::vector<NodeId>>& dependencies) {
    std::vector<NodeDefinition> definitions;
    for (const auto& predecessors : dependencies) {
        definitions.push_back({[](const Inputs&) -> Output { return 42; }, predecessors,
                               std::to_string(definitions.size())});
    }
    auto graph = std::make_shared<Graph>(std::move(definitions));
    graph->validate();
    return graph;
}

struct Fixture {
    explicit Fixture(std::initializer_list<std::vector<NodeId>> dependencies)
        : run(1, snapshot(dependencies)) {
        std::lock_guard lock(mutex);
        scheduler.start_locked(run);
    }

    Inputs claim_next(NodeId expected) {
        const auto work = queue.pop_locked();
        check(work && work->run == run.id && work->node == expected, "Unexpected ready item");
        auto inputs = scheduler.claim_locked(run, expected);
        check(inputs.has_value(), "Expected a successful claim");
        return std::move(*inputs);
    }

    void succeed(NodeId node) { scheduler.complete_locked(run, node, output, {}, detached); }

    void cancel() {
        run.state = RunState::Cancelling;
        queue.erase_run_locked(run.id);
        scheduler.cancel_pending_locked(run, detached);
    }

    std::mutex mutex;
    FairQueue queue;
    EventLogger logger;
    Scheduler scheduler{queue, logger};
    GraphRun run;
    const OutputHandle output = std::make_shared<const Output>(42);
    std::vector<OutputHandle> detached;
};

void test_empty_and_single() {
    {
        Fixture fixture{};
        std::lock_guard lock(fixture.mutex);
        check(fixture.run.nodes.empty() && fixture.run.remaining_nodes == 0, "Empty run counters");
        check(fixture.run.state == RunState::Active, "Executor owns empty-run finalization");
        check(fixture.queue.empty_locked(), "Empty run must enqueue nothing");
        check(fixture.logger.snapshot_locked().empty(), "Empty run must log nothing");
    }

    Fixture fixture{{}};
    std::lock_guard lock(fixture.mutex);
    auto& node = fixture.run.nodes[0];
    check(node.state == NodeState::Ready && node.remaining_predecessors == 0 &&
              node.remaining_consumers == 0,
          "Single node initialization");
    fixture.succeed(0);
    check(node.state == NodeState::Ready && fixture.run.remaining_nodes == 1,
          "Completion before claim must be ignored");
    check(fixture.claim_next(0).empty(), "Root must claim with empty inputs");
    check(!fixture.scheduler.claim_locked(fixture.run, 0), "A second claim must be rejected");
    fixture.succeed(0);
    fixture.succeed(0);
    check(node.state == NodeState::Succeeded && fixture.run.remaining_nodes == 0,
          "Single node must finish exactly once");
    check(fixture.run.outputs.get_locked(0) == fixture.output, "Sink output must be retained");
    check(fixture.detached.empty(), "Sink output must not be detached");

    const auto events = fixture.logger.snapshot_locked();
    const auto worker = std::this_thread::get_id();
    check(events.size() == 3, "Expected exactly three transitions for one task");
    check(events[0].state == NodeState::Ready && !events[0].worker_id, "Caller Ready event");
    check(events[1].state == NodeState::Running && events[1].worker_id == worker, "Running event");
    check(events[2].state == NodeState::Succeeded && events[2].worker_id == worker,
          "Success event");
}

void test_input_order_and_missing_output() {
    Fixture fixture{{}, {}, {1, 0}};
    const OutputHandle first = std::make_shared<const Output>(10);
    const OutputHandle second = std::make_shared<const Output>(20);
    OutputHandle detached_output;
    std::lock_guard lock(fixture.mutex);
    check(fixture.run.remaining_nodes == 3, "Initial multiple-root node count");
    check(fixture.run.nodes[0].state == NodeState::Ready &&
              fixture.run.nodes[1].state == NodeState::Ready &&
              fixture.run.nodes[2].remaining_predecessors == 2,
          "Both roots must start ready and their consumer must wait");
    check(!fixture.scheduler.claim_locked(fixture.run, 2), "Pending task must not be claimed");
    fixture.claim_next(0);
    fixture.claim_next(1);
    fixture.scheduler.complete_locked(fixture.run, 0, first, {}, fixture.detached);
    check(fixture.run.nodes[2].remaining_predecessors == 1 && fixture.queue.empty_locked(),
          "One of two successful dependencies is insufficient");
    fixture.scheduler.complete_locked(fixture.run, 1, second, {}, fixture.detached);

    detached_output = fixture.run.outputs.take_locked(0);
    bool rejected = false;
    try {
        fixture.scheduler.claim_locked(fixture.run, 2);
    } catch (const std::logic_error&) {
        rejected = true;
    }
    check(rejected && fixture.run.nodes[2].state == NodeState::Ready, "Missing input invariant");
    fixture.run.outputs.put_locked(0, detached_output);

    const auto inputs = fixture.claim_next(2);
    check(inputs.size() == 2 && inputs[0] == second && inputs[1] == first, "Declared input order");
    fixture.succeed(2);
    check(fixture.detached.size() == 2 && fixture.run.remaining_nodes == 0,
          "Both consumed intermediates must be detached once");
}

void test_diamond_and_chain() {
    Fixture fixture{{}, {0}, {0}, {1, 2}, {3}};
    auto payload = std::make_shared<int>(10);
    const std::weak_ptr<int> lifetime = payload;
    OutputHandle root_output = std::make_shared<const Output>(std::move(payload));
    {
        std::lock_guard lock(fixture.mutex);
        const std::array<std::size_t, 5> predecessors{0, 1, 1, 2, 1};
        const std::array<std::size_t, 5> consumers{2, 1, 1, 1, 0};
        for (NodeId node = 0; node < predecessors.size(); ++node) {
            check(fixture.run.nodes[node].remaining_predecessors == predecessors[node] &&
                      fixture.run.nodes[node].remaining_consumers == consumers[node],
                  "Initial diamond and chain counters");
        }
        fixture.claim_next(0);
        fixture.scheduler.complete_locked(fixture.run, 0, root_output, {}, fixture.detached);
    }
    root_output.reset();
    {
        std::lock_guard lock(fixture.mutex);
        fixture.claim_next(1);
        fixture.claim_next(2);
        fixture.succeed(1);
        check(fixture.run.nodes[0].remaining_consumers == 1 && fixture.run.outputs.get_locked(0),
              "First consumer must leave the shared input stored");
        check(fixture.queue.empty_locked(), "Join must wait for both predecessors");
        fixture.succeed(2);
        check(fixture.run.nodes[0].remaining_consumers == 0 && !fixture.run.outputs.get_locked(0),
              "Last consumer must detach the shared input");
        check(fixture.detached.size() == 1 && !lifetime.expired(),
              "Detached payload survives lock");
        check(fixture.claim_next(3).size() == 2, "Join needs both inputs");
        fixture.succeed(3);
        check(fixture.claim_next(4).size() == 1, "Chain needs its predecessor's input");
        fixture.succeed(4);
        check(fixture.detached.size() == 4, "Each intermediate must be detached once");
        check(fixture.run.remaining_nodes == 0 && fixture.queue.empty_locked(), "Diamond drained");
        check(fixture.run.outputs.get_locked(4) == fixture.output, "Chain sink is retained");
    }
    fixture.detached.clear();
    check(lifetime.expired(), "Detached payload is released after unlocking");
}

void test_concurrent_predecessors() {
    Fixture fixture{{}, {}, {0, 1}};
    std::promise<void> start_completions;
    const auto start = start_completions.get_future().share();
    std::array<std::promise<void>, 2> claimed;
    std::array<std::promise<void>, 2> completed;
    auto worker = [&](std::promise<void>& ready, std::promise<void>& done) {
        NodeId node;
        {
            std::lock_guard lock(fixture.mutex);
            const auto work = fixture.queue.pop_locked();
            check(work && work->node < 2, "Worker must pop one of the roots");
            node = work->node;
            check(fixture.scheduler.claim_locked(fixture.run, node).has_value(), "Worker claim");
        }
        ready.set_value();
        await(start, "Timed out waiting to start predecessor completions");
        {
            std::lock_guard lock(fixture.mutex);
            fixture.succeed(node);
        }
        done.set_value();
    };
    auto first_claim = claimed[0].get_future();
    auto second_claim = claimed[1].get_future();
    auto first_completion = completed[0].get_future();
    auto second_completion = completed[1].get_future();
    std::thread first(worker, std::ref(claimed[0]), std::ref(completed[0]));
    std::thread second(worker, std::ref(claimed[1]), std::ref(completed[1]));
    await(first_claim, "First predecessor did not claim");
    await(second_claim, "Second predecessor did not claim");
    start_completions.set_value();
    await(first_completion, "First predecessor did not complete");
    await(second_completion, "Second predecessor did not complete");
    first.join();
    second.join();

    std::lock_guard lock(fixture.mutex);
    check(fixture.run.nodes[2].remaining_predecessors == 0, "Both decrements must be applied");
    const auto work = fixture.queue.pop_locked();
    check(work && work->run == fixture.run.id && work->node == 2, "Join must be queued");
    check(!fixture.queue.pop_locked(), "Concurrent completions must enqueue the join once");
    check(fixture.scheduler.claim_locked(fixture.run, 2).has_value(), "Join must be claimable");
    fixture.succeed(2);
    check(fixture.run.remaining_nodes == 0, "Concurrent join must finish");
}

void test_failure_propagation() {
    Fixture fixture{{}, {}, {}, {0}, {0, 1}, {3, 4}, {3}, {5, 6}, {2}};
    const auto failure = std::make_exception_ptr(std::runtime_error("expected task failure"));
    std::lock_guard lock(fixture.mutex);
    fixture.claim_next(0);
    fixture.succeed(0);
    fixture.claim_next(1);
    fixture.claim_next(2);
    fixture.claim_next(3);
    fixture.scheduler.complete_locked(fixture.run, 3, {}, failure, fixture.detached);
    check(fixture.run.nodes[3].state == NodeState::Failed && fixture.run.nodes[3].error == failure,
          "Original task failure must be preserved");
    check(fixture.run.nodes[0].remaining_consumers == 1 && fixture.run.outputs.get_locked(0),
          "Failed consumer counts toward release");
    fixture.scheduler.complete_locked(fixture.run, 1, {}, failure, fixture.detached);
    check(fixture.run.nodes[0].remaining_consumers == 0 && !fixture.run.outputs.get_locked(0) &&
              fixture.detached.size() == 1,
          "Skipped last consumer must release the intermediate output");
    for (NodeId node : {4, 5, 6, 7}) {
        check(fixture.run.nodes[node].state == NodeState::Skipped, "Transitive dependent skipped");
    }
    check(fixture.run.remaining_nodes == 2, "Independent branch must remain live");
    fixture.succeed(2);
    fixture.claim_next(8);
    fixture.succeed(8);
    check(fixture.run.remaining_nodes == 0 && fixture.queue.empty_locked(), "Failed run drained");
    for (const auto& node : fixture.run.nodes) {
        check(node.remaining_consumers == 0, "Each consumer edge must be counted exactly once");
    }

    std::array<int, 9> skipped_events{};
    for (const auto& event : fixture.logger.snapshot_locked()) {
        if (event.state == NodeState::Skipped) {
            check(event.worker_id == std::this_thread::get_id(), "Skip event uses failing worker");
            ++skipped_events[event.work.node];
        }
    }
    for (NodeId node : {4, 5, 6, 7}) {
        check(skipped_events[node] == 1, "A converging dependency is skipped and logged once");
    }
}

void test_cancellation_bookkeeping() {
    Fixture fixture{{}, {}, {0}, {1, 2}};
    std::lock_guard lock(fixture.mutex);
    fixture.claim_next(0);
    fixture.succeed(0);
    fixture.claim_next(1);
    check(fixture.run.nodes[2].state == NodeState::Ready, "Expected a ready consumer");
    check(fixture.run.nodes[3].state == NodeState::Pending, "Expected a pending consumer");
    fixture.run.state = RunState::Cancelling;
    check(!fixture.scheduler.claim_locked(fixture.run, 2),
          "Cancelling run must reject stale claim");
    fixture.cancel();
    fixture.cancel();
    check(fixture.run.nodes[0].state == NodeState::Succeeded, "Preserve existing terminal state");
    check(fixture.run.nodes[1].state == NodeState::Running, "Running task survives cancellation");
    check(fixture.run.nodes[2].state == NodeState::Cancelled &&
              fixture.run.nodes[3].state == NodeState::Cancelled,
          "Both ready and pending tasks must be cancelled");
    check(fixture.run.remaining_nodes == 1 && fixture.detached.size() == 1 &&
              !fixture.run.outputs.get_locked(0),
          "Cancellation detaches the last consumer's input exactly once");
    check(fixture.run.nodes[1].remaining_consumers == 0, "Running producer has no live consumers");
    fixture.succeed(1);
    fixture.succeed(1);
    check(fixture.run.nodes[1].state == NodeState::Succeeded && fixture.run.remaining_nodes == 0,
          "Running producer finishes exactly once after cancellation");
    check(!fixture.run.outputs.get_locked(1) && fixture.queue.empty_locked(),
          "Unused intermediate is never published and cancellation prevents new work");

    int cancelled_events = 0;
    for (const auto& event : fixture.logger.snapshot_locked()) {
        if (event.state == NodeState::Cancelled) {
            check(!event.worker_id, "Cancellation events originate from the caller");
            ++cancelled_events;
        }
    }
    check(cancelled_events == 2, "Repeated cancellation must not log duplicates");
}

void test_cancellation_interleavings() {
    // Control each lock ordering without sleeps: cancellation first, claim first,
    // and completion first. The worker simulates the executor's lock boundaries.
    for (int worker_steps_before_cancel : {0, 1, 2}) {
        Fixture fixture{{}, {0}};
        std::promise<void> allow_claim;
        std::promise<void> allow_completion;
        std::promise<void> claim_done;
        std::promise<void> completion_done;
        auto start_claim = allow_claim.get_future();
        auto start_completion = allow_completion.get_future();
        auto claimed = claim_done.get_future();
        auto completed = completion_done.get_future();

        std::thread worker([&] {
            await(start_claim, "Timed out waiting to claim the root");
            std::optional<Inputs> inputs;
            {
                std::lock_guard lock(fixture.mutex);
                if (worker_steps_before_cancel != 0) {
                    check(fixture.queue.pop_locked().has_value(), "Worker must get ready root");
                }
                inputs = fixture.scheduler.claim_locked(fixture.run, 0);
            }
            claim_done.set_value();
            await(start_completion, "Timed out waiting to complete the root");
            if (inputs) {
                std::lock_guard lock(fixture.mutex);
                fixture.succeed(0);
            }
            completion_done.set_value();
        });

        if (worker_steps_before_cancel >= 1) {
            allow_claim.set_value();
            await(claimed, "Root claim did not finish");
        }
        if (worker_steps_before_cancel == 2) {
            allow_completion.set_value();
            await(completed, "Root completion did not finish before cancellation");
        }
        {
            std::lock_guard lock(fixture.mutex);
            if (worker_steps_before_cancel == 2) {
                check(fixture.run.nodes[1].state == NodeState::Ready,
                      "Completion won before cancel");
            }
            fixture.cancel();
        }
        if (worker_steps_before_cancel == 0) {
            allow_claim.set_value();
        }
        if (worker_steps_before_cancel < 2) {
            allow_completion.set_value();
        }
        await(completed, "Worker did not finish after cancellation");
        worker.join();

        std::lock_guard lock(fixture.mutex);
        const NodeState expected_root =
            worker_steps_before_cancel == 0 ? NodeState::Cancelled : NodeState::Succeeded;
        check(fixture.run.nodes[0].state == expected_root, "Root outcome follows mutex order");
        check(fixture.run.nodes[1].state == NodeState::Cancelled, "Dependent must be cancelled");
        check(fixture.run.remaining_nodes == 0 && fixture.queue.empty_locked(),
              "Cancelled run drained");
        check(fixture.detached.size() == (worker_steps_before_cancel == 2 ? 1u : 0u),
              "Only completion before cancellation stores an output that must be detached");
    }
}

void test_failure_after_cancellation() {
    Fixture fixture{{}, {0}};
    const auto failure = std::make_exception_ptr(std::runtime_error("running task failed"));
    std::lock_guard lock(fixture.mutex);
    fixture.claim_next(0);
    fixture.cancel();
    fixture.scheduler.complete_locked(fixture.run, 0, {}, failure, fixture.detached);
    fixture.cancel();
    check(fixture.run.nodes[0].state == NodeState::Failed && fixture.run.nodes[0].error == failure,
          "Running task retains its failure after cancellation");
    check(fixture.run.nodes[1].state == NodeState::Cancelled && fixture.run.remaining_nodes == 0 &&
              fixture.run.nodes[0].remaining_consumers == 0 && fixture.queue.empty_locked(),
          "Failure after cancellation must preserve the cancelled consumer and drain the run");
}

void test_producer_after_skipped_consumer() {
    Fixture fixture{{}, {}, {0, 1}};
    const auto failure = std::make_exception_ptr(std::runtime_error("other input failed"));
    std::lock_guard lock(fixture.mutex);
    fixture.claim_next(0);
    fixture.claim_next(1);
    fixture.scheduler.complete_locked(fixture.run, 1, {}, failure, fixture.detached);
    check(fixture.run.nodes[2].state == NodeState::Skipped &&
              fixture.run.nodes[0].remaining_consumers == 0,
          "A skip must account for the consumer of a still-running producer");
    fixture.succeed(0);
    check(fixture.run.nodes[0].state == NodeState::Succeeded && fixture.run.remaining_nodes == 0 &&
              !fixture.run.outputs.get_locked(0) && fixture.detached.empty() &&
              fixture.queue.empty_locked(),
          "A producer finishing after its final consumer was skipped must leave no output stored");
}

void test_deep_failure_chain() {
    constexpr NodeId depth = 16384;
    std::vector<std::vector<NodeId>> dependencies(depth);
    for (NodeId node = 1; node < depth; ++node) {
        dependencies[node].push_back(node - 1);
    }
    GraphRun run(1, snapshot(dependencies));
    std::mutex mutex;
    FairQueue queue;
    EventLogger events;
    Scheduler scheduler(queue, events);
    const auto failure = std::make_exception_ptr(std::runtime_error("chain root failed"));
    std::vector<OutputHandle> detached;
    std::lock_guard lock(mutex);
    scheduler.start_locked(run);
    const auto work = queue.pop_locked();
    check(work && work->node == 0 && scheduler.claim_locked(run, 0), "Deep chain root claim");
    scheduler.complete_locked(run, 0, {}, failure, detached);
    check(run.remaining_nodes == 0 && queue.empty_locked(), "Deep chain must drain");
    for (NodeId node = 1; node < depth; ++node) {
        check(
            run.nodes[node].state == NodeState::Skipped && run.nodes[node].remaining_consumers == 0,
            "Every descendant in the deep chain is skipped and accounted for");
    }
    check(events.snapshot_locked().size() == depth + 2, "Every chain node logs one terminal event");
}

void test_mixed_runs() {
    const auto graph = snapshot({{}, {0}});
    GraphRun success(1, graph);
    GraphRun failed(2, graph);
    GraphRun cancelled(3, graph);
    std::mutex mutex;
    FairQueue queue;
    EventLogger events;
    Scheduler scheduler(queue, events);
    const auto output = std::make_shared<const Output>(42);
    const auto failure = std::make_exception_ptr(std::runtime_error("failed graph"));
    std::vector<OutputHandle> detached;
    std::lock_guard lock(mutex);
    scheduler.start_locked(success);
    scheduler.start_locked(failed);
    scheduler.start_locked(cancelled);
    auto claim = [&](GraphRun& run, NodeId node) {
        const auto work = queue.pop_locked();
        check(
            work && work->run == run.id && work->node == node && scheduler.claim_locked(run, node),
            "Shared queue must identify the correct run");
    };
    claim(success, 0);
    scheduler.complete_locked(success, 0, output, {}, detached);
    cancelled.state = RunState::Cancelling;
    queue.erase_run_locked(cancelled.id);
    scheduler.cancel_pending_locked(cancelled, detached);
    claim(failed, 0);
    scheduler.complete_locked(failed, 0, {}, failure, detached);
    claim(success, 1);
    scheduler.complete_locked(success, 1, output, {}, detached);
    check(success.remaining_nodes == 0 && failed.remaining_nodes == 0 &&
              cancelled.remaining_nodes == 0 && queue.empty_locked(),
          "Mixed runs must all drain without cross-run work");
    check(success.nodes[1].state == NodeState::Succeeded &&
              success.outputs.get_locked(1) == output && detached.size() == 1,
          "Successful run retains its sink and detaches its intermediate");
    check(failed.nodes[0].state == NodeState::Failed && failed.nodes[0].error == failure &&
              failed.nodes[1].state == NodeState::Skipped,
          "Failed run preserves its outcome and skips its dependent");
    check(cancelled.nodes[0].state == NodeState::Cancelled &&
              cancelled.nodes[1].state == NodeState::Cancelled,
          "Cancellation must only affect the selected run");
}

void test_fanout_queue_order() {
    const auto other_graph = snapshot({{}, {}});
    for (bool already_queued : {false, true}) {
        std::vector<std::vector<NodeId>> dependencies{{}, {0}, {0}, {0}};
        if (already_queued) {
            dependencies.emplace_back();
        }

        GraphRun fanout(1, snapshot(dependencies));
        GraphRun first_other(2, other_graph);
        GraphRun second_other(3, other_graph);
        const std::array<GraphRun*, 3> runs{&fanout, &first_other, &second_other};
        std::mutex mutex;
        FairQueue queue;
        EventLogger events;
        Scheduler scheduler(queue, events);
        const auto output = std::make_shared<const Output>(42);
        std::vector<OutputHandle> detached;
        std::lock_guard lock(mutex);
        scheduler.start_locked(fanout);
        scheduler.start_locked(first_other);

        const auto root = queue.pop_locked();
        check(
            root && root->run == fanout.id && root->node == 0 && scheduler.claim_locked(fanout, 0),
            "Fan-out root must be claimed first");
        scheduler.start_locked(second_other);
        scheduler.complete_locked(fanout, 0, output, {}, detached);
        scheduler.complete_locked(fanout, 0, output, {}, detached);

        // A waiting run keeps its round-robin position. A run that becomes ready joins the tail.
        const std::vector<WorkItem> expected =
            already_queued
                ? std::vector<WorkItem>{{2, 0}, {1, 4}, {3, 0}, {2, 1},
                                        {1, 1}, {3, 1}, {1, 2}, {1, 3}}
                : std::vector<WorkItem>{{2, 0}, {3, 0}, {1, 1}, {2, 1}, {3, 1}, {1, 2}, {1, 3}};
        for (const auto& item : expected) {
            const auto actual = queue.pop_locked();
            check(actual && actual->run == item.run && actual->node == item.node,
                  "Fan-out must preserve round-robin and per-run FIFO order");
        }
        check(!queue.pop_locked(), "Fan-out must leave no duplicate work in the raw queue");

        for (const auto& item : expected) {
            auto& run = *runs[item.run - 1];
            check(scheduler.claim_locked(run, item.node).has_value(), "Queued task must be ready");
            scheduler.complete_locked(run, item.node, output, {}, detached);
        }
        for (const auto* run : runs) {
            check(run->remaining_nodes == 0, "All three runs must finish after the fan-out");
        }
        check(detached.size() == 1 && queue.empty_locked(), "Fan-out releases its input once");
    }
}

void test_concurrent_abort_and_queue_order() {
    Fixture f{{}, {}, {}, {0, 1}};
    const auto graph = snapshot({{}, {}});
    GraphRun other(2, graph), last(3, graph);
    const std::array<std::exception_ptr, 2> errors{
        std::make_exception_ptr(std::runtime_error("first worker")),
        std::make_exception_ptr(std::runtime_error("second worker"))};
    {
        std::lock_guard lock(f.mutex);
        f.claim_next(0);
        f.claim_next(1);
        f.scheduler.start_locked(other);
        f.scheduler.start_locked(last);
    }
    std::promise<void> start;
    const auto gate = start.get_future().share();
    std::optional<NodeId> first_report;
    auto report = [&](NodeId node) {
        await(gate, "Timed out waiting to report worker fault");
        std::lock_guard lock(f.mutex);
        if (!first_report) {
            first_report = node;
        }
        f.scheduler.abort_run_locked(f.run, node, errors[node]);
    };
    auto a = std::async(std::launch::async, report, 0);
    auto b = std::async(std::launch::async, report, 1);
    start.set_value();
    await(a, "First worker did not recover");
    await(b, "Second worker did not recover");
    a.get();
    b.get();

    std::lock_guard lock(f.mutex);
    check(first_report && f.run.infrastructure_error == errors[*first_report] &&
              f.run.remaining_nodes == 0 && f.run.state == RunState::Cancelling,
          "Exactly the first report must determine the run error");
    for (NodeId node : {0, 1}) {
        check(f.run.nodes[node].state == NodeState::Failed && f.run.nodes[node].error == errors[node] &&
                  f.run.nodes[node].remaining_consumers == 0, "Each reporting worker settles once");
    }
    check(f.run.nodes[2].state == NodeState::Cancelled && f.run.nodes[3].state == NodeState::Cancelled &&
              !f.scheduler.claim_locked(f.run, 2), "Queued and pending nodes must be cancelled");
    for (NodeId node : {0, 1}) {
        for (GraphRun* run : {&other, &last}) {
            const auto item = f.queue.pop_locked();
            check(item && item->run == run->id && item->node == node &&
                      f.scheduler.claim_locked(*run, node), "Abort changed another run's queue order");
            f.scheduler.complete_locked(*run, node, f.output, {}, f.detached);
        }
    }
    check(f.queue.empty_locked() && !other.infrastructure_error && !last.infrastructure_error &&
              other.remaining_nodes == 0 && last.remaining_nodes == 0, "Other runs must drain normally");
    for (auto frozen : {RunState::Finalizing, RunState::Finished}) {
        other.state = frozen;
        f.scheduler.abort_run_locked(other, 0, errors[0]);
        check(other.state == frozen && !other.infrastructure_error, "Frozen run must remain unchanged");
    }
}

}  // namespace

int main() {
    test_empty_and_single();
    test_input_order_and_missing_output();
    test_diamond_and_chain();
    test_concurrent_predecessors();
    test_failure_propagation();
    test_cancellation_bookkeeping();
    test_cancellation_interleavings();
    test_failure_after_cancellation();
    test_producer_after_skipped_consumer();
    test_deep_failure_chain();
    test_mixed_runs();
    test_fanout_queue_order();
    test_concurrent_abort_and_queue_order();
    std::cout << "PASS: 13 scheduler scenarios\n";
    return EXIT_SUCCESS;
}
