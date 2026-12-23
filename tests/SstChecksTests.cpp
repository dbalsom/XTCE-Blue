#include "../src/core/interpreted_808X/Cpu.h"
#include "../src/core/generated_808X/Cpu.h"
#include "../src/core/generated_VX0/Cpu.h"
#include "../src/core/StubBus.h"
#include "../src/core/test_support/SstBus.h"
#include "../src/frontend/SingleStep.h"
#include "../src/frontend/SstComparison.h"
#include "../src/frontend/SstReplay.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <type_traits>

static void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

static Moo::Reader::Cycle cycle(bool ale, uint32_t address, uint8_t segment,
                                uint8_t memory, uint8_t io, uint8_t data,
                                uint8_t bus, uint8_t phase, uint8_t queue, uint8_t byte) {
    Moo::Reader::Cycle c{};
    c.pin_bitfield0.ale = ale;
    c.address_latch = address;
    c.segment_status = segment;
    c.memory_status = memory;
    c.io_status = io;
    c.data_bus = data;
    c.bus_status = bus;
    c.t_state = phase;
    c.queue_op_status = queue;
    c.queue_byte_read = byte;
    return c;
}

static void exactFlags() {
    Moo::Reader::Test test{};
    const auto flags_index = static_cast<unsigned>(Moo::REG16::FLAGS);
    test.init_state.regs.values.resize(flags_index + 1);
    test.init_state.regs.values[flags_index] = 0xf046;
    test.final_state.regs.values.resize(flags_index + 1);
    test.final_state.regs.bitmask = 1U << flags_index;
    test.final_state.regs.values[flags_index] = 0xf892;
    test.final_state.masks.values.resize(flags_index + 1);
    test.final_state.masks.bitmask = 1U << flags_index;

    for (const uint16_t mask : {0xffff, 0xf72a, 0x0000}) {
        test.final_state.masks.values[flags_index] = mask;
        require(matchesSstRegister(test, Moo::REG16::FLAGS, 0xf892), "exact FLAGS match with any supplied mask");
        for (unsigned bit = 0; bit < 16; ++bit) {
            require(!matchesSstRegister(test, Moo::REG16::FLAGS, 0xf892 ^ (1U << bit)),
                    "every FLAGS bit is checked, including undefined and reserved bits");
        }
    }

    test.final_state.regs.bitmask = 0;
    require(matchesSstRegister(test, Moo::REG16::FLAGS, 0xf046), "omitted final FLAGS use initial FLAGS");
    require(!matchesSstRegister(test, Moo::REG16::FLAGS, 0xf056), "a mask cannot hide AF changing in sparse final state");

    test.final_state.masks.bitmask = 1U << static_cast<unsigned>(Moo::REG16::AX);
    test.final_state.masks.values[static_cast<unsigned>(Moo::REG16::AX)] = 0x00ff;
    test.init_state.regs.values[static_cast<unsigned>(Moo::REG16::AX)] = 0xab34;
    require(matchesSstRegister(test, Moo::REG16::AX, 0xcd34), "other registers retain their supplied masks");
    require(!matchesSstRegister(test, Moo::REG16::AX, 0xcd35), "unmasked register bits are still checked");
    require(!matchesSstRegister(test, Moo::REG16::FLAGS, 0xf056), "FLAGS are exact without a supplied mask too");
}

static void prefetchInputs() {
    StubBus bus;
    bus.startAccess(0x12345, BusStatus::InstructionFetch);
    require(bus.read() == 0, "NOP fallback is opt-in");

    bus.setInstructionFetchBytes(1);
    require(bus.read() == 0, "explicit zero instruction byte is fetched from RAM");
    require(bus.read() == 0x90, "subsequent code fetch returns NOP");

    bus.startAccess(0x12345, BusStatus::MemoryRead);
    require(bus.read() == 0, "unspecified data read still returns RAM");

    bus.setMemory(0x112345, 0x67);
    bus.startAccess(0x12345, BusStatus::InstructionFetch);
    require(bus.read() == 0x90, "branch back into instruction bytes receives terminating NOP");

    bus.startAccess(0x12345, BusStatus::MemoryRead);
    require(bus.read() == 0x67, "data reads retain explicit RAM and address wrapping");

    bus.startAccess(0x22222, BusStatus::MemoryWrite);
    bus.write(0x42);
    bus.startAccess(0x22222, BusStatus::MemoryRead);
    require(bus.read() == 0x42, "CPU memory writes remain visible to data reads");

    bus.reset();
    bus.startAccess(0x12345, BusStatus::InstructionFetch);
    require(bus.read() == 0, "test reset disables the SST fetch policy");
}

