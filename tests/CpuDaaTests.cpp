#include "../src/core/interpreted_808X/Cpu.h"
#include "../src/core/StubBus.h"
#include "../src/frontend/SingleStep.h"

#include <cstdio>
#include <cstdlib>

static void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

static void daaByteOperand() {
    struct Case {
        uint16_t ax;
        uint16_t flags;
        uint16_t expected_ax;
        uint16_t expected_flags;
    };
    // First two cases are 8088 SingleStepTests 27.MOO.gz cases 0 and 1.
    // The rest cover adjustment thresholds, byte wrapping and undefined OF.
    const Case cases[] = {
        {0x162c, 0xfcc7, 0x1692, 0xfc93},
        {0x4a40, 0xf047, 0x4aa0, 0xf887},
        {0x557a, 0xf002, 0x5580, 0xf892},
        {0x55fa, 0xf002, 0x5560, 0xf017},
        {0x559a, 0xf012, 0x55a0, 0xf096},
        {0x559a, 0xf002, 0x5500, 0xf057},
        {0x5500, 0xf002, 0x5500, 0xf046},
        {0x551a, 0xf003, 0x5580, 0xf893},
    };

    Cpu<StubBus> cpu;
    for (const uint16_t tmpa_high : {0x0000, 0xab00, 0xff00}) {
        for (std::size_t i = 0; i < 2 * std::size(cases); ++i) {
            const auto& test = cases[i % std::size(cases)];
            const bool prefixed = i >= std::size(cases);
            cpu.reset();
            cpu.getBus()->reset();
            cpu.setRegister(Register::CS, 0x1000);
            cpu.setRegister(Register::PC, 0x0100);
            cpu.setRegister(Register::AX, test.ax);
            cpu.setRegister(Register::FLAGS, test.flags);
            cpu.setRegister(Register::TMPA, tmpa_high);
            cpu.getBus()->ram()[0x10100] = prefixed ? 0x26 : 0x27;
            if (prefixed) {
                cpu.getBus()->ram()[0x10101] = 0x27;
            }
            // Leave a flag-changing ADD (00 00) after DAA to detect overstepping.

            const auto step = runSingleStep(cpu, prefixed ? 2 : 1);
            require(step.completed, "DAA must reach the next first-byte queue status");

            require(cpu.getRegister(Register::AX) == test.expected_ax,
                    "DAA must adjust AL, preserve AH and ignore stale tmpaH");
            if (cpu.getRegister(Register::FLAGS) != test.expected_flags) {
                std::fprintf(stderr, "FAIL: AX=%04X FLAGS=%04X tmpaH=%04X: expected FLAGS=%04X, got %04X\n",
                             test.ax, test.flags, tmpa_high, test.expected_flags,
                             cpu.getRegister(Register::FLAGS));
                std::exit(1);
            }
            require(cpu.getInstructionPointer() == (prefixed ? 0x0102 : 0x0101),
                    "the runner must stop at the instruction immediately after DAA");
        }
    }
}

int main() {
    daaByteOperand();
    std::puts("DAA and SingleStepTests runner regressions passed.");
}
