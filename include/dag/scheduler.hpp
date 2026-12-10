#pragma once
#include <optional>
#include <thread>
#include <vector>

#include "dag/event_logger.hpp"
#include "dag/fair_queue.hpp"
#include "dag/graph_run.hpp"

namespace dag {

class Scheduler {
public:
    Scheduler(FairQueue& ready, EventLogger& events);

    // All methods require the executor mutex. The caller notifies waiting workers.
    // Start once on a fresh Active run with a validated graph and empty output slots.
    // If admission throws, the caller removes this run and any of its queued work.
    void start_locked(GraphRun& run);
    // Claim Ready -> Running and acquire predecessor outputs in graph order.
    // A stale or cancelled item yields no inputs and must not be executed.
    std::optional<Inputs> claim_locked(GraphRun& run, NodeId node);
    // Claim and cancellation serialize on the same mutex. Each terminal transition
    // accounts for this node and all of its predecessor edges exactly once.
    // Both operations append detached outputs to caller-owned storage that outlives the lock.
    void complete_locked(GraphRun& run, NodeId node, const OutputHandle& output,
                         const std::exception_ptr& error,
                         std::vector<OutputHandle>& release_after_unlock);
    // The caller must set Cancelling and remove the run's queued work first.
    // A diagnostic exception from completion or cancellation is reported after bookkeeping.
    void cancel_pending_locked(GraphRun& run, std::vector<OutputHandle>& release_after_unlock);
    // The caller finalizes a run when remaining_nodes reaches zero.
private:
    void finish_node_locked(GraphRun& run, NodeId node, NodeState state,
                            std::vector<OutputHandle>& release_after_unlock);
    void record_locked(const Event& event, std::exception_ptr& diagnostic_error);

    FairQueue& ready_;
    EventLogger& events_;
};

}  // namespace dag
