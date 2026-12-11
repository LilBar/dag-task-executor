// Demonstration of the DAG Task Executor: the log analysis example from the project brief.
//
//   read1 -> parse1 -> count1 --+
//   ...                         +--> merge --> top10 --> write_report
//   read8 -> parse8 -> count8 --+      |
//                                      +--> country_stats --> country_map
//   load_geo (always fails) --------------------^
//
// Usage:
//   demo_pipeline [workers]
//       Runs the log analysis on 1 to 64 workers (default 4) and prints the run in the terminal.
//   demo_pipeline --json <log|chain|fanout|diamond|cycle> <workers> <fail: 0|1>
//       Runs one scenario and prints everything about it as JSON. Used by demo/server.py.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iomanip>
#include <iostream>
#include <map>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "dag/executor.hpp"

using namespace dag;

namespace {

using Clock = std::chrono::steady_clock;
using Words = std::vector<std::string>;
using WordCounts = std::map<std::string, int>;

constexpr int file_count = 8;
constexpr int words_per_file = 1'000'000;
constexpr int words_per_file_json = 500'000;  // Smaller, because --json repeats every run.

double to_ms(Clock::duration time) {
    return std::chrono::duration<double, std::milli>(time).count();
}

// ---------------------------------------------------------------------------
// 1. The tasks. They do real CPU work: there are no sleeps.
// ---------------------------------------------------------------------------

// The log files are generated, so the demo needs no input files. The same seed always gives
// the same text.
const Words log_vocabulary{"error", "warning", "login", "logout",  "timeout", "request",
                           "cache", "disk",    "user",  "network", "retry",   "database"};
const Words geo_vocabulary{"country=AM", "country=FR", "country=US", "country=DE"};

std::string generate_log(unsigned seed, int word_count, const Words& vocabulary = log_vocabulary) {
    std::mt19937 random(seed);
    std::string text;
    for (int i = 0; i < word_count; ++i) {
        // The smaller of two draws makes the first words more frequent.
        const auto index = std::min(random() % vocabulary.size(), random() % vocabulary.size());
        text += vocabulary[index];
        text += ' ';
    }
    return text;
}

Words split_words(const std::string& text) {
    Words words;
    std::size_t start = 0;
    for (auto end = text.find(' '); end != std::string::npos; end = text.find(' ', start)) {
        words.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    return words;
}

WordCounts count_words(const Words& words) {
    WordCounts counts;
    for (const auto& word : words) {
        ++counts[word];
    }
    return counts;
}

WordCounts merge_counts(const Inputs& inputs) {
    WordCounts total;
    for (const auto& input : inputs) {
        for (const auto& [word, count] : std::any_cast<const WordCounts&>(*input)) {
            total[word] += count;
        }
    }
    return total;
}

using Ranking = std::vector<std::pair<std::string, int>>;

Ranking top_ten(const WordCounts& counts) {
    Ranking ranking(counts.begin(), counts.end());
    std::sort(ranking.begin(), ranking.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });
    ranking.resize(std::min<std::size_t>(ranking.size(), 10));
    return ranking;
}

std::string format_report(const Ranking& ranking) {
    std::ostringstream report;
    for (const auto& [word, count] : ranking) {
        report << "  " << std::left << std::setw(10) << word << count << '\n';
    }
    return report.str();
}

// ---------------------------------------------------------------------------
// 2. The graph. Each task receives the outputs of its dependencies, in order.
// ---------------------------------------------------------------------------

// With geo_fails, load_geo throws. The report does not depend on it and must still succeed.
Graph build_log_pipeline(bool geo_fails, int words) {
    Graph graph;
    const auto add = [&graph](const std::string& name, TaskFunction task,
                              std::vector<std::string> depends_on) {
        graph.add(name, std::move(task), std::move(depends_on));
    };

    // Eight independent branches: this is the part that can run in parallel.
    std::vector<std::string> all_counts;
    for (int file = 1; file <= file_count; ++file) {
        const auto id = std::to_string(file);
        add("read" + id,
            [file, words](const Inputs&) -> Output { return generate_log(file, words); }, {});
        add("parse" + id,
            [](const Inputs& in) -> Output {
                return split_words(std::any_cast<const std::string&>(*in[0]));
            },
            {"read" + id});
        add("count" + id,
            [](const Inputs& in) -> Output {
                return count_words(std::any_cast<const Words&>(*in[0]));
            },
            {"parse" + id});
        all_counts.push_back("count" + id);
    }

    // The branches join here.
    add(
        "merge", [](const Inputs& in) -> Output { return merge_counts(in); }, all_counts);
    add("top10",
        [](const Inputs& in) -> Output {
            return top_ten(std::any_cast<const WordCounts&>(*in[0]));
        },
        {"merge"});
    add("write_report",
        [](const Inputs& in) -> Output {
            return format_report(std::any_cast<const Ranking&>(*in[0]));
        },
        {"top10"});

    // The country branch. If load_geo fails, its two dependents must be skipped.
    add("load_geo",
        [geo_fails, words](const Inputs&) -> Output {
            const auto data =
                generate_log(99, words / 2, geo_fails ? log_vocabulary : geo_vocabulary);
            if (data.find("country") == std::string::npos) {
                throw std::runtime_error("no country data found");
            }
            return data;
        },
        {});
    add("country_stats",
        [](const Inputs& in) -> Output {
            return count_words(split_words(std::any_cast<const std::string&>(*in[1])));
        },
        {"merge", "load_geo"});
    add("country_map",
        [](const Inputs& in) -> Output {
            return format_report(top_ten(std::any_cast<const WordCounts&>(*in[0])));
        },
        {"country_stats"});

    return graph;
}

// CPU work for the benchmark shapes. The result depends on every input, so a task that received
// the wrong inputs would be noticed when the parallel result is compared with the sequential one.
TaskFunction busy_task(bool fails = false) {
    return [fails](const Inputs& inputs) -> Output {
        std::uint64_t value = inputs.size() + 1;
        for (const auto& input : inputs) {
            value = value * 31 + std::any_cast<std::uint64_t>(*input);
        }
        for (int i = 0; i < 10'000'000; ++i) {
            value ^= value << 13;
            value ^= value >> 7;
            value ^= value << 17;
        }
        if (fails) {
            throw std::runtime_error("simulated failure");
        }
        return value;
    };
}

// The shapes of the benchmarks, small enough to draw: the benchmarks use 1000 nodes.
Graph build_chain(bool fails) {
    Graph graph;
    for (int i = 1; i <= 10; ++i) {
        std::vector<std::string> previous;
        if (i > 1) {
            previous.push_back("step" + std::to_string(i - 1));
        }
        graph.add("step" + std::to_string(i), busy_task(fails && i == 5), previous);
    }
    return graph;
}

Graph build_fan_out(bool fails) {
    Graph graph;
    graph.add("source", busy_task());
    for (int i = 1; i <= 16; ++i) {
        graph.add("task" + std::to_string(i), busy_task(fails && i == 5), {"source"});
    }
    return graph;
}

Graph build_diamond(bool fails) {
    Graph graph;
    graph.add("source", busy_task());
    std::vector<std::string> middle;
    for (int i = 1; i <= 12; ++i) {
        middle.push_back("task" + std::to_string(i));
        graph.add(middle.back(), busy_task(fails && i == 5), {"source"});
    }
    graph.add("sink", busy_task(), middle);
    return graph;
}

// clean -> train -> evaluate -> tune -> clean is a cycle, so validate() must reject this graph.
Graph build_cycle() {
    Graph graph;
    graph.add("load", busy_task());
    graph.add("clean", busy_task(), {"load", "tune"});
    graph.add("train", busy_task(), {"clean"});
    graph.add("evaluate", busy_task(), {"train"});
    graph.add("tune", busy_task(), {"evaluate"});
    graph.add("report", busy_task(), {"evaluate"});
    return graph;
}

// ---------------------------------------------------------------------------
// 3. Analysis of the run, from the executor's event log.
// ---------------------------------------------------------------------------

// What happened to one task. Times are milliseconds since the start of the run.
struct TaskInfo {
    NodeState state = NodeState::Pending;
    std::string error;
    int worker = 0;  // 1, 2, ... in order of first appearance. 0: never ran, or not recorded.
    double start = 0;
    double end = 0;

