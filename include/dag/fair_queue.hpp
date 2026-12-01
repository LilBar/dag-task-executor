#pragma once
#include <deque>
#include <optional>
#include <unordered_map>

#include "dag/types.hpp"

namespace dag {

class FairQueue {
public:
    // All methods require the executor mutex.
    void push_locked(WorkItem work);
    std::optional<WorkItem> pop_locked();
    void erase_run_locked(RunId run);
    bool empty_locked() const noexcept;

private:
    std::unordered_map<RunId, std::deque<NodeId>> ready_;
    std::deque<RunId> ready_runs_;
};

}  // namespace dag
