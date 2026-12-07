// SPDX-License-Identifier: MIT
#include "../src/core/Machine.h"

#include <cstdio>
#include <cstdlib>

int main() {
    Machine interpreted({CpuExecution::Interpreted, CpuModel::Intel8088});
    Machine generated({CpuExecution::Generated, CpuModel::Intel8088});
    interpreted.setCycleLogCapacity(2500);
    generated.setCycleLogCapacity(2500);
    interpreted.setCycleLogging(true);
    generated.setCycleLogging(true);
    interpreted.run_for(2000 * 3);
    generated.run_for(2000 * 3);

    const auto& expected = interpreted.getCycleLogBuffer();
    const auto& actual = generated.getCycleLogBuffer();
    if (expected.size() != actual.size()) {
        std::fprintf(stderr, "cycle log lengths differ: %zu vs %zu\n", expected.size(), actual.size());
        return EXIT_FAILURE;
    }
    std::string expected_line, actual_line;
    for (size_t i = 0; i < expected.size(); ++i) {
        interpreted.formatCycleLogEntry(expected[i], expected_line);
        generated.formatCycleLogEntry(actual[i], actual_line);
        if (expected[i] != actual[i] || expected_line != actual_line) {
            std::fprintf(stderr, "cycle %zu interpreted: %s\ncycle %zu generated:   %s\n",
                         i, expected_line.c_str(), i, actual_line.c_str());
            return EXIT_FAILURE;
        }
    }

    interpreted.setCycleLogCapacity(1000);
    generated.setCycleLogCapacity(1000);
    for (int chunk = 0; chunk < 100; ++chunk) {
        const uint64_t interpreted_start = interpreted.cycleCount();
        const uint64_t generated_start = generated.cycleCount();
        interpreted.beginCycleLogFrame();
        generated.beginCycleLogFrame();
        interpreted.run_for(1000 * 3);
        generated.run_for(1000 * 3);
        interpreted.endCycleLogFrame();
        generated.endCycleLogFrame();
        if (interpreted.cycleCount() - interpreted_start != 1000 ||
            generated.cycleCount() - generated_start != 1000) {
            std::fprintf(stderr, "machine trace stopped before chunk %d completed\n", chunk);
            return EXIT_FAILURE;
        }
        const auto& expected_tail = interpreted.getCycleLogBuffer();
        const auto& actual_tail = generated.getCycleLogBuffer();
        if (expected_tail.size() != actual_tail.size()) {
            std::fprintf(stderr, "deferred cycle log lengths differ in chunk %d: %zu vs %zu\n",
                         chunk, expected_tail.size(), actual_tail.size());
            return EXIT_FAILURE;
        }
        for (size_t i = 0; i < expected_tail.size(); ++i) {
            interpreted.formatCycleLogEntry(expected_tail[i], expected_line);
            generated.formatCycleLogEntry(actual_tail[i], actual_line);
            if (expected_tail[i] != actual_tail[i] || expected_line != actual_line) {
                std::fprintf(stderr, "chunk %d line %zu interpreted: %s\ngenerated: %s\n",
                             chunk, i, expected_line.c_str(), actual_line.c_str());
                return EXIT_FAILURE;
            }
        }
    }
    std::puts("Both cores produced the same full and deferred machine traces.");
}
