#pragma once
#include <exception>
#include <optional>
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
    // Detached outputs go to caller-owned storage that outlives the lock.
    // After an infrastructure abort, running tasks finish without publishing or detaching outputs.
    void complete_locked(GraphRun& run, NodeId node, const OutputHandle& output,
                         const std::exception_ptr& error,
                         std::vector<OutputHandle>& release_after_unlock);
    // For ordinary cancellation, the caller sets Cancelling and removes queued work first.
    void cancel_pending_locked(GraphRun& run, std::vector<OutputHandle>& release_after_unlock);
    // Pass the captured infrastructure exception and the worker's popped or running node,
    // or nullopt if no worker node is being abandoned. Other running workers still own theirs.
    void abort_run_locked(GraphRun& run, std::optional<NodeId> failed_node,
                          const std::exception_ptr& error) noexcept;
    // The caller finalizes a run when remaining_nodes reaches zero.
private:
    // Normal completion supplies pre-reserved slots. Null retains all outputs during recovery.
    void finish_node_locked(GraphRun& run, NodeId node, NodeState state,
                            std::vector<OutputHandle>* release_after_unlock) noexcept;

    FairQueue& ready_;
    EventLogger& events_;
};

}  // namespace dag
