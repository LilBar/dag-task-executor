# Functional Requirements

What our DAG Task Executor does, and how we checked each point.

**Contents:** 1. Tested on · 2. Summary · 3. Requirements · 4. Open question · 5. Gaps · 6. Exam questions

**How to read the references**

- **L46** means line 46 of the professor's brief (`projects.md`).
- `test_graph.cpp:72` is a file and a line number. `test_graph`, `test_fair_queue` and `test_run_lifecycle` are in `tests/`. The other tests are in `tests/integration/`.
- A **task** is a node of the graph. Its **parents** are the tasks it depends on.
- How fast the system is (non-functional) is in Lilit's document: see [Tested on](#1-tested-on).

---

# 1. Tested on

**Functional tests and performance numbers come from two different machines.**

| | Machine A: functional tests | Machine B: performance |
|---|---|---|
| Owner | Ruzanna | Lilit |
| Processor | Intel Core i5-1135G7, 2.40 GHz | Intel Core Ultra X7 358H |
| Cores | 4 cores, 8 threads | 16 logical processors visible in WSL (physical cores not verified) |
| Architecture | x86-64 | x86-64 |
| RAM | 8 GB, of which 3.7 GiB visible in WSL | 7.5 GiB visible in WSL (total not verified) |
| System | Ubuntu 22.04 on WSL2, Windows 11 | Ubuntu on WSL (version not recorded) |
| Compiler | GCC 11.4.0 | GCC 15.2.0 |
| **What was run** | All 9 test programs in `release` and `tsan`, and the demo | Benchmarks: speedup, overhead, memory, idle CPU, latency, fairness. Also the `tsan` tests |
| **Results are in** | This document | `benchmarks/README.md` (link below) |

**Result on machine A, 11 December 2026, code of `main` at `7f458e4`:**

| Preset | Test programs passed |
|---|---|
| `release` | 9 of 9 |
| `tsan` (ThreadSanitizer, finds data races) | 9 of 9 |

