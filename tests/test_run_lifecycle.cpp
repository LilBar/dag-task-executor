#include <iostream>
#include <memory>
#include <stdexcept>

#include "dag/event_logger.hpp"
#include "dag/graph.hpp"
#include "dag/graph_run.hpp"
#include "dag/output_store.hpp"

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::cerr << "FAILED: " #cond " (line " << __LINE__ << ")\n";    \
            return 1;                                                        \
        }                                                                    \
    } while (0)

using namespace dag;

static OutputHandle make_output(int v) {
    return std::make_shared<const Output>(std::any(v));
}

static int test_output_store() {
    OutputStore store(2);
    OutputHandle value = make_output(42);
    std::weak_ptr<const Output> watcher = value;

    store.put_locked(0, value);
    value.reset();                      // now only the store owns it
    CHECK(!watcher.expired());

    bool threw = false;                 // single publication
    try {
        store.put_locked(0, make_output(1));
    } catch (const std::logic_error&) {
        threw = true;
    }
    CHECK(threw);

    {
        OutputHandle borrowed = store.get_locked(0);
        CHECK(borrowed != nullptr);
        OutputHandle taken = store.take_locked(0);
        CHECK(store.get_locked(0) == nullptr);   // store no longer owns it
        CHECK(!watcher.expired());               // borrowed + taken still alive
    }
    CHECK(watcher.expired());           // no hidden owner left
    return 0;
}

static std::shared_ptr<const Graph> make_chain() {
    auto g = std::make_shared<Graph>();
    g->add("a", [](const Inputs&) { return Output(1); });
    g->add("b", [](const Inputs&) { return Output(2); }, {"a"});
    g->add("c", [](const Inputs&) { return Output(3); }, {"b"});
    g->validate();
    return g;
}

static int test_graph_run_independent() {
    auto graph = make_chain();
    GraphRun r1(1, graph);
    GraphRun r2(2, graph);

    CHECK(r1.nodes.size() == 3);
    CHECK(r1.remaining_nodes == 3);
    CHECK(r1.nodes[0].remaining_predecessors == 0);
    CHECK(r1.nodes[1].remaining_predecessors == 1);
    CHECK(r1.nodes[0].remaining_consumers == 1);
    CHECK(r1.nodes[2].remaining_consumers == 0);   // sink

    // Change run 1. Run 2 must not notice.
    r1.nodes[0].state = NodeState::Succeeded;
    r1.remaining_nodes = 2;
    r1.outputs.put_locked(0, make_output(7));

    CHECK(r2.nodes[0].state == NodeState::Pending);
    CHECK(r2.remaining_nodes == 3);
    CHECK(r2.outputs.get_locked(0) == nullptr);
    CHECK(r1.id != r2.id);
    return 0;
}

static int test_empty_run_and_future() {
    auto graph = std::make_shared<Graph>();
    graph->validate();
    GraphRun run(5, graph);
    CHECK(run.nodes.empty());
    CHECK(run.remaining_nodes == 0);

    std::future<Result> fut = run.get_future();
    Result r;
    r.run = 5;
    run.completion.set_value(std::move(r));        // exactly once
    CHECK(fut.get().nodes.empty());

    bool threw = false;                            // second fulfilment must fail
    try {
        run.completion.set_value(Result{});
    } catch (const std::future_error&) {
        threw = true;
    }
    CHECK(threw);
    return 0;
}

static int test_event_logger() {
    EventLogger on(true);
    on.record_locked({WorkItem{1, 0}, NodeState::Running,
                      std::chrono::steady_clock::now(), std::this_thread::get_id()});
    on.record_locked({WorkItem{1, 0}, NodeState::Succeeded,
                      std::chrono::steady_clock::now()});   // no worker id
    auto snap = on.snapshot_locked();
    CHECK(snap.size() == 2);
    CHECK(snap[0].worker_id.has_value());
    CHECK(!snap[1].worker_id.has_value());
    CHECK(snap[0].time <= snap[1].time);

    EventLogger off(false);                        // memory benchmark mode
    off.record_locked({WorkItem{1, 0}, NodeState::Running,
                       std::chrono::steady_clock::now()});
    CHECK(off.snapshot_locked().empty());
    return 0;
}

int main() {
    if (test_output_store()) return 1;
    if (test_graph_run_independent()) return 1;
    if (test_empty_run_and_future()) return 1;
    if (test_event_logger()) return 1;
    std::cout << "run lifecycle tests passed\n";
    return 0;
}