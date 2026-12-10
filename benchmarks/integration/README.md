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

The enqueue benchmark times `Scheduler::complete_locked()` with the executor mutex already held and logging disabled. A second run contributes 1,000, 4,000, 16,000, or 32,000 queued roots. One successor exercises `push_locked()` and four exercise `push_batch_locked()`. Graph validation, admission, claiming, and queue checks occur outside the timing window. Each case has five warmups and 101 timed samples and reports the median and 95th percentile in microseconds. The first warmup checks the full pop order and exact queue contents.

## Batch insertion and integration follow-ups

The scheduler gathers only the successors whose final predecessor just completed. A single successor uses `push_locked()`. Several successors use Member 3's `push_batch_locked()` from `5beea0b`, cherry-picked as `0a70c2d`. The batch appends to the target run's deque. A waiting run keeps its round-robin position, and a newly ready run joins the tail once. On allocation failure, the queue retains its exact logical contents and order. The scheduler then rolls back tentative output publication and propagates the exception before touching node states or counters. The scheduler's temporary storage grows with the number of newly ready successors. This addresses [PR #4's queue-copy comment](https://github.com/LilBar/dag-task-executor/pull/4#discussion_r4876230589) in the working tree.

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

### PR #4 follow-up

The follow-up used the production Graph from `89e479a` in a temporary build with the branch's Scheduler, FairQueue, executor, and thread pool. Only GraphRun, OutputStore, and EventLogger used temporary substitutes. The scheduler suite passed 12 scenarios and the fault suite passed 10, including cancellation with and without a running task, in Debug, Release, ThreadSanitizer, and AddressSanitizer with undefined-behavior and leak checks. The executor suite and worker stress run passed in those four configurations.

Member 1's parallel comparison passed 2,000 randomized DAGs each in Debug, Release, and AddressSanitizer. Under ThreadSanitizer, it reported a race between reading a task exception message and destroying `std::runtime_error`. A separate program using only standard-library `std::exception_ptr` ownership and transfer through a future reproduced the same report under GCC 15.2.0. The randomized ThreadSanitizer run remains unverified past that report.

Bounded fault probes against the current executor confirmed that an injected logging allocation failure reaches `std::terminate` on both completion paths. When cancelling a run with zero running tasks, the corresponding fault left the future and shutdown pending even after the unrelated running task completed. The scheduler regression verifies the cancellation state and counts needed for the executor's finalization check after the diagnostic exception.

### Batch insertion comparison

Both Release binaries used the same benchmark source, GCC 15.2.0 with `-O3 -DNDEBUG`, FairQueue from `0a70c2d`, and Graph from `89e479a`. GraphRun, OutputStore, and EventLogger used the same temporary substitutes in both binaries. The before binary used the scheduler source at `0a70c2d`. The after binary used the batch insertion change. There were three runs per binary, with order alternated and 101 timed samples per case in each run. The table reports the median across the three run medians and the median across the three run p95s, in microseconds per completion.

| Queued tasks | New successors | Before median / p95 | After median / p95 | Median speedup |
| ---: | ---: | ---: | ---: | ---: |
| 1,000 | 1 | 0.157 / 0.308 | 0.168 / 0.357 | 0.93× |
| 1,000 | 4 | 0.992 / 1.227 | 0.255 / 0.422 | 3.9× |
| 4,000 | 1 | 0.236 / 0.914 | 0.209 / 0.515 | 1.13× |
| 4,000 | 4 | 3.787 / 6.997 | 0.351 / 1.045 | 10.8× |
| 16,000 | 1 | 0.393 / 1.235 | 0.400 / 1.477 | 0.98× |
| 16,000 | 4 | 16.521 / 23.482 | 0.746 / 2.119 | 22.1× |
| 32,000 | 1 | 0.747 / 2.265 | 0.722 / 2.231 | 1.03× |
| 32,000 | 4 | 28.142 / 55.822 | 1.018 / 2.757 | 27.6× |

Both registered FairQueue executables passed in the Debug, Release, and ThreadSanitizer presets. In direct runs with production Graph and the temporary run components, all 12 scheduler, 11 scheduler fault, and 14 executor scenarios passed in Debug, Release, ThreadSanitizer, and AddressSanitizer with undefined-behavior and leak checks. The scheduler fault sweep checked 22 allocation failure points for a newly ready run and 19 for an already queued run, each with 1,024 successors. The FairQueue fault suite checked 136 and 133 points, respectively. Worker stress passed in all four configurations. The randomized Graph comparison passed in Debug, Release, and ASan/UBSan. Its ThreadSanitizer run stopped on the previously reproduced exception-lifetime warning described above.

Full production integration awaits the production Graph merge, GraphRun, OutputStore, EventLogger, and the executor recovery changes above. The sink-only output retention policy remains pending professor approval.
