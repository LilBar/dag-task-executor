# Scheduler verification

## Run the experiments

From the repository root in Ubuntu or WSL, build and run the deterministic dependency-counter demonstration.

```bash
cmake --preset release
cmake --build --preset release --parallel
./build/release/examples/demo_scheduler_race
```

The model enumerates the six possible interleavings of two workers, each with a read followed by a write. If both read `2` before either writes, both write `1` and the join stays pending. Four interleavings produce that result. Serializing each decrement and its readiness check produces `remaining=0` and exactly one Ready transition.

The scheduler scenarios, fault tests, and two benchmarks live in `integration/` directories while the shared implementations are pending, following the executor test layout. Once Graph and the run components are available on the same branch, link each program against the production library. Register the two test files as separate CTest executables with a 60-second timeout. The fault test replaces allocation functions within its own executable.

```bash
cmake --build --preset release --parallel
g++ -std=c++17 -O3 -DNDEBUG -pthread -Iinclude \
    tests/integration/test_scheduler.cpp build/release/libdag_executor.a \
    -o build/release/test_scheduler
g++ -std=c++17 -O3 -DNDEBUG -pthread -Iinclude \
    tests/integration/test_scheduler_faults.cpp build/release/libdag_executor.a \
    -o build/release/test_scheduler_faults
g++ -std=c++17 -O3 -DNDEBUG -pthread -Iinclude \
    benchmarks/integration/bench_scheduler.cpp build/release/libdag_executor.a \
    -o build/release/bench_scheduler
g++ -std=c++17 -O3 -DNDEBUG -pthread -Iinclude \
    benchmarks/integration/bench_scheduler_enqueue.cpp build/release/libdag_executor.a \
    -o build/release/bench_scheduler_enqueue
./build/release/test_scheduler
./build/release/test_scheduler_faults
./build/release/bench_scheduler
./build/release/bench_scheduler_enqueue
```

Each stress run submits 64 graphs of 128 tasks per worker count. The program expects zero duplicate and missing executions, dependency-order violations, invalid state transitions, and incorrect results. It checks order at Ready and Running events, checks task inputs in declared order, and verifies sink output retention. Elapsed time covers graph construction, submission, execution, and waiting for results. The event and result audit runs afterward.

The enqueue benchmark times `Scheduler::complete_locked()` with the executor mutex already held and logging disabled. A second run contributes 1,000, 4,000, 16,000, or 32,000 queued roots. One successor exercises the single insertion path and four exercise the queue transaction. Graph validation, admission, claiming, and queue checks occur outside the timing window. Each case has five warmups and 101 timed samples and reports the median and 95th percentile in microseconds. The first warmup checks the full pop order and exact queue contents.

## Executor and run component follow-ups

The scheduler prepares release capacity and the failure traversal before changing node state or counters. A fan-out that readies several successors stages insertions in a copy of the existing `FairQueue` and commits the queue with a non-throwing move assignment. A single successor uses the existing strong guarantee for one push. Copying costs time and memory proportional to queued work per batch. Repeated fan-outs into a growing queue can make the cumulative work quadratic.

**Member 3, batch insertion.** Agree on a batch operation for one run under the existing mutex. On success it appends the items in FIFO order. A run already waiting keeps its round-robin position, and a newly ready run is registered once at the tail. On allocation failure the queue must retain its exact contents and order, including unrelated runs. One implementation records the target deque's original size and rolls back appended entries with `pop_back()`. If the run was newly inserted, erase the entry if any append or round-robin registration fails. Exercise both paths with allocation faults. These guarantees let the scheduler replace the copy while retaining publication rollback and leaving counters uncommitted on failure.

**Member 3, executor recovery.** In `cancel()`, reserve up to one release slot per node in the caller-owned vector while the run is still Active and its queue entries are intact. If reservation throws, leave the run Active. After setting Cancelling and removing work, catch a scheduler diagnostic exception while still holding the mutex, claim finalization when `remaining_nodes` is zero, then unlock, notify, and run the finalizer before reporting the exception. A running task may still finish after a cancellation diagnostic error. Test diagnostic faults both with a running task and when cancellation can finalize immediately.

Wrap worker queue pop, claim, and completion in an executor-level exception path. A failed queue pop in the current implementation preserves the front item. A failed claim can leave its popped node Ready. A preparation failure in completion leaves the node Running, so retry completion with the worker's original output or exception. If safe retry is unavailable, fail the accepted run through a coordinated recovery path that removes its queued items, accounts for abandoned work through the Scheduler, and drains tasks already executing. Recovery under allocation failure needs reserved storage or an explicitly defined fallback. When completion throws with the node already terminal, its state changes, counters, and successor enqueues are committed. Keep those changes, notify workers, and check finalization. Preserve the first worker-side infrastructure error and surface it through the run future at finalization. Hold the exception, input and output handles, detached handles, and owning run reference through unlock in each path. Verify that the fault settles the affected future once and unrelated runs can still finish.

