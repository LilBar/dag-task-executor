# Scheduler verification

## Run the experiments

From the repository root in Ubuntu or WSL, build and run the deterministic counter model.

```bash
cmake --preset release
cmake --build --preset release --parallel
./build/release/benchmarks/bench_scheduler_counter
```

The model enumerates the six possible interleavings of two workers, each with a read followed by a write. If both read `2` before either writes, both write `1` and the join stays pending. Four interleavings produce that result. Serializing each decrement and its readiness check produces `remaining=0` and exactly one Ready transition.

The scheduler scenarios, fault tests, and worker stress program live in `integration/` directories while the shared implementations are pending, following the executor test layout. Once Graph, the run components, and the executor sources are available on the same branch, link each program against the production library. Register the two test files as separate CTest executables with a 60-second timeout. The fault test replaces allocation functions within its own executable.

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
./build/release/test_scheduler
./build/release/test_scheduler_faults
./build/release/bench_scheduler
```

Each stress run submits 64 graphs of 128 tasks per worker count. The program expects zero duplicate and missing executions, dependency-order violations, invalid state transitions, and incorrect results. It checks order at Ready and Running events, checks task inputs in declared order, and verifies sink output retention. Elapsed time covers graph construction, submission, execution, and waiting for results. The event and result audit runs afterward.

## Executor and run component follow-ups

The scheduler prepares release capacity and the failure traversal before changing node state or counters. A fan-out that readies several successors stages insertions in a copy of the existing `FairQueue` and commits the queue with a non-throwing move assignment. A single successor uses the existing strong guarantee for one push. The queue copy adds time and memory proportional to queued work when several successors become ready together. An internal batch insertion with rollback in FairQueue could remove that cost in a later integration change.

**Member 3.** In `cancel()`, reserve up to one release slot per node in the caller-owned vector while the run is still Active and its queue entries are intact. If reservation throws, leave the run Active. After setting Cancelling and removing work, catch a scheduler diagnostic exception while still holding the mutex, claim finalization when `remaining_nodes` is zero, then unlock, notify, and run the finalizer before reporting the exception. A running task may still finish after a cancellation diagnostic error.

Wrap worker queue operations, claiming, and completion in an executor-level exception path. A failed claim can leave its popped node Ready. A preparation failure in completion leaves the node Running, so retry completion with the worker's original output or exception. If safe retry is unavailable, fail the accepted run through a coordinated recovery path that removes its queued items, accounts for abandoned work, and still drains tasks already executing. Recovery under allocation failure needs reserved storage or an explicitly defined fallback. When completion throws with the node already terminal, its state changes, counters, and successor enqueues are committed. Keep those changes, notify workers, and check finalization. Preserve the first worker-side infrastructure error and surface it through the run future at finalization. Hold the exception, input and output handles, detached handles, and owning run reference through unlock in each path.

**Member 4.** Keep `EventLogger::record_locked()` an append that can report allocation failure by throwing. A failed append should leave existing events readable and should invoke no user callbacks. The Scheduler defers the first exception during completion or cancellation until the full operation commits, leaving an event prefix when recording fails. Claims report an event failure before changing Ready to Running. Coordinate the executor's per-run infrastructure error storage if it belongs in `GraphRun`. `OutputStore` access for valid slots needs to be allocation-free. `put_locked()` should validate before writing, and `take_locked()` should move the stored reference out and return an empty handle for an empty slot. These guarantees also cover rollback of a published value after a queue allocation failure.

## Observed results

GCC 15.2.0 under Ubuntu in WSL built the Debug, Release, and ThreadSanitizer presets. CTest discovered zero tests through the top-level `tests/test_*.cpp` glob. Directly linking the scheduler test against the branch's library reported undefined references for Graph, GraphRun, OutputStore, EventLogger, and FairQueue.

All 11 scheduler scenarios and 9 fault scenarios passed in Debug, Release, ThreadSanitizer, and the AddressSanitizer and UndefinedBehaviorSanitizer build with leak detection enabled. The tests used Member 3's production FairQueue. The 14 executor scenarios and the stress run also used Member 3's production executor and thread pool from `ab74a8f`. These executables linked temporary test-only substitutes for Graph, GraphRun, OutputStore, and EventLogger. The substitutes are excluded from the source changes. Member 3's 10 FairQueue tests passed using the production queue alone in all four configurations.

Each cell below is one run of 8,192 tasks. Across 131,072 tasks there were zero duplicate or missing executions, dependency-order violations, invalid transitions, and result violations. The sanitizer runs reported zero diagnostics.

| Workers | Debug ms | Release ms | ThreadSanitizer ms | AddressSanitizer and UndefinedBehaviorSanitizer ms |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 50.73 | 14.06 | 130.59 | 159.44 |
| 2 | 84.22 | 19.97 | 187.61 | 224.09 |
| 4 | 88.90 | 29.11 | 218.56 | 195.95 |
| 8 | 97.68 | 33.49 | 186.61 | 186.36 |

These timings describe a small-task correctness workload with event logging enabled. Full production integration awaits the shared components and the executor recovery changes above. The sink-only output retention policy remains pending professor approval.
