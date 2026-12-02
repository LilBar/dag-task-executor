# Step 0 — Shared architecture

| Owner | Interfaces in include/dag | Source directory |
| --- | --- | --- |
| Member 1 | graph.hpp | src/graph |
| Member 2 | scheduler.hpp | src/scheduler |
| Member 3 | executor.hpp, thread_pool.hpp, fair_queue.hpp | src/executor |
| Member 4 | graph_run.hpp, result.hpp, output_store.hpp, event_logger.hpp | src/run |

## Graph construction and submission

`graph.add(name, function, dependsOn)` returns a stable numeric NodeId. Names
are unique. Dependency order defines task input order. A forward reference
reserves an ID and a named slot until the task is defined. The bulk constructor
uses vector indices as IDs. For legacy unnamed bulk nodes, use their numeric
IDs as diagnostic names. Reject name collisions, empty functions, duplicate
edges, invalid IDs and unresolved references. Any addition invalidates the
derived successor lists and topological order.

`graph.validate()` checks the definitions and builds those derived lists.
A cycle raises `std::invalid_argument` with the actual cycle path, for example
`load -> parse -> load`. Callers serialize edits to the graph with validation
and copying. The sequential executor also works from a validated definition.

`executor.run(graph)` copies the definition and validates that copy outside
the executor mutex. Each accepted GraphRun owns a private, const snapshot and
fresh counters, outputs and promise. Later edits to the caller's graph affect
only future submissions. Tasks that share mutable captured objects must
synchronize access themselves. The compatibility entry point `submit(ptr)`
rejects null with `std::invalid_argument` and follows the same snapshot rules.
Invalid graphs fail synchronously before a run is published.

## Scheduling and terminal transitions

DAGExecutor owns the single mutex and condition variable. After publication,
the mutex protects the run registry, lifecycle flags, ready queues, mutable
run state and event log. Every `_locked` method requires the caller to hold
this mutex. Public executor methods are entered unlocked.

1. Under the mutex, the executor checks admission, assigns an executor-local
   RunId and registers the run with its future obtained once. Scheduler
   initializes dependency and direct-consumer counts and enqueues ready nodes.
2. A worker pops a WorkItem and claims Ready → Running under the same mutex
   used by cancellation. Only the winning claim invokes the task. The worker
   keeps the snapshot and input handles alive, unlocks, then calls user code.
3. A worker reports success or failure under the mutex. Cancellation affects
   Pending and Ready nodes. Running tasks finish normally. Failure skips
   dependents that cannot run. Scheduler owns **all** terminal transitions,
   including those requested by cancellation.
4. Only the first transition into Succeeded, Failed, Skipped or Cancelled
   records the outcome, decrements remaining_nodes and decrements each
   predecessor's remaining_consumers. Stale queue entries and repeated
   cancellation have no bookkeeping effects.
5. When remaining_nodes reaches zero, one caller changes Active or Cancelling
   to Finalizing under the mutex. All other callers leave finalization to it.
   The finalizer owns the frozen run, assembles Result and fulfills the promise
   once outside the mutex. It then marks Finished and removes the run under
   the mutex, notifies waiters, and releases its owning reference after unlock.
   An empty graph uses this same path during run() and returns a ready future.

## Output lifetime and results

**Pending professor approval.** The specification requires results for every
node. Keep terminal state and any error for every NodeId. The proposed memory
policy keeps successful sink outputs in Result and releases the store's
reference to intermediate outputs when their last direct consumer is terminal.
A sink is identified by the graph's empty successor list. A zero remaining
count alone cannot distinguish a sink from an exhausted intermediate.
If the specification requires every successful value to be retrievable, retain
those handles in Result and revisit the memory benchmark expectations.

Check eligibility both when a consumer becomes terminal and when its producer
publishes. A non-sink can finish after all its consumers have been cancelled
or skipped. In that case the worker keeps its new output locally for release
after unlocking, without inserting it into the store.

Completion and cancellation receive a caller-owned vector of handles.
Before detaching a stored handle, ensure space in that vector (for example,
append an empty slot first), then move the handle into it. Its lifetime must
span the lock scope, including exception unwinding. The store only accepts
a publication into an empty slot. Workers also keep their input handles,
output, exception and owning run reference alive through unlock. User functions,
user-defined destructors (including callable captures and exception objects),
promise fulfillment and thread joins all run outside the executor mutex.

## Executor lifetime and diagnostics

- Reject zero workers with std::invalid_argument before starting threads. If
  creation fails partway, set the stop flag under the mutex, notify all, join
  every started thread outside the mutex, then rethrow the startup exception.
- Shutdown closes admission under the mutex. A racing run is either accepted
  and drained or rejected with std::runtime_error. Workers continue serving
  accepted runs until every future has been fulfilled and the registry is
  empty. Their wait predicate is ready work or (stopping and no active runs).
  Notify on new work, shutdown and retirement of the last run. Join outside
  the mutex. Sequential shutdown calls are idempotent. The owner serializes
  shutdown and destruction and performs both outside pool workers.
- Events use steady_clock timestamps. Record the worker's thread ID for
  worker-originated transitions and leave it empty for caller-originated ones.
  Logging retains events for the executor lifetime when enabled. For memory
  benchmarks construct a fresh DAGExecutor(worker_count, false) so event
  history allocates no entries during the measurement.
