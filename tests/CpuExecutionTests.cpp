// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Daniel Balsom
#include "../src/core/interpreted_808X/Cpu.h"
#include "../src/core/generated_808X/Cpu.h"
#include "../src/core/StubBus.h"
#include "../src/core/test_support/SstBus.h"
#include "../src/core/Log.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <type_traits>

using Interpreted = Cpu<StubBus>;
using Generated = xtce::generated::Cpu<StubBus>;
static_assert(std::is_same_v<Interpreted::RunResult, Generated::RunResult>);
static_assert(!std::is_polymorphic_v<cpu::ExecutionControl>);

static void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

template<class Core>
static void initialize(Core& cpu, std::initializer_list<uint8_t> program) {
    cpu.reset();
    cpu.setRegister(Register::CS, 0x1000);
    cpu.setRegister(Register::SS, 0x2000);
    cpu.setRegister(Register::SP, 0xfffe);
    std::copy(program.begin(), program.end(), cpu.getBus()->ram() + 0x10000);
}

template<class Core>
static void dasAfterWordAdd(Core& cpu) {
    initialize(cpu, {0x01, 0xc0, 0x2f, 0xf4}); // ADD AX,AX; DAS; HLT
    cpu.setRegister(Register::AX, 0x0a30);
    cpu.run_for(100);
    // ADD leaves a nonzero tmpaH. AL=60h and both adjustment flags are clear.
    require(cpu.getRegister(Register::AX) == 0x1460, "DAS must ignore tmpaH left by ADD");
    require((cpu.getRegister(Register::FLAGS) & 0x0011) == 0, "DAS must leave CF and AF clear");
}

template<class Core>
static void byteMemoryRead(Core& cpu, uint16_t expected_opr) {
    initialize(cpu, {0xa0, 0x00, 0x02, 0xf4}); // MOV AL,[0200h]; HLT
    cpu.setRegister(Register::DS, 0);
    cpu.setRegister(Register::AX, 0xa512);
    cpu.getBus()->ram()[0x0200] = 0x40;
    cpu.getBus()->ram()[0x0201] = 0x78;
    cpu.run_for(80);
    require(cpu.getRegister(Register::AX) == 0xa540, "byte load must preserve AH");
    require(cpu.getRegister(Register::OPR) == expected_opr, "byte load must latch the CPU-specific OPR high byte");
}

template<class Core>
static void jumpThroughByteRegister(Core& cpu) {
    // Undefined FE /4 exposes the whole register operand as the jump target.
    for (const uint8_t modrm : {0xe0, 0xe4}) { // JMP AL, JMP AH
        initialize(cpu, {0xfe, modrm});
        cpu.setRegister(Register::AX, 0xa0d1);
        const uint16_t target = modrm == 0xe0 ? 0xa0d1 : 0xd1a0;
        cpu.setBreakpoint(0x1000, target);
        require(cpu.run_for(100) == Core::RunResult::BreakpointHit,
                "byte-register jump must preserve both bytes with the selected byte low");
        cpu.clearBreakpoint();
    }
}

template<class Core>
static void cliBlocksPendingIntr(Core& cpu) {
    initialize(cpu, {0xfa, 0x43, 0xfb, 0x41, 0xf4}); // CLI; INC BX; STI; INC CX; HLT
    cpu.setRegister(Register::FLAGS, 0xf202);
    auto* bus = cpu.getBus();
    bus->irq = false;
    auto* ram = bus->ram();
    ram[0x80] = 0;
    ram[0x81] = 1;
    ram[0x82] = ram[0x83] = 0;
    ram[0x100] = 0xf4; // Vector 20h handler halts with the return frame intact.

    for (int i = 0; i < 50 && cpu.instructionCount() == 0; ++i) {
        cpu.run_for(1);
    }
    require(cpu.instructionCount() == 1 && (cpu.getRegister(Register::FLAGS) & 0x200),
            "assert INTR after CLI decodes while IF is still set");
    bus->irq = true;
    cpu.run_for(300);
    bus->irq = false;
    require(cpu.getRegister(Register::CS) == 0, "STI must eventually admit the pending INTR");
    const auto stack = 0x20000 + cpu.getRegister(Register::SP);
    require(ram[stack] == 4 && ram[stack + 1] == 0, "INTR must wait through CLI, STI and the following INC");
}