static void daaTraces() {
    // Golden cycle traces from 8088 V2 27.MOO.gz tests 0 and 1.
    // Test 0 starts with four prefetched bytes; test 1 starts empty.
    const std::vector<Moo::Reader::Cycle> prefetched = {
        cycle(0, 33836, 4, 0, 0, 0, 7, 0, 1, 39),
        cycle(0, 33836, 4, 0, 0, 0, 7, 0, 0, 0),
        cycle(1, 599471, 4, 0, 0, 0, 4, 1, 0, 0),
        cycle(0, 140719, 2, 4, 0, 0, 4, 2, 0, 0),
    };

    const std::vector<Moo::Reader::Cycle> empty = {
        cycle(0, 192615, 2, 4, 0, 0, 4, 2, 1, 39),
        cycle(0, 192656, 2, 4, 0, 144, 7, 3, 0, 0),
        cycle(0, 192656, 2, 0, 0, 0, 7, 4, 0, 0),
        cycle(1, 520296, 4, 0, 0, 0, 4, 1, 0, 0),
    };

    Cpu<StubBus> cpu;

    for (bool full : {true, false, true}) {
        cpu.reset();

        auto& bus = *cpu.getBus();
        bus.reset();
        bus.setInstructionFetchBytes(full ? 0 : 1);

        const uint16_t ip = full ? 2043 : 48710;

        cpu.setRegister(Register::CS, full ? 37339 : 29474);
        cpu.setRegister(Register::PC, ip);
        cpu.setRegister(Register::AX, full ? 0x162c : 0x4a40);
        cpu.setRegister(Register::FLAGS, full ? 0xfcc7 : 0xf047);

        bus.setMemory(full ? 599467 : 520294, 0x27);

        const std::vector<uint8_t> queue = full ? std::vector<uint8_t>{0x27, 0x90, 0x90, 0x90} :
                                                 std::vector<uint8_t>{};
        cpu.setPrefetchQueue(queue);
        require(cpu.getRegister(Register::PC) == static_cast<uint16_t>(ip + queue.size()),
                "BIU PC advances over initial queue bytes");

        cpu.setBusCycleCapture(true);

        std::vector<CpuBusCycle> actual;

        const auto step = runSingleStepObserved(cpu, 1, [&](int) { actual.push_back(cpu.getBusCycle()); });

        require(step.completed && step.instruction_cycles == 4, "DAA trace spans exactly four clocks");
        require(step.cycles > step.instruction_cycles, "startup and terminating F are excluded");
        require(cpu.getInstructionPointer() == ip + 1, "final IP is the next instruction, not the BIU PC");
        require(cpu.getRegister(Register::AX) == (full ? 0x1692 : 0x4aa0), "DAA final AX");

        const auto& expected = full ? prefetched : empty;
        const auto result = compareSstTrace(expected, actual);

        require(result.timing.empty() && result.bus.empty() && result.queue.empty(), "golden DAA trace matches");

        auto changed = expected;
        changed[0].queue_op_status = 0;
        require(!compareSstTrace(changed, actual).queue.empty(), "detect a missing queue-status pulse");

        changed = expected;
        changed[0].queue_byte_read ^= 1;
        require(!compareSstTrace(changed, actual).queue.empty(), "detect wrong queue byte");

        changed = expected;
        changed[0].t_state = 5;
        require(!compareSstTrace(changed, actual).timing.empty(), "detect wrong phase with equal cycle count");

        auto shortened = actual;
        shortened.pop_back();
        require(!compareSstTrace(expected, shortened).timing.empty(), "detect missing clock");

        auto extended = actual;
        extended.push_back(actual.back());
        require(!compareSstTrace(expected, extended).timing.empty(), "detect extra clock");

        changed = expected;
        changed[0].address_latch ^= 0xfffff;
        require(compareSstTrace(changed, actual).bus.empty(), "do not interpret non-ALE bus bits as an address");

        const size_t t1 = full ? 2 : 3;
        const size_t t2 = full ? 3 : 0;
        changed = expected;
        changed[t1].pin_bitfield0.ale = 0;
        require(!compareSstTrace(changed, actual).bus.empty(), "detect ALE difference");

        changed = expected;
        changed[t1].address_latch ^= 1;
        require(!compareSstTrace(changed, actual).bus.empty(), "detect wrong fetch address");

        changed = expected;
        changed[t2].bus_status = 3;
        require(!compareSstTrace(changed, actual).bus.empty(), "detect S2:S0 difference");

        changed = expected;
        changed[t2].segment_status = 3;
        require(!compareSstTrace(changed, actual).bus.empty(), "detect S4:S3 difference");

        changed = expected;
        changed[t2].memory_status = 0;
        require(!compareSstTrace(changed, actual).bus.empty(), "detect memory control strobe difference");

        changed = expected;
        changed[t2].io_status = 4;
        require(!compareSstTrace(changed, actual).bus.empty(), "detect IO control strobe difference");

        if (!full) {
            changed = expected;
            changed[1].data_bus ^= 1;
            require(!compareSstTrace(changed, actual).bus.empty(), "detect wrong transferred data");
        }
    }

    // Branches must report the target IP, including 16-bit IP and 20-bit bus wrapping.
    cpu.reset();
    cpu.getBus()->reset();
    cpu.setRegister(Register::CS, 0xffff);
    cpu.setRegister(Register::PC, 0xfffe);
    cpu.getBus()->setMemory(0xffee, 0xeb);
    cpu.getBus()->setMemory(0xffef, 0xfe);

    const std::vector<uint8_t> branch{0xeb, 0xfe, 0x90, 0x90};
    cpu.setPrefetchQueue(branch);
    require(cpu.getRegister(Register::PC) == 2, "prefetch initialization wraps 16-bit PC");

    const auto branch_step = runSingleStep(cpu, 2);
    require(branch_step.completed && cpu.getInstructionPointer() == 0xfffe, "IP follows taken backward branch");
}

