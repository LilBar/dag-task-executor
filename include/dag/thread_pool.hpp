#pragma once
#include <cstddef>
#include <thread>
#include <vector>

namespace dag {

class DAGExecutor;

class ThreadPool {
public:
    explicit ThreadPool(DAGExecutor& executor);
    ~ThreadPool();

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    // Lifecycle calls are serialized by the owner and made outside the executor mutex.
    void start(std::size_t worker_count);
    void join();

private:
    DAGExecutor& executor_;
    std::vector<std::thread> workers_;
};

}  // namespace dag
