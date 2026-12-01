#pragma once
#include <optional>

#include "dag/event_logger.hpp"
#include "dag/fair_queue.hpp"
#include "dag/graph_run.hpp"

namespace dag {

class Scheduler {
public:
    Scheduler(FairQueue& ready, EventLogger& events);

    // All methods require the executor mutex. The caller notifies waiting workers.
    void start_locked(GraphRun& run);
    // Claim Ready -> Running and acquire predecessor outputs in graph order.
    // A stale or cancelled item yields no inputs and must not be executed.
    std::optional<Inputs> claim_locked(GraphRun& run, NodeId node);
    // Supply an output on success or an exception on failure.
    void complete_locked(GraphRun& run, NodeId node, const OutputHandle& output,
                         const std::exception_ptr& error);
    void cancel_pending_locked(GraphRun& run);
    // The caller finalizes a run when remaining_nodes reaches zero.
private:
    FairQueue& ready_;
    EventLogger& events_;
};

}  // namespace dag
