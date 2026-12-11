# DAG Executor — benchmark methodology and results

Measurements recorded on 11 December 2026. These are experiments against the production C++ engine, not the browser demo. The targets below identify the tested workload; they are not universal performance guarantees.

## Test environment

- Intel Core Ultra X7 358H, x86-64; 16 logical processors visible to Ubuntu on WSL (Microsoft hypervisor).
- 7.5 GiB RAM visible to WSL; 2 GiB swap. Host physical core count and RAM are not independently verified.
- GCC 15.2.0; optimized Release build for benchmarks; separate TSan build for concurrency diagnostics.
- Exact engine revision and Ubuntu/kernel version: record before final sign-off (see commands below). Do not retroactively label earlier runs with an unverified revision.

## Results

| Requirement | Acceptance target and workload | Measured | Status |
| --- | --- | --- | --- |
| NFR10 — Speedup | ≥5× vs one worker; 64 independent ~10 ms CPU tasks; 10 trials | 7.036× | Pass |
| Throughput scaling (additional) | ≥4× vs one worker; 1,000-node fan-out, 20,000 iterations/task | 5.96× | Pass |
| NFR11 — Chain overhead | ≤20% vs one worker; 64 serial ~10 ms CPU tasks; 10 trials | 1.614% | Pass |
| NFR14 — Peak tracked payload | ≤8 MiB; 1,000-node chain, 1 MiB/node, 2 workers | 2 MiB | Pass, conditional on sink-only retention policy |
| Idle CPU (working NFR15 protocol) | ≤5% of one logical core; 8 workers, no tasks, 5 s | 0.002678% | Pass for 5 s |
| Dispatch latency (additional) | p95 ≤1 ms; 8 workers, no competing queue backlog, 1,000 samples | 0.047869 ms | Pass |
| Large graph (working NFR12 protocol) | ≤10 s per 10,000-node chain/wide diamond; 2 workers, lightweight tasks | 8.737 ms maximum of the two observations | Pass for tested graphs |
| Fairness (working NFR08 protocol) | Small run dispatched within next two opportunities; 1 worker, 2 runs | 2nd dispatch | Pass for one trial |
| NFR16 — Race detection | Zero reported data races in TSan tests | 9/9 tests passed, 3.32 s | Test suite passed; inspect full diagnostic log |

## Reproduce

From the repository root in Ubuntu/WSL:

```bash
set -o pipefail
cmake --preset release
cmake --build --preset release --parallel
```

The integration parallel benchmark is not automatically discovered by the top-level benchmark glob. Build it manually against the actual production library:

```bash
g++ -std=c++17 -O3 -DNDEBUG -pthread -Iinclude \
    benchmarks/integration/bench_graph_parallel.cpp \
    build/release/libdag_executor.a -o build/release/bench_graph_parallel
./build/release/bench_graph_parallel
```

The other benchmark executables are built automatically from `benchmarks/bench_*.cpp`:

```bash
./build/release/benchmarks/bench_calibrated
./build/release/benchmarks/bench_memory
./build/release/benchmarks/bench_idle_cpu
./build/release/benchmarks/bench_dispatch
timeout 30s ./build/release/benchmarks/bench_large_graph
timeout 30s ./build/release/benchmarks/bench_fairness
```

Raw terminal summaries are stored in [`results/`](results/). Benchmarks are not run by CTest. Preserve failed or preliminary measurements rather than replacing them with a better run without explanation.

## Performance and overhead

`bench_graph_parallel` uses four 1,000-node DAG shapes, 20,000 deterministic xorshift iterations per task, logging disabled, and the median of nine runs per configuration. It compares the sequential executor with 1, 2, 4 and 8 workers. Graph construction and pool startup are excluded; submission through future readiness is included for parallel runs. All nodes must succeed. No explicit warm-ups or individual sample variation are reported by this preliminary benchmark.

Saved run (milliseconds):

| Graph | Sequential | 1 worker | 2 workers | 4 workers | 8 workers |
| --- | ---: | ---: | ---: | ---: | ---: |
| Chain | 32.388 | 34.097 | 34.909 | 41.400 | 48.330 |
| Fan-out | 32.741 | 33.092 | 16.700 | 8.934 | 5.549 |
| Diamond | 32.932 | 33.861 | 17.044 | 9.064 | 5.674 |
| Diamond-chain | 32.282 | 33.138 | 29.219 | 32.397 | 35.243 |

Fan-out speedup vs sequential = 32.741/5.549 = 5.90×; scaling vs one worker = 33.092/5.549 = 5.96×. Throughput at eight workers = 1,000/0.005549 ≈ 180,213 tasks/s. Short-task chain overhead is 49.22% vs sequential or 41.74% vs one worker. The short-task workload does not meet a 20% overhead target. Its result is retained as a workload sensitivity observation, not replaced by the calibrated test.

