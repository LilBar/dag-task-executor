#include <array>
#include <cstdlib>
#include <iostream>

int main() {
    // Model both workers in one thread so the demonstration has defined behavior.
    // Each worker reads the join counter and later writes its decremented value.
    // Choose the two positions for worker A to enumerate all six legal interleavings.
    int interleavings = 0;
    int lost_updates = 0;
    for (int first_a = 0; first_a < 3; ++first_a) {
        for (int second_a = first_a + 1; second_a < 4; ++second_a) {
            int remaining = 2;
            int ready_transitions = 0;
            std::array<int, 2> observed{};
            std::array<bool, 2> has_read{};
            for (int step = 0; step < 4; ++step) {
                const int worker = step == first_a || step == second_a ? 0 : 1;
                if (has_read[worker]) {
                    remaining = observed[worker] - 1;
                    ready_transitions += remaining == 0;
                } else {
                    observed[worker] = remaining;
                    has_read[worker] = true;
                }
            }
            ++interleavings;
            lost_updates += remaining == 1 && ready_transitions == 0;
        }
    }

    // Under the executor mutex, each decrement and readiness check happens together.
    int remaining = 2;
    int ready_transitions = 0;
    for (int completed = 0; completed < 2; ++completed) {
        ready_transitions += --remaining == 0;
    }

    std::cout << "Split read/write: " << lost_updates << '/' << interleavings
              << " interleavings lose a decrement and strand the join\n"
              << "Serialized completion: remaining=" << remaining
              << ", ready transitions=" << ready_transitions << '\n';
    return interleavings == 6 && lost_updates == 4 && remaining == 0 && ready_transitions == 1
               ? EXIT_SUCCESS
               : EXIT_FAILURE;
}
