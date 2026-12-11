
#include <chrono>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <thread>

#include "dag/executor.hpp"

using namespace dag;

int main() {
    constexpr std::size_t workers = 8;
    constexpr int idle_seconds = 5;
    constexpr double target = 5.0;

    // Create the executor with event logging disabled.
    DAGExecutor executor(workers, false);

    // Allow worker threads to initialize and enter waiting.
    std::this_thread::sleep_for(
        std::chrono::milliseconds(500)
    );

    // Start measuring.
    const auto wall_start =
        std::chrono::steady_clock::now();

    const auto cpu_start = std::clock();

    // Do not submit any tasks.
    std::this_thread::sleep_for(
        std::chrono::seconds(idle_seconds)
    );

    // Stop measuring.
    const auto cpu_end = std::clock();

    const auto wall_end =
        std::chrono::steady_clock::now();

    if (cpu_start == static_cast<std::clock_t>(-1) ||
        cpu_end == static_cast<std::clock_t>(-1)) {
        std::cerr << "CPU time measurement unavailable\n";
        return 1;
    }

    // Calculate elapsed wall-clock time.
    const double wall_time =
        std::chrono::duration<double>(
            wall_end - wall_start
        ).count();

    // Calculate CPU time consumed by the process.
    const double cpu_time =
        static_cast<double>(cpu_end - cpu_start)
        / CLOCKS_PER_SEC;

    // CPU utilization relative to one core.
    const double cpu_usage =
        (cpu_time / wall_time) * 100.0;

    const bool passed = cpu_usage <= target;

    std::cout << std::fixed << std::setprecision(6);

    std::cout << "Workers: " << workers << '\n';

    std::cout << "Wall-clock time: "
              << wall_time << " s\n";

    std::cout << "CPU time: "
              << cpu_time << " s\n";

    std::cout << "Idle CPU usage: "
              << cpu_usage << " %\n";

    std::cout << "Target: <= "
              << target << " %\n";

    std::cout << "Result: "
              << (passed ? "PASS" : "FAIL") << '\n';

    executor.shutdown();

    return passed ? 0 : 1;
}
