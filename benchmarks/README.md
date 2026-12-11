# DAG Task Executor — Non-Functional Requirements

Experimental evaluation of the production C++ DAG executor, recorded on **11 December 2026**. The benchmarks evaluate parallel performance, resource efficiency, scheduling responsiveness, scalability and concurrency correctness independently of the browser demonstration.

## 1. Results at a glance

| Requirement | Acceptance target | Measured result | Status |
| :--- | :--- | :--- | :---: |
| Parallel speedup (NFR10) | ≥ 5× with 8 workers vs 1 | **7.036×** | Pass |
| Throughput scalability | ≥ 4× with 8 workers vs 1 | **5.96×** | Pass |
| Chain overhead (NFR11) | ≤ 20% with 8 workers vs 1 | **1.614%** | Pass |
| Peak live payload memory (NFR14) | ≤ 8 MiB | **2 MiB** | Pass¹ |
| Idle CPU consumption (NFR15) | ≤ 5% of one core over 5 s | **0.002678%** | Pass² |
| Dispatch latency | p95 ≤ 1 ms | **0.047869 ms** | Pass |
| Large graph execution (NFR12) | 10,000 nodes in ≤ 10 s | **8.737 ms** (chain); **5.719 ms** (diamond) | Pass² |
| Fair scheduling (NFR08) | Small run dispatched within 2 opportunities | **2nd dispatch** | Pass² |
| Data-race detection (NFR16) | Zero reported data races under TSan | **9/9 tests passed** (3.32 s) | Suite passed³ |

<sub>¹ Conditional on the sink-only output retention policy. ² Pass for the documented working protocol, which differs from the proposed guide protocol. ³ The CTest summary shows no failures; the full diagnostic log must be checked before confirming zero reported races. See Section 5 for scope and limitations.</sub>

## 2. Test environment

| Hardware / software | Configuration |
| :--- | :--- |
| Processor | Intel Core Ultra X7 358H |
| Architecture and processors | x86-64; 16 logical processors visible to WSL |
| Memory | 7.5 GiB RAM visible to WSL; 2 GiB swap |
| Operating system | Ubuntu 26.04.1 LTS (WSL2) |
| Kernel | `6.18.58.1-microsoft-standard-WSL2` |
| Compiler | GCC 15.2.0 |
| Build configurations | Release (performance); ThreadSanitizer (concurrency diagnostics) |
| Recorded repository revision | `c99e1d65fbfbbd8a8a78a660085dc13a6fc30f5f` |

The recorded revision and OS/kernel details were collected after the experiments. The revision identifies the repository at that point, not necessarily the exact source revision of every earlier run. Host physical core count and total installed RAM were not independently verified.

### Visual overview

![Summary of non-functional requirements and measured benchmark results](results/non_functional_requirements.png)

The results table and scope notes above and below are the authoritative interpretation of the infographic, including the workload-specific qualifications.

## 3. Experimental evaluation

Expand each benchmark for its workload, measurements and interpretation.

<details>
<summary><strong>3.1 Parallel speedup and chain overhead — calibrated workload</strong></summary>

### Methodology

`bench_calibrated` compares 64 independent tasks and a 64-node chain on the same executor with 1, 2, 4 and 8 workers. Calibration selected 6,087,912 deterministic xorshift iterations per task on this machine, targeting approximately 10 ms of work per node. Each configuration uses one warm-up run and ten measured trials; event logging is disabled. The reported p95 is the maximum of ten samples under the nearest-rank definition.

The one-worker median divided by 64 is 10.053 ms per node for independent tasks and 10.019 ms for the chain. These estimates include scheduling costs.

### Measurements

| Workers | Independent median (ms) | Independent p95 (ms) | Chain median (ms) | Chain p95 (ms) |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 643.390 | 650.818 | 641.202 | 659.754 |
| 2 | 315.132 | 324.154 | 639.894 | 655.217 |
| 4 | 160.253 | 165.988 | 638.961 | 654.556 |
| 8 | 91.436 | 93.154 | 651.553 | 669.985 |