    double duration() const { return end - start; }
};

bool is_finished(NodeState state) {
    return state == NodeState::Succeeded || state == NodeState::Failed;
}

std::vector<TaskInfo> analyse(const Result& result, const std::vector<Event>& events) {
    std::vector<TaskInfo> tasks(result.nodes.size());
    std::map<std::thread::id, int> worker_numbers;
    for (const auto& event : events) {
        auto& task = tasks[event.work.node];
        const double time = to_ms(event.time - events.front().time);
        if (event.state == NodeState::Running && event.worker_id) {
            // emplace keeps the existing number if this worker was seen before.
            const int next_number = static_cast<int>(worker_numbers.size()) + 1;
            task.worker = worker_numbers.emplace(*event.worker_id, next_number).first->second;
            task.start = time;
        } else if (is_finished(event.state)) {
            task.end = time;
        }
    }
    for (NodeId node = 0; node < tasks.size(); ++node) {
        tasks[node].state = result.nodes[node].state;
        if (result.nodes[node].error) {
            try {
                std::rethrow_exception(result.nodes[node].error);
            } catch (const std::exception& error) {
                tasks[node].error = error.what();
            } catch (...) {
                tasks[node].error = "unknown error";
            }
        }
    }
    return tasks;
}

// The executor never stops a run because of its event log: if it cannot store an event, it drops
// it. A log is therefore compared with the Result before anything is concluded from it.
enum class Trace {
    Complete,    // Every task has exactly the events that its final state requires.
    Incomplete,  // Some events are missing. The others are in the expected order.
    Wrong        // A task has an event that it should not have, or in the wrong order.
};

Trace check_trace(const Result& result, const std::vector<Event>& events) {
    std::vector<std::vector<NodeState>> recorded(result.nodes.size());
    for (const auto& event : events) {
        recorded[event.work.node].push_back(event.state);
    }
    Trace trace = Trace::Complete;
    for (NodeId node = 0; node < result.nodes.size(); ++node) {
        const NodeState final_state = result.nodes[node].state;
        std::vector<NodeState> expected{final_state};  // A skipped task has only this event.
        if (is_finished(final_state)) {
            expected = {NodeState::Ready, NodeState::Running, final_state};
        }
        // Every recorded event must be found in the expected ones, in the same order.
        auto next = expected.begin();
        for (NodeState state : recorded[node]) {
            next = std::find(next, expected.end(), state);
            if (next == expected.end()) {
                return Trace::Wrong;
            }
            ++next;
        }
        if (recorded[node].size() < expected.size()) {
            trace = Trace::Incomplete;
        }
    }
    return trace;
}

// Only meaningful for a complete trace.
// The event log is in the order in which things happened, because the executor records every
// event under its mutex. Reading it once from top to bottom is therefore enough.
bool parents_finished_first(const Graph& graph, const std::vector<Event>& events) {
    std::vector<bool> succeeded(graph.nodes().size());
    for (const auto& event : events) {
        if (event.state == NodeState::Ready || event.state == NodeState::Running) {
            for (NodeId parent : graph.nodes()[event.work.node].predecessors) {
                if (!succeeded[parent]) {
                    return false;
                }
            }
        } else if (event.state == NodeState::Succeeded) {
            succeeded[event.work.node] = true;
        }
    }
    return true;
}

// The slowest chain of dependent tasks. No number of workers can make the run shorter than this.
std::vector<NodeId> critical_path(const Graph& graph, const std::vector<TaskInfo>& tasks) {
    const auto count = graph.nodes().size();
    std::vector<double> length(count);                 // Longest chain ending at each node.
    std::vector<NodeId> slowest_parent(count, count);  // count means "no parent".
    NodeId last = 0;
    // In topological order, the parents of a node are always computed before the node.
    for (NodeId node : graph.topological_order()) {
        for (NodeId parent : graph.nodes()[node].predecessors) {
            if (slowest_parent[node] == count || length[parent] > length[slowest_parent[node]]) {
                slowest_parent[node] = parent;
            }
        }
        length[node] = tasks[node].duration();
        if (slowest_parent[node] != count) {
            length[node] += length[slowest_parent[node]];
        }
        // Skipped tasks did not run, so the path must not end with one.
        if (is_finished(tasks[node].state) && length[node] >= length[last]) {
            last = node;
        }
    }
    std::vector<NodeId> path;
    for (NodeId node = last; node != count; node = slowest_parent[node]) {
        path.push_back(node);
    }
    std::reverse(path.begin(), path.end());
    return path;
}

// Only the tasks at the end of a graph keep their output. In every scenario that is a text or a
// number.
bool same_output(const OutputHandle& a, const OutputHandle& b) {
    if (!a || !b) {
        return !a && !b;
    }
    if (const auto* text = std::any_cast<std::string>(a.get())) {
        const auto* other = std::any_cast<std::string>(b.get());
        return other && *text == *other;
    }
    const auto* number = std::any_cast<std::uint64_t>(a.get());
    const auto* other = std::any_cast<std::uint64_t>(b.get());
    return number && other && *number == *other;
}

// Both runs must agree on the state of every task and on every final output.
bool same_results(const Result& a, const Result& b) {
    if (a.nodes.size() != b.nodes.size()) {
        return false;
    }
    for (NodeId node = 0; node < a.nodes.size(); ++node) {
        if (a.nodes[node].state != b.nodes[node].state ||
            !same_output(a.nodes[node].output, b.nodes[node].output)) {
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// 4. Terminal output.
// ---------------------------------------------------------------------------

const char* name_of(NodeState state) {
    switch (state) {
        case NodeState::Succeeded:
            return "Succeeded";
        case NodeState::Failed:
            return "Failed";
        case NodeState::Skipped:
            return "Skipped";
        default:
            return "Unfinished";  // Impossible after a complete run.
    }
}

void print_title(const std::string& title) {
    std::cout << "\n=== " << title << " ===\n";
}

// Prints "a -> b -> c" on lines of at most 90 characters.
void print_chain(const Graph& graph, const std::vector<NodeId>& chain) {
    std::string line = " ";
    for (std::size_t i = 0; i < chain.size(); ++i) {
        const auto item = (i == 0 ? " " : " -> ") + graph.nodes()[chain[i]].name;
        if (line.size() + item.size() > 90) {
            std::cout << line << '\n';
            line = " ";
        }
        line += item;
    }
    std::cout << line << '\n';
}

// Prints "task <- its dependencies", three tasks per line.
void print_graph(const Graph& graph) {
    int on_this_line = 0;
    for (const auto& node : graph.nodes()) {
        auto text = node.name;
        for (std::size_t i = 0; i < node.predecessors.size(); ++i) {
            text += (i == 0 ? " <- " : ", ") + graph.nodes()[node.predecessors[i]].name;
        }
        // A long description gets its own line.
        const bool is_long = text.size() > 24;
        if (on_this_line == 3 || (is_long && on_this_line > 0)) {
            std::cout << '\n';
            on_this_line = 0;
        }
        std::cout << "  " << std::left << std::setw(24) << text;
        on_this_line = is_long ? 3 : on_this_line + 1;
    }
    std::cout << '\n';
}

void print_tasks(const Graph& graph, const std::vector<TaskInfo>& tasks) {
    std::cout << std::left << "  " << std::setw(15) << "task" << std::setw(11) << "state"
              << std::setw(8) << "worker" << std::right << std::setw(9) << "start ms"
              << std::setw(13) << "duration ms" << '\n';
    for (NodeId node = 0; node < tasks.size(); ++node) {
        const auto& task = tasks[node];
        std::cout << std::left << "  " << std::setw(15) << graph.nodes()[node].name << std::setw(11)
                  << name_of(task.state);
        if (task.worker == 0) {
            std::cout << "(never ran)";
        } else {
            std::cout << std::setw(8) << task.worker << std::right << std::setw(9) << task.start
                      << std::setw(13) << task.duration();
        }
        std::cout << (task.error.empty() ? "" : "   error: " + task.error) << '\n';
    }
}

// The tasks one worker ran, in the order it ran them.
std::vector<NodeId> tasks_of_worker(const std::vector<TaskInfo>& tasks, int worker) {
    std::vector<NodeId> nodes;
    for (NodeId node = 0; node < tasks.size(); ++node) {
        if (tasks[node].worker == worker) {
            nodes.push_back(node);
        }
    }
    std::sort(nodes.begin(), nodes.end(),
              [&](NodeId a, NodeId b) { return tasks[a].start < tasks[b].start; });
    return nodes;
}

void print_timeline(const Graph& graph, const std::vector<TaskInfo>& tasks, int workers,
                    double total_ms) {
    constexpr double width = 72;
    for (int worker = 1; worker <= workers; ++worker) {
        std::string row;
        for (NodeId node : tasks_of_worker(tasks, worker)) {
            const auto start = static_cast<std::size_t>(tasks[node].start / total_ms * width);
            const auto end = static_cast<std::size_t>(tasks[node].end / total_ms * width);
            // Dots until the task starts, then its letter. Every task gets at least one letter.
            row.resize(std::max(row.size(), start), '.');
            const char letter =
                tasks[node].state == NodeState::Failed ? 'X' : graph.nodes()[node].name[0];
            row.resize(std::max(row.size() + 1, end), letter);
        }
        row.resize(std::max(row.size(), static_cast<std::size_t>(width)), '.');
        std::cout << "  worker " << std::left << std::setw(3) << worker << '|' << row << "|\n";
    }
    std::cout << "  0 ms to " << total_ms << " ms.  r = read, p = parse, c = count, m = merge, "
              << "t = top10,\n  w = write_report, X = failed task, . = idle\n";
}

// ---------------------------------------------------------------------------
// 5. JSON output, for the web interface.
// ---------------------------------------------------------------------------

struct Sample {
    double ms = 0;
    Result result;
    std::vector<Event> events;  // Empty for a sequential run.
};

// The sequential run gets its own thread, like the workers. On the main thread the same work is
// slower: glibc gives freed memory back to the system there, and asking for it again causes about
// three times as many page faults. That made one worker look faster than no executor at all.
Sample run_sequential(const Graph& graph) {
    Sample sample;
    std::exception_ptr error;
    std::thread thread([&] {
        try {
            const auto start = Clock::now();
            sample.result = execute_sequential(graph);
            sample.ms = to_ms(Clock::now() - start);
        } catch (...) {
            error = std::current_exception();
        }
    });
    thread.join();
    if (error) {
        std::rethrow_exception(error);
    }
    return sample;
}

Sample run_parallel(const Graph& graph, int workers) {
    Sample sample;
    DAGExecutor executor(static_cast<std::size_t>(workers));
    const auto start = Clock::now();
    sample.result = executor.run(graph).result.get();
    sample.ms = to_ms(Clock::now() - start);
    executor.shutdown();
    sample.events = executor.events();
    return sample;
}

// The middle sample. It is a real run, so its events match its time.
const Sample& median(const std::vector<Sample>& samples) {
    std::vector<const Sample*> sorted;
    for (const auto& sample : samples) {
        sorted.push_back(&sample);
    }
    std::sort(sorted.begin(), sorted.end(),
              [](const Sample* a, const Sample* b) { return a->ms < b->ms; });
    return *sorted[sorted.size() / 2];
}

double path_ms(const std::vector<NodeId>& path, const std::vector<TaskInfo>& tasks) {
    double total = 0;
    for (NodeId node : path) {
        total += tasks[node].duration();
    }
    return total;
}

// A JSON string, or null for an empty text.
std::string json_text(const std::string& text) {
    if (text.empty()) {
        return "null";
    }
    std::ostringstream out;
    out << '"';
    for (char c : text) {
        if (c == '"' || c == '\\') {
            out << '\\' << c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(c)
                << std::dec;
        } else {
            out << c;
        }
    }
    out << '"';
    return out.str();
}

// A JSON array, where format(item) gives the JSON of one item.
template <typename Items, typename Format>
std::string json_list(const Items& items, Format format) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(3) << '[';
    bool first = true;
    for (const auto& item : items) {
        out << (first ? "" : ",") << format(item);
        first = false;
    }
    out << ']';
    return out.str();
}

template <typename Number>
std::string json_numbers(const std::vector<Number>& numbers) {
    return json_list(numbers, [](Number number) { return number; });
}

std::string json_samples(const std::vector<Sample>& samples) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(3) << "{\"median_ms\":" << median(samples).ms
        << ",\"samples_ms\":" << json_list(samples, [](const Sample& s) { return s.ms; }) << '}';
    return out.str();
}

const char* json_state(NodeState state) {
    switch (state) {
        case NodeState::Ready:
            return "\"ready\"";
        case NodeState::Running:
            return "\"running\"";
        case NodeState::Succeeded:
            return "\"succeeded\"";
        case NodeState::Failed:
            return "\"failed\"";
        case NodeState::Skipped:
            return "\"skipped\"";
        case NodeState::Cancelled:
            return "\"cancelled\"";
        default:
            return "\"pending\"";
    }
}

// Extracts the names from "Graph contains a cycle: a -> b -> a". Empty for other errors.
std::vector<std::string> cycle_names(const std::string& error) {
    const std::string prefix = "Graph contains a cycle: ", arrow = " -> ";
    std::vector<std::string> names;
    if (error.compare(0, prefix.size(), prefix) != 0) {
        return names;
    }
    std::size_t start = prefix.size();
    for (auto end = error.find(arrow); end != std::string::npos; end = error.find(arrow, start)) {
        names.push_back(error.substr(start, end - start));
        start = end + arrow.size();
    }
    names.push_back(error.substr(start));
    return names;
}

// Edges and topological order. The order is empty if the graph was rejected.
void write_json_graph(std::ostream& out, const Graph& graph) {
    std::vector<std::pair<NodeId, NodeId>> edges;
    for (NodeId node = 0; node < graph.nodes().size(); ++node) {
        for (NodeId parent : graph.nodes()[node].predecessors) {
            edges.emplace_back(parent, node);
        }
    }
    out << "\"edges\":"
        << json_list(edges,
                     [](const auto& edge) {
                         return "[" + std::to_string(edge.first) + "," +
                                std::to_string(edge.second) + "]";
                     })
        << ",\n\"topological_order\":" << json_numbers(graph.topological_order());
}

void write_json_nodes(std::ostream& out, const Graph& graph, const std::vector<TaskInfo>& tasks) {
    out << "\"nodes\":[";
    for (NodeId node = 0; node < tasks.size(); ++node) {
        const auto& task = tasks[node];
        const auto& definition = graph.nodes()[node];
        out << (node == 0 ? "\n" : ",\n") << "{\"id\":" << node
            << ",\"name\":" << json_text(definition.name)
            << ",\"deps\":" << json_numbers(definition.predecessors)
            << ",\"state\":" << json_state(task.state);
        if (task.worker == 0) {
            out << ",\"worker\":null,\"start_ms\":null,\"duration_ms\":null";
        } else {
            out << ",\"worker\":" << task.worker << ",\"start_ms\":" << task.start
                << ",\"duration_ms\":" << task.duration();
        }
        out << ",\"error\":" << json_text(task.error) << '}';
    }
    out << "]";
}

void write_json_events(std::ostream& out, const std::vector<Event>& events,
                       const std::vector<TaskInfo>& tasks) {
    out << "\"events\":[";
    for (std::size_t i = 0; i < events.size(); ++i) {
        const auto& event = events[i];
        out << (i == 0 ? "\n" : ",\n") << "{\"t_ms\":" << to_ms(event.time - events.front().time)
            << ",\"node\":" << event.work.node << ",\"state\":" << json_state(event.state)
            << ",\"worker\":";
        const bool on_worker = event.state == NodeState::Running || is_finished(event.state);
        if (on_worker && tasks[event.work.node].worker != 0) {
            out << tasks[event.work.node].worker << '}';
        } else {
            out << "null}";
        }
    }
    out << "]";
}

// Throws std::invalid_argument if there is no such scenario.
Graph build_scenario(const std::string& name, bool fails) {
    if (name == "log") {
        return build_log_pipeline(fails, words_per_file_json);
    }
    if (name == "chain") {
        return build_chain(fails);
    }
    if (name == "fanout") {
        return build_fan_out(fails);
    }
    if (name == "diamond") {
        return build_diamond(fails);
    }
    if (name == "cycle") {
        return build_cycle();
    }
    throw std::invalid_argument("unknown scenario");
}

int run_json(const std::string& scenario, int workers, bool fails) {
    constexpr int rounds = 7;
    Graph graph = build_scenario(scenario, fails);

    std::ostringstream out;
    out << std::fixed << std::setprecision(3) << "{\"scenario\":" << json_text(scenario)
        << ",\"workers\":" << workers << ",\"fail\":" << (fails ? "true" : "false")
        << ",\n\"hardware_threads\":" << std::thread::hardware_concurrency();

    try {
        graph.validate();
    } catch (const std::invalid_argument& error) {
        // A rejected graph is not an error of this program: it is what the page wants to show.
        out << ",\n\"validation\":{\"ok\":false,\"error\":" << json_text(error.what())
            << ",\"cycle\":" << json_list(cycle_names(error.what()), json_text) << "},\n";
        write_json_graph(out, graph);
        out << ",\n";
        write_json_nodes(out, graph, std::vector<TaskInfo>(graph.nodes().size()));
        std::cout << out.str() << "}\n";
        return EXIT_SUCCESS;
    }

    // One warm-up run that is not measured. Then the kinds of run take turns, so that a slow
    // moment of the computer affects all of them and not only one.
    run_sequential(graph);
    std::vector<Sample> sequential, one_worker, parallel;
    for (int round = 0; round < rounds; ++round) {
        sequential.push_back(run_sequential(graph));
        one_worker.push_back(run_parallel(graph, 1));
        if (workers > 1) {
            parallel.push_back(run_parallel(graph, workers));
        }
    }
    if (workers == 1) {
        parallel = one_worker;
    }

    // The page shows the median parallel run.
    const Sample& shown = median(parallel);
    const bool shown_complete = check_trace(shown.result, shown.events) == Trace::Complete;
    auto tasks = analyse(shown.result, shown.events);
    if (!shown_complete) {
        // The start of the run may be missing too, so no time of this trace can be trusted.
        for (auto& task : tasks) {
            task.worker = 0;
            task.start = task.end = 0;
        }
    }
    const auto path = shown_complete ? critical_path(graph, tasks) : std::vector<NodeId>{};

    // The speedup and its limit both start from the sequential time, so they can be compared. The
    // critical path comes from a run with one worker, where the tasks do not slow each other down.
    // It is another run than the one shown, so the limit is an estimate.
    const Sample& alone = median(one_worker);
    const double sequential_ms = median(sequential).ms;
    std::string path_alone_json = "null", limit_json = "null";
    if (check_trace(alone.result, alone.events) == Trace::Complete) {
        const auto tasks_alone = analyse(alone.result, alone.events);
        const double path_alone_ms = path_ms(critical_path(graph, tasks_alone), tasks_alone);
        path_alone_json = std::to_string(path_alone_ms);
        limit_json = std::to_string(sequential_ms / path_alone_ms);
    }

    out << ",\n\"validation\":{\"ok\":true,\"error\":null,\"cycle\":[]},\n";
    write_json_graph(out, graph);
    out << ",\n";
    write_json_nodes(out, graph, tasks);
    out << ",\n";
    write_json_events(out, shown.events, tasks);
    out << ",\n\"trace_complete\":" << (shown_complete ? "true" : "false")
        << ",\n\"critical_path\":{\"nodes\":" << json_numbers(path) << ",\"ms\":";
    if (shown_complete) {
        out << path_ms(path, tasks);
    } else {
        out << "null";
    }
    out << ",\"one_worker_ms\":" << path_alone_json << "}"
        << ",\n\"timing\":{\"runs\":" << rounds << ",\"sequential\":" << json_samples(sequential)
        << ",\"one_worker\":" << json_samples(one_worker)
        << ",\"parallel\":" << json_samples(parallel)
        << ",\"one_worker_speedup\":" << sequential_ms / alone.ms
        << ",\"speedup\":" << sequential_ms / shown.ms << ",\"limit\":" << limit_json << "}";

    // The checks look at every parallel run, not only at the one shown.
    bool in_order = true, same = true, missing = false, wrong = false;
    for (const auto* samples : {&one_worker, &parallel}) {
        for (const auto& sample : *samples) {
            const Trace trace = check_trace(sample.result, sample.events);
            missing = missing || trace == Trace::Incomplete;
            wrong = wrong || trace == Trace::Wrong;
            in_order = in_order && parents_finished_first(graph, sample.events);
            same = same && same_results(sequential.front().result, sample.result);
        }
    }
    const auto boolean = [](bool value) { return value ? "true" : "false"; };
    // null means "cannot be verified": a missing event proves neither success nor failure.
    out << ",\n\"checks\":{\"parents_first\":" << (missing ? "null" : boolean(in_order))
        << ",\"event_sequence\":"
        << (wrong     ? "false"
            : missing ? "null"
                      : "true")
        << ",\"same_result\":" << boolean(same) << "}}\n";
    std::cout << out.str();
    return EXIT_SUCCESS;
}

// ---------------------------------------------------------------------------
// 6. The demo itself.
// ---------------------------------------------------------------------------

// Returns 0 if the argument is not a whole number from 1 to 64.
int parse_workers(const std::string& argument) {
    const bool digits = !argument.empty() && argument.size() <= 2 &&
                        argument.find_first_not_of("0123456789") == std::string::npos;
    const int workers = digits ? std::stoi(argument) : 0;
    return workers <= 64 ? workers : 0;
}

int run_demo(int workers) {
    Graph graph = build_log_pipeline(true, words_per_file);
    // Rejects cycles and unknown dependencies, and computes the topological order.
    graph.validate();
    std::cout << std::fixed << std::setprecision(1);

    print_title("1. Graph: " + std::to_string(graph.nodes().size()) + " tasks");
    print_graph(graph);

    print_title("2. Topological order (parents always before children)");
    print_chain(graph, graph.topological_order());

    // The first run warms up the memory and the CPU and is not measured. Without it, the
    // sequential time would be too high and the speedup would look better than it is.
    execute_sequential(graph);

    auto start = Clock::now();
    const Result sequential = execute_sequential(graph);
    const double sequential_ms = to_ms(Clock::now() - start);

    DAGExecutor executor(static_cast<std::size_t>(workers));
    start = Clock::now();
    RunHandle handle = executor.run(graph);
    const Result parallel = handle.result.get();
    const double parallel_ms = to_ms(Clock::now() - start);

    executor.shutdown();
    const std::vector<Event> events = executor.events();
    const std::vector<TaskInfo> tasks = analyse(parallel, events);
    const bool complete = check_trace(parallel, events) == Trace::Complete;
    const auto unavailable = [] { std::cout << "  Unavailable: the event log is incomplete.\n"; };

    print_title("3. Task states, " + std::to_string(workers) + " worker(s)");
    if (complete) {
        print_tasks(graph, tasks);
    } else {
        for (NodeId node = 0; node < tasks.size(); ++node) {
            std::cout << "  " << std::left << std::setw(15) << graph.nodes()[node].name
                      << name_of(tasks[node].state) << '\n';
        }
        unavailable();
    }

    print_title("4. Timeline: which worker ran which task");
    if (complete) {
        double end_of_run = 0;
        for (const auto& task : tasks) {
            end_of_run = std::max(end_of_run, task.end);
        }
        print_timeline(graph, tasks, workers, end_of_run);
    } else {
        unavailable();
    }

    print_title("5. Critical path (slowest chain of dependent tasks)");
    if (complete) {
        const auto path = critical_path(graph, tasks);
        print_chain(graph, path);
        std::cout << "  " << path_ms(path, tasks)
                  << " ms: no number of workers can finish faster than this.\n";
    } else {
        unavailable();
    }

    print_title("6. Speed");
    std::ostringstream summary;
    summary << std::fixed << std::setprecision(1) << "Sequential: " << sequential_ms
            << " ms. Parallel with " << workers << " worker(s): " << parallel_ms
            << " ms. Speedup: " << std::setprecision(2) << sequential_ms / parallel_ms << "x.";
    std::cout << "  " << summary.str() << '\n';

    print_title("7. Final report (top 10 words)");
    const auto write_report =
        std::find_if(graph.nodes().begin(), graph.nodes().end(),
                     [](const NodeDefinition& node) { return node.name == "write_report"; });
    const auto& report = parallel.nodes[write_report - graph.nodes().begin()].output;
    std::cout << (report ? std::any_cast<const std::string&>(*report) : "  MISSING\n");

    print_title("8. Checks");
    bool all_ok = true;
    const auto check = [&all_ok](const char* text, bool ok) {
        std::cout << "  [" << (ok ? "OK" : "FAILED") << "] " << text << '\n';
        all_ok = all_ok && ok;
    };
    check("Event log: every node started after all its parents finished",
          complete && parents_finished_first(graph, events));
    check("Event log: one start and one end per executed node (none if skipped)", complete);
    check("Parallel result is identical to the sequential result",
          report && same_results(sequential, parallel));

    return all_ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

}  // namespace

int main(int argc, char* argv[]) {
    const std::vector<std::string> arguments(argv + 1, argv + argc);
    try {
        if (arguments.size() == 4 && arguments[0] == "--json") {
            const int workers = parse_workers(arguments[2]);
            if (workers != 0 && (arguments[3] == "0" || arguments[3] == "1")) {
                return run_json(arguments[1], workers, arguments[3] == "1");
            }
        } else if (arguments.size() <= 1) {
            const int workers = arguments.empty() ? 4 : parse_workers(arguments[0]);
            if (workers != 0) {
                return run_demo(workers);
            }
        }
    } catch (const std::exception& error) {
        std::cerr << "Error: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
    std::cerr << "Usage: demo_pipeline [workers, 1 to 64]\n"
                 "       demo_pipeline --json <log|chain|fanout|diamond|cycle> <workers> <0|1>\n";
    return EXIT_FAILURE;
}
