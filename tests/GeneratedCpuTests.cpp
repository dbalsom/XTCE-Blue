// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Daniel Balsom
#include "../src/core/generated_808X/Cpu.h"
#include "../src/core/StubBus.h"
#include "../src/core/CpuSelection.h"
#include "../src/core/test_support/FlatBus.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <type_traits>

using marty::testing::FlatBus;
using Intel = marty::intel::GeneratedCpu;
static_assert(!std::is_polymorphic_v<Intel>);
static_assert(!std::is_polymorphic_v<xtce::generated::Cpu<StubBus>>);

static void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

struct Bus : marty::testing::FlatBus {
    uint64_t access_tick = 0;
    unsigned delay = 0, acknowledgements = 0, writes = 0, reads = 0, lock_edges = 0;
    bool completed = true;
    void startAccess(uint32_t address, BusStatus bus_status, unsigned width) {
        require(completed, "an access must complete before the next T1");
        FlatBus::startAccess(address, bus_status, width);
        access_tick = ticks;
        completed = false;
    }
    bool ready() const { return ticks - access_tick >= delay; }
    uint16_t read() {
        require(!completed && ready(), "read side effect must occur once, after READY");
        completed = true;
        ++reads;
        if (bus_status == BusStatus::InterruptAcknowledge) {
            if (++acknowledgements == 2) {
                irq = false;
            }
            return 0x20;
        }
        return FlatBus::read();
    }
    void write(uint16_t value) {
        require(!completed && ready(), "write side effect must occur once, after READY");
        completed = true;
        ++writes;
        FlatBus::write(value);
    }
    void setLock(bool value) {
        if (value != locked) {
            ++lock_edges;
        }
        FlatBus::setLock(value);
    }
};

static void initialize(Intel& cpu, Bus& bus, std::initializer_list<uint8_t> program) {
    cpu.sr(1) = 0x1000;
    cpu.sr(2) = 0x2000;
    cpu.rw(4) = 0xfffe;
    std::copy(program.begin(), program.end(), bus.memory.begin() + 0x10000);
}

static void continuous(Intel::Model model) {
    Intel whole(model), sliced(model);
    Bus a, b;
    // MOV AX,1234; MOV [0200],AX; LOCK INC word [0200]; IN AL,80;
    // OUT 80,AL; HLT. Memory and port accesses both exercise READY.
    const auto program = {0xb8,0x34,0x12,0xa3,0x00,0x02,0xf0,0xff,0x06,0x00,0x02,
                          0xe4,0x80,0xe6,0x80,0xf4};
    std::vector<uint8_t> bytes(program.begin(), program.end());
    initialize(whole, a, {});
    initialize(sliced, b, {});
    std::copy(bytes.begin(), bytes.end(), a.memory.begin() + 0x10000);
    b.memory = a.memory;
    a.delay = b.delay = 6;
    unsigned waits = 0;
    bool halt_announced = false;
    for (unsigned n = 0; n < 1000; ++n) {
        Intel::Cycle pins;
        whole.clockWithCycles(a, pins);
        require(whole.queueStatus() == pins.queueStatus() && whole.queueByte() == pins.queueByte,
                "CPU queue pins must agree with SST capture");
        waits += pins.t == TState::TWait;
        if (halt_announced) {
            require(pins.t == TState::TIdle && pins.status == uint8_t(BusStatus::Passive) &&
                    !pins.ale && !pins.memory && !pins.io, "bus must be idle immediately after HALT T1");
        }
        else if (pins.status == uint8_t(BusStatus::Halt)) {
            require(pins.t == TState::T1 && pins.ale && !pins.memory && !pins.io,
                    "HALT must announce itself for one T1");
            halt_announced = true;
        }
    }
    require(halt_announced, "CPU must emit the HALT indication");
    for (unsigned n = 0; n < 1000; ++n) {
        sliced.runFor(b, 1);
    }
    require(whole.halted() && sliced.halted(), "continuous program must reach HLT");
    require(a.ticks == 1000 && b.ticks == 1000, "HLT must continue device clocks");
    require(waits > 0, "READY must produce wait clocks");
    require(a.memory[0x200] == 0x35 && a.memory[0x201] == 0x12, "memory writes and locked RMW");
    require(a.writes == (model == Intel::Model::Intel8088 ? 5u : 3u), "one write per completed bus transaction");
    require(a.lock_edges == 2 && !a.locked, "LOCK must assert and release");
    require(a.memory == b.memory && a.reads == b.reads && a.writes == b.writes,
            "batch and individual clocks must have identical bus effects");
    require(std::equal(std::begin(whole.registers_), std::end(whole.registers_), std::begin(sliced.registers_)),
            "batch and individual clocks must have identical registers");
    require(std::equal(whole.queue.begin(), whole.queue.end(), sliced.queue.begin(), sliced.queue.end()),
            "batch and individual clocks must have identical queues");
}