template<class Core>
static void segmentLoadTrapShadow(Core& cpu) {
    auto check = [&](std::initializer_list<uint8_t> program, uint16_t expectedBX) {
        initialize(cpu, program);
        cpu.setRegister(Register::BX, 0);
        cpu.setRegister(Register::FLAGS, 0xf102); // TF set
        auto* ram = cpu.getBus()->ram();
        ram[4] = 0;
        ram[5] = 1;
        ram[6] = ram[7] = 0;
        ram[0x100] = 0xf4; // Let the final stack write complete in the INT 1 handler.
        cpu.run_for(300);
        require(cpu.getRegister(Register::CS) == 0 && cpu.getRegister(Register::BX) == expectedBX,
                "a deferred single-step must reach INT 1 even when the next instruction is HLT");
        const auto stack = 0x20000 + cpu.getRegister(Register::SP);
        require(ram[stack] == program.size() && ram[stack + 1] == 0,
                "a segment load must defer single-step through exactly one following instruction");
    };
    check({0x8e, 0xd8, 0x43}, 1); // MOV DS,AX; INC BX
    check({0x07, 0x43}, 1);       // POP ES; INC BX
    check({0x8e, 0xd8, 0xf4}, 0); // MOV DS,AX; HLT
    check({0x07, 0xf4}, 0);       // POP ES; HLT
}

template<class Core>
static void haltWakeTiming8088() {
    // The IBM XT captures F4_0 and F4_1 start this sequence with a full
    // queue. A NOP before HLT leaves one free byte after the last fetch.
    struct Case {
        std::array<uint8_t, 4> queue;
        int clocksFromHltToHaltT1, firstAck;
    };
    const Case cases[] = {
        {{0xf4, 0xeb, 0x00, 0xcd}, 7, 6},
        {{0x90, 0xf4, 0xeb, 0x00}, 4, 7},
    };
    for (const auto& test : cases) {
        Core cpu;
        initialize(cpu, {});
        cpu.setRegister(Register::FLAGS, 0xf202);
        cpu.setPrefetchQueue(test.queue);
        cpu.setBusCycleCapture(true);
        cpu.setCycleLogging(true);
        bool halt_announced = false;
        int hlt_clock = -1;
        for (int clock = 0; clock < 80; ++clock) {
            cpu.run_for(1);
            const auto& pins = cpu.getBusCycle();
            if (pins.queue_status == QueueReadState::FirstByte && pins.queue_byte == 0xf4) {
                hlt_clock = clock;
            }
            if (halt_announced) {
                require(pins.phase == TState::TIdle && pins.bus_status == uint8_t(BusStatus::Passive) &&
                        !pins.ale && !pins.memory_status && !pins.io_status, "bus must stay idle after HALT T1");
            } else if (pins.bus_status == uint8_t(BusStatus::Halt)) {
                require(pins.phase == TState::T1 && pins.ale && !pins.memory_status && !pins.io_status,
                        "HALT must assert ALE for one T1 without a transfer");
                require(hlt_clock >= 0 && clock - hlt_clock == test.clocksFromHltToHaltT1,
                        "HALT T1 must match the IBM XT capture relative to the HLT opcode");
                const auto& line = cpu.getCycleLogBuffer().back().text;
                require(line.starts_with("A:") && line.find("HALT") != std::string::npos &&
                        line.find(".......  T1") != std::string::npos,
                        "cycle log must show the HALT T1 and ALE with the bus strobes inactive");
                halt_announced = true;
            }
        }
        require(halt_announced, "8088 must announce HALT before waiting for INTR");

        // Pulse INTR for one clock. The BIU can delay INTA after the EU has
        // accepted the request, even if the input goes low in the meantime.
        const int secondAck = test.firstAck + 4;
        for (int clock = 1; clock <= secondAck; ++clock) {
            cpu.getBus()->irq = clock == 1;
            cpu.run_for(1);
            const auto& pins = cpu.getBusCycle();
            require(pins.ale == (clock == test.firstAck || clock == secondAck),
                    "both INTA T1 clocks must match the IBM XT capture");
            if (pins.ale) {
                require(pins.bus_status == uint8_t(BusStatus::InterruptAcknowledge),
                        "INTA must preempt the wake-up prefetch before its T1");
            }
        }
    }
}

template<size_t QueueLen>
struct HaltEntryCase {
    std::array<uint8_t, QueueLen> queue;
    int intr, nmi, haltT1, firstInterruptBusCycle;
    int lastPrefetch = -1;
};

