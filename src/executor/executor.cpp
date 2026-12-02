#include "dag/executor.hpp"

// TODO(Member 3): Snapshot and validate before admission, run workers and drain on shutdown.
// TODO(Member 4): Route cancellation through Scheduler and publish each result exactly once,
// including empty runs. Keep owning handles alive until after unlocking.