static void lockReleaseBeforeModRM(Intel::Model model) {
    Intel cpu(model);
    Bus bus;
    initialize(cpu, bus, {});
    // LOCK MOV AL,AL followed by ADD. Keep the ADD ModR/M byte out of the queue.
    const std::array<uint8_t, 4> bytes{0xf0, 0x88, 0xc0, 0x00};
    cpu.setPrefetchQueue(bytes.begin(), bytes.end());
    bus.delay = 12;
    for (unsigned n = 0; n < 32; ++n) {
        const bool was_locked = bus.locked;
        Intel::Cycle pins;
        cpu.clockWithCycles(bus, pins);
        if (pins.queueStatus() == uint8_t(QueueReadState::FirstByte) && pins.queueByte == 0x00) {
            require(was_locked && bus.reads == 0, "ADD follows LOCK with its ModR/M fetch outstanding");
            require(!pins.lock && !bus.locked, "LOCK releases on the next opcode before its ModR/M arrives");
            return;
        }
    }
    require(false, "ADD opcode reached the loader");
}

static void interrupt(Intel::Model model, bool nmi) {
    Intel cpu(model);
    Bus bus;
    initialize(cpu, bus, {0xfb,0xf4,0x40,0xf4}); // STI; HLT; INC AX; HLT
    const unsigned vector = nmi ? 2 : 0x20;
    bus.memory[vector * 4] = 0x00;
    bus.memory[vector * 4 + 1] = 0x01;
    bus.memory[vector * 4 + 2] = 0x00;
    bus.memory[vector * 4 + 3] = 0x10;
    bus.memory[0x10100] = 0x43; // INC BX
    bus.memory[0x10101] = 0xcf; // IRET
    for (unsigned n = 0; n < 1000 && !cpu.halted(); ++n) {
        cpu.clock(bus);
    }
    require(cpu.halted() && cpu.ax() == 0, "HLT must not execute the following instruction");
    if (nmi) {
        cpu.setNmiLine(true);
        cpu.clock(bus);
        cpu.setNmiLine(false);
        cpu.runFor(bus, 100);
        require(cpu.halted() && cpu.rw(3) == 0, "a one-clock NMI pulse must not wake HLT");
        cpu.setNmiLine(true);
    }
    else {
        bus.irq = true;
    }
    cpu.runFor(bus, 2000);
    require(cpu.rw(3) == 1 && cpu.ax() == 1 && cpu.halted(), "interrupt must wake HLT, run handler and return");
    require(bus.acknowledgements == (nmi ? 0u : 2u), "INTR requires two acknowledges; NMI requires none");
    require(!bus.locked && bus.lock_edges == (nmi ? 0u : 2u),
            "INTR releases the bus lock after its second acknowledge so DMA can resume");
    require(cpu.rw(4) == 0xfffe, "IRET must restore SP");
    require(cpu.flags() & 0x200, "IRET must restore IF");
    if (nmi) {
        cpu.runFor(bus, 200);
        require(cpu.rw(3) == 1, "a held NMI line must not retrigger");
    }
}

static void debugAdapter(bool cycle_logging) {
    xtce::generated::Cpu<StubBus> cpu;
    cpu.setRegister(Register::CS, 0x1000);
    const uint8_t program[] = {0xb8,0x11,0x11,0x40,0xf9,0xf4};
    std::copy(std::begin(program), std::end(program), cpu.getBus()->ram() + 0x10000);
    cpu.setBreakpoint(0x1000, 4);
    cpu.setLogInstructions(true);
    cpu.setCycleLogging(cycle_logging);
    cpu.setCycleLogCapacity(7);
    const auto result = cpu.run_for(1000);
    require(result == xtce::generated::Cpu<StubBus>::RunResult::BreakpointHit, "CS:IP breakpoint must stop a batch");
    require(cpu.getRegister(Register::AX) == 0x1112, "breakpoint must retire the preceding INC");
    require(cpu.getInstructionPointer() == 4, "debugger IP must identify the breakpoint");
    require(!(cpu.getRegister(Register::FLAGS) & 1), "breakpoint must precede STC's side effect");
    require(cpu.getCycleLogSize() == (cycle_logging ? 7 : 0), "cycle log must be opt-in and bounded");
    const auto history = cpu.getHistory(10);
    require(history.size() == 2 && history[0].cs == 0x1000 && history[0].ip == 3 && history[1].ip == 0,
            "history must retain addresses and list the newest instruction first");
    cpu.clearBreakpoint();
    cpu.stepToNextInstruction();
    require(cpu.getRegister(Register::FLAGS) & 1, "single step must execute STC");
    cpu.run_for(100);
    require(cpu.isHalted(), "resume must preserve execution state");
    cpu.reset();
    require(cpu.cycle() == 0 && cpu.getRegister(Register::CS) == 0xffff, "reset must reset CPU state");
    require(cpu.getBus()->ram()[0x10000] == 0xb8, "CPU reset must preserve host memory");
    cpu.setRegister(Register::CS, 0x1000);
    cpu.stepToNextInstruction();
    require(cpu.getRegister(Register::AX) == 0x1111 && cpu.getInstructionPointer() == 3,
            "step from reset must execute the first MOV");
}

