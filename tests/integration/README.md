# Production Integration Tests

## Overview

The integration tests verify the interaction between the Graph, Scheduler, DAGExecutor, ThreadPool, FairQueue, GraphRun, OutputStore and EventLogger production components.

All integration test suites are permanently registered with CTest. No temporary dependency implementations are required.

## Integration Test Suites

| Executable | Responsibility |
|---|---|
| `test_executor` | Executor functionality and concurrency |
| `test_executor_faults` | Infrastructure exception recovery |
| `test_scheduler` | Scheduler behavior |
| `test_scheduler_faults` | Scheduler exception safety |
| `test_graph_parallel` | Parallel graph execution |

## Executor Functional Coverage

1. Zero-worker rejection
2. Empty graph execution
3. Single task execution
4. Task exception handling
5. Multiple graph runs
6. Graceful and repeated shutdown
7. Submission rejection after shutdown
8. Null graph rejection
9. Parallel task execution
10. Worker thread reuse
11. Concurrent graph submissions
12. Cancellation during execution
13. Graph snapshot isolation
14. Round-robin fair scheduling

## Executor Infrastructure Recovery Coverage

1. User-thrown `std::bad_alloc` remains an ordinary task failure.
2. Output allocation failure and subsequent worker reuse.
3. Persistent allocation failure and graceful shutdown.
4. Isolation of infrastructure failures from unrelated graph runs.
5. Cancellation reservation failure before state mutation.
6. Output and finalization allocation-failure sweep.
7. Dependency allocation-failure sweep.
8. Concurrent emergency recovery with other running tasks.
9. Output destruction outside the executor mutex during recovery.

## Infrastructure Recovery Contract

Infrastructure exceptions are distinguished from ordinary task exceptions.

When an infrastructure failure occurs after run admission:

- The first infrastructure exception is preserved.
- Pending and Ready nodes are cancelled.
- Queued work belonging to the affected run is removed.
- Other running tasks retain responsibility for their terminal transitions.
- Emergency Scheduler bookkeeping avoids dynamic allocation.
- Stored outputs are retained for safe destruction outside the executor mutex.
- The run's future reports the infrastructure exception.
- Unrelated runs can continue executing.
- Shutdown drains accepted runs and joins worker threads.

Event logging is best-effort. Diagnostic allocation failures do not interrupt scheduling, and incomplete event collection is recorded internally.

## Production Verification

### Final Recovery Branch

The final Executor recovery branch is based on main after
the integration of PR #7 and PR #8.

| Component | Commit |
|---|---|
| Main baseline | `17d0a31` |
| Executor infrastructure recovery | `49a3459` |
| Original Executor recovery commit | `570b2b0` |
| Scheduler recovery and compatibility fix | `995433b` |
| Run lifecycle and event logging | `d307e43` |
| Preserved integration snapshot | `cbc7ee2` |

Testing environment: Apple Silicon M5, macOS, AppleClang 21,
C++17, CMake and macOS 26.5 SDK.

| Final verification | Result |
|---|---|
| Debug | 9/9 passed |
| Release | 9/9 passed |
| ThreadSanitizer | 9/9 passed |
| AddressSanitizer and UndefinedBehaviorSanitizer | 9/9 passed |
| Executor functional coverage | 14 test functions passed |
| Executor fault-injection coverage | 9 test functions passed |
| Dependency allocation-failure sweep | 9 failure points exercised |

No sanitizer diagnostics were reported in the completed local
verification runs.

### Earlier Integration Stress Testing

The following results were obtained on earlier production
integration snapshots.

| Verification | Snapshot | Result |
|---|---|---|
| Debug full stress | `c4c414f` | 900/900 passed |
| ASan/UBSan full stress | `c4c414f` | 900/900 passed |
| Lifecycle Debug stress | `4de7bbe` | 100/100 passed |
| Lifecycle ASan/UBSan stress | `4de7bbe` | 100/100 passed |
| Extended TSan stress | `4de7bbe` | 716 successful executions before manual interruption |
| Executor fault TSan stress | `e7f9d7f` | 10/10 passed |
| Parallel graph TSan stress | `e7f9d7f` | 10/10 passed |

The extended TSan stress run was manually interrupted due to
laptop heating. It is not claimed as a completed stress run.
No sanitizer diagnostics were reported in the captured output.

All production verification uses the actual project
implementations without temporary dependency stubs.

### Linux Verification

The existing GitHub Actions workflow runs Debug, Release and
ThreadSanitizer on Ubuntu 24.04.

Final pull request CI results are pending.

Explicit LeakSanitizer activation is unsupported by the local
AppleClang runtime. Combined Linux leak-detection verification
remains pending.

## Running the Tests

From the repository root, configure and build using the Debug preset:

    cmake --preset debug
    cmake --build --preset debug -j 4
    ctest --preset debug --output-on-failure

Run the Executor-specific suites:

    ctest --preset debug -R '^test_executor(_faults)?$' -V

Run repeated stress testing:

    ctest --preset debug --repeat until-fail:100 --output-on-failure

Run Release verification:

    cmake --preset release
    cmake --build --preset release -j 4
    ctest --preset release --output-on-failure

Run ThreadSanitizer verification:

    cmake --preset tsan
    cmake --build --preset tsan -j 4
    ctest --preset tsan --output-on-failure

Use compiler and SDK overrides during configuration if required by the local development environment.

Each registered test executable has a 60-second CTest timeout to prevent indefinite hangs.

## Known Limitations

- Partial worker startup failure cleanup has been reviewed but has not been experimentally triggered.
- Allocation-failure tests exercise selected allocation paths rather than every possible system resource failure.
- Explicit LeakSanitizer activation is unsupported by the tested AppleClang runtime. Leak detection should be verified in a supported environment.
- Successful stress and sanitizer testing provides evidence of correctness but does not prove the absence of all concurrency or memory defects.
