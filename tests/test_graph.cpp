#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "dag/graph.hpp"

using namespace dag;

namespace {

// Unlike assert(), this check also works in Release builds.
void check(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

Output noop(const Inputs&) {
    return 0;
}

void expect_invalid(const std::function<void()>& action, const std::string& text) {
    try {
        action();
    } catch (const std::invalid_argument& error) {
        check(std::string(error.what()).find(text) != std::string::npos,
              "expected \"" + text + "\" in \"" + error.what() + "\"");
        return;
    }
    check(false, "expected std::invalid_argument: " + text);
}

void check_topological_order(const Graph& graph) {
    const auto& order = graph.topological_order();
    const auto count = graph.nodes().size();
    check(order.size() == count, "order must contain every node");
    std::vector<std::size_t> position(count, count);
    for (std::size_t i = 0; i < order.size(); ++i) {
        check(order[i] < count && position[order[i]] == count, "order must be a permutation");
        position[order[i]] = i;
    }
    for (NodeId node = 0; node < count; ++node) {
        for (NodeId predecessor : graph.nodes()[node].predecessors) {
            check(position[predecessor] < position[node], "predecessor must come first");
            const auto& successors = graph.successors(predecessor);
            check(std::count(successors.begin(), successors.end(), node) == 1,
                  "successor lists must mirror predecessors");
        }
    }
}

// --- Construction ----------------------------------------------------------

void test_empty_graph() {
    Graph graph;
    graph.validate();
    check(graph.nodes().empty() && graph.topological_order().empty(), "empty graph");
    check(execute_sequential(graph).nodes.empty(), "empty result");
}

void test_construction_and_order() {
    Graph graph;
    check(graph.add("a", noop) == 0, "first ID");
    check(graph.add("b", noop, {"a"}) == 1, "second ID");
    check(graph.add("c", noop, {"a"}) == 2, "third ID");
    check(graph.add("d", noop, {"c", "b"}) == 3, "fourth ID");
    graph.validate();
    check_topological_order(graph);
    check(graph.topological_order() == std::vector<NodeId>{0, 1, 2, 3}, "deterministic order");
    check(graph.successors(0) == std::vector<NodeId>{1, 2}, "successors of a");
    check(graph.successors(3).empty(), "d is a sink");
    check(graph.nodes()[3].predecessors == std::vector<NodeId>{2, 1}, "dependency order kept");

    // Several roots are ordered by increasing ID, whatever order they were referenced in.
    Graph roots;
    roots.add("child", noop, {"third"});
    roots.add("second", noop);
    roots.add("third", noop);
    roots.add("fourth", noop);
    roots.validate();
    check_topological_order(roots);
    check(roots.topological_order() == std::vector<NodeId>{1, 2, 3, 0}, "roots ordered by ID");
}

void test_forward_references() {
    Graph graph;
    const NodeId last = graph.add("last", noop, {"middle"});
    const NodeId middle = graph.add("middle", noop, {"first"});
    const NodeId first = graph.add("first", noop);
    check(last == 0 && middle == 1 && first == 2, "reserved IDs stay stable");
    graph.validate();
    check_topological_order(graph);
    check(graph.topological_order() == std::vector<NodeId>{2, 1, 0}, "forward order");
}

void test_add_invalidates_lists() {
    Graph graph;
    graph.add("a", noop);
    graph.validate();
    graph.add("b", noop, {"a"});
    check(graph.topological_order().empty(), "add must clear the order");
    bool thrown = false;
    try {
        graph.successors(0);
    } catch (const std::out_of_range&) {
        thrown = true;
    }
    check(thrown, "successors need validation");
    graph.validate();
    graph.validate();
    check_topological_order(graph);
}

void test_bulk_constructor() {
    Graph graph(std::vector<NodeDefinition>{{noop, {1}, ""}, {noop, {}, "named"}});
    graph.validate();
    check_topological_order(graph);
    check(graph.add("next", noop, {"named", "0"}) == 2, "bulk nodes are addressable by name");
    graph.validate();
    check_topological_order(graph);
}

// --- Invalid definitions ---------------------------------------------------

void test_invalid_add() {
    Graph graph;
    graph.add("a", noop);
    graph.validate();
    expect_invalid([&] { graph.add("a", noop); }, "Duplicate task name 'a'");
    expect_invalid([&] { graph.add("b", TaskFunction{}); }, "'b' has an empty function");
    expect_invalid([&] { graph.add("", noop); }, "name must not be empty");
    expect_invalid([&] { graph.add("b", noop, {""}); }, "empty dependency name");
    expect_invalid([&] { graph.add("b", noop, {"new", "new"}); }, "'new' more than once");
    check(graph.nodes().size() == 1 && graph.topological_order().size() == 1,
          "rejected add must not modify the graph");
}

void test_invalid_definitions() {
    using Nodes = std::vector<NodeDefinition>;
    const auto validate_bulk = [](Nodes nodes) { Graph(std::move(nodes)).validate(); };
    expect_invalid([&] { validate_bulk({{noop, {7}, "a"}}); }, "invalid node ID 7");
    expect_invalid([&] { validate_bulk({{nullptr, {}, "a"}}); }, "'a' has no function");
    expect_invalid(
        [&] {
            validate_bulk({{noop, {}, "a"}, {noop, {}, "a"}});
        },
        "Duplicate task name 'a'");
    expect_invalid(
        [&] {
            validate_bulk({{noop, {}, ""}, {noop, {}, "0"}});
        },
        "Duplicate task name '0'");
    expect_invalid(
        [&] {
            validate_bulk({{noop, {}, "a"}, {noop, {0, 0}, "b"}});
        },
        "'a' more than once");

    Graph graph;
    graph.add("a", noop, {"missing"});
    expect_invalid([&] { graph.validate(); }, "Task 'a' depends on unknown task 'missing'");
    expect_invalid([&] { execute_sequential(graph); }, "unknown task 'missing'");
    graph.add("missing", noop);
    graph.validate();
    check_topological_order(graph);
}

// --- Cycles ----------------------------------------------------------------

void test_cycles() {
    Graph self;
    self.add("a", noop, {"a"});
    expect_invalid([&] { self.validate(); }, "cycle: a -> a");
    check(self.topological_order().empty(), "failed validation leaves no order");

    Graph two;
    two.add("load", noop, {"parse"});
    two.add("parse", noop, {"load"});
    expect_invalid([&] { two.validate(); }, "cycle: load -> parse -> load");

    // The reported path excludes nodes that only lead into or out of the cycle.
    Graph three;
    three.add("after", noop, {"z"});
    three.add("root", noop);
    three.add("x", noop, {"root", "z"});
    three.add("y", noop, {"x"});
    three.add("z", noop, {"y"});
    expect_invalid([&] { three.validate(); }, "cycle: z -> x -> y -> z");
    expect_invalid([&] { execute_sequential(three); }, "cycle:");

    Graph unnamed(std::vector<NodeDefinition>{{noop, {1}, ""}, {noop, {0}, ""}});
    expect_invalid([&] { unnamed.validate(); }, "cycle: 0 -> 1 -> 0");

    // Deep cycles must not exhaust the call stack.
    constexpr NodeId size = 200000;
    std::vector<NodeDefinition> ring;
    for (NodeId node = 0; node < size; ++node) {
        ring.push_back({noop, {(node + size - 1) % size}, ""});
    }
    Graph deep(std::move(ring));
    expect_invalid([&] { deep.validate(); }, "cycle: 0 -> 1 -> 2 -> 3");
}

// --- Sequential execution --------------------------------------------------

void test_sequential_values() {
    Graph graph;
    graph.add("four", [](const Inputs&) -> Output { return 4; });
    graph.add("ten", [](const Inputs&) -> Output { return 10; });
    graph.add("subtract",
              [](const Inputs& in) -> Output {
                  return std::any_cast<int>(*in.at(0)) - std::any_cast<int>(*in.at(1));
              },
              {"ten", "four"});
    const auto result = execute_sequential(graph);
    check(graph.topological_order().empty(), "caller's graph is not modified");
    for (const auto& node : result.nodes) {
        check(node.state == NodeState::Succeeded && !node.error, "all succeed");
    }
    check(std::any_cast<int>(*result.nodes[2].output) == 6, "inputs follow dependency order");
    check(!result.nodes[0].output && !result.nodes[1].output, "intermediates released");
}

void test_failure_handling() {
    Graph graph;
    int skipped_runs = 0;
    const auto must_skip = [&](const Inputs&) -> Output { return ++skipped_runs; };
    graph.add("ok", noop);
    graph.add("bad", [](const Inputs&) -> Output { throw std::runtime_error("boom"); }, {"ok"});
    graph.add("direct", must_skip, {"bad", "ok"});
    graph.add("transitive", must_skip, {"direct"});
    graph.add("independent", noop, {"ok"});
    graph.add("joined", must_skip, {"independent", "transitive"});
    const auto result = execute_sequential(graph);
    const std::vector<NodeState> expected{NodeState::Succeeded, NodeState::Failed,
                                          NodeState::Skipped,   NodeState::Skipped,
                                          NodeState::Succeeded, NodeState::Skipped};
    for (NodeId node = 0; node < expected.size(); ++node) {
        check(result.nodes[node].state == expected[node], "state after failure");
        check(bool(result.nodes[node].error) == (node == 1), "only the failed node has an error");
        check(!result.nodes[node].output, "no sink succeeded");
    }
    check(skipped_runs == 0, "skipped tasks must not run");
    try {
        std::rethrow_exception(result.nodes[1].error);
    } catch (const std::runtime_error& error) {
        check(std::string(error.what()) == "boom", "original error kept");
    }
}

// --- Output retention ------------------------------------------------------

// Returns a value whose lifetime the test can observe from later tasks.
TaskFunction tracked(std::weak_ptr<int>& observer) {
    return [&observer](const Inputs&) -> Output {
        auto value = std::make_shared<int>(1);
        observer = value;
        return value;
    };
}

Output fail(const Inputs&) {
    throw std::runtime_error("expected");
}

// A task that records whether the observed value has been destroyed yet.
TaskFunction probe(const std::weak_ptr<int>& observer, bool& released) {
    return [&observer, &released](const Inputs&) -> Output {
        released = observer.expired();
        return 0;
    };
}

void test_release_after_success_or_failure() {
    for (bool consumer_fails : {false, true}) {
        Graph graph;
        std::weak_ptr<int> value;
        bool released_early = true;
        bool released_late = false;
        graph.add("producer", tracked(value));
        graph.add("p1", noop);
        graph.add("consumer1", consumer_fails ? fail : noop, {"producer"});
        graph.add("early", probe(value, released_early), {"p1"});
        graph.add("p2", noop, {"early"});
        graph.add("consumer2", consumer_fails ? fail : noop, {"producer", "p2"});
        graph.add("p3", noop, {"p2"});
        graph.add("late", probe(value, released_late), {"p3"});
        const auto result = execute_sequential(graph);
        check(result.nodes[2].state == result.nodes[5].state, "both consumers behave alike");
        check(!released_early, "kept while a consumer is waiting");
        check(released_late, "released when the last consumer is terminal");
    }
}

void test_release_after_skip() {
    Graph graph;
    std::weak_ptr<int> value;
    bool released = false;
    graph.add("producer", tracked(value));
    graph.add("bad", fail);
    graph.add("probe", probe(value, released));
    graph.add("consumer", noop, {"producer", "bad"});
    const auto result = execute_sequential(graph);
    check(result.nodes[3].state == NodeState::Skipped, "consumer skipped");
    check(released, "released when the last consumer is skipped");
}

void test_producer_after_skipped_consumers() {
    Graph graph;
    std::weak_ptr<int> value;
    bool released = false;
    graph.add("bad", fail);
    graph.add("producer", tracked(value));
    graph.add("probe", probe(value, released));
    graph.add("consumer", noop, {"producer", "bad"});
    const auto result = execute_sequential(graph);
    check(result.nodes[1].state == NodeState::Succeeded, "producer still runs");
    check(released && !result.nodes[1].output, "output without consumers is not retained");
}

// --- Snapshots -------------------------------------------------------------

void test_snapshot_isolation() {
    Graph graph;
    graph.add("a", noop);
    auto copy = std::make_shared<Graph>(graph);
    copy->validate();
    const std::shared_ptr<const Graph> snapshot = copy;
    graph.add("b", noop, {"a"});
    check(snapshot->nodes().size() == 1 && snapshot->successors(0).empty(),
          "edits must not reach the snapshot");
    check(graph.nodes().size() == 2, "original keeps its edits");
}

// --- Random DAGs -----------------------------------------------------------

// std distributions and std::shuffle differ between standard libraries. Raw mt19937_64 output
// does not, so these graphs are identical on every platform. Keep this generator in sync with
// tests/integration/test_graph_parallel.cpp.
struct RandomDag {
    std::vector<std::vector<NodeId>> predecessors;
    std::vector<bool> fails;
};

RandomDag random_dag(std::uint64_t seed) {
    std::mt19937_64 random(seed);
    const std::size_t count = 1 + random() % 60;
    const std::uint64_t edge_percent = 2 + random() % 30;
    std::vector<NodeId> rank(count);
    for (NodeId node = 0; node < count; ++node) {
        rank[node] = node;
    }
    for (std::size_t i = count; i > 1; --i) {
        std::swap(rank[i - 1], rank[random() % i]);
    }
    RandomDag dag;
    dag.predecessors.resize(count);
    dag.fails.resize(count);
    // Edges only go from lower to higher rank, so no cycle is possible.
    for (std::size_t to = 0; to < count; ++to) {
        for (std::size_t from = 0; from < to; ++from) {
            if (random() % 100 < edge_percent) {
                dag.predecessors[rank[to]].push_back(rank[from]);
            }
        }
        dag.fails[rank[to]] = random() % 100 < 5;
    }
    return dag;
}

std::uint64_t mix(std::uint64_t hash, std::uint64_t value) {
    return (hash ^ value) * 1099511628211ULL;
}

// If runs is given, each task counts its own executions there. It must outlive the graph.
Graph build(const RandomDag& dag, std::vector<int>* runs = nullptr) {
    std::vector<NodeDefinition> nodes;
    for (NodeId node = 0; node < dag.predecessors.size(); ++node) {
        auto task = [node, runs, fails = bool(dag.fails[node])](const Inputs& inputs) -> Output {
            if (runs) {
                ++(*runs)[node];
            }
            if (fails) {
                throw std::runtime_error("node " + std::to_string(node));
            }
            std::uint64_t hash = node + 1;
            for (const auto& input : inputs) {
                hash = mix(hash, std::any_cast<std::uint64_t>(*input));
            }
            return hash;
        };
        nodes.push_back({std::move(task), dag.predecessors[node], ""});
    }
    return Graph(std::move(nodes));
}

// Independent oracle: compute each node by memoized recursion from its definition.
struct Oracle {
    const RandomDag& dag;
    std::vector<NodeState> states;
    std::vector<std::uint64_t> values;

    explicit Oracle(const RandomDag& source)
        : dag(source),
          states(source.predecessors.size(), NodeState::Pending),
          values(source.predecessors.size()) {
        for (NodeId node = 0; node < states.size(); ++node) {
            evaluate(node);
        }
    }

    NodeState evaluate(NodeId node) {
        if (states[node] != NodeState::Pending) {
            return states[node];
        }
        auto state = dag.fails[node] ? NodeState::Failed : NodeState::Succeeded;
        std::uint64_t hash = node + 1;
        for (NodeId predecessor : dag.predecessors[node]) {
            if (evaluate(predecessor) != NodeState::Succeeded) {
                state = NodeState::Skipped;
            }
            hash = mix(hash, values[predecessor]);
        }
        values[node] = hash;
        return states[node] = state;
    }
};

void test_random_dags() {
    std::size_t failed = 0;
    std::size_t skipped = 0;
    for (std::uint64_t seed = 1; seed <= 500; ++seed) {
        const auto dag = random_dag(seed);
        std::vector<int> runs(dag.predecessors.size(), 0);
        auto graph = build(dag, &runs);
        graph.validate();
        check_topological_order(graph);
        const auto result = execute_sequential(graph);
        const Oracle oracle(dag);
        for (NodeId node = 0; node < result.nodes.size(); ++node) {
            const auto where =
                " (seed " + std::to_string(seed) + ", node " + std::to_string(node) + ")";
            const auto& actual = result.nodes[node];
            check(actual.state == oracle.states[node], "state differs" + where);
            const int expected_runs = actual.state == NodeState::Skipped ? 0 : 1;
            check(runs[node] == expected_runs, "runs exactly once, or never if skipped" + where);
            check(bool(actual.error) == (actual.state == NodeState::Failed), "error" + where);
            const bool retained =
                actual.state == NodeState::Succeeded && graph.successors(node).empty();
            check(bool(actual.output) == retained, "retention" + where);
            check(!retained || std::any_cast<std::uint64_t>(*actual.output) == oracle.values[node],
                  "value" + where);
            failed += actual.state == NodeState::Failed;
            skipped += actual.state == NodeState::Skipped;
        }
    }
    check(failed > 0 && skipped > 0, "seeds must exercise failures");
}

void test_random_cycles() {
    for (std::uint64_t seed = 1; seed <= 200; ++seed) {
        auto dag = random_dag(seed);
        auto graph = build(dag);
        graph.validate();
        // Pick any edge u -> v and add v -> u.
        for (NodeId to = 0; to < dag.predecessors.size(); ++to) {
            if (!dag.predecessors[to].empty()) {
                dag.predecessors[dag.predecessors[to].front()].push_back(to);
                break;
            }
        }
        auto changed = build(dag);
        const bool has_edge = changed.nodes().size() > 0 &&
                              std::any_of(dag.predecessors.begin(), dag.predecessors.end(),
                                          [](const auto& list) { return !list.empty(); });
        if (!has_edge) {
            continue;
        }
        std::string message;
        try {
            changed.validate();
        } catch (const std::invalid_argument& error) {
            message = error.what();
        }
        const std::string prefix = "Graph contains a cycle: ";
        check(message.rfind(prefix, 0) == 0, "cycle must be reported");

        // Every step of the reported path must be a real edge, and the path must close.
        std::vector<NodeId> path;
        std::size_t begin = prefix.size();
        while (true) {
            const auto end = message.find(" -> ", begin);
            path.push_back(std::stoul(message.substr(begin, end - begin)));
            if (end == std::string::npos) {
                break;
            }
            begin = end + 4;
        }
        check(path.size() >= 2 && path.front() == path.back(), "path must be closed");
        for (std::size_t i = 1; i < path.size(); ++i) {
            const auto& list = dag.predecessors.at(path[i]);
            check(std::count(list.begin(), list.end(), path[i - 1]) == 1, "path uses real edges");
        }
    }
}

// A const Graph may be copied and executed by several threads at once.
void test_concurrent_readers() {
    const Graph graph = build(random_dag(42));
    const Oracle oracle(random_dag(42));
    constexpr int thread_count = 4;
    // Start gate: wait until every thread exists, so that they really overlap.
    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    for (int i = 0; i < thread_count; ++i) {
        threads.emplace_back([&] {
            ++ready;
            while (!go) {
                std::this_thread::yield();
            }
            for (int repeat = 0; repeat < 20; ++repeat) {
                const auto result = execute_sequential(graph);
                for (NodeId node = 0; node < result.nodes.size(); ++node) {
                    check(result.nodes[node].state == oracle.states[node], "concurrent state");
                }
            }
        });
    }
    while (ready < thread_count) {
        std::this_thread::yield();
    }
    go = true;
    for (auto& thread : threads) {
        thread.join();
    }
}

}  // namespace

int main() {
    const std::vector<std::pair<const char*, void (*)()>> tests{
        {"Empty graph", test_empty_graph},
        {"Construction and topological order", test_construction_and_order},
        {"Forward references", test_forward_references},
        {"add() invalidates derived lists", test_add_invalidates_lists},
        {"Bulk constructor", test_bulk_constructor},
        {"Invalid add() calls", test_invalid_add},
        {"Invalid definitions", test_invalid_definitions},
        {"Cycle detection and paths", test_cycles},
        {"Sequential values", test_sequential_values},
        {"Failure handling", test_failure_handling},
        {"Release after success or failure", test_release_after_success_or_failure},
        {"Release after skip", test_release_after_skip},
        {"Producer after skipped consumers", test_producer_after_skipped_consumers},
        {"Snapshot isolation", test_snapshot_isolation},
        {"500 random DAGs against an oracle", test_random_dags},
        {"200 random cycle paths", test_random_cycles},
        {"Concurrent readers", test_concurrent_readers},
    };
    for (const auto& [name, test] : tests) {
        test();
        std::cout << "PASS: " << name << '\n';
    }
    return EXIT_SUCCESS;
}
