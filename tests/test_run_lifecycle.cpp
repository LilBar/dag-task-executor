#include <cstdlib>
#include <exception>
#include <iostream>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <thread>
#include <utility>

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

namespace {

constexpr auto kUnarmed = std::numeric_limits<std::size_t>::max();
thread_local std::size_t g_allocations_before_failure = kUnarmed;

struct AllocationFault {
    explicit AllocationFault(std::size_t count) {
        g_allocations_before_failure = count;
    }
    ~AllocationFault() {
        g_allocations_before_failure = kUnarmed;
    }
};

}  // namespace

[[gnu::noinline]] void* operator new(std::size_t size) {
    if (g_allocations_before_failure != kUnarmed) {
        if (g_allocations_before_failure == 0) {
            g_allocations_before_failure = kUnarmed;
            throw std::bad_alloc{};
        }
        --g_allocations_before_failure;
    }
    if (void* ptr = std::malloc(size == 0 ? 1 : size)) {
        return ptr;
    }
    throw std::bad_alloc{};
}

[[gnu::noinline]] void operator delete(void* ptr) noexcept {
    std::free(ptr);
}

[[gnu::noinline]] void operator delete(void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

using namespace dag;

static_assert(noexcept(std::declval<EventLogger&>().record_locked(std::declval<Event>())));
static_assert(noexcept(std::declval<EventLogger&>().mark_incomplete_locked()));
static_assert(noexcept(std::declval<const EventLogger&>().incomplete_locked()));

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
    CHECK(!on.incomplete_locked());
    on.record_locked({WorkItem{1, 0}, NodeState::Running,
                      std::chrono::steady_clock::now(), std::this_thread::get_id()});
    on.record_locked({WorkItem{1, 0}, NodeState::Succeeded,
                      std::chrono::steady_clock::now()});   // no worker id
    CHECK(!on.incomplete_locked());
    auto snap = on.snapshot_locked();
    CHECK(snap.size() == 2);
    CHECK(snap[0].worker_id.has_value());
    CHECK(!snap[1].worker_id.has_value());
    CHECK(snap[0].time <= snap[1].time);

    EventLogger off(false);                        // memory benchmark mode
    CHECK(!off.incomplete_locked());
    off.record_locked({WorkItem{1, 0}, NodeState::Running,
                       std::chrono::steady_clock::now()});
    CHECK(!off.incomplete_locked());
    CHECK(off.snapshot_locked().empty());

    EventLogger mark_on(true);
    CHECK(!mark_on.incomplete_locked());
    mark_on.mark_incomplete_locked();
    CHECK(mark_on.incomplete_locked());
    // Subsequent successful record_locked must not clear incomplete_ (sticky).
    mark_on.record_locked({WorkItem{1, 1}, NodeState::Running,
                           std::chrono::steady_clock::now(), std::this_thread::get_id()});
    CHECK(mark_on.incomplete_locked());
    CHECK(mark_on.snapshot_locked().size() == 1);

    EventLogger mark_off(false);
    CHECK(!mark_off.incomplete_locked());
    mark_off.mark_incomplete_locked();
    CHECK(!mark_off.incomplete_locked());
    return 0;
}

static int test_record_locked_alloc_failure() {
    EventLogger logger(true);
    const auto now = std::chrono::steady_clock::now();

    // Record one initial event while allocations succeed.
    logger.record_locked({WorkItem{1, 0}, NodeState::Ready, now, std::nullopt});
    CHECK(!logger.incomplete_locked());
    CHECK(logger.snapshot_locked().size() == 1);

    // Force allocation failure on the next record_locked() call.
    // Must not throw, must drop the event, and must set incomplete_locked() to true.
    {
        const AllocationFault fault(0);
        logger.record_locked({WorkItem{1, 1}, NodeState::Running, now, std::this_thread::get_id()});
    }
    CHECK(logger.incomplete_locked());
    CHECK(logger.snapshot_locked().size() == 1);

    // Subsequent logging still works without throwing, while incomplete_locked() stays true.
    logger.record_locked({WorkItem{1, 2}, NodeState::Succeeded, now, std::this_thread::get_id()});
    CHECK(logger.incomplete_locked());
    auto snap = logger.snapshot_locked();
    CHECK(snap.size() == 2);
    CHECK(snap[0].work.node == 0);
    CHECK(snap[1].work.node == 2);
    return 0;
}

static int test_recovery_contracts() {
    auto graph = make_chain();
    GraphRun run(9, graph);
    CHECK(run.infrastructure_error == nullptr);

    try {
        throw std::runtime_error("infra boom");
    } catch (...) {
        run.infrastructure_error = std::current_exception();
    }
    CHECK(run.infrastructure_error != nullptr);

    OutputHandle h = make_output(99);
    std::weak_ptr<const Output> w = h;
    run.outputs.put_locked(1, h);
    h.reset();
    OutputHandle taken = run.outputs.take_locked(1);
    CHECK(taken != nullptr);
    CHECK(!w.expired());
    taken.reset();
    CHECK(w.expired());
    return 0;
}

int main() {
    if (test_output_store()) return 1;
    if (test_graph_run_independent()) return 1;
    if (test_empty_run_and_future()) return 1;
    if (test_event_logger()) return 1;
    if (test_record_locked_alloc_failure()) return 1;
    if (test_recovery_contracts()) return 1;
    std::cout << "run lifecycle tests passed\n";
    return 0;
}