- **Speedup:** S₈ = T₁ / T₈ = 643.390 / 91.436 = **7.036×** (target ≥ 5×).
- **Parallel efficiency:** S₈ / 8 × 100 = **87.95%**.
- **Chain overhead:** (T₈ / T₁ − 1) × 100 = (651.553 / 641.202 − 1) × 100 = **1.614%** (target ≤ 20%).

### Interpretation

Independent tasks expose parallelism; a chain has no task-level parallelism and therefore cannot benefit from additional workers in the same way. Longer tasks amortize synchronization and dispatch costs. The small deviations from ideal speedup at two and four workers are observations, not evidence of a guaranteed superlinear speedup.

Raw output: [`benchmark_calibrated_results.txt`](results/benchmark_calibrated_results.txt).

</details>

<details>
<summary><strong>3.2 Throughput scalability and graph structure — short-task workload</strong></summary>

### Methodology

`bench_graph_parallel` uses four 1,000-node DAG shapes (chain, fan-out, diamond and diamond-chain), 20,000 deterministic xorshift iterations per task, and logging disabled. Each configuration reports the median of nine runs. It compares the sequential executor with 1, 2, 4 and 8 workers. Graph construction and pool startup are excluded; parallel timing includes submission through future readiness. Every node must succeed. The benchmark does not report explicit warm-ups or individual sample variability.

### Measurements

Saved run, execution time in milliseconds:

| Graph | Sequential | 1 worker | 2 workers | 4 workers | 8 workers |
| :--- | ---: | ---: | ---: | ---: | ---: |
| Chain | 32.388 | 34.097 | 34.909 | 41.400 | 48.330 |
| Fan-out | 32.741 | 33.092 | 16.700 | 8.934 | 5.549 |
| Diamond | 32.932 | 33.861 | 17.044 | 9.064 | 5.674 |
| Diamond-chain | 32.282 | 33.138 | 29.219 | 32.397 | 35.243 |

For fan-out:

- Sequential-baseline speedup = 32.741 / 5.549 = **5.90×**.
- Throughput scaling vs one worker = 33.092 / 5.549 = **5.96×** (target ≥ 4×).
- Eight-worker throughput = 1,000 / 0.005549 ≈ **180,213 tasks/s**.

### Interpretation and workload sensitivity

Fan-out and diamond benefit from many independent tasks. Chains and diamond-chains expose limited parallelism. The short-task chain overhead is **49.22% vs sequential** or **41.74% vs one worker**, exceeding 20%. This preliminary result is retained: the calibrated chain's 1.614% overhead uses a different, longer task workload and a one-worker baseline. It does not erase the short-task result.

Raw output: [`benchmark_parallel_results.txt`](results/benchmark_parallel_results.txt).

</details>

<details>
<summary><strong>3.3 Memory efficiency — peak live payload memory</strong></summary>

`bench_memory` executes a 1,000-node chain with two workers, logging disabled, and a unique 1 MiB payload per node. Noncopyable payload objects use atomic live/peak counters to track their lifetimes. Removing an output from `OutputStore` does not necessarily destroy it immediately because workers may still hold shared references.

| Measurement | Result |
| :--- | ---: |
| Payloads created | 1,000 |
| Cumulative payload allocation | 1,000 MiB |
| Peak tracked live payload memory | **2 MiB** |
| Live memory while retaining final result | 1 MiB |
| Live memory after cleanup | 0 MiB |

All nodes succeeded. Peak tracked memory meets the ≤ 8 MiB target. The result supports the intermediate-output release mechanism: the current task can retain its predecessor's payload while producing its own. This single run measures tracked payload bytes, not total process RSS, metadata, thread stacks or exact allocator peaks. Sink-only output retention remains subject to professor approval.

Raw output: [`benchmark_memory_results.txt`](results/benchmark_memory_results.txt).