static void interruptShadow(std::initializer_list<uint8_t> program, uint16_t expected_ip, bool pending_at_reset) {
    Intel cpu(Intel::Model::Intel8088);
    Bus bus;
    initialize(cpu, bus, program);
    cpu.ax() = 0x2000;
    cpu.flags() = pending_at_reset ? 0xf002 : 0xf202;
    cpu.rw(4) = 0xfffc;
    bus.memory[0x2fffc] = 0;
    bus.memory[0x2fffd] = 0x20;
    bus.memory[0x80] = 0;
    bus.memory[0x81] = 1;
    bus.memory[0x82] = 0;
    bus.memory[0x83] = 0x10;
    bus.memory[0x10100] = 0xf4; // Handler stops with its return frame intact.
    bus.irq = pending_at_reset;
    for (unsigned n = 0; n < 1000 && !cpu.halted(); ++n) {
        cpu.clock(bus);
        if (!pending_at_reset && cpu.instructionCount() == 1) {
            bus.irq = true;
        }
    }
    require(bus.acknowledgements == 2 && cpu.halted(), "interrupt after shadow must enter the handler");
    const unsigned stack = 0x20000 + cpu.rw(4);
    const unsigned saved_ip = bus.memory[stack] | (bus.memory[stack + 1] << 8);
    require(saved_ip == expected_ip, "STI and segment loads must allow the following instruction before INTR");
}

static void trap() {
    Intel cpu(Intel::Model::Intel8088);
    Bus bus;
    initialize(cpu, bus, {0x40,0xf4}); // INC AX; HLT
    cpu.flags() = 0xf102;
    bus.memory[4] = 0;
    bus.memory[5] = 1;
    bus.memory[6] = 0;
    bus.memory[7] = 0x10;
    bus.memory[0x10100] = 0xf4;
    for (unsigned n = 0; n < 1000 && !cpu.halted(); ++n) {
        cpu.clock(bus);
    }
    require(cpu.halted() && cpu.instructionPointer() == 0x100 && cpu.ax() == 1,
            "TF must trap after completing the instruction");
    require(bus.acknowledgements == 0 && !(cpu.flags() & 0x100), "trap must clear TF without INTA");
    require(bus.memory[0x2fff8] == 1 && bus.memory[0x2fff9] == 0, "trap return IP must follow INC");
}

static void flagsWriteback(Intel::Model model) {
    Intel cpu(model);
    Bus bus;
    initialize(cpu, bus, {0x9d, 0xf5, 0x9c, 0xf4}); // POPF; CMC; PUSHF; HLT
    cpu.flags() = 0xf002;
    bus.memory[0x2fffe] = 0xd7;
    bus.memory[0x2ffff] = 0xfe;
    const auto code = bus.memory.begin() + 0x10000;
    cpu.setPrefetchQueue(code, code + 4);

    Intel::Cycle pins;
    const auto popfWrite = Intel::mc_instruction_table[0x9d].entry[0] + 2; // 03E: OPR -> F, RNI
    for (int n = 0; n < 100; ++n) {
        cpu.clockWithCycles(bus, pins);
        if (pins.microcodePointer == popfWrite) {
            break;
        }
    }
    require(pins.microcodePointer == popfWrite && cpu.flags() == 0xf002 && !pins.interruptFlag,
            "POPF must issue the F write while the old FLAGS and IF are still visible");
    require(cpu.queueStatus() == 1 && cpu.queueByte() == 0xf5, "CMC must overlap the retiring POPF");
    cpu.clockWithCycles(bus, pins);
    require(cpu.flags() == 0xfed6 && pins.interruptFlag,
            "the next clock must latch POPF and complement its new CF");
    cpu.runFor(bus, 200);
    require(cpu.halted() && bus.memory[0x2fffe] == 0xd6 && bus.memory[0x2ffff] == 0xfe,
            "PUSHF must see both writes, including the preserved POPF bits");
}

