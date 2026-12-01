# DAG Task Executor

[![Build](https://github.com/LilBar/dag-task-executor/actions/workflows/build.yml/badge.svg)](https://github.com/LilBar/dag-task-executor/actions/workflows/build.yml)

A concurrent task execution engine for directed acyclic graphs (DAG), written
in C++17 using only the standard library.

## Overview

Many workloads (build systems, data pipelines, schedulers) can be described as
a set of tasks with dependencies between them. Such a set forms a **directed
acyclic graph**: a task may only start once all the tasks it depends on have
finished, while independent tasks can run at the same time.

The goal of this project is to build an engine that executes such a graph
**concurrently and correctly** on a pool of worker threads.

## Scope

- Representation of tasks and their dependencies as a DAG.
- A worker thread pool and a task queue, implemented from scratch.
- Concurrent execution of independent tasks while respecting dependencies.
- Cancellation of pending work.
- Correctness testing, including data race detection with ThreadSanitizer.
- Performance benchmarks.

## Technical constraints

- **C++17**, GCC 11+, CMake 3.21+, Linux (Ubuntu).
- Concurrency built only on the standard library: `std::thread`,
  `std::mutex`, `std::condition_variable`, `std::atomic`.
- No external threading library and no unnecessary dependencies.

## Project status

Initial project setup is complete (build system, presets, CI, coding style).
The implementation is in progress.

## Repository structure

```text
include/      public headers of the dag_executor library
src/          library implementation
tests/        test programs
benchmarks/   benchmark programs
examples/     demo programs
```

## Building

On Ubuntu (or WSL2) with GCC 11+ and CMake 3.21+:

```bash
cmake --preset release
cmake --build --preset release -j
ctest --preset release
```

Three build configurations are provided: `debug`, `tsan` (ThreadSanitizer)
and `release`. Full instructions for Windows, macOS and Ubuntu are in
[SETUP.md](SETUP.md).

## Documentation

| Document                             | Contents                                             |
|--------------------------------------|------------------------------------------------------|
| [SETUP.md](SETUP.md)                 | Installation, build, tests, formatting, troubleshooting |
| [CONTRIBUTING.md](CONTRIBUTING.md)   | Team Git workflow, branches, Pull Requests           |

## Team

| Name        | Responsibility |
|-------------|----------------|
| _Member 1_  | _TBD_          |
| _Member 2_  | _TBD_          |
| _Member 3_  | _TBD_          |
| _Member 4_  | _TBD_          |

Course: _TBD_ — Supervisor: _TBD_ — Academic year: _TBD_