</details>

<details>
<summary><strong>3.4 Idle CPU consumption — condition-variable waiting</strong></summary>

`bench_idle_cpu` creates an eight-worker executor with logging disabled, waits 500 ms for initialization, submits no tasks and measures a five-second idle interval. Pool startup and shutdown are excluded.

| Measurement | Result |
| :--- | ---: |
| Wall-clock time | 5.003260 s |
| Process CPU time | 0.000134 s |
| CPU usage relative to one logical core | **0.002678%** |

CPU usage = 100 × 0.000134 / 5.003260 = **0.002678%**, below the 5% target. This supports efficient condition-variable waiting instead of busy polling. One five-second observation; the proposed guide protocol uses ten seconds.

Raw output: [`benchmark_idle_cpu_results.txt`](results/benchmark_idle_cpu_results.txt).

</details>

<details>
<summary><strong>3.5 Dispatch latency — Ready to Running</strong></summary>

`bench_dispatch` uses eight workers with logging enabled. After 20 warm-up runs, it submits and awaits 1,000 single-node graphs one at a time to avoid competing ready-queue backlog. Required event transitions and successful results are checked before calculating the timestamp difference: L = t(Running) − t(Ready).

| Statistic | Latency (ms) |
| :--- | ---: |
| Minimum | 0.000677 |
| Mean | 0.014348 |
| Median | 0.007527 |
| 95th percentile | **0.047869** |
| Maximum | 0.149525 |

The p95 satisfies the ≤ 1 ms target: at least 950 of the 1,000 measured tasks transitioned to Running within 47.869 µs. This is logged dispatch latency, not the exact instant of callable entry. A saturated ready queue can introduce legitimate waiting; this controlled run does not establish a latency guarantee under load.

Raw output: [`benchmark_dispatch_results.txt`](results/benchmark_dispatch_results.txt).

</details>

<details>
<summary><strong>3.6 Large graph scalability — 10,000 nodes</strong></summary>

`bench_large_graph` executes a chain and a wide diamond, each with 10,000 nodes, two workers and logging disabled. Each task returns 1 plus the sum of predecessor outputs. Per-node atomic invocation counters check exactly-once execution; all node states and the final output are verified. Timing includes submission through result readiness. Each graph is measured once.

| Shape | Time (s) | Succeeded | Invocation violations | Expected / actual sink |
| :--- | ---: | ---: | ---: | :--- |
| Chain | 0.008737 | 10,000 | 0 | 10,000 / 10,000 |
| Wide diamond | 0.005719 | 10,000 | 0 | 19,997 / 19,997 |

Both graphs meet the ≤ 10 s target. The fixed worker pool handles large numbers of tasks without creating one thread per node or blocking workers on unsatisfied dependencies. This is evidence for the two tested graph shapes and lightweight workload, not for arbitrary 10,000-node graphs.

Raw output: [`benchmark_large_graph_results.txt`](results/benchmark_large_graph_results.txt).

</details>

<details>
<summary><strong>3.7 Fairness — competing graph runs</strong></summary>

`bench_fairness` uses one worker, a large run with 1,000 independent tasks and a small run with one task. A promise/shared-future gate pauses the first large task while the small run is admitted, making the competing-run scenario controlled and the dispatch order unambiguous.

| Measurement | Result |
| :--- | ---: |
| Large tasks started before small task | 2 (including the already-running task) |
| Small task dispatch position after submission | **2nd** |
| Successful large-run tasks | 1,000 |

The small run receives its second subsequent dispatch opportunity, meeting the target. FairQueue provides round-robin dispatch between ready runs in this experiment. Fairness concerns dispatch opportunities, not equal execution durations or preemption of running tasks. One trial demonstrates the controlled case, not general starvation freedom or per-node invocation counting.

Raw output: [`benchmark_fairness_results.txt`](results/benchmark_fairness_results.txt).

</details>

