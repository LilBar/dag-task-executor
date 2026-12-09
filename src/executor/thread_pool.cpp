
#include "dag/thread_pool.hpp"
#include "dag/executor.hpp"

#include <stdexcept>

namespace dag {

ThreadPool::ThreadPool(DAGExecutor& executor)
    : executor_(executor) {
}

ThreadPool::~ThreadPool() {
    join();
}

void ThreadPool::start(std::size_t worker_count) {
    if (worker_count == 0) {
        throw std::invalid_argument(
            "ThreadPool requires at least one worker"
        );
    }

    if (!workers_.empty()) {
        throw std::logic_error(
            "ThreadPool has already been started"
        );
    }

    // Allocate storage before creating worker threads.
    workers_.reserve(worker_count);

    try {
        for (std::size_t i = 0; i < worker_count; ++i) {
            workers_.emplace_back([this]() {
                executor_.worker_loop();
            });
        }
    } catch (...) {
        // Stop any workers that were successfully created.
        {
            std::lock_guard<std::mutex> lock(executor_.mutex_);
            executor_.stopping_ = true;
        }

        executor_.work_available_.notify_all();

        // Never join while holding the executor mutex.
        join();

        // Preserve the original startup exception.
        throw;
    }
}

void ThreadPool::join() {
    for (auto& worker : workers_) {
        if (worker.joinable()) {
            worker.join();
        }
    }

    workers_.clear();
}

}  // namespace dag