// Clocks are relative to the first QS pulse. The TIN harness drives the
// interrupt pins after sampling each clock. A missing event is marked -1.
static constexpr HaltEntryCase<4> haltCases8088[] = {
    // The fetch overlapping HLT leaves two bytes after SHL and three after DEC.
    // With the same NMI edge, the latter delays the next prefetch by one clock.
    {{0xd0, 0xe3, 0xf4, 0x90}, -1,  1, -1, 12, 8}, // 2676: SHL BL,1; HLT
    {{0x49, 0xf4, 0x90, 0x90}, -1,  1, -1, 13, 9}, //  124: DEC CX; HLT
    {{0x8a, 0xcf, 0xf4, 0x90},  3, -1, -1, 10, 2}, // 2984: MOV CL,BH; HLT
};

static constexpr HaltEntryCase<6> haltCases8086[] = {
    {{0x40, 0xf4, 0x90, 0x90, 0x90, 0x90},  5, -1, -1, 11}, // 4694: INC AX; HLT
    {{0x43, 0xf4, 0x90, 0x90, 0x90, 0x90},  6, -1,  9, 12}, //  306: INC BX; HLT
    {{0x47, 0xf4, 0x90, 0x90, 0x90, 0x90}, -1,  4, -1, 16}, //  784: INC DI; HLT
    {{0x46, 0xf4, 0x90, 0x90, 0x90, 0x90}, -1,  5,  9, 17}, // 1948: INC SI; HLT
    {{0x80, 0xf1, 0xb0, 0xf4, 0x90, 0x90},  4, -1, -1, 10}, //   96: XOR CL,B0; HLT
    {{0x42, 0xf4, 0x90, 0x90, 0x90, 0x90}, 76, 76,  9, 82}, //  497: INTR before NMI qualifies
};

static void haltEntry(auto& cpu, const auto& cases) {
    for (const auto& test : cases) {
        initialize(cpu, {});
        cpu.getBus()->reset();
        cpu.setBusCycleCapture(true);
        cpu.setRegister(Register::FLAGS, test.intr < 0 ? 0xf002 : 0xf202);
        cpu.setPrefetchQueue(test.queue);
        int cycle = -1, halt = -1, firstInterrupt = -1, lastPrefetch = -1;
        bool consumedHlt = false;
        for (int clock = 0; clock < 128; ++clock) {
            cpu.run_for(1);
            const auto& pins = cpu.getBusCycle();
            if (cycle < 0 && pins.queue_status != QueueReadState::FirstByte) {
                continue;
            }
            ++cycle;
            consumedHlt = consumedHlt || (pins.queue_status == QueueReadState::FirstByte && pins.queue_byte == 0xf4);
            if (pins.ale && pins.bus_status == uint8_t(BusStatus::InstructionFetch)) {
                lastPrefetch = cycle;
            }
            if (pins.ale && pins.bus_status == uint8_t(BusStatus::Halt)) {
                require(halt == -1, "HLT must produce at most one HALT T1");
                halt = cycle;
            }
            if (pins.ale && (pins.bus_status == uint8_t(BusStatus::InterruptAcknowledge) ||
                             pins.bus_status == uint8_t(BusStatus::MemoryRead))) {
                const bool acknowledge = pins.bus_status == uint8_t(BusStatus::InterruptAcknowledge);
                require(acknowledge == (test.intr >= 0) && (acknowledge || pins.address == 8),
                        "HLT wake must select the first eligible interrupt");
                firstInterrupt = cycle;
                break;
            }
            if (cycle == test.intr) {
                cpu.getBus()->irq = true;
            }
            if (cycle == test.nmi) {
                cpu.setNmiLine(true);
            }
        }
        require(consumedHlt && halt == test.haltT1 && firstInterrupt == test.firstInterruptBusCycle,
                "HALT indication and interrupt bus cycle must match the capture");
        if (test.lastPrefetch >= 0) {
            require(lastPrefetch == test.lastPrefetch, "HLT wake-up prefetch must respect queue occupancy");
        }
    }
}

