# Architecture Overview

How our DAG Task Executor is built, for the exam presentation.

**Contents:** 1. Overview · 2. Components · 3. One run, step by step · 4. Threads and locking · 5. Design decisions · 6. Public API

Related documents: [FUNCTIONAL_REQUIREMENTS.md](FUNCTIONAL_REQUIREMENTS.md) (what it does, tests, exam questions) and [ARCHITECTURE.md](../ARCHITECTURE.md) (the team's detailed rules).

File names such as `executor.cpp:34` mean file and line. `.cpp` files are under `src/`, `.hpp` files under `include/dag/`.

---

# 1. Overview

Our system is a C++17 library that runs a graph of tasks on a pool of worker threads, inside one process. The client describes the tasks and what each one depends on. The executor makes a private copy of the graph, checks it, and starts each task as soon as all its parents have succeeded. Outputs flow from parents to children. If a task fails, the tasks that depend on it are skipped and the rest continue. Several graphs can run at once on the same workers. At the end, the client receives a `Result` with the state of every task. We use only the C++ standard library.

**Test machine (functional tests):** Intel Core i5-1135G7, 4 cores / 8 threads, x86-64, 8 GB RAM (3.7 GiB visible in WSL), Ubuntu 22.04 on WSL2, GCC 11.4.0. Performance was measured on **another** machine: see [Tested on](FUNCTIONAL_REQUIREMENTS.md#1-tested-on).

---

# 2. Components

| Component | Member | Job | Files |
|---|---|---|---|
| **Graph** | 1 | Stores the tasks, checks them, finds cycles, computes the order | `graph.cpp` |
| **Scheduler** | 2 | Decides which task is ready, skipped, finished or cancelled | `scheduler.cpp` |
| **DAGExecutor** | 3 | The entry point: `run`, `cancel`, `shutdown`. Owns the mutex | `executor.cpp` |
| **ThreadPool** | 3 | Creates the worker threads and joins them | `thread_pool.cpp` |
| **FairQueue** | 3 | Holds the ready tasks. Graphs take turns | `fair_queue.cpp` |
| **GraphRun** | 4 | The state of one run: counters, states, errors | `graph_run.cpp` |
| **OutputStore** | 4 | Holds the outputs until nobody needs them | `output_store.cpp` |
| **EventLogger** | 4 | Records what happened and when | `event_logger.cpp` |

## Diagram (Mermaid)

```mermaid
flowchart TB
    Client(["Client code"])

    subgraph M1["Member 1: Graph and validation"]
        Graph["Graph<br/>add, validate"]
    end

    subgraph M3["Member 3: Executor"]
        Exec["DAGExecutor<br/>run, cancel, shutdown<br/>owns the mutex"]
        Pool["ThreadPool<br/>N worker threads"]
        Queue["FairQueue<br/>ready tasks"]
    end

    subgraph M2["Member 2: Scheduling"]
        Sched["Scheduler<br/>all task state changes"]
    end

    subgraph M4["Member 4: Run state"]
        Run["GraphRun<br/>one per run"]
        Store["OutputStore"]
        Log["EventLogger"]
    end

    Client -->|"add"| Graph
    Client -->|"run, cancel, shutdown"| Exec
    Exec -->|"copies and validates"| Graph
    Exec -->|"creates"| Run
    Exec -->|"starts and joins"| Pool
    Pool -->|"pops a ready task"| Queue
    Pool -->|"claim, complete"| Sched
    Sched -->|"adds ready tasks"| Queue
    Sched -->|"updates"| Run
    Sched -->|"records"| Log
    Run -->|"contains"| Store
    Exec -->|"Result, through a future"| Client
```

## Diagram (text)

```text
                        +----------------+
                        |  Client code   |<---------- Result (future)
                        +----------------+                  |
                          |           |                     |
                      add |           | run / cancel /      |
                          |           | shutdown            |
                          v           v                     |
  MEMBER 1   +--------------+       +------------------------------+
             | Graph        | copy  | DAGExecutor  (owns the mutex)|  MEMBER 3
             | add,validate |<------|                              |
             +--------------+       |  +------------+              |
                                    |  | ThreadPool |  N workers   |
                                    |  +------------+              |
                                    |     |      ^                 |
                                    |     |      | pop             |
                                    |     |  +-----------+         |
                                    |     |  | FairQueue |         |
                                    |     |  +-----------+         |
                                    +-----|------^-----------------+
                           claim/complete |      | ready tasks
                                          v      |
  MEMBER 2                          +------------------------------+
                                    | Scheduler                    |
                                    | all task state changes       |
                                    +------------------------------+
                                          |                |
                                   update |                | record
                                          v                v
  MEMBER 4                   +------------------+  +---------------+
                             | GraphRun         |  | EventLogger   |
                             |  + OutputStore   |  |               |
                             +------------------+  +---------------+
```

---

# 3. One run, step by step

| # | Step | What happens | Under the lock? | Code |
|---|---|---|---|---|
| 1 | **Add** | The client adds tasks to a `Graph` | no | `graph.cpp:68` |
| 2 | **Copy** | `run()` makes a private copy of the graph | no | `executor.cpp:34` |
| 3 | **Validate** | The copy is checked. A bad graph throws an error here, and nothing starts | no | `executor.cpp:35`, `graph.cpp:132` |
| 4 | **Start** | A `GraphRun` is created. Tasks without parents go into the queue. The client gets a future | **yes** | `executor.cpp:44`, `scheduler.cpp:92` |
| 5 | **Claim** | A worker takes a ready task, marks it Running, and collects its inputs | **yes** | `executor.cpp:110`, `scheduler.cpp:119` |
| 6 | **Run** | The worker calls the user's function. An exception is caught and kept | no | `executor.cpp:177` |
| 7 | **Complete** | The worker stores the output, or marks the task Failed and its dependents Skipped | **yes** | `executor.cpp:202`, `scheduler.cpp:145` |
| 8 | **Wake children** | Each child's counter goes down by one. At zero, the child is ready | **yes** | `scheduler.cpp:194`, `:208` |
| 9 | **Release** | Outputs nobody needs are taken out of the store under the lock, and destroyed after it | **both** | `scheduler.cpp:285`, `executor.cpp:242` |
| 10 | **Finish** | When no task remains, one thread builds the `Result` and completes the future | no | `executor.cpp:335`, `:353` |

Steps 5 to 9 repeat for every task. The client may call `validate()` before step 2 to see errors early, but `run()` always does it.

**States of a task:**

```text
Pending ---> Ready ---> Running ---> Succeeded
   |           |           |
   |           |           +-------> Failed
   |           |
   +-----------+-------------------> Cancelled   (the run was cancelled)
   |
   +-------------------------------> Skipped     (a parent failed or was skipped)
```

---

# 4. Threads and locking

**The rule: everything that changes is protected by one mutex. Everything else is read-only, or belongs to one thread.**

## What is shared

| Data | Protection | Code |
|---|---|---|
| List of runs, ready queue, event log, `stopping_` flag | Executor mutex | `executor.hpp:56`–`62` |
| Task states, counters, stored outputs of each run | Executor mutex | `graph_run.hpp:30` |
| The copy of the graph | Read-only (`const`) | `graph_run.hpp`, `graph_run.cpp:7` |
| Task outputs | Read-only (`shared_ptr<const Output>`) | `types.hpp:14` |
| A worker's local variables: inputs, output, error | One thread only | `executor.cpp:103`, `:167` |

Every function whose name ends in `_locked` expects the caller to hold the mutex.

## What we never do under the lock

| Never under the lock | Why | Code |
|---|---|---|
| **Run user functions** | Only one task could run at a time. A task that calls our executor would block itself | `executor.cpp:172`–`193` |
| **Destroy task outputs** | An output's destructor is user code, for the same reason | list declared at `executor.cpp:197`, before the lock at `:202`, so it is destroyed after |
| **Join threads** | The workers need the lock to exit, so we would wait forever | `executor.cpp:428`, `thread_pool.cpp:48` |
| **Copy and validate the graph** | It can be slow | `executor.cpp:33` |
| **Complete the future** | It wakes the client, and can destroy user objects | `executor.cpp:362`, `:387` |

The second rule has a test for the recovery path: an output whose destructor takes the mutex (`test_executor_faults.cpp:822`).

## Why there are no data races

1. **Changes happen one at a time**, because there is one mutex.
2. **A task's output is ready before its child reads it.** The parent stores it under the lock, and the child takes it later under the same lock.
3. **The graph copy never changes** after step 4.
4. **One thread finishes each run.** It claims the run under the lock (`executor.cpp:348`). No task is left, so nobody else touches the run. That is why `finish_run` can read it without the lock.
5. **ThreadSanitizer** found no race: 9 of 9 tests pass. This covers what the tests run. It is not a proof for every possible case.

**The "last finisher wins" counter (L70–71):** two parents finish together, and the child has a counter of 2.

```text
Without a lock                    With our lock
A reads 2                         A: 2 -> 1, not ready
B reads 2                         B: 1 -> 0, ready: schedule the child
A writes 1
B writes 1   -> never ready!      -> scheduled exactly once
```

**Why there is no deadlock:** the library has one lock, so there is no locking order to get wrong. A worker never waits for another task, because only ready tasks are in the queue.

## Limits we know

- With very short tasks, the single lock becomes a noticeable cost.
- `cancel()` does not interrupt a running task. A task that never ends also blocks `shutdown()`.
- `shutdown()` must not be called from inside a task: the worker would wait for itself.
- If two tasks share a variable, the user must protect it.
- The event log keeps growing until the executor is destroyed, unless it is turned off.

---

# 5. Design decisions

| Decision | Why | Rejected alternative |
|---|---|---|
| **Kahn's algorithm** | Gives the order **and** finds cycles, without recursion | Depth-first search: the recursive version can overflow the stack on a deep graph. We test a cycle of 200,000 tasks (`test_graph.cpp:205`) |
| **Number IDs inside** | Finding a task by number is fast | Names everywhere: slower |
| **Private copy of the graph** | The client can edit its graph during a run | Share it with a lock: slower, easier to get wrong |
| **One mutex** | Simple, easier to prove correct, no locking order | One lock per run: less waiting, but more complex |
| **Counter per task** | Finishing a task only looks at its children | Check all parents each time: slower, and wrong without a lock |
| **Queue only ready tasks** | Workers never wait for each other | Queue all tasks and wait for parents: deadlocks with few workers |
| **Graphs take turns** | A small graph is not stuck behind a large one | One common queue: simpler but unfair |
| **Keep errors (`exception_ptr`)** | A failed task does not stop the others, and the original error is kept | Let the exception escape: the program would end |
| **Release outputs early** | Saves memory (L62) | Keep them all: simpler, more memory (L53). See the [open question](FUNCTIONAL_REQUIREMENTS.md#4-open-question-for-the-professor) |
| **Shutdown finishes accepted work** | Every future gets an answer | Stop at once: futures without a result |

---

# 6. Public API

| Call | What it does |
|---|---|
| `graph.add(name, function, parents)` | Adds a task and returns its ID |
| `graph.validate()` | Checks the graph. Throws `std::invalid_argument` if it is wrong |
| `execute_sequential(graph)` | Runs the graph on one thread. This is our reference for testing |
| `DAGExecutor executor(n)` | Starts `n` worker threads |
| `executor.run(graph)` | Starts a run. Returns its ID and a future, without waiting for the tasks |
| `executor.cancel(id)` | Cancels a run. Returns `false` if it is unknown, finished or already cancelled |
| `executor.events()` | Returns a copy of the event log |
| `executor.shutdown()` | Finishes the accepted runs, then stops the workers |
| `result.nodes[id]` | `.state`, `.error` and `.output` of one task |

**Example:**

```cpp
#include <any>
#include <iostream>

#include "dag/executor.hpp"

using namespace dag;

int main() {
    Graph graph;
    graph.add("load", [](const Inputs&) -> Output { return 20; });
    const NodeId twice = graph.add(
        "double", [](const Inputs& in) -> Output { return 2 * std::any_cast<int>(*in[0]); },
        {"load"});

    DAGExecutor executor(4);                     // 4 workers
    RunHandle handle = executor.run(graph);      // does not wait for the tasks
    const Result result = handle.result.get();   // waits for the end

    std::cout << std::any_cast<int>(*result.nodes[twice].output) << '\n';   // 40
}
```