static void operandAccesses() {
    std::vector<Moo::Reader::Cycle> cycles{
        cycle(true, 0x200, 0, 0, 0, 0, 5, 1, 0, 0),
        cycle(false, 0, 0, 4, 0, 0x34, 7, 3, 0, 0),
        cycle(true, 0x201, 0, 0, 0, 0, 6, 1, 0, 0),
        cycle(false, 0, 0, 3, 0, 0x56, 7, 3, 0, 0),
        cycle(true, 0x202, 0, 0, 0, 0, 4, 1, 0, 0),
        cycle(false, 0, 2, 4, 0, 0x90, 7, 3, 0, 0)};

    std::vector<marty::testing::BusAccess> accesses{{0x200,0x34,false,false}, {0x201,0x56,true,false}};
    require(compareSstAccesses(cycles, accesses, false).empty(), "architectural operand accesses match");

    std::swap(accesses[0], accesses[1]);
    require(!compareSstAccesses(cycles, accesses, false).empty(), "operand access ordering must match");

    accesses = {{0x200,0x34,false,false}, {0x201,0x12,false,false}, {0x201,0x56,true,false}};
    cycles[1].data_bus = 0x1234;
    cycles[3].data_bus = 0x5600;
    require(compareSstAccesses(cycles, accesses, true).empty(), "V30 word and odd-address high lane");

    accesses[1].value ^= 1;
    require(!compareSstAccesses(cycles, accesses, true).empty(), "upper byte is validated");
}

