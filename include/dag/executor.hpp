#pragma once
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <exception>
#include <optional>

#include "dag/scheduler.hpp"
#include "dag/thread_pool.hpp"

namespace dag {

struct RunHandle {
    RunId id;
    std::future<Result> result;
};

class DAGExecutor {
public:
    // Zero workers is invalid. Disable event collection for memory benchmarks.
    explicit DAGExecutor(std::size_t worker_count, bool record_events = true);
    ~DAGExecutor();

    DAGExecutor(const DAGExecutor&) = delete;
    DAGExecutor& operator=(const DAGExecutor&) = delete;

    // Call public operations without holding the executor mutex.
    // Copy and validate a private graph snapshot before publishing a run.
    RunHandle run(const Graph& graph);
    // Compatibility entry point with the same snapshot and admission rules as run().
    RunHandle submit(std::shared_ptr<const Graph> graph);
    bool cancel(RunId run);
    std::vector<Event> events() const;
    // Close admission, drain accepted runs, then join. Call from outside pool workers.
    // Serialize shutdown with destruction and other shutdown calls.
    void shutdown();

private:
    friend class ThreadPool;

    void worker_loop();
    // Recover an infrastructure-aborted run under the executor mutex.
    // Returns true if this caller claims finalization.
    bool recover_run_locked(
        GraphRun& run,
        std::optional<NodeId> failed_node,
        const std::exception_ptr& error
    ) noexcept;
    // Claim finalization under the mutex if all nodes are terminal.
    bool begin_finalization_locked(GraphRun& run) noexcept;
    // Sole finalizer enters unlocked, fulfills the promise, then locks to retire the run.
    void finish_run(std::shared_ptr<GraphRun> run);

    mutable std::mutex mutex_;
    std::condition_variable work_available_;
    bool stopping_ = false;
    RunId next_run_ = 0;
    std::unordered_map<RunId, std::shared_ptr<GraphRun>> runs_;
    FairQueue ready_;
    EventLogger events_;
    Scheduler scheduler_;
    ThreadPool pool_;
};

}  // namespace dag