**Performance numbers:** [Lilit's benchmarks/README.md](https://github.com/LilBar/dag-task-executor/blob/feature/non-functional-benchmarks/benchmarks/README.md)

> **Note:** that document is on the branch `feature/non-functional-benchmarks` and is **not merged into `main` yet**. After the merge, change the link to `../benchmarks/README.md`.

A third machine, an Apple M5, appears in `tests/integration/README.md`. It was used for earlier tests of the executor. No result in this document comes from it.

**To repeat the tests:**

```bash
cmake --preset release && cmake --build --preset release -j 4 && ctest --preset release
cmake --preset tsan    && cmake --build --preset tsan -j 4    && ctest --preset tsan
```

---

# 2. Summary

| Status | Meaning | Count | Which |
|---|---|---|---|
| **Met** | Works, and an automatic test proves it | 28 | all the others |
| **Met, shown in demo** | Works, and the demo shows it, but no automatic test does | 2 | FR33, FR35 |
| **Met, not directly tested** | The code does it, but nothing checks exactly this | 2 | FR08, FR31 |
| **Partially met** | Only part of it is done | 2 | FR22, FR34 |
| **Not implemented** | Not done. The brief calls all four optional or "stretch" | 4 | FR19, FR36, FR37, FR38 |
| | **Total** | **38** | |

---

# 3. Requirements

## Graph definition

| ID | Requirement | Brief | How it is verified | Status |
|---|---|---|---|---|
| FR01 | The client adds a task with a name, a function and a list of parents. | L46–47 | `test_graph.cpp:72` test_construction_and_order | **Met** |
| FR02 | Each task gets a number (ID) that never changes. | our choice | `test_graph.cpp:96` test_forward_references | **Met** |
| FR03 | A task may depend on a task that is added later. | our choice | `test_graph.cpp:96` test_forward_references | **Met** |
| FR04 | A rejected `add` leaves the graph unchanged. | our choice | `test_graph.cpp:136` test_invalid_add. Running out of memory during `add` is not tested | **Met** |

## Validation

| ID | Requirement | Brief | How it is verified | Status |
|---|---|---|---|---|
| FR05 | A graph with an unknown parent is rejected, and the error names it. | L48–49 | `test_graph.cpp:149` test_invalid_definitions | **Met** |
| FR06 | Duplicate names, repeated parents and empty functions are rejected. | our choice | `test_graph.cpp:136` test_invalid_add, `:149` test_invalid_definitions | **Met** |
| FR07 | A graph with a cycle is rejected, and the error names the cycle: `load -> parse -> load`. | L48 | `test_graph.cpp:181` test_cycles, `:471` test_random_cycles (200 seeds). Demo: "cycle" scenario | **Met** |
| FR08 | An invalid graph never starts running. | L48 | Code: `run()` validates before it starts anything (`executor.cpp:35`). Tested only for the sequential version (`test_graph.cpp:173`, `:200`) | **Met, not directly tested** |

## Ordering

| ID | Requirement | Brief | How it is verified | Status |
|---|---|---|---|---|
| FR09 | In the computed order, every parent comes before its children. | L56, L89 | `test_graph.cpp:440` test_random_dags (500 random graphs) | **Met** |
| FR10 | The same graph always gives the same order. | our choice | `test_graph.cpp:72` test_construction_and_order | **Met** |

## Execution

| ID | Requirement | Brief | How it is verified | Status |
|---|---|---|---|---|
| FR11 | Every task runs exactly once. A skipped task never runs. | L56–57 | `test_graph_parallel.cpp:148` run_and_compare: each task counts its own runs | **Met** |
| FR12 | A task starts only after all its parents succeeded. | L56 | `test_scheduler.cpp:115` test_input_order_and_missing_output, `:151` test_diamond_and_chain | **Met** |
| FR13 | When two parents finish at the same moment, the child is still scheduled only once. | L70–71 | `test_scheduler.cpp:194` test_concurrent_predecessors | **Met** |
| FR14 | A task receives its parents' outputs, in the order the parents were listed. | L46–47 | `test_graph.cpp:217` test_sequential_values, `test_scheduler.cpp:115` | **Met** |
| FR15 | Independent tasks run at the same time. | L31–32 | `test_executor.cpp:245` test_parallel_execution: 4 tasks active at once on 4 workers | **Met** |

## Failure handling

| ID | Requirement | Brief | How it is verified | Status |
|---|---|---|---|---|
| FR16 | A failed task keeps its original error. | L53 | `test_executor.cpp:102` test_task_exception | **Met** |
| FR17 | When a task fails, everything that depends on it is skipped. | L58 | `test_scheduler.cpp:241` test_failure_propagation, `:424` test_deep_failure_chain (16,384 tasks) | **Met** |
| FR18 | When a task fails, independent branches keep running. | L58–59 | `test_scheduler.cpp:241` test_failure_propagation, `test_graph.cpp:235` test_failure_handling | **Met** |
| FR19 | A task can be retried a chosen number of times. | L59, *optional* | — | **Not implemented** |

## Outputs and memory release

| ID | Requirement | Brief | How it is verified | Status |
|---|---|---|---|---|
| FR20 | An output is released as soon as all tasks that need it are finished, failed, skipped or cancelled. | L62 | `test_scheduler.cpp:151` test_diamond_and_chain, `:241`, `:283`; `test_graph.cpp:285`, `:306` | **Met** |
| FR21 | The result gives the final state of every task, and the error of every failed task. | L53 | `test_graph_parallel.cpp:133` compare | **Met** |
| FR22 | The result gives the output of every successful task. | L53 | Only final tasks (tasks with no children) keep their output: `test_graph.cpp:459`. See [Open question](#4-open-question-for-the-professor) | **Partially met** |

## Parallel execution

| ID | Requirement | Brief | How it is verified | Status |
|---|---|---|---|---|
| FR23 | The results are the same as with one thread, for any number of workers. | L63, L76–77 | `test_graph_parallel.cpp:167` main: 500 random graphs, each with 1, 2, 4 and 8 workers (2,000 comparisons) | **Met** |
| FR24 | 1,000 tasks finish on 2 workers, without deadlock. | L64–65 | `test_graph_parallel.cpp:179` | **Met** |

## Several graphs at once

| ID | Requirement | Brief | How it is verified | Status |
|---|---|---|---|---|
| FR25 | Many threads can submit graphs at the same time, and all graphs share one pool of workers. | L50–51 | `test_executor.cpp:354` test_concurrent_submissions: 8 threads, 400 runs | **Met** |
| FR26 | Changing a graph after submitting it does not change the running copy. | our choice | `test_executor.cpp:483` test_snapshot_isolation | **Met** |
| FR27 | Graphs take turns, so a large graph does not block a small one. | L66 | `test_executor.cpp:527` test_fair_scheduling, `test_fair_queue.cpp:76` test_unequal_runs. These graphs are small. The test with 1,000 tasks against 1 is in Lilit's document | **Met** |

## Cancel and shutdown

| ID | Requirement | Brief | How it is verified | Status |
|---|---|---|---|---|
| FR28 | After a cancel, tasks that have not started never start. Running tasks finish. | L60 | `test_executor.cpp:415` test_cancellation | **Met** |
| FR29 | If a cancel and a task start at the same moment, every task still ends in one consistent state. | L61, L72 | `test_scheduler.cpp:322` test_cancellation_interleavings (3 orders), `:392` test_failure_after_cancellation | **Met** |
| FR30 | Shutdown finishes the accepted work and refuses new work. | L52, L67 | `test_executor.cpp:167` test_shutdown, `:209` test_submission_after_shutdown | **Met** |
| FR31 | After shutdown, no worker thread is left running. | L67 | Code: every worker is joined (`thread_pool.cpp:56`). No test counts the threads | **Met, not directly tested** |

## Event log and run tracking

| ID | Requirement | Brief | How it is verified | Status |
|---|---|---|---|---|
| FR32 | The log records when a task becomes ready, starts and ends, with the time and the worker. | L78 | `test_scheduler.cpp:78` test_empty_and_single, `test_run_lifecycle.cpp:156` test_event_logger | **Met** |
| FR33 | The log of a run proves that each task started after its parents and ran once. | L78–79 | Demo, section "Checks": `demo_pipeline.cpp:341` and `:310`. No automatic test reads the log of a full run | **Met, shown in demo** |

## Other items in the brief

| ID | Requirement | Brief | How it is verified | Status |
|---|---|---|---|---|
| FR34 | A naive mode without a lock shows tasks running twice or never. | L82–83 | `demo_scheduler_race.cpp` goes through all 6 possible orders of two workers: 4 of 6 lose an update, so the child never starts. It is a **model**: it does not run our real executor without a lock, and it does not show "twice" | **Partially met** |
| FR35 | A timeline shows which worker ran which task, and when. | L87, *stretch* | Demo, terminal and web page: `demo_pipeline.cpp:502` | **Met, shown in demo** |
| FR36 | Unchanged tasks are skipped, using saved results. | L85–86, *stretch* | — | **Not implemented** |
| FR37 | Tasks on the longest path run first. | L86, *stretch* | — (the demo shows the longest path, but the scheduler does not use it) | **Not implemented** |
| FR38 | At most 2 "heavy" tasks run at a time. | L86–87, *stretch* | — | **Not implemented** |

The benchmarks of chain, fan-out and diamond (L80–81) are in Lilit's document.

---

# 4. Open question for the professor

Two lines of the brief seem to disagree:

- **L53:** "`Result` — output or error or 'skipped' for **every node**."
- **L62:** "An output is **released from memory** as soon as all its consumers finished."

If an output is released, we cannot also return it.

- **What we do now:** every task keeps its state and its error. Only a successful **final task** (one with no children) keeps its output. This follows L62.
- **If the professor prefers L53:** we keep all the outputs in the result. It is a small change, but it uses more memory.

> **Say it:** "The two lines disagree, so we chose to release the memory. Which one do you prefer?"

---

# 5. Gaps: what we have not proved

| Gap | What to say if asked |
|---|---|
| **FR08:** no test sends an invalid graph to the parallel executor | "The parallel executor calls the same `validate()`, and that function is well tested." |
| **FR31:** no test counts threads after shutdown | "Shutdown joins every thread, so it cannot return while one is alive." |
| **FR33:** no automatic test reads the event log of a full run | "The demo checks it on every run. The automatic tests check the order and the number of runs in other ways." |
| **FR34:** naive mode is only a model | "It shows why the lock is needed. Really running without a lock is undefined behavior in C++." |
| **ThreadSanitizer** only sees what the tests run | "It found no data race in our tests. That is strong evidence, not a proof." |

---

# 6. Exam questions

Short answers to say out loud.

**1. What does your system do?**
> "It runs a graph of tasks on several threads. A task starts when all its parents are finished, and it receives their outputs."

**2. How do you know the parallel results are correct?**
> "We have a simple version with one thread, which has no races. We ran 500 random graphs with 1, 2, 4 and 8 workers and compared. All 2,000 comparisons were identical."

*Proof: `test_graph_parallel.cpp:167`*

**3. How do you know that a task runs exactly once?**
> "In the test, each task counts how many times it runs. The answer must be one, or zero if it was skipped."

*Proof: `test_graph_parallel.cpp:158`*

**4. Two parents finish at the same instant. What happens?**
> "Each child has a counter of unfinished parents. The counter only changes under the lock, so one parent goes first. The last one brings it to zero and schedules the child once."

*Proof: `test_scheduler.cpp:194`, `scheduler.cpp:214`*

**5. How do you find a cycle?**
> "With Kahn's algorithm: we remove tasks that have no remaining parents, again and again. If some tasks are left, there is a cycle. Then we walk backwards through them to name it."

*Proof: `test_graph.cpp:181`, `graph.cpp:175`*

**6. What happens when a task fails?**
> "We keep its error. Everything that depends on it is skipped. The other branches continue."

*Proof: `test_scheduler.cpp:241`*

**7. Do you have retries?**
> "No. The brief says they are optional, so we did the required parts first."

**8. Why can it not deadlock?**
> "Our library has only one lock, and a worker never waits for another task. A task enters the queue only when its inputs are ready. So 1,000 tasks finish even on 2 workers."

*Proof: `test_graph_parallel.cpp:179`*

**9. Why is there no data race?**
> "Everything that changes is protected by one mutex. Everything that is not protected is read-only. And ThreadSanitizer found nothing in our tests."

*Proof: 9 of 9 tests pass with the `tsan` preset*

**10. Why only one mutex? Is it not slow?**
> "It is simpler, so it is easier to prove correct. We hold it only for bookkeeping, never while a task runs. With very short tasks it does cost time: that is our trade-off."

**11. Why do you run user functions outside the lock?**
> "Otherwise only one task could run at a time. And a task that calls our executor would block itself."

**12. When is memory released?**
> "When the last task that needs an output is done. We keep only the outputs of final tasks. The brief is not clear here, so it is our question for you."

*Proof: `test_scheduler.cpp:151`*

**13. What happens if I cancel while tasks are running?**
> "The running tasks finish. The tasks that have not started never start. Starting and cancelling use the same lock, so one always happens first."

*Proof: `test_executor.cpp:415`, `test_scheduler.cpp:322`*

**14. How do you stop a large graph from blocking a small one?**
> "Each graph has its own queue, and the workers take one task from each graph in turn. But if all workers are inside long tasks, the small graph waits until one ends."

*Proof: `test_executor.cpp:527`*

**15. Which machine did you use? And how fast is it?**
> "The functional tests ran on my laptop: Intel i5, 4 cores, 8 threads, 8 gigabytes of RAM. The performance was measured on Lilit's laptop: 7 times faster with 8 workers, for independent tasks of about 10 milliseconds."

*Proof: Lilit's document, NFR10: 7.036×*

**If he asks why the demo shows a smaller speedup:**
> "It is another machine and another kind of work. The demo tasks use a lot of memory, and each one becomes slower when four run together. Lilit's benchmark tasks only compute."