static void popfBeforeFarReturn(Intel::Model model) {
    Intel cpu(model);
    Bus bus;
    initialize(cpu, bus, {0x9d, 0xcb, 0xf4}); // POPF; RETF; HLT
    cpu.rw(4) = 0xfff8;
    const uint8_t stack[] = {0xd7, 0xf8, 2, 0, 0, 0x10}; // FLAGS, IP, CS
    std::copy(std::begin(stack), std::end(stack), bus.memory.begin() + 0x2fff8);
    const auto code = bus.memory.begin() + 0x10000;
    cpu.setPrefetchQueue(code, code + 3);
    cpu.runFor(bus, 200);
    require(cpu.halted() && cpu.rw(4) == 0xfffe && cpu.flags() == 0xf8d7,
            "RETF's internal carry write must preserve the CF written by the preceding POPF");
}

static void aluFlagsWriteback(Intel::Model model) {
    Intel cpu(model);
    Bus bus;
    initialize(cpu, bus, {0x04, 1, 0x14, 0, 0xf4}); // ADD AL,1; ADC AL,0; HLT
    cpu.ax() = 0xff;
    const auto code = bus.memory.begin() + 0x10000;
    cpu.setPrefetchQueue(code, code + 4);
    Intel::Cycle pins;
    const auto addWrite = Intel::mc_instruction_table[0x04].entry[0] + 3; // 01B: SIGMA -> M, RNI, FLAGS
    for (int n = 0; n < 100 && pins.microcodePointer != addWrite; ++n) {
        cpu.clockWithCycles(bus, pins);
    }
    require(pins.microcodePointer == addWrite && cpu.flags() == 0xf002, "ADD must issue its FLAGS write first");
    cpu.clock(bus);
    require(cpu.flags() == 0xf057, "ADD's carry, parity, auxiliary carry and zero must latch together");
    cpu.runFor(bus, 200);
    require(cpu.halted() && cpu.ax() == 1, "ADC must consume the carry from the preceding ADD");
}

static void selection() {
    require(cpuSelectionId({}) == "generated-8088", "default selection must use generated 8088");
    const auto interpreted = parseCpuSelection("interpreted", "8088");
    validateMachineCpu(interpreted);
    require(cpuSelectionId(interpreted) == "interpreted-8088", "explicit interpreted override must remain available");
    validateMachineCpu(parseCpuSelection("generated", "8088"));
    validateMachineCpu(parseCpuSelection("generated", "8086"));
    validateMachineCpu(parseCpuSelection("interpreted", "8086"));
    require(cpuFamily(CpuModel::Intel8086) == CpuFamily::Intel && cpuFamily(CpuModel::NecV30) == CpuFamily::Nec,
            "sibling models must share family identity");
    for (const auto selection : {CpuSelection{CpuExecution::Interpreted, CpuModel::NecV20},
                                CpuSelection{CpuExecution::Interpreted, CpuModel::NecV30}}) {
        bool rejected = false;
        try { validateMachineCpu(selection); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "unavailable model must be rejected, never silently substituted");
    }
}

int main() {
    selection();
    for (const auto model : {Intel::Model::Intel8088, Intel::Model::Intel8086}) {
        continuous(model);
        lockReleaseBeforeModRM(model);
        flagsWriteback(model);
        popfBeforeFarReturn(model);
        aluFlagsWriteback(model);
        interrupt(model, false);
        interrupt(model, true);
    }
    interruptShadow({0xfb,0x40,0xf4}, 2, true);       // STI; INC AX; HLT
    interruptShadow({0x8e,0xd0,0x40,0xf4}, 3, false); // MOV SS,AX; INC AX; HLT
    interruptShadow({0x17,0x40,0xf4}, 2, false);      // POP SS; INC AX; HLT
    interruptShadow({0x8e,0xd8,0x40,0xf4}, 3, false); // MOV DS,AX; INC AX; HLT
    interruptShadow({0x07,0x40,0xf4}, 2, false);      // POP ES; INC AX; HLT
    trap();
    debugAdapter(false);
    debugAdapter(true);
    std::puts("Generated CPU integration tests passed.");
}