template<class Core>
static void executionControls(bool capture) {
    Core cpu;
    initialize(cpu, {0xb8, 0x34, 0x12, 0xcd, 0x19, 0xf4});
    cpu.setBusCycleCapture(capture);
    cpu.setSoftwareInterruptBreakpoint(0x19);
    require(cpu.run_for(1000) == Core::RunResult::BreakpointHit, "INT vector consumption must stop execution");
    require(cpu.getRegister(Register::AX) == 0x1234 && cpu.getRegister(Register::SP) == 0xfffe,
            "INT stop must follow MOV and precede interrupt stack writes");
    require(cpu.getRegister(Register::CS) == 0x1000, "INT stop must precede handler entry");
    require(cpu.breakpointHit(), "INT stop must report a breakpoint");
    initialize(cpu, {0xb8, 0x34, 0x12, 0xcd, 0x19, 0xf4});
    require(!cpu.breakpointHit(), "reset must clear stop state");
    require(cpu.run_for(1000) == Core::RunResult::BreakpointHit, "reset must preserve the configured INT breakpoint");
    cpu.clearSoftwareInterruptBreakpoint();

    initialize(cpu, {0xb8, 0x34, 0x12, 0xf9, 0xf4});
    cpu.setBreakpoint(0x1000, 3);
    require(cpu.run_for(1000) == Core::RunResult::BreakpointHit, "address breakpoint must stop execution");
    require(cpu.getRegister(Register::AX) == 0x1234 && !(cpu.getRegister(Register::FLAGS) & 1),
            "address breakpoint must stop before STC's side effect");
    cpu.clearBreakpoint();
    require(cpu.run_for(1000) == Core::RunResult::Ok && !cpu.breakpointHit(), "clearing a breakpoint must permit resume");
    require(cpu.getRegister(Register::FLAGS) & 1, "resume must execute STC");

    // Repeated ADD AL,AL exercises the same configurable runaway threshold.
    initialize(cpu, {0x00,0xc0,0x00,0xc0,0x00,0xc0,0x00,0xc0,0xf4});
    cpu.setOffRailsDetection(true, 3);
    require(cpu.run_for(1000) == Core::RunResult::OffRails, "runaway detector must stop at the configured threshold");
    require(cpu.instructionCount() == 3, "configuring the threshold must not seed the repeat counter");
    cpu.setOffRailsDetection(false, 3);
    require(cpu.run_for(1000) == Core::RunResult::Ok, "disabled runaway detector must allow execution to resume");
}

static void interpretedCycleLogUsesCpuQueue() {
    Interpreted cpu;
    initialize(cpu, {0x90, 0x90, 0xf4});
    const std::array<uint8_t, 2> prefetched{0x90, 0x90};
    cpu.setPrefetchQueue(prefetched);

    // The first opcode is consumed before logging is enabled.
    cpu.run_for(1);
    cpu.setCycleLogging(true);
    cpu.run_for(1);

    const auto& line = cpu.getCycleLogBuffer().back().text;
    std::string expectedQueue = "[" + cpu.getQueueString();
    expectedQueue.resize(9, ' ');
    expectedQueue += ']';
    require(line.substr(57, 10) == expectedQueue, "cycle log must show the CPU's actual prefetch queue");
    require(line.find("NOP") != std::string::npos, "delayed queue status must disassemble the CPU's read byte");
}

static void interpretedCycleLogStartsAtInstructionBoundary() {
    Logger logger;
    logger.reset();
    cpu::PrefetchQueue<4> queue;

    logger.beginLogging();
    const auto partial = logger.getLine(queue, QueueReadState::SubsequentByte, 0x90);
    require(partial.find("NOP") == std::string::npos,
            "logging enabled mid-instruction must ignore an operand byte");
    const auto complete = logger.getLine(queue, QueueReadState::FirstByte, 0xf4);
    require(complete.find("HLT") != std::string::npos,
            "disassembly must resume at the next opcode boundary");

    logger.getLine(queue, QueueReadState::FirstByte, 0xb8);
    logger.beginLogging();
    const auto restarted = logger.getLine(queue, QueueReadState::FirstByte, 0x90);
    require(restarted.find("!a") == std::string::npos && restarted.find("NOP") != std::string::npos,
            "re-enabling logging must discard a partial instruction");
}

static void interpretedCycleLogBoundsPhysicalAddresses() {
    Logger logger;
    logger.reset();
    logger.setCpuAddress(0x123456);
    cpu::PrefetchQueue<4> queue;
    const auto line = logger.getLine(queue, QueueReadState::NoOperation, 0);
    require(line.substr(2, 12) == "23456:23456:",
            "cycle log address fields must stay five hex digits at 20-bit wraparound");
}

