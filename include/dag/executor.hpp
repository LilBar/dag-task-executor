#pragma once
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <unordered_map>

#include "dag/scheduler.hpp"
#include "dag/thread_pool.hpp"

namespace dag {

struct RunHandle {
    RunId id;
    std::future<Result> result;
};

class DAGExecutor {
public:
    explicit DAGExecutor(std::size_t worker_count);
    ~DAGExecutor();

    DAGExecutor(const DAGExecutor&) = delete;
    DAGExecutor& operator=(const DAGExecutor&) = delete;

    // Call public operations without holding the executor mutex.
    RunHandle submit(std::shared_ptr<const Graph> graph);
    bool cancel(RunId run);
    std::vector<Event> events() const;
    // Serialize shutdown with destruction and other shutdown calls.
    void shutdown();

private:
    friend class ThreadPool;

    void worker_loop();
    // Claim finalization under the mutex if all nodes are terminal.
    bool begin_finalization_locked(GraphRun& run);
    // Called by the sole finalizer outside the mutex. Acquires it to detach the run.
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
