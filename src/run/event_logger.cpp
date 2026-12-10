#include "dag/event_logger.hpp"

#include <utility>

namespace dag {

EventLogger::EventLogger(bool enabled) : enabled_(enabled) {}

// Caller holds the executor mutex. When disabled, nothing is stored.
void EventLogger::record_locked(Event event) {
    if (!enabled_) {
        return;
    }
    events_.push_back(std::move(event));
}

// Returns an owned copy, safe to read after unlocking.
std::vector<Event> EventLogger::snapshot_locked() const {
    return events_;
}

}  // namespace dag