template<class Core>
static void dmaCycleLogRestoresCpuAddress(bool deferred) {
    Core cpu;
    cpu.getBus()->reset();
    initialize(cpu, {0x90, 0xeb, 0xfd}); // NOP; JMP back to NOP.
    cpu.setBusCycleCapture(true);
    cpu.setCycleLogging(true);
    cpu.setCycleLogCapacity(64);
    if (deferred) {
        cpu.beginCycleLogFrame();
    }

    uint32_t cpu_address = 0, saved_cpu_address = 0, dma_address = 0;
    size_t dma_cycle = 0, restored_cycle = 0;
    bool saw_dma = false, saw_restore = false;
    auto* bus = cpu.getBus();
    for (size_t cycle = 0; cycle < 64; ++cycle) {
        if (cycle == 12) {
            auto* dma = bus->dmac();
            dma->write(0x0c, 0); // Reset the byte pointer.
            dma->write(0x00, 0x56);
            dma->write(0x00, 0x34); // Channel 0 address: 0x3456.
            dma->write(0x01, 0xff);
            dma->write(0x01, 0xff); // Keep the transfer short of terminal count.
            dma->write(0x0b, 0x48); // Channel 0, single transfer, memory read.
            dma->write(0x0a, 0); // Unmask channel 0.
            dma->setDMARequestLine(0, true);
        }
        const bool dma_s3 = bus->getDMAS3();
        const bool dma_delayed_t2 = bus->getDMADelayedT2();
        if (dma_s3) {
            dma_address = bus->getDMAAddress() & 0xfffff;
        }
        cpu.run_for(1);
        if (cpu.getBusCycle().phase == TState::T1) {
            cpu_address = cpu.getBusCycle().address & 0xfffff;
        }
        if (dma_s3) {
            saved_cpu_address = cpu_address;
            dma_cycle = cycle;
            saw_dma = true;
        }
        if (dma_delayed_t2) {
            restored_cycle = cycle;
            saw_restore = true;
        }
    }
    if (deferred) {
        cpu.endCycleLogFrame();
    }

    require(saw_dma && saw_restore, "DMA logging test must exercise takeover and CPU restoration");
    const auto& entries = cpu.getCycleLogBuffer();
    require(entries.size() == 64, "DMA logging test must retain every clock");
    require(entries[dma_cycle].text.substr(2, 12) == std::format("{:05X}:{:05X}:", dma_address, dma_address),
            "DMA takeover must display the DMA address");
    require(entries[restored_cycle].text.substr(2, 12) ==
                std::format("{:05X}:{:05X}:", saved_cpu_address, saved_cpu_address),
            "DMA completion must restore the CPU's original T1 address");
}

template<class Core>
static void deferredCycleLogMatchesImmediateLogging() {
    Core immediate, deferred;
    const std::initializer_list<uint8_t> program = {0xb8, 0x34, 0x12, 0x90, 0xcd, 0x19, 0xf4};
    initialize(immediate, program);
    initialize(deferred, program);
    immediate.setCycleLogCapacity(25);
    deferred.setCycleLogCapacity(25);
    immediate.setCycleLogging(true);
    deferred.setCycleLogging(true);
    immediate.setSoftwareInterruptBreakpoint(0x19);
    deferred.setSoftwareInterruptBreakpoint(0x19);
    deferred.beginCycleLogFrame();
    require(immediate.run_for(1000) == Core::RunResult::BreakpointHit,
            "immediate log run must stop at INT 19h");
    require(deferred.run_for(1000) == Core::RunResult::BreakpointHit,
            "deferred log run must stop at INT 19h");
    deferred.endCycleLogFrame();
    require(immediate.getCycleLogBuffer() == deferred.getCycleLogBuffer(),
            "deferred cycle log must preserve the final lines across an early stop");
    require(deferred.getCycleLogSize() == 25, "deferred cycle log must respect capacity");

    immediate.clearBreakpoint();
    deferred.clearBreakpoint();
    immediate.clearSoftwareInterruptBreakpoint();
    deferred.clearSoftwareInterruptBreakpoint();
    immediate.run_for(300);
    deferred.beginCycleLogFrame();
    deferred.run_for(300);
    deferred.endCycleLogFrame();
    require(immediate.getCycleLogBuffer() == deferred.getCycleLogBuffer(),
            "deferred cycle log must match immediate logging after many evictions");
}

static void compareCycleLogs(std::initializer_list<uint8_t> program, int cycles, bool stopOnInt19) {
    Interpreted interpreted;
    Generated generated;
    initialize(interpreted, program);
    initialize(generated, program);
    if (stopOnInt19) {
        interpreted.setSoftwareInterruptBreakpoint(0x19);
        generated.setSoftwareInterruptBreakpoint(0x19);
    }
    interpreted.setCycleLogging(true);
    generated.setCycleLogging(true);
    const auto interpretedResult = interpreted.run_for(cycles);
    const auto generatedResult = generated.run_for(cycles);
    require(interpretedResult == generatedResult, "both cores must stop on the same cycle log event");
    const auto& expected = interpreted.getCycleLogBuffer();
    const auto& actual = generated.getCycleLogBuffer();
    require(expected.size() == actual.size(), "both cores must log the same number of cycles");
    std::string expected_line, actual_line;
    for (size_t i = 0; i < expected.size(); ++i) {
        interpreted.formatCycleLogEntry(expected[i], expected_line);
        generated.formatCycleLogEntry(actual[i], actual_line);
        if (expected[i] != actual[i] || expected_line != actual_line) {
            std::fprintf(stderr, "cycle %zu interpreted: %s\ncycle %zu generated:   %s\n",
                         i, expected_line.c_str(), i, actual_line.c_str());
            require(false, "generated cycle log must match the interpreted format and values");
        }
    }
}