template<class CpuType>
static void intelWaitedRead(CpuType& cpu) {
    for (const bool ready_at_t2 : {true, false}) {
        cpu.reset();
        auto& bus = *cpu.getBus();
        bus.reset();
        bus.capture = true;
        cpu.setRegister(Register::CS, 0);
        cpu.setRegister(Register::PC, 0);
        cpu.setRegister(Register::DX, 0x80);
        bus.setMemory(0, 0xec); // IN AL,DX
        cpu.setPrefetchQueue({});
        cpu.setBusCycleCapture(true);

        auto clock = [&](bool ready) {
            bus.ready_line = ready;
            cpu.run_for(1);
            return cpu.getBusCycle();
        };
        CpuBusCycle t1;
        for (unsigned i = 0; i < 64; ++i) {
            t1 = clock(true);
            if (t1.ale && t1.bus_status == uint8_t(BusStatus::IoRead)) {
                break;
            }
        }
        require(t1.ale && t1.address == 0x80, "IN starts a port read");
        const auto t2 = clock(ready_at_t2);
        const auto t3 = clock(false);
        const auto tw = clock(false);
        require(bus.accesses.empty() && !t3.data_valid && !tw.data_valid, "a stalled read does not consume data");
        const auto last_tw = clock(true);
        const auto t4 = clock(true);

        // Status follows the T2 sample. IORC persists for one more clock after S2:S0 goes passive.
        const uint8_t status = uint8_t(ready_at_t2 ? BusStatus::Passive : BusStatus::IoRead);
        const uint8_t strobe = ready_at_t2 ? 0 : 4;
        require(t2.io_status == 4 && t3.io_status == 4 && t3.bus_status == status, "T3 status and IORC");
        for (const auto& wait : {tw, last_tw}) {
            require(wait.phase == TState::TWait && wait.bus_status == status && wait.io_status == strobe,
                    "Tw retains the status and IORC selected by T2 READY");
        }
        require(last_tw.data_valid && last_tw.data == 0xff && t4.phase == TState::T4 &&
                t4.bus_status == uint8_t(BusStatus::Passive) && !t4.io_status, "read completes on the last Tw");

        std::vector<Moo::Reader::Cycle> cycles{
            cycle(true, 0x80, 4, 0, 0, 0, 1, 1, 0, 0),
            cycle(false, 0, 2, 0, 4, 0, 1, 2, 0, 0),
            cycle(false, 0, 2, 0, 4, 0x11, status, 3, 0, 0),
            cycle(false, 0, 2, 0, strobe, 0x22, status, 5, 0, 0),
            cycle(false, 0, 2, 0, strobe, 0xff, status, 5, 0, 0)};
        cycles[0].pin_bitfield0.ready = cycles[4].pin_bitfield0.ready = 1;
        cycles[1].pin_bitfield0.ready = ready_at_t2;
        for (auto& c : cycles) {
            c.pin_bitfield0.lock = 1;
        }
        const std::array pins{t1, t2, t3, tw, last_tw};
        require(compareSstAccesses(cycles, bus.accesses, false, true).empty(), "only the final Tw supplies the I/O byte");
        require(compareSstTrace(cycles, pins, false, true).bus.empty(), "waited read matches the pin capture");
        cycles.back().data_bus ^= 1;
        require(!compareSstTrace(cycles, pins, false, true).bus.empty(), "check the final Tw even after IORC drops");
    }
}

static void interruptAcknowledgeTrace() {
    // The TIN harness drives 20h on the low data lane at T3 of INTA.
    std::vector<Moo::Reader::Cycle> cycles{
        cycle(true, 0x9080, 0, 0, 0, 0, 0, 1, 0, 0),
        cycle(false, 0, 2, 0, 0, 0x20, 7, 3, 0, 0)};

    cycles[0].pin_bitfield0 = 0x0d;
    cycles[1].pin_bitfield0 = 0x04;

    std::vector<CpuBusCycle> pins(2);
    pins[0].phase = TState::T1;
    pins[0].ale = true;
    pins[0].bus_status = uint8_t(BusStatus::InterruptAcknowledge);
    pins[1].phase = TState::T3;
    pins[1].segment_status = 2;
    pins[1].locked = true;
    pins[1].data_valid = true;
    pins[1].data = 0xab20;
    require(compareSstTrace(cycles, pins, true, true).bus.empty(), "INTA has no addressed operand");

    pins[1].data ^= 1;
    require(!compareSstTrace(cycles, pins, true, true).bus.empty(), "INTA checks the supplied vector");

    pins[1].data ^= 1;
    pins[1].locked = false;
    require(!compareSstTrace(cycles, pins, true, true).bus.empty(), "INTA checks the active-low LOCK pin");
}