**Member 4.** Under the current throwing append contract, a failed `EventLogger::record_locked()` should leave existing events readable and invoke no user callbacks. The scheduler defers the first exception during completion or cancellation until the full operation commits. Claims report an event failure before changing Ready to Running. PR #4 proposes best-effort logging as an alternative. If that policy is adopted, handle allocation failure inside `EventLogger`, record a loss flag or count without allocating, and agree on how callers can observe gaps in the event history. Match the regression tests to the agreed policy. The executor's recovery path is still needed for other scheduler exceptions.

Coordinate the executor's per-run infrastructure error storage if it belongs in `GraphRun`. `OutputStore` access for valid slots needs to be allocation-free. `put_locked()` should validate before writing, and `take_locked()` should move the stored reference out and return an empty handle for an empty slot. These guarantees also cover rollback of a published value after a queue allocation failure.

## Observed results

GCC 15.2.0 under Ubuntu in WSL built the Debug, Release, and ThreadSanitizer presets. The registered FairQueue test passed in each preset. The renamed demonstration reproduced four lost-update interleavings out of six and one Ready transition with serialized completion.

All 12 scheduler scenarios and 9 fault scenarios passed in Debug, Release, ThreadSanitizer, and the AddressSanitizer and UndefinedBehaviorSanitizer build with leak detection enabled. The scheduler tests and enqueue benchmark used the production FairQueue from the branch. The 14 executor scenarios and worker stress run also used the branch's production executor and thread pool. These runs linked temporary test-only substitutes for Graph, GraphRun, OutputStore, and EventLogger. The substitutes are excluded from the source changes. All 10 FairQueue scenarios passed using the production queue alone in all four configurations.

Each cell below is one run of 8,192 tasks. Across 131,072 tasks there were zero duplicate or missing executions, dependency-order violations, invalid transitions, and result violations. The sanitizer runs reported zero diagnostics.

| Workers | Debug ms | Release ms | ThreadSanitizer ms | AddressSanitizer and UndefinedBehaviorSanitizer ms |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 54.10 | 13.67 | 158.62 | 136.31 |
| 2 | 73.25 | 14.86 | 205.68 | 134.42 |
| 4 | 74.68 | 22.21 | 208.34 | 125.07 |
| 8 | 76.71 | 35.96 | 216.05 | 154.27 |

Release enqueue results in microseconds per completion follow. This workload runs with logging disabled and records the cost of completing a producer whose successors join an unrelated run's backlog.

| Queued tasks | One successor median | One successor p95 | Four successors median | Four successors p95 |
| ---: | ---: | ---: | ---: | ---: |
| 1,000 | 0.208 | 1.325 | 1.587 | 3.075 |
| 4,000 | 0.404 | 1.888 | 4.885 | 7.921 |
| 16,000 | 1.266 | 2.501 | 19.077 | 25.844 |
| 32,000 | 1.629 | 2.525 | 53.257 | 77.679 |

### PR #4 follow-up

The follow-up used the production Graph from `89e479a` in a temporary build with the branch's Scheduler, FairQueue, executor, and thread pool. Only GraphRun, OutputStore, and EventLogger used temporary substitutes. The scheduler suite passed 12 scenarios and the fault suite passed 10, including cancellation with and without a running task, in Debug, Release, ThreadSanitizer, and AddressSanitizer with undefined-behavior and leak checks. The executor suite and worker stress run passed in those four configurations.

Member 1's parallel comparison passed 2,000 randomized DAGs each in Debug, Release, and AddressSanitizer. Under ThreadSanitizer, it reported a race between reading a task exception message and destroying `std::runtime_error`. A separate program using only standard-library `std::exception_ptr` ownership and transfer through a future reproduced the same report under GCC 15.2.0. The randomized ThreadSanitizer run remains unverified past that report.

Bounded fault probes against the current executor confirmed that an injected logging allocation failure reaches `std::terminate` on both completion paths. When cancelling a run with zero running tasks, the corresponding fault left the future and shutdown pending even after the unrelated running task completed. The scheduler regression verifies the cancellation state and counts needed for the executor's finalization check after the diagnostic exception.

Full production integration awaits the production Graph merge, GraphRun, OutputStore, EventLogger, and the executor recovery changes above. The sink-only output retention policy remains pending professor approval.