static void generatedCycleLogMatchesInterpreted() {
    compareCycleLogs({0xb8, 0x34, 0x12, 0xa3, 0x00, 0x02, 0xb8, 0x00, 0x00,
                      0xa1, 0x00, 0x02, 0xf4}, 300, false);
    compareCycleLogs({0xeb, 0x02, 0x90, 0x90, 0xb8, 0x01, 0x00,
                      0x05, 0x02, 0x00, 0xcd, 0x19, 0xf4}, 500, true);
}

template<class Core>
static void cycleLogFormatting() {
    Core cpu;
    const auto description = cpu.getMicrocodeDisassembly(0);
    require(description == "008: M     -> tmpa      1   XI    tmpa      ",
            "logical address zero must resolve to physical ROM word 008");
    CycleLogEntry entry{"bus ", CycleLogMicrocodeState{0, true, false, 0x1234, 0xabcd, 0, true}};
    std::string line;
    cpu.formatCycleLogEntry(entry, line);
    require(line == "bus 008: M     -> tmpa      1   XI    tmpa        000000000.0000"
                    " alu_CF: 1 CF: 0 tA: 1234 tB: ABCD tC: 0000 wordSize: 16",
            "lazy formatting must preserve microcode columns and numeric details");
    require(line.size() == CycleLogMicrocode::formattedSize(entry, description),
            "viewer width must match formatted word-size text");
    entry.microcode = CycleLogMicrocodeState{0x1002, false, true, 0, 0xffff, 0xbeef, false};
    cpu.formatCycleLogEntry(entry, line);
    require(line == "bus 19A: XA    -> tmpc      6   IRQ   D0,P0       100000000.0010"
                    " alu_CF: 0 CF: 1 tA: 0000 tB: FFFF tC: BEEF wordSize: 8",
            "lazy formatting must preserve nonzero addresses and byte-size details");
    require(line.size() == CycleLogMicrocode::formattedSize(entry, cpu.getMicrocodeDisassembly(0x1002)),
            "viewer width must match formatted byte-size text");

    for (const uint16_t address : {uint16_t{8}, uint16_t{8192}, uint16_t{0xffff}}) {
        require(cpu.getMicrocodeDisassembly(address).empty(), "unmapped and invalid addresses must return no view");
        entry.microcode->address = address;
        cpu.formatCycleLogEntry(entry, line);
        require(line == entry.text, "unmapped descriptions must not append a partial microcode suffix");
        require(CycleLogMicrocode::formattedSize(entry, {}) == line.size(), "unmapped row width must be exact");
    }
    entry.microcode.reset();
    cpu.formatCycleLogEntry(entry, line);
    require(line == "bus ", "no-microcode entries must replace the reusable buffer without a stale suffix");
    cpu.appendCycleLogLine("--- diagnostic ---");
    require(!cpu.getCycleLogBuffer().back().microcode, "diagnostics must have no microcode snapshot");
    cpu.formatCycleLogEntry(cpu.getCycleLogBuffer().back(), line);
    require(line == "--- diagnostic ---", "diagnostic text must be unchanged");
    cpu.reset();
    require(description == cpu.getMicrocodeDisassembly(0), "description views must survive CPU reset");
}

static void cycleLogSelectsMicrocodeModel() {
    Cpu<StubBus, uint16_t, 6> cpu8086;
    require(cpu8086.getMicrocodeDisassembly(0x1002) == "19A: ZERO  -> IND       6   IRQ   D0,P0     ",
            "8086 lookup must select the 8086 ROM description");
}