static void interruptAcknowledgeReplay() {
    Cpu<SstBus> cpu;
    cpu.reset();
    auto& bus = *cpu.getBus();
    cpu.setRegister(Register::CS, 0x1000);
    cpu.setRegister(Register::FLAGS, 0xf202);
    bus.setMemory(0x10000, 0xf4); // HLT
    bus.setMemory(0x42 * 4 + 3, 0x20); // Vector 42h points to 2000:0000.
    bus.setMemory(0x20000, 0x90);
    cpu.setBusCycleCapture(true);

    // Wake HLT with INTR and stretch the second acknowledge by one clock.
    Moo::Reader::Test test{};
    auto& cycles = test.cycles;
    cycles.resize(35);
    cycles[5].queue_op_status = 1;
    cycles[27] = cycles[31] = cycle(true, 0, 0, 0, 0, 0, 0, 1, 0, 0);
    cycles[29] = cycle(false, 0, 2, 0, 0, 0x73, 7, 3, 0, 0);
    cycles[33] = cycle(false, 0, 2, 0, 0, 0x99, 7, 3, 0, 0);
    cycles[34] = cycle(false, 0, 2, 0, 0, 0x42, 7, 5, 0, 0);
    for (size_t i = 0; i < cycles.size(); ++i) {
        cycles[i].pin_bitfield0.ready = i != 33;
        cycles[i].pin_bitfield0.intr = i >= 20 && i < 34;
    }

    std::vector<CpuBusCycle> trace;
    const auto step = replaySstCapture(cpu, test, trace);
    require(step.completed && trace.size() > 34 && trace[29].data == 0x73 && !trace[33].data_valid &&
            trace[34].data == 0x42, "each INTA uses its own byte on the clock that completes the read");
    require(cpu.getRegister(Register::CS) == 0x2000, "the second INTA byte selects the handler");
}

static void v30IncInterruptBoundary() {
    using Cpu = xtce::nec::Cpu<SstBus>;
    // Reduced from v1/tin_cycle/40.MOO.gz, tests 4 (empty queue) and 6 (full queue).
    constexpr std::array<uint8_t, 6> code{0x40, 0x90, 0x90, 0x90, 0x90, 0x90};
    for (const bool prefetched : {false, true}) {
        Cpu cpu(marty::nec::GeneratedCpu::Model::V30);

        const uint16_t cs = prefetched ? 0x6879 : 0x33a9;
        const uint16_t ip = prefetched ? 0xaabc : 0x81ac;

        cpu.setRegister(Register::CS, cs);
        cpu.setRegister(Register::PC, ip);
        cpu.setRegister(Register::SS, 0x3000);
        cpu.setRegister(Register::SP, 0x1000);
        cpu.setRegister(Register::FLAGS, prefetched ? 0xf6d6 : 0xfc83);

        auto* ram = cpu.getBus()->ram();
        std::ranges::copy(code, ram + (static_cast<uint32_t>(cs) << 4) + ip);

        constexpr std::array<uint8_t, 4> nmi_vector{0x00, 0x04, 0x00, 0x20};
        constexpr std::array<uint8_t, 4> intr_vector{0x87, 0xb6, 0x1a, 0x8d};
        std::ranges::copy(nmi_vector, ram + 2 * 4);
        std::ranges::copy(intr_vector, ram + 0x20 * 4);

        cpu.setPrefetchQueue(std::span(code).first(prefetched ? code.size() : 0));
        cpu.setBusCycleCapture(true);
        cpu.setBreakpoint(0x2000, 0x0400);

        do {
            cpu.run_for(1);
        } while (cpu.getQueueStatus() != QueueReadState::FirstByte && cpu.cycle() < 50);

        require(cpu.getQueueStatus() == QueueReadState::FirstByte, "V30 consumed INC AX");

        // Test 4 raises NMI one clock after the INC pulse. Test 6 asserts
        // both pins on that pulse, with IF set.
        if (prefetched) {
            cpu.getBus()->irq = true;
        } else {
            cpu.run_for(1);
        }

        cpu.setNmiLine(true);
        require(cpu.run_for(300) == Cpu::RunResult::BreakpointHit, "V30 reached the NMI handler");

        const auto stackWord = [ram](uint16_t offset) {
            return ram[0x30000 + offset] | (ram[0x30000 + offset + 1] << 8);
        };

        if (prefetched) {
            require(cpu.getRegister(Register::SP) == 0x0ff4 && stackWord(0x0ffa) == 0xaabd &&
                    stackWord(0x0ff4) == 0xb687 && stackWord(0x0ff6) == 0x8d1a,
                    "INTR follows INC and NMI saves the INTR handler entry");
        } else {
            require(cpu.getRegister(Register::SP) == 0x0ffa && stackWord(0x0ffa) == 0x81ae,
                    "late NMI saves the IP after the following NOP");
        }
    }
}

