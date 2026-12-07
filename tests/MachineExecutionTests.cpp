// SPDX-License-Identifier: MIT
#include "../src/core/Machine.h"

#include <cstdio>
#include <cstdlib>

static void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(EXIT_FAILURE);
    }
}

static void initialize(Machine& machine, uint8_t opcode) {
    machine.resetMachine();
    machine.registers()[reg_to_idx(Register::CS)] = 0x1000;
    // Both ADD AL,AL (00 C0) and INC AX (FF C0) are valid instructions.
    for (unsigned offset = 0; offset < 64; offset += 2) {
        machine.ram()[0x10000 + offset] = opcode;
        machine.ram()[0x10001 + offset] = 0xc0;
    }
    machine.ram()[0x10040] = 0xcd;
    machine.ram()[0x10041] = 0x19;
    machine.setSoftwareInterruptBreakpoint(0x19);
    machine.run();
}

static void offRailsIsOptIn(CpuSelection selection, uint8_t opcode) {
    Machine machine(selection);
    initialize(machine, opcode);
    machine.run_for(3000 * 3);
    require(machine.getState() == MachineState::BreakpointHit && machine.breakpointHit(),
            "default settings must execute all 32 repeated opcodes and reach INT 19h");
    require(machine.getStateString() == "Breakpoint Hit", "real breakpoints retain their status");

    machine.setOffRailsDetection(true);
    initialize(machine, opcode); // Reset must preserve the configured option.
    machine.run_for(3000 * 3);
    require(machine.getState() == MachineState::OffRails && !machine.breakpointHit(),
            "enabled detection must stop separately from a breakpoint");
    require(machine.getStateString() == "Off Rails", "the status must identify the heuristic");

    machine.setOffRailsDetection(false);
    machine.run();
    machine.run_for(3000 * 3);
    require(machine.getState() == MachineState::BreakpointHit && machine.breakpointHit(),
            "disabling detection must allow the remaining opcodes to reach INT 19h");
}

int main() {
    for (const auto selection : {
             CpuSelection{CpuExecution::Interpreted, CpuModel::Intel8088},
             CpuSelection{CpuExecution::Interpreted, CpuModel::Intel8086},
             CpuSelection{CpuExecution::Generated, CpuModel::Intel8088},
             CpuSelection{CpuExecution::Generated, CpuModel::Intel8086},
             CpuSelection{CpuExecution::Generated, CpuModel::NecV20},
             CpuSelection{CpuExecution::Generated, CpuModel::NecV30}}) {
        offRailsIsOptIn(selection, 0x00);
        offRailsIsOptIn(selection, 0xff);
    }
    std::puts("Machine off-rails detection is opt-in and reports a distinct stop reason on every CPU.");
}