template<class Core>
static void cycleLogPreservesHistoricalState() {
    Core cpu;
    initialize(cpu, {0xb8, 0x34, 0x12, 0x05, 0x01, 0x00, 0xeb, 0xfb});
    cpu.setCycleLogCapacity(500);
    cpu.setCycleLogging(true);
    cpu.run_for(100);
    const auto saved = cpu.getCycleLogBuffer();
    std::vector<std::string> rendered;
    bool has_microcode = false, has_idle = false;
    for (const auto& entry : saved) {
        require(entry.text.size() == Logger::kMicrocodeColumn,
                "captured text must stop before the microcode column");
        has_microcode |= entry.microcode.has_value();
        has_idle |= !entry.microcode;
        cpu.formatCycleLogEntry(entry, rendered.emplace_back());
    }
    require(has_microcode && has_idle, "trace must distinguish executed microcode from idle cycles");
    cpu.getRegisters()[12] = 0xaaaa;
    cpu.getRegisters()[13] = 0xbbbb;
    cpu.getRegisters()[14] = 0xcccc;
    cpu.run_for(100);
    std::string line;
    for (size_t i = 0; i < saved.size(); ++i) {
        require(cpu.getCycleLogBuffer()[i] == saved[i], "further execution must not change historical snapshots");
        cpu.formatCycleLogEntry(cpu.getCycleLogBuffer()[i], line);
        require(line == rendered[i], "rendering historical rows must not read current CPU registers");
    }
}

template<class Core>
static void cycleLogCapacityAndClearing() {
    Core cpu;
    initialize(cpu, {0x90, 0xeb, 0xfd});
    auto revision = cpu.getCycleLogRevision();
    cpu.setCycleLogging(true);
    cpu.setCycleLogCapacity(0);
    cpu.appendCycleLogLine("discard");
    cpu.run_for(20);
    cpu.beginCycleLogFrame();
    cpu.run_for(20);
    cpu.endCycleLogFrame();
    require(cpu.getCycleLogBuffer().empty(), "zero capacity must discard immediate, deferred and diagnostic rows");
    require(cpu.getCycleLogRevision() == revision, "discarded entries must not change the visible log revision");

    cpu.setCycleLogCapacity(3);
    cpu.run_for(20);
    require(cpu.getCycleLogSize() == 3, "immediate logging must evict old entries");
    require(cpu.getCycleLogRevision() == revision + 20, "every committed cycle must advance the log revision");
    revision = cpu.getCycleLogRevision();
    cpu.run_for(20);
    require(cpu.getCycleLogSize() == 3 && cpu.getCycleLogRevision() == revision + 20,
            "replacement at capacity must change revision without changing size");
    revision = cpu.getCycleLogRevision();
    cpu.beginCycleLogFrame();
    cpu.run_for(20);
    require(cpu.getCycleLogRevision() == revision, "pending cycles must not change the visible log revision");
    cpu.setCycleLogCapacity(2);
    require(cpu.getCycleLogSize() == 2, "shrinking capacity must trim committed entries");
    require(cpu.getCycleLogRevision() == revision + 1, "trimming committed entries must advance revision once");
    revision = cpu.getCycleLogRevision();
    cpu.endCycleLogFrame();
    require(cpu.getCycleLogSize() == 2, "shrinking capacity must also trim deferred entries");
    require(cpu.getCycleLogRevision() == revision + 2, "only surviving deferred entries advance revision at commit");
    revision = cpu.getCycleLogRevision();
    cpu.appendCycleLogLine("first");
    cpu.appendCycleLogLine("second");
    cpu.appendCycleLogLine("third");
    require(cpu.getCycleLogBuffer()[0].text == "second" && cpu.getCycleLogBuffer()[1].text == "third",
            "diagnostic insertion must preserve rolling-buffer order");
    require(cpu.getCycleLogRevision() == revision + 3, "diagnostic replacement must also advance revision");
    revision = cpu.getCycleLogRevision();
    cpu.setCycleLogCapacity(2);
    cpu.setCycleLogCapacity(3);
    require(cpu.getCycleLogRevision() == revision, "capacity changes without removals must preserve revision");

    cpu.beginCycleLogFrame();
    cpu.run_for(20);
    cpu.clearCycleLog();
    cpu.endCycleLogFrame();
    require(cpu.getCycleLogBuffer().empty(), "clear must remove pending and committed entries");
    require(cpu.getCycleLogRevision() == revision + 1, "clearing committed entries must advance revision once");
    revision = cpu.getCycleLogRevision();
    cpu.clearCycleLog();
    cpu.beginCycleLogFrame();
    cpu.run_for(20);
    cpu.clearCycleLog();
    cpu.endCycleLogFrame();
    require(cpu.getCycleLogRevision() == revision, "clearing only pending entries must preserve visible revision");
    cpu.run_for(20);
    revision = cpu.getCycleLogRevision();
    cpu.beginCycleLogFrame();
    cpu.run_for(20);
    cpu.reset();
    cpu.endCycleLogFrame();
    require(cpu.getCycleLogBuffer().empty(), "reset must remove pending and committed entries");
    require(cpu.getCycleLogRevision() == revision + 1, "CPU reset must advance revision without restarting it");
    revision = cpu.getCycleLogRevision();
    cpu.reset();
    require(cpu.getCycleLogRevision() == revision, "resetting an empty log must preserve revision");
    cpu.appendCycleLogLine("after reset");
    require(cpu.getCycleLogRevision() == revision + 1, "revision must continue after CPU reset");
    cpu.setCycleLogCapacity(0);
    require(cpu.getCycleLogRevision() == revision + 2, "zero capacity must publish removal of existing entries");
}