`bench_calibrated` uses 64 independent nodes or a 64-node chain; 6,087,912 iterations per node were selected by calibration on this machine. One warm-up and ten timed runs per configuration; median and nearest-rank p95 (maximum with ten samples). Event logging disabled. The measured one-worker mean time per node was 10.053 ms for independent tasks and 10.019 ms for the chain.

| Workers | Independent median / p95 (ms) | Chain median / p95 (ms) |
| ---: | ---: | ---: |
| 1 | 643.390 / 650.818 | 641.202 / 659.754 |
| 2 | 315.132 / 324.154 | 639.894 / 655.217 |
| 4 | 160.253 / 165.988 | 638.961 / 654.556 |
| 8 | 91.436 / 93.154 | 651.553 / 669.985 |

Speedup S8 = T1/T8 = 7.036×; parallel efficiency S8/8 = 87.95%. Chain overhead = 100(T8/T1 − 1) = 1.614%. A chain has no task-level parallelism; longer tasks amortize synchronization and dispatch costs. The benchmark reports PASS/FAIL per shape; inspect those lines (the current program returns zero even when a printed target is missed).

## Memory, idle CPU, responsiveness

- `bench_memory`: 1,000 unique 1 MiB payloads, chain, two workers, logging off. Noncopyable payloads are tracked with atomic live/peak counters; shared ownership means release from OutputStore alone does not prove destruction. Peak 2 MiB, final retained sink 1 MiB, cleanup 0 MiB. All nodes succeeded. Measures tracked payload bytes, not RSS, metadata or exact allocator peaks. One run.
- `bench_idle_cpu`: eight workers, 500 ms initialization settling, no tasks, logging off, five-second idle interval. CPU usage = 100 × process CPU seconds / wall seconds = 100 × 0.000134/5.003260 = 0.002678% of one core. One run; pool construction and shutdown excluded.
- `bench_dispatch`: eight workers, logging on, 20 warm-up and 1,000 measured single-node submissions, each awaited before the next. Checks required event transitions and successful results. Ready-to-Running timestamp difference measures logged dispatch latency, not callable entry. Min/mean/median/p95/max in ms: 0.000677 / 0.014348 / 0.007527 / 0.047869 / 0.149525. One controlled run; not a latency guarantee under saturation.

## Large graph and fairness

`bench_large_graph`: two workers, logging off, 10,000 nodes per graph, task returns 1 + sum of predecessor outputs. Per-node atomic invocation counters verify exactly once; all node states and final output checked. Times cover submission through result readiness. Each graph measured once.

| Shape | Time (s) | Succeeded | Invocation violations | Expected / actual sink |
| --- | ---: | ---: | ---: | ---: |
| Chain | 0.008737 | 10,000 | 0 | 10,000 / 10,000 |
| Wide diamond | 0.005719 | 10,000 | 0 | 19,997 / 19,997 |

`bench_fairness`: one worker, 1,000 independent tasks in large run, one task in small run. A promise/shared_future gate pauses the first large task while the small run is admitted. The small task observes two large invocations, including the already-running one; thus it receives the second subsequent dispatch. All 1,000 large tasks succeeded. One trial demonstrates controlled round-robin dispatch, not general starvation freedom or per-node invocation counting.

## Concurrency diagnostics

```bash
cmake --preset tsan
cmake --build --preset tsan --parallel
ctest --preset tsan --output-on-failure
# Inspect successful-test output too:
grep -nE 'WARNING: ThreadSanitizer|FATAL: ThreadSanitizer|SUMMARY: ThreadSanitizer' \
    build/tsan/Testing/Temporary/LastTest.log
```

The recorded suite passed all nine executables: fair queue, fair queue faults, graph, run lifecycle, graph parallel, scheduler, scheduler faults, executor, executor faults. Total wall time 3.32 seconds. The CTest summary contains no race reports, but `--output-on-failure` suppresses successful-test output; inspect the full log before concluding zero reported races. Sanitizers detect exercised failures, not all possible schedules. Do not use sanitized execution times as performance measurements.

## Scope and remaining sign-off

The working protocols differ from several proposed guide protocols. Exact guide NFR08 requests 100 fairness trials; NFR12 requests a seeded sparse graph (≤30,000 edges), eight workers, no-op tasks and maximum of ten trials; NFR15 requests ten seconds of idle observation. NFR13 requires 100% eligible releases including failed, skipped and cancelled consumers; the chain benchmark alone does not establish that. Sink-only retention (successful sink outputs plus every node's state/error) remains subject to professor approval. The existing integration README includes historical experiments with temporary substitutes; those are not the source of the measurements above.

Record provenance for the current validation run using `git rev-parse HEAD`, `git status --short`, `cat /etc/os-release`, `uname -r`, `lscpu`, `free -h` and `g++ --version`. Check the actual measured source revisions and note any differences from earlier runs. Results above were transcribed from the recorded terminal outputs; no additional executions were performed while drafting this README.

## Non-Functional Requirements — Results Overview

![Non-functional requirements validation](results/non_functional_requirements.png)