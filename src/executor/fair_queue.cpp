
#include "dag/fair_queue.hpp"

#include <algorithm>

namespace dag {

void FairQueue::push_locked(WorkItem work) {
    auto [it, inserted] = ready_.try_emplace(work.run);

    if (!inserted) {
        // The run is already waiting for its turn.
        it->second.push_back(work.node);
        return;
    }

    // Register a newly ready run.
    try {
        it->second.push_back(work.node);
        ready_runs_.push_back(work.run);
    } catch (...) {
        ready_.erase(it);
        throw;
    }
}

std::optional<WorkItem> FairQueue::pop_locked() {
    if (ready_runs_.empty()) {
        return std::nullopt;
    }

    const RunId run = ready_runs_.front();
    auto it = ready_.find(run);
    auto& nodes = it->second;

    const NodeId node = nodes.front();

    if (nodes.size() > 1) {
        // Give other ready runs a chance before this run.
        ready_runs_.push_back(run);
        ready_runs_.pop_front();
        nodes.pop_front();
    } else {
        // This run has no more ready tasks.
        ready_runs_.pop_front();
        ready_.erase(it);
    }

    return WorkItem{run, node};
}

void FairQueue::erase_run_locked(RunId run) {
    ready_.erase(run);

    ready_runs_.erase(
        std::remove(
            ready_runs_.begin(),
            ready_runs_.end(),
            run
        ),
        ready_runs_.end()
    );
}

bool FairQueue::empty_locked() const noexcept {
    return ready_runs_.empty();
}

}  // namespace dag