static void v30StiWriteback() {
    using Cpu = xtce::nec::Cpu<SstBus>;
    // Reduced from v1/tin_cycle/FB.MOO.gz. Clock zero is the first fetch T1.
    struct Case { uint16_t ip, flags; int irqClock, vector, savedOffset; };
    for (const auto test : {Case{0xc314, 0xf5d6, -1, 1, 1},     // #1, TF already set
                            Case{0xfc62, 0xf6d3, 5, 0x20, 1},  // #2, IF already set
                            Case{0x9e65, 0xfc82, 6, 0x20, 2}}) { // #82, STI sets IF

        Cpu cpu(marty::nec::GeneratedCpu::Model::V30);
        cpu.setRegister(Register::CS, 0x1000);
        cpu.setRegister(Register::PC, test.ip);
        cpu.setRegister(Register::SS, 0x3000);
        cpu.setRegister(Register::SP, 0x1000);
        cpu.setRegister(Register::FLAGS, test.flags);
        auto* ram = cpu.getBus()->ram();
        constexpr std::array<uint8_t, 4> code{0xfb, 0x90, 0x90, 0x90};
        std::ranges::copy(code, ram + 0x10000 + test.ip);
        ram[test.vector * 4 + 3] = 0x20; // Handler at 2000:0000.

        cpu.setPrefetchQueue({});
        cpu.setBreakpoint(0x2000, 0);

        for (int clock = 0; clock <= test.irqClock; ++clock) {
            cpu.run_for(1);
        }

        cpu.getBus()->irq = test.irqClock >= 0;
        require(cpu.run_for(300) == Cpu::RunResult::BreakpointHit, "STI entered the captured interrupt vector");

        const int savedIp = ram[0x30ffa] | (ram[0x30ffb] << 8);
        const int savedFlags = ram[0x30ffe] | (ram[0x30fff] << 8);
        require(savedIp == test.ip + test.savedOffset && savedFlags == (test.flags | 0x0200),
                "STI samples the incoming IF and TF, and stacks FLAGS after writeback");
    }
}

template<class CpuType>
static void readyReplay(CpuType& cpu) {
    for (const bool prefetched : {false, true}) {
        cpu.reset();
        auto& bus = *cpu.getBus();
        bus.ready_line = false;
        bus.reset();
        require(bus.ready(), "READY resets high between captures");
        cpu.setRegister(Register::CS, 0);
        cpu.setRegister(Register::PC, 0);
        std::fill_n(bus.ram(), 8, 0x90);

        // End the input while READY is low. A delayed fetch must still finish.
        Moo::Reader::Test test{};
        test.cycles.resize(4);
        test.cycles[1].pin_bitfield0.ready = 1;
        if (prefetched) {
            test.init_state.queue.bytes = {0x90, 0x90, 0x90, 0x90};
            test.cycles[0].queue_op_status = 1;
        }
        cpu.setPrefetchQueue(test.init_state.queue.bytes);
        cpu.setBusCycleCapture(true);

        std::vector<CpuBusCycle> trace;
        const auto step = replaySstCapture(cpu, test, trace);
        require(step.completed && trace.size() >= 2, "READY replay reaches the next opcode");
        require(!trace[0].ready && trace[1].ready, "READY starts at the first captured clock");
        if (!prefetched) {
            require(trace.size() >= 6 && trace[2].phase == TState::T3 && !trace[2].data_valid &&
                    trace[3].phase == TState::TWait && !trace[3].data_valid &&
                    trace[4].phase == TState::TWait && trace[4].ready && trace[4].data_valid &&
                    trace[5].phase == TState::T4, "low READY stretches the first fetch by two clocks");
        }
    }
}

