# Scheduler verification

## Run the experiments

From the repository root in Ubuntu or WSL, build and run the deterministic counter model.

```bash
cmake --preset release
cmake --build --preset release --parallel
./build/release/benchmarks/bench_scheduler_counter
```

The model enumerates the six possible interleavings of two workers, each with a read followed by a write. If both read `2` before either writes, both write `1` and the join stays pending. Four interleavings produce that result. Serializing each decrement and its readiness check produces `remaining=0` and exactly one Ready transition.

The scheduler scenarios and worker stress program live in `integration/` directories while the shared implementations are pending, following the executor test layout. Once Graph, the run components, and the executor sources are available on the same branch, link both programs against the production library.

```bash
cmake --build --preset release --parallel
g++ -std=c++17 -O3 -DNDEBUG -pthread -Iinclude \
    tests/integration/test_scheduler.cpp build/release/libdag_executor.a \
    -o build/release/test_scheduler
g++ -std=c++17 -O3 -DNDEBUG -pthread -Iinclude \
    benchmarks/integration/bench_scheduler.cpp build/release/libdag_executor.a \
    -o build/release/bench_scheduler
./build/release/test_scheduler
./build/release/bench_scheduler
```

Each stress run submits 64 graphs of 128 tasks per worker count. The program expects zero duplicate and missing executions, dependency-order violations, invalid state transitions, and incorrect results. It checks order at Ready and Running events, checks task inputs in declared order, and verifies sink output retention. Elapsed time covers graph construction, submission, execution, and waiting for results. The event and result audit runs afterward.

## Observed results

GCC 15.2.0 under Ubuntu in WSL built the Debug, Release, and ThreadSanitizer presets. CTest discovered zero tests through the top-level `tests/test_*.cpp` glob. Directly linking the scheduler test against the branch's library reported undefined references for Graph, GraphRun, OutputStore, EventLogger, and FairQueue.

The seven scheduler scenarios passed in Debug, Release, and ThreadSanitizer with Member 3's production FairQueue. The stress run also used Member 3's production executor and thread pool from `ab74a8f`. Both programs linked temporary test-only substitutes for Graph, GraphRun, OutputStore, and EventLogger. Those substitutes are excluded from the source changes. Full production integration awaits those components.

Five Release repetitions per worker count produced the following results.

| Workers | Graph runs | Tasks | Median ms per repetition | Duplicates | Missing | Dependency violations | Transition violations | Result violations |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 320 | 40,960 | 12.41 | 0 | 0 | 0 | 0 | 0 |
| 2 | 320 | 40,960 | 13.13 | 0 | 0 | 0 | 0 | 0 |
| 4 | 320 | 40,960 | 18.75 | 0 | 0 | 0 | 0 | 0 |
| 8 | 320 | 40,960 | 23.56 | 0 | 0 | 0 | 0 | 0 |

One ThreadSanitizer repetition per worker count covered another 32,768 tasks in total and reported zero correctness violations and zero sanitizer diagnostics. These timings describe a small-task correctness workload with event logging enabled. The sink-only output retention policy remains pending professor approval.
