#pragma once
#include <chrono>
#include <optional>
#include <thread>
#include <vector>

#include "dag/types.hpp"

namespace dag {

struct Event {
    WorkItem work;
    NodeState state;
    std::chrono::steady_clock::time_point time;
    std::optional<std::thread::id> worker_id = std::nullopt;
};

class EventLogger {
public:
    // When disabled, record_locked stores no events (memory benchmark mode).
    explicit EventLogger(bool enabled = true);
    // Both record and snapshot require the executor mutex. Returned events are an owned snapshot.
    void record_locked(Event event) noexcept;
    void mark_incomplete_locked() noexcept;
    bool incomplete_locked() const noexcept;
    std::vector<Event> snapshot_locked() const;

private:
    const bool enabled_;
    bool incomplete_ = false;
    std::vector<Event> events_;
};

}  // namespace dag