template<class CpuType>
static void capturedOperandAccesses(CpuType& cpu) {
    for (const uint8_t opcode : {0xa0, 0xa2, 0xec, 0xee}) {
        for (const bool word : {false, true}) {
            for (const bool odd : {false, true}) {
                cpu.reset();
                auto& bus = *cpu.getBus();
                bus.reset();

                cpu.setRegister(Register::CS, 0x1000);
                cpu.setRegister(Register::DS, 0x2000);
                cpu.setRegister(Register::SS, 0x3000);
                cpu.setRegister(Register::SP, 0xf000);
                cpu.setRegister(Register::PC, 0x100);
                cpu.setRegister(Register::FLAGS, 0xf002);
                cpu.setRegister(Register::AX, 0x1234);

                const uint16_t port = odd ? 0xffff : 0xfffe;
                cpu.setRegister(Register::DX, port);

                const uint16_t offset = odd ? 0x1235 : 0x1234;
                const bool io = opcode >= 0xec;
                const bool write = (opcode & 2) != 0;
                std::vector<uint8_t> code(io ? 1 : 3);
                code[0] = uint8_t(opcode | unsigned(word));

                if (!io) {
                    code[1] = uint8_t(offset);
                    code[2] = uint8_t(offset >> 8);
                }

                for (size_t n = 0; n < code.size(); ++n) {
                    bus.setMemory(0x10100 + n, code[n]);
                }

                bus.setMemory(0x20000 + offset, 0x56);
                bus.setMemory(0x20001 + offset, 0x78);
                bus.setInstructionFetchBytes(code.size());

                if constexpr (!std::is_same_v<CpuType, Cpu<SstBus>>) {
                    bus.setInstructionStream(code, 0);
                }

                cpu.setPrefetchQueue({});
                cpu.setCycleLogging(true);
                cpu.setCycleLogCapacity(4);
                bus.capture = true;
                const auto step = runSingleStep(cpu, code.size());
                require(step.completed, "SST bus instruction completes on every core");

                const unsigned lanes = word ? 2 : 1;
                require(bus.accesses.size() == lanes, "capture contains each operand lane and excludes prefetch");
                const uint16_t value = write ? 0x1234 : io ? 0xffff : 0x7856;

                for (unsigned lane = 0; lane < lanes; ++lane) {
                    const auto& access = bus.accesses[lane];
                    const uint32_t address = io ? uint16_t(port + lane) : 0x20000 + offset + lane;
                    require(access.address == address && access.value == uint8_t(value >> (8 * lane)) &&
                            access.write == write && access.port == io,
                            "captured memory/I/O address, value, direction and lane order match");
                }
            }
        }
    }
}

static void sharedSstBus() {
    auto check = [](auto& cpu) {
        if constexpr (!std::is_same_v<std::remove_cvref_t<decltype(cpu)>, xtce::nec::Cpu<SstBus>>) {
            intelWaitedRead(cpu);
        }
        readyReplay(cpu);
        capturedOperandAccesses(cpu);
    };
    Cpu<SstBus> interpreted;
    check(interpreted);
    Cpu<SstBus, uint16_t, 6> interpreted8086;
    check(interpreted8086);
    for (const auto model : {marty::intel::GeneratedCpu::Model::Intel8088,
                            marty::intel::GeneratedCpu::Model::Intel8086}) {
        xtce::generated::Cpu<SstBus> cpu(model);
        check(cpu);
    }
    for (const auto model : {marty::nec::GeneratedCpu::Model::V20, marty::nec::GeneratedCpu::Model::V30}) {
        xtce::nec::Cpu<SstBus> cpu(model, true);
        check(cpu);
    }
}

int main() {
    exactFlags();
    prefetchInputs();
    daaTraces();
    operandAccesses();
    interruptAcknowledgeTrace();
    interruptAcknowledgeReplay();
    v30IncInterruptBoundary();
    v30StiWriteback();
    sharedSstBus();
    std::puts("SST FLAGS, IP, timing, bus, queue and memory-input checks passed.");
}
