// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Daniel Balsom
#include "../src/core/generated_VX0/Cpu.h"
#include "../src/core/test_support/FlatBus.h"
#include "../src/core/CpuSelection.h"
#include "../src/frontend/SingleStep.h"
#include "../src/frontend/SstComparison.h"
#include "fixtures/V20SstFixtures.h"
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <tuple>

using Core = marty::nec::GeneratedCpu;

static void require(bool condition, const char* message) {
    if (!condition) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct TestBus : marty::testing::BasicFlatBus<true> {
    bool ready_pin = true;
    unsigned acknowledgements = 0;
    uint8_t interrupt_vector = 0x20;
    bool ready() const { return ready_pin; }
    uint8_t read() {
        if (bus_status == BusStatus::InterruptAcknowledge) {
            ++acknowledgements;
            if (acknowledgements % 2 == 0) { irq = false; return interrupt_vector; }
            return 0xff;
        }
        return readByte();
    }
    void write(uint8_t value) { writeByte(value); }
};
using Cpu = xtce::nec::Cpu<TestBus>;

struct TransferBus : TestBus {
    struct Access { uint32_t address; unsigned width; BusStatus operation; uint16_t value; };
    std::vector<Access> starts, reads, writes;
    uint16_t port_base = 0x80;

    void startAccess(uint32_t address, BusStatus operation, unsigned width = 1) {
        TestBus::startAccess(address, operation, width);
        if (operation == BusStatus::IoRead || operation == BusStatus::IoWrite) {
            starts.push_back({address, width, operation, 0});
        }
    }
    uint16_t readTransfer(uint32_t address, unsigned width, BusStatus operation) {
        if (operation != BusStatus::IoRead) {
            return TestBus::readTransfer(address, width, operation);
        }
        const uint16_t value = width == 2 ? 0xcafe : address == port_base ? 0xfe : 0xca;
        reads.push_back({address, width, operation, value});
        return value;
    }
    void writeTransfer(uint32_t address, uint16_t value, unsigned width, BusStatus operation) {
        if (operation == BusStatus::IoWrite) {
            writes.push_back({address, width, operation, value});
        } else {
            TestBus::writeTransfer(address, value, width, operation);
        }
    }
};

static void nativeBusWidths(Core::Model model) {
    for (uint16_t port : {0x80, 0x81}) {
        xtce::nec::Cpu<TransferBus> cpu(model);
        cpu.setRegister(Register::CS, 0x1000);
        cpu.setRegister(Register::AX, 0x1234);
        cpu.setRegister(Register::DX, port);
        cpu.getBus()->port_base = port;

        const uint8_t program[] = {0xef, 0xed, 0xf4}; // OUT DX,AX; IN AX,DX; HLT.
        std::copy(std::begin(program), std::end(program), cpu.getBus()->ram() + 0x10000);

        cpu.setPrefetchQueue({});
        cpu.run_for(300);
        require(cpu.isHalted() && cpu.getRegister(Register::AX) == 0xcafe, "word I/O preserves both data bytes");

        const bool word_bus = model == Core::Model::V30 && !(port & 1);
        const unsigned transfers = word_bus ? 1 : 2;
        const auto& bus = *cpu.getBus();

        require(bus.starts.size() == transfers * 2 && bus.reads.size() == transfers && bus.writes.size() == transfers,
            "V20 splits words in the BIU; V30 forwards an aligned word intact to the bus");

        for (unsigned n = 0; n < transfers; ++n) {
            const unsigned width = word_bus ? 2 : 1;
            require(bus.starts[n].width == width && bus.starts[n + transfers].width == width,
                "native transfer width reaches the motherboard at T1");

            require(bus.writes[n].address == port + n && bus.writes[n].width == width &&
                    (bus.writes[n].value & (word_bus ? 0xffff : 0xff)) == (word_bus ? 0x1234 : n == 0 ? 0x34 : 0x12),
                "CPU adapter forwards native write address, width and data without conversion");

            require(bus.reads[n].address == port + n && bus.reads[n].width == width,
                "CPU adapter forwards native read address and width without conversion");
        }
    }
}

static void bytes(Cpu& cpu, uint32_t address, std::initializer_list<uint8_t> data) {
    std::copy(data.begin(), data.end(), cpu.getBus()->ram() + address);
}
static void word(Cpu& cpu, uint32_t address, uint16_t value) {
    bytes(cpu, address, {uint8_t(value), uint8_t(value >> 8)});
}
static void initialize(Cpu& cpu) {
    cpu.setRegister(Register::CS, 0x1000);
    cpu.setRegister(Register::DS, 0x2000);
    cpu.setRegister(Register::ES, 0x2000);
    cpu.setRegister(Register::SS, 0x3000);
    cpu.setRegister(Register::SP, 0x1000);
    cpu.setPrefetchQueue({});
}
static void step(Cpu& cpu) {
    require(cpu.stepToNextInstruction() < 1000000, "instruction must retire");
}

static void prefixLock(Core::Model model) {
    for (bool single_instruction : {false, true}) {
        Cpu cpu(model, single_instruction);
        initialize(cpu);
        // LOCK CS: JMP SHORT to INC AX. The jump flushes the prefetch queue.
        bytes(cpu, 0x10000, {0xf0, 0x2e, 0xeb, 0x02, 0xcc, 0xcc, 0x40, 0xf4});
        cpu.setBusCycleCapture(true);
        bool saw_prefix = false, saw_target = false;

        for (unsigned clock = 0; clock < 100; ++clock) {
            cpu.run_for(1);
            const auto& cycle = cpu.getBusCycle();
            const bool first = cycle.queue_status == QueueReadState::FirstByte;

            if (first && cycle.queue_byte == 0x40) {
                saw_target = true;
            }

            const bool expected = saw_prefix && !saw_target;
            require(cycle.locked == expected && cpu.getBus()->locked == expected,
                "LOCK stays asserted through the queue flush and releases on the target's first-byte read");

            if (first && cycle.queue_byte == 0xf0) {
                saw_prefix = true;
            }
        }
        require(saw_prefix && saw_target, "LOCK test reaches the branch target");
    }
}

static void resetFlags(Core::Model model) {
    Cpu cpu(model);
    for (bool reset : {false, true}) {
        if (reset) {
            cpu.setRegister(Register::FLAGS, 0x0fd5);
            cpu.reset();
        }
        // Read FLAGS before any instruction has written them. Use the reset
        // vector and stack directly, without test initialization of registers.
        bytes(cpu, 0xffff0, {0x9c, 0x58, 0xf4}); // PUSHF; POP AX; HLT.
        cpu.run_for(200);
        require(cpu.isHalted() && cpu.isNativeMode(), "reset starts in native mode");
        require(cpu.getRegister(Register::AX) == 0xf002,
            "first PUSHF after construction or reset includes fixed-one FLAGS bits");
    }
}

static void instructionGroupDecoding() {
    using Group = Core::InstructionGroup;
    // Check the complete native, 0F and 8080 input spaces. Miscellaneous
    // selectors such as CLD, HLT and REP must not become instruction families.
    for (unsigned page = 0; page < 3; ++page) {
        for (unsigned opcode = 0; opcode < 256; ++opcode) {
            const auto& info = Core::opcodeDecodeTable[page * 256 + opcode];

            require(info.isGroup(Group::SegmentTransfer) == (page == 0 &&
                    (opcode == 0x07 || opcode == 0x17 || opcode == 0x1f || opcode == 0x8c || opcode == 0x8e)),
                "segment-transfer family covers POP segment and both MOV directions");

            require(info.isGroup(Group::Bitfield) == (page == 1 && opcode >= 0x30 && opcode <= 0x3f),
                "bit-field family covers the complete extended 30-3F block");

            require(info.isGroup(Group::ModrmEntry) == (page == 0 &&
                    (opcode == 0xf6 || opcode == 0xf7 || opcode == 0xfe || opcode == 0xff)),
                "ModR/M entry family excludes miscellaneous HLT");

            require(info.isGroup(Group::IncDec) == ((page == 0 && opcode >= 0x40 && opcode <= 0x4f) ||
                    (page == 2 && opcode < 0x40 && ((opcode & 7) == 4 || (opcode & 7) == 5))),
                "INC/DEC family covers native registers and every 8080 INR/DCR operand");

            require(info.isGroup(Group::Dad) == (page == 2 && (opcode & 0xcf) == 0x09),
                "DAD family excludes miscellaneous repeat prefixes");
        }
    }
}

static void emulationGroupOperations(Core::Model model) {
    Cpu cpu(model);
    initialize(cpu);
    bytes(cpu, 0x10000, {0x0f, 0xff, 0x20}); // BRKEM 20h.
    word(cpu, 0x80, 0x200);
    word(cpu, 0x82, 0x1000);
    bytes(cpu, 0x10200, {0x09, 0x19, 0x29, 0x39, 0x34, 0x35, 0x76});
    step(cpu);
    cpu.setRegister(Register::BX, 0x8001); // HL.
    cpu.setRegister(Register::CX, 0x7fff); // BC.
    cpu.setRegister(Register::DX, 0x8000); // DE.
    cpu.setRegister(Register::BP, 0x1000); // 8080 SP.
    cpu.setRegister(Register::FLAGS, 0x7856);

    const uint16_t expected_hl[] = {0x0000, 0x8000, 0x0000, 0x1000};
    for (unsigned n = 0; n < 4; ++n) {
        step(cpu);

        require(cpu.getRegister(Register::BX) == expected_hl[n], "DAD selects BC, DE, HL and SP");

        require(cpu.getRegister(Register::FLAGS) == (n % 2 == 0 ? 0x7857 : 0x7856),
            "DAD updates carry while preserving every other FLAGS bit");
    }

    bytes(cpu, 0x21000, {0x7f});
    step(cpu); // INR M.

    require(cpu.getBus()->ram()[0x21000] == 0x80 && cpu.getRegister(Register::BX) == 0x1000,
        "INR M reads and writes memory through HL");

    require(!(cpu.getRegister(Register::FLAGS) & 1), "INR M preserves carry");

    step(cpu); // DCR M.
    require(cpu.getBus()->ram()[0x21000] == 0x7f && cpu.getRegister(Register::BX) == 0x1000,
        "DCR M reads and writes memory through HL");
    require(!(cpu.getRegister(Register::FLAGS) & 1), "DCR M preserves carry");

    step(cpu);
    require(cpu.isHalted() && !cpu.isNativeMode(), "8080 group operations remain in emulation mode");
}

// These embedded V20 captures use the v1.0 wire encoding and bypass Moo::Reader.
static constexpr BusStatus v20FixtureStatus[] = {
    BusStatus::InterruptAcknowledge, BusStatus::IoRead, BusStatus::IoWrite, BusStatus::MemoryRead,
    BusStatus::MemoryWrite, BusStatus::Halt, BusStatus::InstructionFetch, BusStatus::Passive
};

static void firstV20Sst() {
    // V20 00.MOO.gz case 0, hash 0a5e080b128ccba34c8786753c6c56a98efef942.
    // Hardware trace for ADD byte [SS:BP+DI-64h],CL, with a full initial queue.
    struct ExpectedCycle {
        uint8_t t, status, segment, memory, queue, byte;
        uint32_t address;
        uint16_t data;
    };
    const ExpectedCycle captured[] = {
        {0,7,4,0,1,0x00,0,0},
        {0,7,4,0,3,0x4b,0,0},
        {1,6,4,0,0,0,0x3218a,0},
        {2,6,2,4,3,0x9c,0,0},
        {3,7,2,4,0,0,0,0x90},
        {4,7,2,0,0,0,0,0},
        {1,3,4,0,0,0,0x21cfd,0},
        {2,3,1,4,0,0,0,0},
        {3,7,1,4,0,0,0,0x14},
        {4,7,1,0,0,0,0,0},
        {1,6,4,0,0,0,0x3218b,0},
        {2,6,2,4,0,0,0,0},
        {3,7,2,4,0,0,0,0x90},
        {4,7,2,0,0,0,0,0},
        {1,4,4,0,0,0,0x21cfd,0},
        {2,4,1,2,0,0,0,0},
        {3,7,1,3,0,0,0,0xdc},
        {4,7,1,0,0,0,0,0},
    };
    std::vector<Moo::Reader::Cycle> expected;
    for (const auto& c : captured) {
        Moo::Reader::Cycle cycle{};
        cycle.t_state = c.t;
        cycle.bus_status = static_cast<uint8_t>(v20FixtureStatus[c.status]);
        cycle.segment_status = c.segment;
        cycle.memory_status = c.memory;
        cycle.queue_op_status = c.queue;
        cycle.queue_byte_read = c.byte;
        cycle.pin_bitfield0.ale = c.t == 1;
        cycle.address_latch = c.address;
        cycle.data_bus = c.data;
        expected.push_back(cycle);
    }
    const std::pair<Register, uint16_t> initial[] = {
        {Register::AX,0x52a1}, {Register::BX,0xe724}, {Register::CX,0x81c8}, {Register::DX,0xf0f7},
        {Register::CS,0x31ed}, {Register::SS,0x1d03}, {Register::DS,0x0258}, {Register::ES,0xccc3},
        {Register::SP,0xbf76}, {Register::BP,0x2608}, {Register::SI,0xcb21}, {Register::DI,0x2729},
        {Register::PC,0x02b6}, {Register::FLAGS,0xf452},
    };
    const std::vector<uint8_t> code{0x00,0x4b,0x9c};
    const std::vector<uint8_t> queue{0x00,0x4b,0x9c,0x90};
    for (bool single_instruction : {true, false}) {
        Cpu cpu(Core::Model::V20, single_instruction);
        for (const auto& reg : initial) { cpu.setRegister(reg.first, reg.second); }
        bytes(cpu, 0x32186, {0x00,0x4b,0x9c,0x90});
        bytes(cpu, 0x21cfd, {0x14});
        cpu.getBus()->setInstructionFetchBytes(0);
        cpu.getBus()->setInstructionStream(code, code.size());
        cpu.getBus()->capture = true;
        cpu.setPrefetchQueue(queue);
        cpu.setBusCycleCapture(true);
        std::vector<CpuBusCycle> trace;
        const auto result = runSingleStepObserved(cpu, code.size(), [&](int) { trace.push_back(cpu.getBusCycle()); });
        const auto comparison = compareSstTrace(expected, trace);
        require(result.completed && result.instruction_cycles == 18 && result.cycles == 19,
            "first V20 SST keeps all 18 clocks before the next opcode's queue signal");
        require(comparison.timing.empty() && comparison.bus.empty() && comparison.queue.empty(),
            "first V20 SST matches every bus and queue cycle in both execution modes");
        require(compareSstAccesses(expected, cpu.getBus()->accesses, false).empty(),
            "first V20 SST preserves operand read/write order and values");
        require(cpu.getBus()->ram()[0x21cfd] == 0xdc && cpu.getInstructionPointer() == 0x02b9,
            "first V20 SST preserves the result and architectural IP");
        for (const auto& reg : initial) {
            if (reg.first != Register::PC) {
                require(cpu.getRegister(reg.first) == (reg.first == Register::FLAGS ? 0xf482 : reg.second),
                    "first V20 SST preserves registers and produces the expected flags");
            }
        }
    }
}

static void v20SstTiming() {
    const Register registers[] = {Register::AX,Register::BX,Register::CX,Register::DX,Register::CS,Register::SS,
        Register::DS,Register::ES,Register::SP,Register::BP,Register::SI,Register::DI,Register::PC,Register::FLAGS};
    for (const auto& fixture : v20SstFixtures()) {
        for (bool single_instruction : {true, false}) {
            Cpu cpu(Core::Model::V20, single_instruction);
            for (size_t n = 0; n < fixture.initial.size(); ++n) {
                cpu.setRegister(registers[n], fixture.initial[n]);
            }
            for (const auto& entry : fixture.initial_ram) { cpu.getBus()->ram()[entry.first] = entry.second; }
            const auto prefetched = std::min(fixture.code.size(), fixture.queue.size());
            cpu.getBus()->setInstructionFetchBytes(fixture.code.size() - prefetched);
            cpu.getBus()->setInstructionStream(fixture.code, prefetched);
            cpu.getBus()->capture = true;
            cpu.setPrefetchQueue(fixture.queue);
            cpu.setBusCycleCapture(true);
            std::vector<Moo::Reader::Cycle> expected;
            for (const auto& c : fixture.cycles) {
                Moo::Reader::Cycle cycle{};
                cycle.t_state = c.t;
                cycle.bus_status = static_cast<uint8_t>(v20FixtureStatus[c.bus]);
                cycle.segment_status = c.segment;
                cycle.memory_status = c.memory;
                cycle.io_status = c.io;
                cycle.queue_op_status = c.queue;
                cycle.queue_byte_read = c.byte;
                cycle.pin_bitfield0.ale = c.t == 1;
                cycle.address_latch = c.address;
                cycle.data_bus = c.data;
                expected.push_back(cycle);
            }
            std::vector<CpuBusCycle> trace;
            const auto step = runSingleStepObserved(cpu, fixture.code.size(), [&](int) { trace.push_back(cpu.getBusCycle()); });
            const auto comparison = compareSstTrace(expected, trace);
            if (!comparison.timing.empty() || !comparison.bus.empty() || !comparison.queue.empty()) {
                std::fprintf(stderr, "V20 SST case %u (%s): %s; %s; %s\n", fixture.index, fixture.name,
                    comparison.timing.c_str(), comparison.bus.c_str(), comparison.queue.c_str());
            }
            require(step.completed && comparison.timing.empty() && comparison.bus.empty() && comparison.queue.empty(),
                "V20 hardware traces match with empty/full queues, prefixes and all displacement widths");
            require(compareSstAccesses(expected, cpu.getBus()->accesses, false).empty(), "V20 SST operand accesses");
            for (size_t n = 0; n < fixture.final.size(); ++n) {
                const auto actual = registers[n] == Register::PC ? cpu.getInstructionPointer() : cpu.getRegister(registers[n]);
                require(actual == fixture.final[n], "V20 SST architectural registers");
            }
            for (const auto& entry : fixture.final_ram) {
                require(cpu.getBus()->ram()[entry.first] == entry.second, "V20 SST final memory");
            }
        }
    }
}

static void cycleLogFormat(Core::Model model) {
    Cpu cpu(model);
    initialize(cpu);
    bytes(cpu, 0x10000, {0xb8,0x34,0x12, 0xa3,0x00,0x02, 0xa1,0x00,0x02, 0xe4,0x80, 0xf4});
    cpu.setCycleLogging(true);
    cpu.setBusCycleCapture(true);
    bool saw_disassembly = false, saw_wait = false, saw_fetch = false, saw_port = false, saw_microcode = false;
    unsigned writes = 0;
    int release_ready = -1;
    static constexpr std::string_view phases[] = {"  ", "T1", "T2", "T3", "T4", "Tw"};
    for (int clock = 0; clock < 300; ++clock) {
        if (clock == release_ready) {
            cpu.getBus()->ready_pin = true;
        }
        cpu.run_for(1);
        const auto& pins = cpu.getBusCycle();
        const auto& entry = cpu.getCycleLogBuffer().back();
        const auto& line = entry.text;
        require(line.size() == Logger::kMicrocodeColumn, "NEC uses Intel's fixed microcode column");
        require(line[7] == ':' && line[13] == ':' && line[57] == '[' && line[66] == ']',
            "NEC uses Intel's bus address, CPU pins and four-slot prefetch columns");
        require(line.substr(51, 2) == phases[static_cast<unsigned>(pins.phase)],
            "NEC log T-state is the captured phase, including waits");
        require((line.substr(0, 2) == "A:") == pins.ale, "NEC log ALE matches the captured pin");
        if (pins.ale) {
            require(line.substr(2, 5) == std::format("{:05X}", pins.address), "NEC log latches the full T1 address");
        }
        if (pins.phase == TState::T2 && release_ready < 0) {
            cpu.getBus()->ready_pin = false;
            release_ready = clock + 4;
        }
        if (pins.phase == TState::TWait && !pins.data_valid) {
            require(line[24] == 'z' && line.substr(68, 18) == std::string(18, ' '),
                "NEC waits show READY low without reporting an early transfer");
            saw_wait = true;
        }
        if (pins.data_valid && (pins.memory_status & 1)) {
            require(line.substr(68, 18).find(std::format("{:05X}", pins.address)) != std::string::npos,
                "NEC completed write displays its memory address");
            ++writes;
        }
        saw_disassembly |= line.substr(Logger::kDisassemblyColumn).find("MOV AX") != std::string::npos;
        saw_fetch |= line.substr(68, 18).find("<-f") != std::string::npos;
        saw_port |= line.substr(68, 18).find("port[0080]") != std::string::npos;
        if (entry.microcode) {
            require(entry.microcode->address_width == 15, "NEC logging retains all microcode address bits");
            saw_microcode = true;
        }
    }
    require(cpu.isHalted() && saw_disassembly && saw_wait && saw_fetch && saw_port && saw_microcode,
        "NEC shared log contains disassembly, waits, fetches, I/O and microcode");
    require(writes == (model == Core::Model::V20 ? 2 : 1), "NEC logs each physical memory write exactly once");

    cpu.reset();
    initialize(cpu);
    cpu.setRegister(Register::FLAGS, 0x7002); // 8080 mode.
    bytes(cpu, 0x10000, {0x76}); // HLT in 8080 mode, JBE in x86.
    cpu.run_for(60);
    for (const auto& entry : cpu.getCycleLogBuffer()) {
        require(entry.text.substr(Logger::kDisassemblyColumn).find_first_not_of(' ') == std::string::npos,
            "8080 bytes are not mislabeled by the Intel disassembler");
    }
}

static void nativeProgram(Core::Model model) {
    Cpu cpu(model);
    initialize(cpu);
    bytes(cpu, 0x10000, {0xb8,0x34,0x12, 0xbb,0x01,0x00, 0x01,0xd8,
        0xbf,0x01,0x04, 0xb9,0x03,0x00, 0xf3,0xab, 0xf4});
    cpu.setLogInstructions(true);
    cpu.setCycleLogging(true);
    cpu.setCycleLogCapacity(20);
    cpu.setBusCycleCapture(true);
    step(cpu);
    require(cpu.getRegister(Register::AX) == 0x1234 && cpu.getInstructionPointer() == 3,
        "MOV retires without consuming following opcode");
    cpu.setBreakpoint(0x1000, 8);
    require(cpu.run_for(1000) == Cpu::RunResult::BreakpointHit, "native address breakpoint");
    require(cpu.getRegister(Register::AX) == 0x1235, "continuous arithmetic");
    cpu.clearBreakpoint();
    cpu.run_for(1000);
    require(cpu.isHalted() && cpu.instructionCount() == 7, "HLT retires and stays halted");
    require(cpu.getRegister(Register::DI) == 0x407 && cpu.getRegister(Register::CX) == 0, "REP count and destination");
    for (unsigned offset = 0; offset < 6; offset += 2) {
        require(cpu.getBus()->ram()[0x20401 + offset] == 0x35 && cpu.getBus()->ram()[0x20402 + offset] == 0x12,
            "odd-address word writes retain both lanes");
    }
    require(cpu.getCycleLogSize() == 20 && !cpu.getHistory(10).empty(), "NEC debugger history and bounded logs");
    require(!cpu.getMicrocodeDisassembly(0x0b80).empty(), "NEC microcode disassembly");
    CycleLogEntry emulation_log{"", CycleLogMicrocodeState{0x6000,false,false,0,0,0,false,15}};
    std::string line;
    cpu.formatCycleLogEntry(emulation_log, line);
    require(line.find("11000000000.0000") != std::string::npos, "cycle log preserves all 15 NEC microaddress bits");
    require(line.size() == CycleLogMicrocode::formattedSize(emulation_log, cpu.getMicrocodeDisassembly(0x6000)),
        "NEC cycle log width includes mode bits");
    const auto clocks = cpu.cycle();
    cpu.run_for(25);
    require(cpu.cycle() == clocks + 25 && cpu.instructionCount() == 7, "halt clocks devices without executing instructions");
    require(cpu.getBus()->ticks == cpu.cycle(), "one motherboard tick per CPU clock");
    cpu.reset();
    require(cpu.model() == model && !cpu.isHalted() && cpu.instructionCount() == 0, "reset retains model");
}

static void cwdAfterDecimalAdjust(Core::Model model) {
    Cpu cpu(model);
    initialize(cpu);
    cpu.setRegister(Register::AX, 0x809a);
    bytes(cpu, 0x10000, {0x27, 0x99, 0xf4}); // DAA; CWD; HLT
    cpu.run_for(200);
    require(cpu.isHalted() && cpu.getRegister(Register::AX) == 0x8000,
        "DAA must apply the 0066h adjustment before CWD");
    require(cpu.getRegister(Register::DX) == 0xffff, "CWD must sign-extend AX after DAA");
}

static void enterNestedFrame(Core::Model model) {
    Cpu cpu(model);
    initialize(cpu);
    cpu.setRegister(Register::BP, 0x1100);
    bytes(cpu, 0x10000, {0xc8,0x10,0x00,0x02,0x90});
    word(cpu, 0x310fe, 0x5a3c);
    const std::array<uint8_t, 4> queue{0xc8,0x10,0x00,0x02};
    cpu.setPrefetchQueue(queue);
    step(cpu);
    require(cpu.getRegister(Register::SP) == 0x0fea && cpu.getRegister(Register::BP) == 0x0ffe,
        "ENTER allocates the nested frame and locals");
    const uint8_t expected[] = {0xfe,0x0f,0x3c,0x5a,0x00,0x11};
    require(std::equal(std::begin(expected), std::end(expected), cpu.getBus()->ram() + 0x30ffa),
        "ENTER's queued final push waits for the new frame-pointer data");
}

static void interrupts(Core::Model model) {
    Cpu cpu(model);
    initialize(cpu);
    bytes(cpu, 0x10000, {0xfb, 0x90, 0xf4, 0xbb, 0x78, 0x56, 0xf4});
    bytes(cpu, 0x10200, {0x40, 0xcf});
    word(cpu, 0x80, 0x200);
    word(cpu, 0x82, 0x1000);
    cpu.run_for(200);
    require(cpu.isHalted() && cpu.getRealIP() == 3, "initial halt");
    cpu.getBus()->irq = true;
    cpu.run_for(1000);
    require(cpu.getBus()->acknowledgements == 2, "both NEC models issue two physical INTA cycles");
    require(cpu.getRegister(Register::AX) == 1 && cpu.getRegister(Register::BX) == 0x5678,
        "interrupt handler and IRET resume after HLT");
    require(cpu.isHalted() && cpu.getRegister(Register::SP) == 0x1000, "interrupt frame restored");
}

static void fastPathParity(Core::Model model, bool waits) {
    uint64_t trace = 14695981039346656037ull;
    auto record = [&](uint64_t value) {
        for (unsigned byte = 0; byte < 8; ++byte) {
            trace = (trace ^ uint8_t(value)) * 1099511628211ull;
            value >>= 8;
        }
    };
    Cpu cpus[] = {Cpu(model), Cpu(model), Cpu(model)};
    for (auto& cpu : cpus) {
        initialize(cpu);
        cpu.setRegister(Register::FLAGS, 0x8202);
        cpu.getBus()->irq = cpu.getBus()->capture = true;
        cpu.getBus()->interrupt_vector = 0x21;
        // Odd word transfers, REP, LOCK, a queue flush and both execution modes.
        bytes(cpu, 0x10000, {0xb8,0x34,0x12, 0xbf,0x01,0x04, 0xb9,0x03,0x00, 0xf3,0xab,
            0xf0,0xff,0x06,0x01,0x04, 0xeb,0x02, 0x90,0x90, 0x0f,0xff,0x20,
            0xbb,0x78,0x56, 0xf4});
        word(cpu, 0x80, 0x200); word(cpu, 0x82, 0x1000);
        word(cpu, 0x84, 0x280); word(cpu, 0x86, 0x1000);
        bytes(cpu, 0x10200, {0x31,0x00,0x08, 0x3e,0x41, 0x32,0x01,0x05, 0x3c, 0xed,0xfd});
        bytes(cpu, 0x10280, {0x42,0xcf}); // IRQ: INC DX; IRET.
    }
    cpus[0].setBusCycleCapture(true);
    auto cycle_fields = [](const CpuBusCycle& cycle) {
        return std::tie(cycle.phase, cycle.ale, cycle.bhe, cycle.address, cycle.bus_status,
            cycle.segment_status, cycle.memory_status, cycle.io_status, cycle.data_valid,
            cycle.data, cycle.queue_status, cycle.queue_byte);
    };
    for (unsigned n = 0; n < 4000 && !cpus[0].isHalted(); ++n) {
        const auto previous_accesses = cpus[0].getBus()->accesses.size();
        // Resume capture at different bus phases, including READY stalls.
        const bool capture = n % 7 < 3;
        cpus[2].setBusCycleCapture(capture);
        for (auto& cpu : cpus) {
            cpu.getBus()->ready_pin = !waits || n % 19 >= 4;
            cpu.run_for(1);
        }
        // Record the original per-clock behavior, independently of which path
        // the optimized core takes. Hash fields explicitly, without padding.
        for (unsigned reg = 0; reg < 32; ++reg) {
            record(cpus[0].getRegisters()[reg]);
        }
        record(cpus[0].cycle());
        record(cpus[0].instructionCount());
        record(cpus[0].isHalted());
        std::apply([&](auto... fields) { (record(uint64_t(fields)), ...); }, cycle_fields(cpus[0].getBusCycle()));
        const auto& recorded_bus = *cpus[0].getBus();
        record(recorded_bus.acknowledgements);
        record(recorded_bus.locked);
        record(recorded_bus.passive);
        record(recorded_bus.address);
        record(uint64_t(recorded_bus.bus_status));
        record(recorded_bus.accesses.size());
        for (size_t j = previous_accesses; j < recorded_bus.accesses.size(); ++j) {
            const auto& access = recorded_bus.accesses[j];
            record(access.address);
            record(access.value);
            record(access.write);
            record(access.port);
        }
        for (unsigned i = 1; i < 3; ++i) {
            require(std::equal(cpus[0].getRegisters(), cpus[0].getRegisters() + 32, cpus[i].getRegisters()) &&
                    cpus[0].cycle() == cpus[i].cycle() && cpus[0].instructionCount() == cpus[i].instructionCount() &&
                    cpus[0].isHalted() == cpus[i].isHalted() && cpus[0].getQueueStatus() == cpus[i].getQueueStatus(),
                "fast, captured and mixed NEC execution agree on every clock");
            const auto& expected = *cpus[0].getBus();
            const auto& actual = *cpus[i].getBus();
            require(expected.acknowledgements == actual.acknowledgements && expected.locked == actual.locked &&
                    expected.passive == actual.passive && expected.address == actual.address &&
                    expected.bus_status == actual.bus_status && expected.accesses.size() == actual.accesses.size(),
                "NEC fast path preserves bus timing, interrupt acknowledgements and LOCK");
            for (size_t j = previous_accesses; j < expected.accesses.size(); ++j) {
                const auto& a = expected.accesses[j];
                const auto& b = actual.accesses[j];
                require(std::tie(a.address, a.value, a.write, a.port) == std::tie(b.address, b.value, b.write, b.port),
                    "NEC bus reads and writes match on the same clock");
            }
        }
        if (capture) {
            require(cycle_fields(cpus[0].getBusCycle()) == cycle_fields(cpus[2].getBusCycle()),
                "enabling NEC capture midway through execution produces the same pins");
        }
    }
    require(cpus[0].isHalted() && cpus[0].isNativeMode() && cpus[0].getRegister(Register::AX) == 0x1242 &&
            cpus[0].getRegister(Register::BX) == 0x5678 && cpus[0].getRegister(Register::DX) == 1 &&
            cpus[0].getBus()->acknowledgements == 2 && cpus[0].getBus()->memory[0x20401] == 0x35 &&
            cpus[0].getBus()->memory[0x20501] == 0x41,
        "NEC parity program completes its IRQ, REP, LOCK and 8080 round trip");
    for (unsigned i = 1; i < 3; ++i) {
        require(cpus[0].getBus()->memory == cpus[i].getBus()->memory, "NEC fast path preserves all memory writes");
    }
    // This trace includes IRQ entry timing, IRET FLAGS writeback and V30 word-prefetch arbitration.
    const uint64_t expected = model == Core::Model::V20
        ? (waits ? 0xcd4058abc9363aa9ull : 0xf71307741b0f8df6ull)
        : (waits ? 0x693a0d3af2efc145ull : 0x39b7ef10644610ceull);
    require(trace == expected, "NEC per-clock trace matches the model's reference");
}

static void modes(Core::Model model) {
    Cpu cpu(model);
    initialize(cpu);
    // BRKEM 20h; MOV BX,ABCDh; HLT.
    bytes(cpu, 0x10000, {0x0f,0xff,0x20, 0xbb,0xcd,0xab, 0xf4});
    word(cpu, 0x80, 0x200); word(cpu, 0x82, 0x1000);
    word(cpu, 0x84, 0x300); word(cpu, 0x86, 0x1000);
    // 8080: LXI SP,800h; LXI H,400h; MVI M,12h; MOV A,M;
    // ADI 34h; STA 500h; CALL 220h; CALLN 21h; RETEM.
    bytes(cpu, 0x10200, {0x31,0x00,0x08, 0x21,0x00,0x04, 0x36,0x12, 0x7e,
        0xc6,0x34, 0x32,0x00,0x05, 0xcd,0x20,0x02, 0xed,0xed,0x21, 0xed,0xfd});
    bytes(cpu, 0x10220, {0x3c, 0xc9}); // INR A; RET.
    bytes(cpu, 0x10300, {0x40, 0xcf}); // Native INC AX; IRET back to 8080.
    step(cpu);
    require(!cpu.isNativeMode() && cpu.getRealIP() == 0x200 && cpu.getRegister(Register::SP) == 0xffa,
        "BRKEM selects emulation and saves native stack frame");
    for (int n = 0; n < 30 && !cpu.isHalted(); ++n) { step(cpu); }
    require(cpu.isHalted() && cpu.isNativeMode(), "RETEM returns to native instruction stream");
    require(cpu.getBus()->ram()[0x20400] == 0x12 && cpu.getBus()->ram()[0x20500] == 0x46,
        "8080 memory and ALU microcode");
    require(cpu.getRegister(Register::AX) == 0x48 && cpu.getRegister(Register::BX) == 0xabcd,
        "8080 CALL/RET and CALLN/IRET preserve mode and registers");
    require(cpu.getRegister(Register::BP) == 0x800 && cpu.getRegister(Register::SP) == 0x1000,
        "8080 and native stacks remain independent");
}

static void waitsAndControls(Core::Model model) {
    Cpu cpu(model);
    initialize(cpu);
    bytes(cpu, 0x10000, {0xb8,0x34,0x12, 0xcd,0x19, 0xf4});
    cpu.getBus()->ready_pin = false;
    cpu.run_for(40);
    require(cpu.instructionCount() == 0 && cpu.getRegister(Register::AX) == 0 && cpu.getBus()->ticks == 40,
        "READY wait holds transaction while devices advance");
    cpu.getBus()->ready_pin = true;
    cpu.setSoftwareInterruptBreakpoint(0x19);
    require(cpu.run_for(1000) == Cpu::RunResult::BreakpointHit, "software interrupt breakpoint");
    require(cpu.getRegister(Register::AX) == 0x1234 && cpu.getRegister(Register::SP) == 0x1000,
        "INT breakpoint precedes stack writes");
    cpu.reset(); initialize(cpu);
    require(cpu.run_for(1000) == Cpu::RunResult::BreakpointHit, "reset preserves debugger controls");
}

static void interruptEdges(Core::Model model) {
    Cpu cpu(model);
    initialize(cpu);
    // A pending IRQ must wait for the instruction following STI.
    bytes(cpu, 0x10000, {0xfb, 0x40, 0xf4});
    bytes(cpu, 0x10200, {0x89,0xc3, 0xcf}); // MOV BX,AX; IRET.
    word(cpu, 0x80, 0x200); word(cpu, 0x82, 0x1000);
    cpu.getBus()->irq = true;
    cpu.run_for(1000);
    require(cpu.getRegister(Register::BX) == 1 && cpu.isHalted(), "STI enables the pending IRQ after INC");

    cpu.reset(); initialize(cpu);
    bytes(cpu, 0x10000, {0x90, 0xf4});
    bytes(cpu, 0x10200, {0x43,0xf4}); // INC BX; HLT.
    word(cpu, 4, 0x200); word(cpu, 6, 0x1000);
    cpu.setRegister(Register::FLAGS, 0x8102);
    cpu.run_for(1000);
    require(cpu.getRegister(Register::BX) == 1 && cpu.getBus()->acknowledgements == 2,
        "TF uses the microcoded trap vector without additional INTA");
    require(cpu.getBus()->ram()[0x30ffa] == 1, "trap return IP follows the trapped instruction");

    cpu.reset(); initialize(cpu);
    cpu.setRegister(Register::BX, 0);
    bytes(cpu, 0x10000, {0xf4});
    word(cpu, 8, 0x200); word(cpu, 10, 0x1000);
    cpu.run_for(50);
    cpu.setNmiLine(true);
    cpu.run_for(1000);
    require(cpu.getRegister(Register::BX) == 1 && cpu.getRealIP() == 0x202, "NMI wakes HLT with IF clear");
    cpu.run_for(50);
    require(cpu.getRegister(Register::BX) == 1, "NMI is edge triggered");
}

static void haltBusTiming(Core::Model model) {
    Cpu cpu(model);
    initialize(cpu);
    bytes(cpu, 0x10000, {0xf4, 0x40, 0xf4}); // HLT; INC AX; HLT, with IF clear.
    cpu.setBusCycleCapture(true);
    int decode = -1, last_fetch = -1, halt = -1;
    for (int clock = 0; clock < 40; ++clock) {
        cpu.run_for(1);
        const auto& pins = cpu.getBusCycle();
        const auto status = static_cast<BusStatus>(pins.bus_status);
        if (pins.queue_status == QueueReadState::FirstByte && pins.queue_byte == 0xf4) {
            decode = clock;
        }
        if (pins.ale && status == BusStatus::InstructionFetch) {
            last_fetch = clock;
        }
        if (status == BusStatus::Halt) {
            require(halt < 0 && decode >= 0 && last_fetch >= 0, "one HALT announcement after decode");
            require(clock == std::max(decode + 2, last_fetch + 5), "HALT waits for the final prefetch");
            require(pins.phase == TState::T1 && pins.ale && pins.bhe == (model == Core::Model::V30),
                "HALT T1 asserts ALE with byte lanes disabled");
            halt = clock;
            cpu.getBus()->ready_pin = false;
        }
        if (halt >= 0) {
            require(!pins.memory_status && !pins.io_status && !pins.data_valid, "HALT has no bus transfer");
            if (clock > halt) {
                constexpr TState tail[] = {TState::T2, TState::T3, TState::T4};
                const auto phase = clock <= halt + 3 ? tail[clock - halt - 1] : TState::TIdle;
                require(!pins.ale && status == BusStatus::Passive && pins.phase == phase,
                    "HALT returns to passive even with READY low");
            }
        }
    }
    require(halt >= 0 && cpu.isHalted(), "CPU remains in standby");
    cpu.getBus()->ready_pin = true;
    cpu.getBus()->irq = true;
    cpu.run_for(1);
    cpu.getBus()->irq = false;
    cpu.run_for(60);
    require(cpu.getBus()->acknowledgements == 0 && cpu.getRegister(Register::AX) == 1 &&
            cpu.isHalted() && cpu.instructionCount() == 3, "masked INTR resumes at the byte after HLT");
}

static void v30InterruptEntryTiming() {
    auto check = [](std::initializer_list<uint8_t> instruction, unsigned irq_clock, unsigned first_inta) {
        Cpu cpu(Core::Model::V30);
        initialize(cpu);
        bytes(cpu, 0x10000, instruction);
        cpu.setRegister(Register::FLAGS, 0x8202);
        cpu.setBusCycleCapture(true);
        for (unsigned clock = 0; clock <= first_inta + 7; ++clock) {
            cpu.run_for(1);
            const auto& cycle = cpu.getBusCycle();
            const bool inta = cycle.ale && cycle.bus_status == static_cast<uint8_t>(BusStatus::InterruptAcknowledge);
            require(inta == (clock == first_inta || clock == first_inta + 7), "V30 interrupt acknowledge T1 timing");
            if (clock == irq_clock) {
                cpu.getBus()->irq = true;
            }
        }
    };
    // V30 tin_cycle captures, counting from the first code fetch with an empty queue.
    check({0x90}, 5, 12);                    // 90 #7: NOP samples INTR before retirement.
    check({0xf0, 0x00, 0x57, 0x80}, 14, 32); // 00 #339: LOCK ADD [BX-80h],DL finishes its write first.
    // F4 #1410: TEST reads its high immediate byte during fetch T3. An odd
    // displacement reproduces the capture's split operand read with BP and DI zero.
    check({0x2e, 0xf7, 0x43, 0x33, 0xc4, 0x54, 0xf4}, 12, 32);
}

static void v30HaltWakeTiming() {
    // V30 tin_cycle/F4: an INTR edge can restart fetching even when NMI wins.
    for (const auto [intr, nmi] : {std::pair{true, false}, {false, true}, {true, true}}) {
        Cpu cpu(Core::Model::V30);
        initialize(cpu);
        bytes(cpu, 0x10000, {0xf4});
        cpu.setRegister(Register::FLAGS, Core::MF | Core::IF | 2);
        cpu.run_for(40);
        require(cpu.isHalted(), "HLT reaches standby before wake input");
        cpu.getBus()->irq = intr;
        cpu.setNmiLine(nmi);
        cpu.setBusCycleCapture(true);
        // With this empty initial queue there is room for a word on wake.
        const unsigned entry = nmi ? (intr ? 12 : 13) : 8;
        for (unsigned clock = 1; clock <= entry; ++clock) {
            cpu.run_for(1);
            const auto& pins = cpu.getBusCycle();
            require(pins.ale == ((intr && clock == 4) || clock == entry), "standby wake ALE timing");
            if (!pins.ale) { continue; }
            const auto status = static_cast<BusStatus>(pins.bus_status);
            if (clock == 4) {
                require(status == BusStatus::InstructionFetch, "INTR restarts prefetch on wake");
            } else if (nmi) {
                require(status == BusStatus::MemoryRead && pins.address == 8, "NMI wins standby arbitration");
            } else {
                require(status == BusStatus::InterruptAcknowledge, "IRQ wake reaches first INTA");
            }
        }
    }
}

static void v30HaltAfterSplitWrite() {
    Cpu cpu(Core::Model::V30);
    initialize(cpu);
    // NEG WORD [0001h]; HLT. Both bytes of the odd write remain on AD15:0.
    constexpr std::array<uint8_t, 6> queue{0xf7, 0x1e, 0x01, 0x00, 0xf4, 0x90};
    cpu.setPrefetchQueue(queue);
    word(cpu, 0x20001, 0x1234);
    cpu.setBusCycleCapture(true);
    for (unsigned clock = 0; clock < 100; ++clock) {
        cpu.run_for(1);
        const auto& pins = cpu.getBusCycle();
        if (pins.ale && pins.bus_status == static_cast<uint8_t>(BusStatus::Halt)) {
            require((pins.address & 0xffff) == 0xcced, "HALT retains both lanes of the preceding split write");
            return;
        }
    }
    require(false, "split write reaches HALT");
}

static void v30NearCallTiming() {
    auto check = [](Cpu& cpu, int empty_clock, int write_clock) {
        cpu.setBusCycleCapture(true);
        for (int clock = 0; clock <= write_clock + 4; ++clock) {
            cpu.run_for(1);
            const auto& cycle = cpu.getBusCycle();
            require((cycle.queue_status == QueueReadState::Flush) == (clock == empty_clock),
                "near CALL queue-empty timing");
            if (clock < empty_clock) { continue; }
            require(cycle.ale == (clock == write_clock || clock == write_clock + 4),
                "near CALL stack write and first target fetch timing");
            if (clock == write_clock) {
                require(cycle.bus_status == static_cast<uint8_t>(BusStatus::MemoryWrite) &&
                        cycle.address == 0x30ffe, "near CALL pushes the return IP");
            } else if (clock == write_clock + 4) {
                require(cycle.bus_status == static_cast<uint8_t>(BusStatus::InstructionFetch) &&
                        cycle.address == 0x10020, "near CALL fetches the target after the stack write");
            }
        }
    };
    Cpu cpu(Core::Model::V30);
    initialize(cpu);
    cpu.setRegister(Register::PC, 1);
    bytes(cpu, 0x10001, {0xe8, 0x1c, 0x00});
    cpu.setPrefetchQueue({});
    check(cpu, 13, 16); // E8 #7: odd IP, empty initial queue, idle BIU at FLUSH.

    cpu.reset();
    initialize(cpu);
    cpu.setRegister(Register::DI, 1);
    word(cpu, 0x20001, 0x20);
    cpu.setPrefetchQueue(std::array<uint8_t, 6>{0xff, 0x15, 0x90, 0x90, 0x90, 0x90});
    check(cpu, 18, 21); // FF.2 #1: CALL [DI] after a split operand read.

    cpu.reset();
    initialize(cpu);
    cpu.setPrefetchQueue(std::array<uint8_t, 6>{0xe8, 0x1d, 0x00, 0x90, 0x90, 0x90});
    check(cpu, 9, 10); // E8 #1: an active fetch delays the queue reset.
}

static void v30TrapVectorTiming() {
    auto check = [](std::initializer_list<uint8_t> instruction, unsigned first_read, bool branch) {
        Cpu cpu(Core::Model::V30);
        initialize(cpu);
        bytes(cpu, 0x10000, instruction);
        cpu.setRegister(Register::FLAGS, Core::MF | Core::TF | Core::OF | 2);
        cpu.setBusCycleCapture(true);
        for (unsigned clock = 0; clock <= first_read + 4; ++clock) {
            cpu.run_for(1);
            const auto& cycle = cpu.getBusCycle();
            if (branch && clock == 13) {
                require(cycle.ale && cycle.bus_status == static_cast<uint8_t>(BusStatus::InstructionFetch) &&
                        cycle.address == 0x1000f, "taken JO fetches its target before the trap vector");
            }
            const bool read = cycle.ale && cycle.bus_status == static_cast<uint8_t>(BusStatus::MemoryRead);
            require(read == (clock == first_read || clock == first_read + 4), "INT1 vector-read T1 timing");
            if (read) {
                require(cycle.address == (clock == first_read ? 4u : 6u), "INT1 reads the vector offset then segment");
            }
        }
    };
    // V30 tin_cycle, empty queue and even starting IP, counting from the first fetch.
    check({0x70, 0x0d}, 20, true); // 70 #1: TF is selected while the branch FLUSH waits.
    check({0xfa}, 16, false);      // FA #1: CLI selects TF at retirement.
}

static void prefetchOnRepInterrupt(Core::Model model) {
    Cpu cpu(model);
    initialize(cpu);
    cpu.setRegister(Register::FLAGS, Core::MF | Core::IF | 2);
    cpu.setRegister(Register::CX, 3);
    cpu.setRegister(Register::SI, 0x10);
    cpu.setRegister(Register::DI, 0x20);
    bytes(cpu, 0x10000, {0xf2, 0xa4, 0xf4}); // REPNE MOVSB; HLT.
    cpu.setBusCycleCapture(true);

    // V30 tin_cycle/A4 #118 shows the restart fetch before the first INTA.
    bool saw_restart_fetch = false;
    for (unsigned clock = 0; clock < 100; ++clock) {
        cpu.run_for(1);
        const auto& cycle = cpu.getBusCycle();
        if (!cycle.ale) { continue; }
        const auto status = static_cast<BusStatus>(cycle.bus_status);
        if (status == BusStatus::MemoryRead && cycle.address == 0x20010) {
            cpu.getBus()->irq = true;
        }
        if (status == BusStatus::InstructionFetch && cycle.address == 0x10000 && cpu.getBus()->irq) {
            saw_restart_fetch = true;
        }
        if (status == BusStatus::InterruptAcknowledge) {
            require(saw_restart_fetch, "REP restart prefetch precedes the first interrupt acknowledge");
            return;
        }
    }
    require(false, "interrupted REP reaches the first interrupt acknowledge");
}

static void singleStepInterruptEntry(Core::Model model) {
    for (const bool nmi : {false, true}) {
        Cpu cpu(model);
        initialize(cpu);
        cpu.setRegister(Register::FLAGS, Core::MF | Core::TF | Core::IF | 2);
        word(cpu, 4, 0x200);
        word(cpu, 6, 0x1000);
        const unsigned vector = nmi ? 2 : cpu.getBus()->interrupt_vector;
        word(cpu, vector * 4, 0x123);
        word(cpu, vector * 4 + 2, 0x2000);
        bytes(cpu, 0x20123, {0x43, 0xf4}); // INC BX; HLT
        cpu.setBreakpoint(0x1000, 0x200);
        cpu.setNmiLine(nmi);
        cpu.getBus()->irq = !nmi;

        require(cpu.run_for(1000) == Cpu::RunResult::BreakpointHit, "external interrupt entry takes INT1");
        require(cpu.getRegister(Register::SP) == 0xff4, "external interrupt and INT1 each push a frame");
        const auto* frame = cpu.getBus()->ram() + 0x30ff4;
        require(frame[0] == 0x23 && frame[1] == 0x01 && frame[2] == 0 && frame[3] == 0x20,
                "INT1 saves the external handler's initial CS:IP");
        require(cpu.getRegister(Register::BX) == 0, "INT1 precedes the first handler instruction");
    }
}

static void nmiAtNopBoundary(Core::Model model) {
    for (const int delay : {0, 1}) {
        Cpu cpu(model);
        initialize(cpu);
        cpu.setRegister(Register::FLAGS, Core::MF | Core::TF | 2);
        bytes(cpu, 0x10000, {0x90, 0x90});
        word(cpu, 4, 0x100); word(cpu, 6, 0x2000);
        word(cpu, 8, 0x200); word(cpu, 10, 0x2000);
        bytes(cpu, 0x20100, {0xf4});
        bytes(cpu, 0x20200, {0xf4});

        do {
            cpu.run_for(1);
        } while (cpu.getQueueStatus() != QueueReadState::FirstByte && cpu.cycle() < 100);
        require(cpu.getQueueStatus() == QueueReadState::FirstByte, "NOP consumes its opcode");
        cpu.run_for(delay);
        cpu.setNmiLine(true);
        cpu.run_for(500);

        // The second frame returns to the first handler's entry point.
        const auto* frame = cpu.getBus()->ram() + 0x30ff4;
        const unsigned first_handler = frame[0] | (frame[1] << 8);
        require(cpu.isHalted() && cpu.getRegister(Register::SP) == 0xff4, "NMI and INT1 each push one frame");
        require(first_handler == (delay == 0 ? 0x200u : 0x100u),
                "NMI wins on the NOP first-byte pulse and follows INT1 one clock later");
    }
}

static void singleStepWait(Core::Model model) {
    for (bool busy : {false, true}) {
        Cpu cpu(model);
        initialize(cpu);
        bytes(cpu, 0x10000, {0x9b, 0xf4}); // WAIT; HLT.
        word(cpu, 4, 0x200);
        word(cpu, 6, 0x1000);
        cpu.setBusyLine(busy);
        cpu.setRegister(Register::FLAGS, Core::MF | Core::TF | 2);
        cpu.setBreakpoint(0x1000, 0x200);
        require(cpu.run_for(1000) == Cpu::RunResult::BreakpointHit, "WAIT takes INT1 with TF set");
        const auto* frame = cpu.getBus()->ram() + 0x30ffa;
        require(frame[0] == (busy ? 0 : 1) && frame[1] == 0,
            "INT1 restarts a busy WAIT and resumes after a completed WAIT");
    }
}

static void singleStepRep(Core::Model model) {
    Cpu cpu(model);
    initialize(cpu);
    cpu.setRegister(Register::AX, 0x5a);
    cpu.setRegister(Register::CX, 3);
    cpu.setRegister(Register::FLAGS, 0x8102);
    bytes(cpu, 0x10000, {0xf3, 0xaa, 0xf3, 0xae, 0xf4}); // REP STOSB; REPE SCASB; HLT
    word(cpu, 4, 0x200);
    word(cpu, 6, 0x1000);
    bytes(cpu, 0x10200, {0xcf}); // IRET restores TF for the next iteration.

    for (unsigned iteration = 1; iteration <= 3; ++iteration) {
        cpu.setBreakpoint(0x1000, 0x200);
        require(cpu.run_for(1000) == Cpu::RunResult::BreakpointHit, "INT1 after each REP iteration");
        require(cpu.getRegister(Register::CX) == 3 - iteration && cpu.getRegister(Register::DI) == iteration,
                "each trap observes exactly one completed store");
        const auto* frame = cpu.getBus()->ram() + 0x30ffa;
        const unsigned return_ip = frame[0] | (frame[1] << 8);
        require(return_ip == (iteration == 3 ? 2u : 0u), "INT1 resumes REP until the final iteration");
        cpu.clearBreakpoint();
        step(cpu);
    }

    cpu.setRegister(Register::CX, 3);
    cpu.setBreakpoint(0x1000, 0x200);
    require(cpu.run_for(1000) == Cpu::RunResult::BreakpointHit, "INT1 after terminating REPE comparison");
    require(cpu.getRegister(Register::CX) == 2 && cpu.getRegister(Register::DI) == 4,
            "REPE SCASB stops on its first mismatch");
    const auto* frame = cpu.getBus()->ram() + 0x30ffa;
    require(frame[0] == 4 && frame[1] == 0, "a completed REPE resumes after the instruction with CX nonzero");
}

static void irqDuringConditionalCompare(Core::Model model) {
    for (uint8_t prefix : {0xf3, 0xf2}) {
        const bool repe = prefix == 0xf3;
        for (bool firstContinues : {false, true}) {
            Cpu cpu(model);
            initialize(cpu);
            cpu.setRegister(Register::FLAGS, 0xf202);
            cpu.setRegister(Register::CX, 3);
            cpu.setRegister(Register::SI, 0x100);
            cpu.setRegister(Register::DI, 0x200);
            bytes(cpu, 0x10000, {prefix, 0xa6, 0xf4}); // REPE/REPNE CMPSB; HLT
            bytes(cpu, 0x20100, {0x33, 0x33, 0x33});
            const bool firstEqual = repe == firstContinues;
            const uint8_t continuingByte = repe ? 0x33 : 0x44;
            bytes(cpu, 0x20200, {static_cast<uint8_t>(firstEqual ? 0x33 : 0x44), continuingByte, continuingByte});
            cpu.getBus()->interrupt_vector = 9;
            word(cpu, 9 * 4, 0x200);
            word(cpu, 9 * 4 + 2, 0x1000);
            bytes(cpu, 0x10200, {0xcf}); // IRET

            for (unsigned clock = 0; clock < 100; ++clock) {
                cpu.run_for(1);
                if (cpu.getBus()->bus_status == BusStatus::MemoryRead) {
                    cpu.getBus()->irq = true;
                    break;
                }
            }

            cpu.setBreakpoint(0x1000, 0x200);
            require(cpu.run_for(500) == Cpu::RunResult::BreakpointHit, "IRQ1 during first CMPSB enters its handler");

            const auto* frame = cpu.getBus()->ram() + 0x30ffa;
            const unsigned savedIp = frame[0] | (frame[1] << 8);
            require(cpu.getRegister(Register::CX) == 2 && savedIp == (firstContinues ? 0u : 2u),
                    "IRQ1 restarts CMPSB only when another comparison is due");

            cpu.clearBreakpoint();
            cpu.run_for(500);

            const unsigned compared = firstContinues ? 3 : 1;
            require(cpu.isHalted() && cpu.getRegister(Register::SP) == 0x1000 &&
                    cpu.getRegister(Register::CX) == 3 - compared &&
                    cpu.getRegister(Register::SI) == 0x100 + compared && cpu.getRegister(Register::DI) == 0x200 + compared &&
                    ((cpu.getRegister(Register::FLAGS) & Core::ZF) != 0) == firstEqual,
                    "IRET preserves the terminating comparison or resumes the unfinished repeat");
        }
    }
}

static void xlatAfterFarPointerLoad(Core::Model model) {
    Cpu cpu(model);
    initialize(cpu);

    // BIOS disk-parameter lookup: LDS leaves INC2 selected before XLAT.
    bytes(cpu, 0x10000, {0xc5,0x1e,0x00,0x01, 0xb0,0x00,0xd7, 0xb0,0x01,0xd7, 0xf4});
    word(cpu, 0x20100, 0x3456);
    word(cpu, 0x20102, 0x4000);
    bytes(cpu, 0x43456, {0xcf,0x02,0x25});
    step(cpu);
    require(cpu.getRegister(Register::DS) == 0x4000 && cpu.getRegister(Register::BX) == 0x3456,
        "LDS loads both parts of the disk-parameter pointer");

    step(cpu);
    const auto flags = cpu.getRegister(Register::FLAGS);

    step(cpu);
    require(uint8_t(cpu.getRegister(Register::AX)) == 0xcf,
        "XLAT after LDS adds AL to BX instead of reusing INC2");
    require(cpu.getRegister(Register::FLAGS) == flags, "XLAT preserves flags");

    step(cpu);
    step(cpu);
    require(uint8_t(cpu.getRegister(Register::AX)) == 0x02,
        "successive XLAT instructions use the new AL index");
}

static void repeatByteScan(Core::Model model) {
    // COMMAND.COM scans environment strings with REPNE SCASB and CX=0100h.
    for (uint16_t count : {0, 1, 0xff, 0x100, 0x101, 0xff00}) {
        for (uint8_t prefix : {0xf2, 0xf3}) {
            Cpu cpu(model);
            initialize(cpu);
            cpu.setRegister(Register::AX, 0x1900);
            cpu.setRegister(Register::CX, count);
            cpu.setRegister(Register::FLAGS, 0xf203);
            bytes(cpu, 0x10000, {prefix,0xae,0xf4});

            if (prefix == 0xf2) {
                bytes(cpu, 0x20000, {'P','A','T','H','=',0});
            }
            else {
                bytes(cpu, 0x20000, {0,0,0,0,0,1});
            }
            cpu.run_for(1000);
            const auto scanned = std::min<unsigned>(count, 6);
            require(cpu.isHalted(), "repeated SCASB must finish");
            require(cpu.getRegister(Register::DI) == scanned && cpu.getRegister(Register::CX) == count - scanned,
                "byte string count uses all 16 bits of CX");

            if (count == 0) {
                require(cpu.getRegister(Register::FLAGS) == 0xf203, "zero-count scan preserves flags");
            } else {
                const bool equal = prefix == 0xf2 ? scanned == 6 : scanned < 6;
                require(bool(cpu.getRegister(Register::FLAGS) & 0x40) == equal,
                    "SCASB flags use the byte comparison even with AH nonzero");
            }
        }
    }
}

static void repeatStringCounts(Core::Model model) {
    // Every REP string entry tests CX through PASS, regardless of operand size.
    for (uint8_t family : {0x6c, 0x6e, 0xa4, 0xa6, 0xaa, 0xac, 0xae}) {
        for (bool wide : {false, true}) {
            for (uint8_t prefix : {0xf2, 0xf3}) {
                for (bool backwards : {false, true}) {
                    for (uint16_t count : {0, 1, 0xff, 0x100, 0x101}) {
                        Cpu cpu(model);
                        initialize(cpu);
                        cpu.setRegister(Register::ES, 0x4000);

                        const uint16_t initial_ax = family == 0xac ? 0xabcd : 0x1234;
                        cpu.setRegister(Register::AX, initial_ax);
                        cpu.setRegister(Register::CX, count);
                        cpu.setRegister(Register::DX, 0x80);
                        cpu.setRegister(Register::SI, 0x1000);
                        cpu.setRegister(Register::DI, 0x3000);
                        const uint16_t flags = backwards ? 0x8457 : 0x8057;
                        cpu.setRegister(Register::FLAGS, flags);

                        bytes(cpu, 0x10000, {prefix, uint8_t(family | wide), 0xf4});

                        const unsigned width = wide ? 2 : 1;
                        const int stride = backwards ? -int(width) : int(width);
                        const bool compare = family == 0xa6 || family == 0xae;
                        const bool source = family == 0x6e || family == 0xa4 || family == 0xa6 || family == 0xac;
                        const bool destination = family == 0x6c || family == 0xa4 || family == 0xa6 || family == 0xaa || family == 0xae;
                        const bool writes_memory = family == 0x6c || family == 0xa4 || family == 0xaa;

                        for (unsigned n = 0; n < count; ++n) {
                            // Keep REPE comparisons equal and REPNE comparisons unequal.
                            const auto source_address = 0x20000 + uint16_t(0x1000 + int(n) * stride);
                            const auto destination_address = 0x40000 + uint16_t(0x3000 + int(n) * stride);
                            const uint16_t destination_value = compare ? (prefix == 0xf3 ? 0x1234 : 0x5678) : 0;
                            if (wide) {
                                word(cpu, source_address, 0x1234);
                                word(cpu, destination_address, destination_value);
                            } else {
                                cpu.getBus()->memory[source_address] = 0x34;
                                cpu.getBus()->memory[destination_address] = uint8_t(destination_value);
                            }
                        }

                        cpu.getBus()->capture = true;
                        cpu.run_for(100000);

                        const bool completed = cpu.isHalted() && cpu.getRegister(Register::CX) == 0;
                        if (!completed) {
                            std::fprintf(stderr, "REP failure: model=%d prefix=%02X opcode=%02X DF=%d count=%04X CX=%04X\n",
                                int(model), prefix, family | wide, backwards, count, cpu.getRegister(Register::CX));
                        }
                        require(completed, "every REP string instruction consumes the full 16-bit count");
                        require(cpu.getRegister(Register::SI) == uint16_t(0x1000 + (source ? count * stride : 0)),
                            "REP source advances by count times signed operand width");
                        require(cpu.getRegister(Register::DI) == uint16_t(0x3000 + (destination ? count * stride : 0)),
                            "REP destination advances by count times signed operand width");
                        require(cpu.getRegister(Register::AX) == (family == 0xac && count ? (wide ? 0x1234 : 0xab34) : initial_ax),
                            "LODS loads the accumulator and other string operations preserve it");

                        unsigned reads = 0, writes = 0, port_reads = 0, port_writes = 0;

                        for (const auto& access : cpu.getBus()->accesses) {
                            if (access.port) {
                                require(access.address == 0x80 || (wide && access.address == 0x81), "string I/O uses DX");
                                if (access.write) {
                                    ++port_writes;
                                    require(access.value == (access.address == 0x80 ? 0x34 : 0x12), "OUTS transfers source data");
                                } else {
                                    ++port_reads;
                                }
                            } else if (access.write) {
                                ++writes;
                            } else {
                                ++reads;
                            }
                        }

                        require(reads == count * width * (unsigned(source) + unsigned(compare)), "REP memory read count");
                        require(writes == (writes_memory ? count * width : 0), "REP memory write count");
                        require(port_reads == (family == 0x6c ? count * width : 0), "REP port read count");
                        require(port_writes == (family == 0x6e ? count * width : 0), "REP port write count");

                        if (writes_memory) {
                            for (unsigned n = 0; n < count; ++n) {
                                const auto address = 0x40000 + uint16_t(0x3000 + int(n) * stride);
                                require(cpu.getBus()->memory[address] == (family == 0x6c ? 0xff : 0x34), "REP writes each low byte");
                                if (wide) {
                                    require(cpu.getBus()->memory[address + 1] == (family == 0x6c ? 0xff : 0x12), "REP writes each high byte");
                                }
                            }
                        }

                        if (!compare || count == 0) {
                            require(cpu.getRegister(Register::FLAGS) == flags, "REP transfer and zero-count operations preserve flags");
                        } else {
                            require(bool(cpu.getRegister(Register::FLAGS) & 0x40) == (prefix == 0xf3), "REP comparison flags reflect the last element");
                        }
                    }
                }
            }
        }
    }
}

static void emulationAlu(Core::Model model) {
    Cpu cpu(model);
    initialize(cpu);

    bytes(cpu, 0x10000, {0x0f,0xff,0x20});
    word(cpu, 0x80, 0x200); word(cpu, 0x82, 0x1000);
    bytes(cpu, 0x10200, {0x3e,0x81, 0x06,0x82, 0x80,0x88,0x90,0x98,0xa0,0xa8,0xb0,0xb8,
        0xfe,0x83, 0x07,0x0f,0x17,0x1f, 0x76});

    step(cpu);
    step(cpu);
    step(cpu);

    const uint8_t expectedA[] = {0x03,0x86,0x04,0x82,0x82,0x00,0x82,0x82,0x82,0x05,0x82,0x05,0x82};
    const bool expectedCarry[] = {true,false,false,true,false,false,false,false,true,true,true,true,true};

    for (unsigned n = 0; n < std::size(expectedA); ++n) {
        step(cpu);
        require(uint8_t(cpu.getRegister(Register::AX)) == expectedA[n], "8080 ALU bank / CMP result suppression");
        require(bool(cpu.getRegister(Register::FLAGS) & 1) == expectedCarry[n], "8080 carry and rotate routing");
    }

    step(cpu);

    require(cpu.isHalted() && !cpu.isNativeMode(), "8080 HLT");
}

int main() {
    instructionGroupDecoding();
    v30InterruptEntryTiming();
    v30HaltWakeTiming();
    v30HaltAfterSplitWrite();
    v30NearCallTiming();
    v30TrapVectorTiming();
    firstV20Sst();
    v20SstTiming();

    Cpu default_cpu;
    require(default_cpu.model() == Core::Model::V30, "NEC adapter defaults to V30");

    initialize(default_cpu);
    bytes(default_cpu, 0x10000, {0xb8,0x34,0x12,0xf4});

    default_cpu.run_for(200);
    require(default_cpu.isHalted() && default_cpu.getRegister(Register::AX) == 0x1234,
        "default V30 executes through the XTCE bus");
    default_cpu.reset();

    require(default_cpu.model() == Core::Model::V30, "reset restores the V30 default");

    for (auto model : {Core::Model::V20, Core::Model::V30}) {
        prefixLock(model);
        resetFlags(model);
        nativeBusWidths(model);
        cycleLogFormat(model);
        nativeProgram(model);
        cwdAfterDecimalAdjust(model);
        enterNestedFrame(model);
        interrupts(model);
        fastPathParity(model, false);
        fastPathParity(model, true);
        modes(model);
        waitsAndControls(model);
        interruptEdges(model);
        haltBusTiming(model);
        prefetchOnRepInterrupt(model);
        singleStepInterruptEntry(model);
        nmiAtNopBoundary(model);
        singleStepWait(model);
        singleStepRep(model);
        irqDuringConditionalCompare(model);
        xlatAfterFarPointerLoad(model);
        repeatByteScan(model);
        repeatStringCounts(model);
        v20WidthCaptures(model);
        emulationAlu(model);
        emulationGroupOperations(model);
    }
    validateMachineCpu(parseCpuSelection("generated", "v20"));
    validateMachineCpu(parseCpuSelection("generated", "v30"));
    Cpu v20(Core::Model::V20), v30(Core::Model::V30);
    require(v20.model() != v30.model(), "both models coexist");
    std::puts("NEC CPU integration tests passed");
}
