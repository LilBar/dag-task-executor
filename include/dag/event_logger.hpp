#pragma once
#include <chrono>
#include <vector>

#include "dag/types.hpp"

namespace dag {

struct Event {
    WorkItem work;
    NodeState state;
    std::chrono::steady_clock::time_point time;
};

class EventLogger {
public:
    // Both methods require the executor mutex. Returned events are an owned snapshot.
    void record_locked(Event event);
    std::vector<Event> snapshot_locked() const;

private:
    std::vector<Event> events_;
};

}  // namespace dag
