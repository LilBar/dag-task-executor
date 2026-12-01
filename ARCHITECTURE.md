# Step 0 — Shared architecture

| Owner | Interfaces in include/dag | Source directory |
| --- | --- | --- |
| Member 1 | graph.hpp | src/graph |
| Member 2 | scheduler.hpp | src/scheduler |
| Member 3 | executor.hpp, thread_pool.hpp, fair_queue.hpp | src/executor |
| Member 4 | graph_run.hpp, result.hpp, output_store.hpp, event_logger.hpp | src/run |

All components share types.hpp. Node IDs are zero-based indices within a
graph. Run IDs are assigned by the executor and scoped to that executor.
Graph stores the validated task definitions and edges. A GraphRun holds a
shared reference to the graph and owns its dependency counters, node states,
outputs, and completion promise. The same graph can be submitted more than
once. Callables used concurrently must synchronize any shared captured state.

## Run lifecycle

1. DAGExecutor creates a GraphRun, obtains its future once, and publishes the
   run. Scheduler initializes dependencies and enqueues ready nodes.
2. A worker pops a WorkItem from FairQueue and asks Scheduler to claim it.
   Only a successful Ready-to-Running transition permits task invocation.
   Claiming gathers predecessor outputs in the order declared in the graph.
3. The worker unlocks, invokes the task, and captures its output or exception.
   It then locks again to report completion. Scheduler updates node states,
   logs transitions, and enqueues eligible children. A task exception marks
   that node Failed. Dependent nodes that cannot run become Skipped.
4. Cancellation is requested through DAGExecutor. Scheduler marks eligible
   Pending and Ready nodes Cancelled. Running tasks finish normally.
5. When every node is terminal, exactly one caller claims finalization.
   Finalization detaches the run from the executor under the mutex and
   fulfills its future after unlocking. The result is indexed by NodeId.

## Synchronization contract

DAGExecutor owns one mutex and one condition variable. The mutex protects
the run registry, shutdown flag, ready queues, event log, and mutable run
fields after publication. Methods ending in _locked require the caller to
hold this mutex. Scheduler and FairQueue share it through their callers.
Public executor methods are entered unlocked. Workers wait with a predicate
covering ready work and the shutdown condition. The executor is responsible
for notifying workers after changes to that predicate.

Task invocation, copying or destroying user-owned payloads, joining workers,
and fulfilling futures happen outside the mutex. While locked, move or copy
output handles only. Move any handle or run reference that may own the last
reference into a local and release it after unlocking. A finalizer claims
ownership under the mutex before touching the promise outside it.

## Decisions to settle during implementation

- Output retention. The first implementation can hold outputs until the
  run finishes. Decide which outputs the final Result should retain and
  whether to allow early release after the last consumer claims its inputs.
  If early release is added, skipped and cancelled consumers must also count
  toward release. Each worker holds shared handles for the duration of its
  call. A null handle in Result represents an output that was not retained.
- Shutdown policy. Agree whether shutdown drains active runs or cancels
  pending work, and how submission after shutdown is reported.
- Event retention. Agree whether the executor keeps its full event history
  or caps it. Expose snapshots through DAGExecutor::events().