<details>
<summary><strong>3.8 Concurrency correctness — ThreadSanitizer</strong></summary>

All nine registered CTest executables passed in the TSan configuration:

| Test | Status |
| :--- | :---: |
| `test_fair_queue` | Pass |
| `test_fair_queue_faults` | Pass |
| `test_graph` | Pass |
| `test_run_lifecycle` | Pass |
| `test_graph_parallel` | Pass |
| `test_scheduler` | Pass |
| `test_scheduler_faults` | Pass |
| `test_executor` | Pass |
| `test_executor_faults` | Pass |

**Total: 9/9 passed; 0 failed; 3.32 s.** The recorded CTest summary contains no race reports. Because `--output-on-failure` hides output from successful tests, inspect the full log before confirming zero reported races. Sanitizers detect issues in exercised executions, not all possible schedules. Sanitized durations are not used as performance measurements.

Raw output: [`threadsanitizer_results.txt`](results/threadsanitizer_results.txt).

</details>

## 4. Reproduction instructions

<details>
<summary><strong>Build and run the benchmarks</strong></summary>

From the repository root in Ubuntu/WSL:

```bash
set -o pipefail
cmake --preset release
cmake --build --preset release --parallel
```

The integration parallel benchmark is not automatically discovered by the top-level benchmark glob. Compile it against the production library:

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

Inspect the printed PASS/FAIL lines as well as exit codes: the current calibrated benchmark returns zero even if a printed target is missed. Benchmarks are not executed by CTest. Recorded terminal summaries are available in [`results/`](results/). Preserve failed and preliminary observations alongside subsequent runs.

</details>

<details>
<summary><strong>Run concurrency diagnostics and record provenance</strong></summary>

```bash
cmake --preset tsan
cmake --build --preset tsan --parallel
ctest --preset tsan --output-on-failure
# Check the full log, including successful tests:
grep -nE 'WARNING: ThreadSanitizer|FATAL: ThreadSanitizer|SUMMARY: ThreadSanitizer' \
    build/tsan/Testing/Temporary/LastTest.log
```

For subsequent validation runs, capture revision, working-tree status and environment:

```bash
git rev-parse HEAD
git status --short
cat /etc/os-release
uname -r
lscpu
free -h
g++ --version
```

</details>

## 5. Scope and limitations

The reported results correspond to the tested workloads, not universal guarantees. The working protocols differ from some proposed acceptance protocols in the project guide:

| Guide requirement | Current evidence / remaining qualification |
| :--- | :--- |
| NFR08 — fairness | One controlled trial; the guide proposes 100 trials. |
| NFR12 — large graphs | Two 10,000-node graph shapes with two workers, one trial each. The guide proposes a seeded sparse graph (≤ 30,000 edges), eight workers, no-op tasks and the maximum of ten trials. |
| NFR13 — eligible output release | Successful-chain release is demonstrated; this benchmark alone does not establish 100% eligible releases including failed, skipped and cancelled consumers. |
| NFR14 — memory | The measured peak supports the current sink-only retention policy, which remains subject to professor approval. |
| NFR15 — idle CPU | Five seconds measured; the guide proposes ten seconds. |
| NFR16 — race detection | 9/9 tests passed; full successful-test diagnostic output still needs confirmation. |

The historical [`integration/README.md`](integration/README.md) includes experiments with temporary component substitutes; those are not the source of the measurements in this README. Results are transcribed from the recorded terminal outputs, not additional executions performed while drafting this document.

## 6. Conclusion

The production executor meets the numerical performance and resource-efficiency targets under the documented workloads. The calibrated experiments show strong parallel speedup for independent tasks and low overhead for long chained tasks. The memory, dispatch, idle CPU, large-graph and fairness experiments demonstrate the intended scheduling and resource-management behavior in their tested configurations. The ThreadSanitizer suite passed all nine registered tests, with full-log confirmation and the guide-specific qualifications noted above.
