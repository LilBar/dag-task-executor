#include "dag/event_logger.hpp"

#include <utility>

namespace dag {

EventLogger::EventLogger(bool enabled) : enabled_(enabled) {}

// Caller holds the executor mutex.
// When disabled, nothing is stored and incomplete_ stays false.
// If recording fails (for example allocation failure), drop the event and mark incomplete_.
void EventLogger::record_locked(Event event) noexcept {
    if (!enabled_) {
        return;
    }
    try {
        events_.push_back(std::move(event));
    } catch (...) {
        incomplete_ = true;
    }
}

// Allocation-free marker for emergency diagnostics or late completions in aborted runs.
// Only sets incomplete_ when logging is enabled.
void EventLogger::mark_incomplete_locked() noexcept {
    if (enabled_) {
        incomplete_ = true;
    }
}

bool EventLogger::incomplete_locked() const noexcept {
    return incomplete_;
}

// Returns an owned copy, safe to read after unlocking.
std::vector<Event> EventLogger::snapshot_locked() const {
    return events_;
}

}  // namespace dag