static void interpretedCycleLogTextConsumers() {
    Interpreted cpu;
    initialize(cpu, {0xb8, 0x34, 0x12, 0x90, 0xf4});
    cpu.setCycleLogging(true);
    cpu.setConsoleLogging();
    std::ostringstream console;
    {
        xtce::log::ScopedOutput redirect(console);
        xtce::log::ScopedLevel cycles(xtce::log::Level::Trace);
        cpu.run_for(60);
    }
    std::string joined, expected_console, line;
    for (const auto& entry : cpu.getCycleLogBuffer()) {
        cpu.formatCycleLogEntry(entry, line);
        joined += line;
        expected_console += line + '\n';
    }
    require(console.str() == expected_console, "console logging must preserve complete lines and newlines");
    require(cpu.log() == joined, "log() must reconstruct its original concatenated text");
}

int main() {
    Cpu<SstBus> interpreted8088;
    xtce::generated::Cpu<SstBus> generated8088;
    Cpu<SstBus, uint16_t, 6> interpreted8086;
    xtce::generated::Cpu<SstBus> generated8086(marty::intel::GeneratedCpu::Model::Intel8086);
    dasAfterWordAdd(interpreted8088);
    dasAfterWordAdd(generated8088);
    dasAfterWordAdd(interpreted8086);
    dasAfterWordAdd(generated8086);
    // The 8086 retains the undriven address lane. The 8088 fills the high byte with ones.
    byteMemoryRead(interpreted8086, 0x0240);
    byteMemoryRead(generated8086, 0x0240);
    byteMemoryRead(interpreted8088, 0xff40);
    byteMemoryRead(generated8088, 0xff40);
    jumpThroughByteRegister(interpreted8086);
    jumpThroughByteRegister(generated8086);
    jumpThroughByteRegister(interpreted8088);
    jumpThroughByteRegister(generated8088);
    segmentLoadTrapShadow(interpreted8088);
    segmentLoadTrapShadow(generated8088);
    segmentLoadTrapShadow(interpreted8086);
    segmentLoadTrapShadow(generated8086);
    cliBlocksPendingIntr(interpreted8088);
    cliBlocksPendingIntr(generated8088);
    cliBlocksPendingIntr(interpreted8086);
    cliBlocksPendingIntr(generated8086);
    haltEntry(interpreted8086, haltCases8086);
    haltEntry(generated8086, haltCases8086);
    haltEntry(interpreted8088, haltCases8088);
    haltEntry(generated8088, haltCases8088);
    haltWakeTiming8088<Cpu<SstBus>>();
    haltWakeTiming8088<xtce::generated::Cpu<SstBus>>();
    interpretedCycleLogUsesCpuQueue();
    interpretedCycleLogStartsAtInstructionBoundary();
    interpretedCycleLogBoundsPhysicalAddresses();
    for (const bool deferred : {false, true}) {
        dmaCycleLogRestoresCpuAddress<Cpu<Bus>>(deferred);
        dmaCycleLogRestoresCpuAddress<xtce::generated::Cpu<Bus>>(deferred);
    }
    deferredCycleLogMatchesImmediateLogging<Interpreted>();
    deferredCycleLogMatchesImmediateLogging<Generated>();
    generatedCycleLogMatchesInterpreted();
    cycleLogFormatting<Interpreted>();
    cycleLogFormatting<Generated>();
    cycleLogSelectsMicrocodeModel();
    cycleLogPreservesHistoricalState<Interpreted>();
    cycleLogPreservesHistoricalState<Generated>();
    cycleLogCapacityAndClearing<Interpreted>();
    cycleLogCapacityAndClearing<Generated>();
    interpretedCycleLogTextConsumers();
    for (const bool capture : {false, true}) {
        executionControls<Interpreted>(capture);
        executionControls<Generated>(capture);
    }
    std::puts("Both cores passed the same execution-control tests.");
}
