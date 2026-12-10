#pragma once
#include <deque>
#include <optional>
#include <unordered_map>
#include <vector>
#include <list>

#include "dag/types.hpp"

namespace dag {

class FairQueue {
public:
    // All methods require the executor mutex.
    void push_locked(WorkItem work);

    // Append a batch of ready nodes belonging to one run.
    // Preserve FIFO and round-robin ordering.
    // Strong exception guarantee: on failure, the logical
    // contents and ordering of the queue remain unchanged.
    void push_batch_locked(
        RunId run,
        const std::vector<NodeId>& nodes
    );

    // Allocation-free and non-throwing operations.
    std::optional<WorkItem> pop_locked() noexcept;
    void erase_run_locked(RunId run) noexcept;
    bool empty_locked() const noexcept;

private:
    std::unordered_map<RunId, std::deque<NodeId>> ready_;
    std::list<RunId> ready_runs_;
};

}  // namespace dag
