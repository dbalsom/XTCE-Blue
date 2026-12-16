// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Daniel Balsom
#include "../src/core/Bus.h"
#include "../src/core/generated_VX0/Cpu.h"
#include "../src/core/generated_808X/Cpu.h"
#include "../src/core/interpreted_808X/Cpu.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

static void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

static void ticks(Bus& bus, unsigned count) {
    for (unsigned n = 0; n < count; ++n) {
        bus.tick();
    }
}

// Independent signal-edge oracle: T2 selects memory, Q1 rises at 6 mod 16,
// the next !RAS edge is eight ticks later, and the 8284 adds one CPU clock.
static unsigned byteDataClock(uint32_t address, uint64_t t1) {
    if (address < 0xb8000 || address >= 0xc0000) {
        return 2;
    }
    const auto selection = t1 + 3;
    auto q1 = (selection & ~uint64_t(15)) + 6;
    if (q1 <= selection) { q1 += 16; }
    const auto synchronized_ready = q1 + 8 + 3;
    unsigned clock = 2;
    while (t1 + clock * 3 < synchronized_ready) { ++clock; }
    return clock;
}

static unsigned byteDataClock(Bus& bus, uint32_t address) {
    return byteDataClock(address, bus.cga()->getDebugState().ticks);
}

static unsigned wordDataClock(Bus& bus, uint32_t address) {
    const auto t1 = bus.cga()->getDebugState().ticks;
    const auto low = byteDataClock(address, t1);
    return low + 2 + byteDataClock((address + 1) & 0xfffff, t1 + (low + 2) * 3);
}

static void cgaByteTiming() {
    Bus bus;
    for (unsigned phase = 0; phase < 16; ++phase) {
        for (auto operation : {BusStatus::MemoryRead, BusStatus::MemoryWrite, BusStatus::InstructionFetch}) {
            for (uint32_t address : {0xb8000u, 0xbbfffu, 0xbc000u, 0xbffffu}) {
                bus.reset();
                ticks(bus, phase); // Multiplication by three visits all 16 master phases.

                const auto begin = bus.cga()->getDebugState().ticks;
                const auto pit_begin = bus.pit()->getTicks();
                const auto data_clock = byteDataClock(bus, address);

                bus.cga()->writeMem(address - 0xb8000, 0x5a);
                bus.startAccess(address, operation);

                for (unsigned clock = 1; clock < data_clock; ++clock) {
                    bus.tick();
                    require(!bus.ready() && !bus.ready(), "CGA READY stays low until synchronized release");
                    require(bus.peek(address) == 0x5a, "inspection and wait clocks have no VRAM side effects");
                    require(bus.getCGA() == ((begin + clock * 3) & 15) >> 2, "bus phase follows CGA master clock");
                }

                bus.tick();
                require(bus.ready(), "CGA READY rises on the oracle clock");

                if (operation == BusStatus::MemoryWrite) {
                    bus.writeTransfer(address, 0xa5, 1, operation);
                    require(bus.peek(address ^ 0x4000) == 0xa5, "accepted byte write updates its VRAM mirror");
                }
                else {
                    require(bus.readTransfer(address, 1, operation) == 0x5a, "accepted byte read/fetch returns VRAM");
                }

                require(bus.cga()->getDebugState().ticks == begin + data_clock * 3 &&

                bus.pit()->getTicks() > pit_begin, "devices continue running through CGA stalls");

                ticks(bus, 16);
                require(bus.ready(), "completed wait does not restart when CGA phase wraps");
            }
        }
    }
    for (auto operation : {BusStatus::MemoryRead, BusStatus::MemoryWrite, BusStatus::InstructionFetch,
                           BusStatus::Passive, BusStatus::Halt, BusStatus::InterruptAcknowledge}) {
        for (uint32_t address : {0xb7fffu, 0xc0000u, 0xfe000u}) {
            bus.reset();
            bus.startAccess(address, operation);
            ticks(bus, 2);
            require(bus.ready(), "non-CGA memory and non-memory operations do not wait");
        }
    }
    for (auto operation : {BusStatus::Passive, BusStatus::Halt, BusStatus::InterruptAcknowledge}) {
        bus.startAccess(0xb8000, operation);
        ticks(bus, 2);
        require(bus.ready(), "CGA address alone does not select memory");
    }
    bus.startAccess(0xb8000, BusStatus::MemoryRead);
    bus.tick();
    require(!bus.ready(), "replacement test starts with a pending CGA wait");
    bus.startAccess(0x100, BusStatus::MemoryRead);
    require(bus.ready(), "replacement access cancels CGA wait");
}

static void nativeMemory() {
    Bus bus;
    bus.reset();
    for (uint32_t address : {0x100u, 0x101u, 0xb7ffeu}) {
        bus.startAccess(address, BusStatus::MemoryWrite, 2);
        bus.driveWriteData(0xa534);
        require(bus.ready(), "motherboard RAM does not add conversion waits");
        bus.writeTransfer(address, 0xa534, 2, BusStatus::MemoryWrite);
        require(bus.peek(address) == 0x34 && bus.peek(address + 1) == 0xa5, "native RAM word write");
        bus.startAccess(address, BusStatus::MemoryRead, 2);
        require(bus.ready() && bus.readTransfer(address, 2, BusStatus::MemoryRead) == 0xa534,
            "native RAM word read");
    }
    bus.startAccess(0xfe000, BusStatus::InstructionFetch, 2);
    require(bus.ready() && bus.readTransfer(0xfe000, 2, BusStatus::InstructionFetch) ==
        (bus.peek(0xfe000) | (bus.peek(0xfe001) << 8)), "motherboard ROM fetch bypasses conversion");

    const auto last_rom_byte = bus.peek(0xfffff);
    bus.startAccess(0xfffff, BusStatus::MemoryWrite, 2);
    bus.writeTransfer(0xfffff, 0x5a12, 2, BusStatus::MemoryWrite);
    require(bus.peek(0) == 0x5a && bus.peek(0xfffff) == last_rom_byte, "20-bit wrap preserves ROM protection");
    bus.startAccess(0xfffff, BusStatus::MemoryRead, 2);
    require(bus.ready() && bus.readTransfer(0xfffff, 2, BusStatus::MemoryRead) == (0x5a00 | last_rom_byte),
        "wrapped native read combines ROM and RAM");
}

static void isaMemory() {
    Bus bus;
    bus.reset();
    for (unsigned phase = 0; phase < 16; ++phase) {
        for (uint32_t address : {0xb7fffu, 0xb8000u, 0xbbfffu, 0xbc000u, 0xbffffu}) {
            ticks(bus, phase);
            const auto low_clock = byteDataClock(bus, address);
            const auto word_clock = wordDataClock(bus, address);
            bus.startAccess(address, BusStatus::MemoryWrite, 2);
            bus.driveWriteData(0xa534);
            require(!bus.ready(), "ISA word holds READY at T1");
            ticks(bus, low_clock - 1);
            require(!bus.ready(), "ISA word holds READY at T2");
            bus.tick();
            require(!bus.ready() && bus.peek(address) == 0x34 && bus.peek(address + 1) != 0xa5,
                "first ISA memory byte commits alone while the CPU waits");
            ticks(bus, word_clock - low_clock - 1);
            require(!bus.ready() && bus.peek(address + 1) != 0xa5, "high byte waits for its own data phase");
            bus.tick();
            const auto high = address + 1 == 0xc0000 ? 0xff : 0xa5;
            require(bus.ready() && bus.peek(address + 1) == high, "READY rises after the high memory byte");
            bus.writeTransfer(address, 0xa534, 2, BusStatus::MemoryWrite);

            const auto read_low_clock = byteDataClock(bus, address);
            const auto read_word_clock = wordDataClock(bus, address);
            bus.startAccess(address, BusStatus::MemoryRead, 2);
            ticks(bus, read_low_clock);
            require(!bus.ready(), "ISA word read holds READY after its low byte");
            ticks(bus, read_word_clock - read_low_clock);
            require(bus.ready() && bus.readTransfer(address, 2, BusStatus::MemoryRead) == ((high << 8) | 0x34),
                "ISA memory assembles both bytes");
            bus.reset();
        }
    }

    bus.startAccess(0xb8000, BusStatus::MemoryWrite);
    ticks(bus, byteDataClock(bus, 0xb8000));
    require(bus.ready(), "byte CGA access completes its device wait");
    bus.writeTransfer(0xb8000, 0x78, 1, BusStatus::MemoryWrite);
    require(bus.peek(0xbc000) == 0x78 && bus.peek(0xb8001) == 0, "CGA mirror and byte lane are preserved");

    bus.cga()->writeMem(1, 0x12);
    const auto fetch_low_clock = byteDataClock(bus, 0xbc000);
    const auto fetch_word_clock = wordDataClock(bus, 0xbc000);
    bus.startAccess(0xbc000, BusStatus::InstructionFetch, 2);
    ticks(bus, fetch_low_clock);
    bus.cga()->writeMem(0, 0x99);
    bus.cga()->writeMem(1, 0x56);
    ticks(bus, fetch_word_clock - fetch_low_clock);
    require(bus.ready() && bus.readTransfer(0xbc000, 2, BusStatus::InstructionFetch) == 0x5678,
        "CGA fetch latches each byte on its separate data phase");
    bus.cga()->writeMem(1, 0xee);
    require(bus.readTransfer(0xbc000, 2, BusStatus::InstructionFetch) == 0x5678,
        "CPU completion consumes latched ISA data without reading the device again");

    bus.startAccess(0xc0000, BusStatus::MemoryRead, 2);
    require(!bus.ready(), "unpopulated expansion memory is still on ISA");
    ticks(bus, 6);
    require(bus.ready() && bus.readTransfer(0xc0000, 2, BusStatus::MemoryRead) == 0xffff,
        "unpopulated ISA memory returns open bus");
}

static void wordIo() {
    Bus bus;
    bus.reset();
    // DMA address/count ports share a byte pointer. Observe the byte writes
    // independently without starting another CPU bus access.
    bus.startAccess(0, BusStatus::IoWrite, 2);
    ticks(bus, 12);
    require(!bus.ready() && bus.dmac()->getDMADebugStatus().channels[0].baseAddress == 0,
        "converter waits for CPU write data without deadlocking its handoff");
    bus.driveWriteData(0x3412);
    bus.tick();
    auto state = bus.dmac()->getDMADebugStatus();
    require(!bus.ready() && state.channels[0].baseAddress == 0x12 && state.channels[0].baseWordCount == 0,
        "low I/O byte commits before the high I/O byte");
    bus.driveWriteData(0xffff);
    ticks(bus, 4);
    require(!bus.ready() && bus.dmac()->getDMADebugStatus().channels[0].baseWordCount == 0,
        "second I/O cycle includes the device wait state");
    bus.tick();
    state = bus.dmac()->getDMADebugStatus();
    require(bus.ready() && state.channels[0].baseWordCount == 0x3400,
        "READY rises only after both I/O writes using latched data");
    bus.dmac()->write(0, 0x99);
    bus.writeTransfer(0, 0x3412, 2, BusStatus::IoWrite);
    require(bus.dmac()->getDMADebugStatus().channels[0].baseAddress == 0x99,
        "CPU write completion does not replay I/O side effects");

    bus.reset();
    bus.dmac()->write(0, 0x12);
    bus.dmac()->write(0, 0x34);
    bus.dmac()->write(1, 0x56);
    bus.dmac()->write(1, 0x78);
    bus.startAccess(0, BusStatus::IoRead, 2);
    ticks(bus, 2);
    require(!bus.ready(), "first I/O cycle includes a wait state");
    bus.tick();
    // Change address after its low byte was read; preserve the byte pointer.
    bus.dmac()->write(0, 0xab);
    bus.dmac()->write(0, 0xcd);
    ticks(bus, 4);
    require(!bus.ready(), "READY remains low between I/O reads");
    bus.tick();
    require(bus.ready() && bus.readTransfer(0, 2, BusStatus::IoRead) == 0x7812,
        "I/O word read latches low address and high count at separate times");
    bus.dmac()->write(1, 0xff);
    bus.dmac()->write(1, 0xee);
    require(bus.readTransfer(0, 2, BusStatus::IoRead) == 0x7812, "I/O completion does not reread ports");

    bus.startAccess(0x10082, BusStatus::IoWrite, 2);
    bus.driveWriteData(0x9876);
    ticks(bus, 8);
    require(bus.ready(), "word I/O write completes with stable CPU data");
    bus.writeTransfer(0x10082, 0x9876, 2, BusStatus::IoWrite);
    bus.startAccess(0x10082, BusStatus::IoRead, 2);
    ticks(bus, 8);
    require(bus.readTransfer(0x10082, 2, BusStatus::IoRead) == 0x9876, "I/O addresses wrap at 16 bits");
}

static void resetAndDma() {
    Bus bus;
    bus.reset();
    bus.startAccess(0xb8000, BusStatus::MemoryWrite, 2);
    bus.driveWriteData(0x5634);
    ticks(bus, byteDataClock(bus, 0xb8000));
    require(bus.peek(0xb8000) == 0x34 && !bus.ready(), "reset test reaches partially converted word");
    bus.reset();
    ticks(bus, 12);
    require(bus.ready() && bus.peek(0xb8001) == 0, "reset cancels pending high-byte write");

    const auto word_clock = wordDataClock(bus, 0xb8000);
    bus.startAccess(0xb8000, BusStatus::MemoryWrite, 2);
    bus.driveWriteData(0xa534);
    bus.dmac()->setDMARequestLine(0, true);
    for (unsigned n = 0; n < word_clock; ++n) {
        bus.tick();
        require(!bus.getAEN(), "DMA cannot acquire the bus halfway through conversion");
    }
    require(bus.ready() && bus.peek(0xb8001) == 0xa5, "word finishes before pending DMA grant");
    bus.tick();
    require(bus.getAEN(), "DMA can acquire the bus after conversion completes");

    bus.startAccess(0xb8002, BusStatus::MemoryWrite, 2);
    bus.driveWriteData(0x9876);
    unsigned waits = 0;
    while (bus.getAEN() && waits++ < 30) {
        require(!bus.ready() && bus.peek(0xb8002) == 0, "existing DMA ownership stalls the converter");
        bus.tick();
    }
    while (!bus.ready() && waits++ < 60) {
        bus.tick();
    }
    require(bus.ready() && bus.peek(0xb8002) == 0x76 && bus.peek(0xb8003) == 0x98,
        "conversion resumes after DMA releases the bus");
}

static void cgaDmaTiming() {
    Bus bus;
    for (unsigned phase = 0; phase < 16; ++phase) {
        for (unsigned width : {1u, 2u}) {
            for (unsigned dma_clock = 0; dma_clock < 6; ++dma_clock) {
                bus.reset();
                ticks(bus, phase);
                bus.dmac()->setDMARequestLine(0, true);
                ticks(bus, 3 + dma_clock);
                require(bus.getAEN(), "deferred CGA test begins during DMA ownership");
                bus.startAccess(0xb8000, BusStatus::MemoryWrite, width);
                bus.driveWriteData(0xa534);
                unsigned timeout = 0;
                while (bus.getAEN() && ++timeout < 20) {
                    bus.tick();
                    require(!bus.ready() && bus.peek(0xb8000) == 0, "DMA-owned clocks cannot complete a CPU byte");
                }
                require(timeout < 20, "DMA releases the bus");
                // Non-converted bytes restart on delayed T1; the converter
                // remains frozen for one more clock until dmaReady().
                const auto t1 = bus.cga()->getDebugState().ticks + (width == 2 ? 3 : 0);
                const auto low = byteDataClock(0xb8000, t1);
                const auto complete = width == 1 ? low :
                    1 + low + 2 + byteDataClock(0xb8001, t1 + (low + 2) * 3);
                for (unsigned clock = 1; clock < complete; ++clock) {
                    bus.tick();
                    require(!bus.ready(), "DMA-delayed access waits from its actual resumed T2 phase");
                }
                bus.tick();
                require(bus.ready(), "DMA-delayed CGA access releases READY on its oracle clock");
                bus.writeTransfer(0xb8000, width == 1 ? 0x34 : 0xa534, width, BusStatus::MemoryWrite);
                require(bus.peek(0xb8000) == 0x34 && bus.peek(0xb8001) == (width == 1 ? 0 : 0xa5),
                    "DMA-delayed write preserves byte lanes");
                bus.dmac()->setDMARequestLine(0, true);
                ticks(bus, 20);
                require(bus.ready(), "later DMA does not restart a completed CGA wait");
            }
        }
    }
    for (unsigned clocks : {0u, 1u, 3u}) {
        bus.reset();
        bus.startAccess(0xb8000, BusStatus::MemoryWrite);
        ticks(bus, clocks);
        bus.reset();
        ticks(bus, 20);
        require(bus.ready() && bus.peek(0xb8000) == 0, "reset cancels an unstarted or active byte wait");
    }
}

struct ObservedBus : Bus {
    struct Access { uint32_t address; unsigned width; BusStatus operation; uint64_t t1; };
    std::vector<Access> accesses;
    void startAccess(uint32_t address, BusStatus operation, unsigned width = 1) {
        accesses.push_back({address, width, operation, cga()->getDebugState().ticks});
        Bus::startAccess(address, operation, width);
    }
};

// Exercise the core's physical pins against the motherboard DMA arbiter.
// Supply the interrupt vector directly so PIC setup cannot hide a LOCK failure.
struct NecInterruptBus : Bus {
    bool irq = false, locked = false;
    unsigned acknowledgements = 0, lock_edges = 0;
    unsigned wait_clocks = 0, waits_remaining = 0;

    void tick() {
        Bus::tick();
        if (waits_remaining) {
            --waits_remaining;
        }
    }
    bool ready() { return waits_remaining == 0 && Bus::ready(); }
    bool interruptPending() { return irq; }
    void setLock(bool value) {
        lock_edges += locked != value;
        locked = value;
        Bus::setLock(value);
    }
    void startAccess(uint32_t address, unsigned width, bool fetch, bool io, bool write, bool acknowledge) {
        const auto operation = acknowledge ? BusStatus::InterruptAcknowledge : fetch ? BusStatus::InstructionFetch :
            io ? (write ? BusStatus::IoWrite : BusStatus::IoRead) :
                 (write ? BusStatus::MemoryWrite : BusStatus::MemoryRead);
        Bus::startAccess(address, operation, width);
        waits_remaining = acknowledge ? wait_clocks : 0;
    }
    uint16_t read(uint32_t address, unsigned width, bool fetch, bool io, uint64_t) {
        return readTransfer(address, width, fetch ? BusStatus::InstructionFetch :
            io ? BusStatus::IoRead : BusStatus::MemoryRead);
    }
    void write(uint32_t address, uint16_t value, unsigned width, bool io, uint64_t) {
        writeTransfer(address, value, width, io ? BusStatus::IoWrite : BusStatus::MemoryWrite);
    }
    uint16_t acknowledge() {
        ++acknowledgements;
        if (acknowledgements % 2 == 0) {
            irq = false;
            return 0x20;
        }
        return 0xff;
    }
};

static void necInterruptLock(marty::nec::GeneratedCpu::Model model, unsigned wait_clocks, bool request_dma) {
    using Core = marty::nec::GeneratedCpu;
    Core cpu(model);
    NecInterruptBus bus;
    bus.reset();
    bus.wait_clocks = wait_clocks;
    cpu.r[1] = 0x1000; // CS
    cpu.r[2] = 0x3000; // SS
    cpu.r[28] = 0x1000; // SP
    const uint8_t program[] = {0xfb, 0x90, 0xf4, 0xeb, 0xfd}; // STI; NOP; HLT; JMP back to HLT.
    std::copy(std::begin(program), std::end(program), bus.ram() + 0x10000);
    bus.ram()[0x10200] = 0x40; // INC AX; IRET.
    bus.ram()[0x10201] = 0xcf;
    bus.ram()[0x81] = 2; // Vector 20h -> 1000:0200.
    bus.ram()[0x83] = 0x10;
    cpu.runFor(bus, 200);
    require(cpu.halted() && !bus.locked, "NEC interrupt lock fixture reaches HLT");

    // A second interrupt proves that completing one pair restores its phase.
    for (unsigned interrupt = 0; interrupt < 2; ++interrupt) {
        bus.irq = true;
        unsigned inta_cycles = 0, inta_waits = 0;
        bool expected_lock = false, saw_dma = false, saw_pending_dma = false;
        bool inta_active = false;

        for (unsigned n = 0; n < 2000; ++n) {
            const auto pins = cpu.clock(bus);
            if (pins.status == 0 && pins.t == TState::T1) {
                inta_active = true;
                ++inta_cycles;
                require(inta_cycles <= 2 && pins.lock == (inta_cycles == 2),
                    "BUSLOCK is inactive at first INTA T1 and still active at second INTA T1");
            }

            if (inta_active) {
                require(pins.io == 0 && pins.memory == 0, "INTA keeps the I/O and memory strobes inactive");
                if (pins.t != TState::T1) {
                    require(pins.segment == 2 && ((pins.multiplexed >> 16) & 3) == 2,
                        "INTA drives S4:S3 = 10 from T2 through T4, including READY waits");
                }
                inta_active = pins.t != TState::T4;
            }

            if (pins.status == 0 && pins.t == TState::T2) {
                expected_lock = inta_cycles == 1;
                require(pins.lock == expected_lock, "BUSLOCK asserts at first INTA T2 and releases at second INTA T2");
                if (inta_cycles == 1 && request_dma) {
                    bus.dmac()->setDMARequestLine(0, true);
                }
            }

            require(pins.lock == expected_lock && bus.locked == expected_lock,
                "NEC pins and motherboard retain the INTA lock state across clocks and READY stalls");

            if (pins.t == TState::TWait && inta_cycles && bus.acknowledgements < (interrupt + 1) * 2) {
                ++inta_waits;
            }

            if (expected_lock) {
                require(!bus.getAEN(), "DMA must not acquire the bus during the protected INTA interval");
                saw_pending_dma |= bus.getDMAS() == 1;
            }

            saw_dma |= bus.getAEN();
            if (cpu.halted() && bus.acknowledgements == (interrupt + 1) * 2 &&
                (!request_dma || (saw_dma && bus.getDMAS() == 0))) {
                break;
            }
        }

        require(cpu.halted() && cpu.r[24] == interrupt + 1 && cpu.r[28] == 0x1000,
            "NEC INTA handler returns with its stack restored");

        require(inta_cycles == 2 && bus.acknowledgements == (interrupt + 1) * 2 &&
                !bus.locked && bus.lock_edges == (interrupt + 1) * 2,
            "each NEC interrupt produces exactly two acknowledges and two LOCK edges");

        require(!wait_clocks || inta_waits > 0, "NEC INTA test exercises READY wait states");

        require(!request_dma || (saw_pending_dma && saw_dma), "pending DMA resumes after INTA unlocks the bus");
    }

    bus.irq = true;
    for (unsigned n = 0; n < 100 && !bus.locked; ++n) {
        cpu.clock(bus);
    }

    require(bus.locked, "reset test interrupts a locked acknowledge pair");

    cpu.reset();
    cpu.clock(bus);
    require(!cpu.pins.lock && !bus.locked, "CPU reset clears an incomplete INTA lock");
}

template<class CpuType>
static bool halted(const CpuType& cpu) {
    if constexpr (requires { cpu.isHalted(); }) {
        return cpu.isHalted();
    }
    else {
        return cpu.getMCState() == CpuType::stateHalted;
    }
}

template<class CpuType>
static void cgaInstructionFetch(CpuType& cpu) {
    std::array<unsigned, 16> reference_clocks{};
    for (unsigned mode = 0; mode < 3; ++mode) {
        for (unsigned phase = 0; phase < 16; ++phase) {
            cpu.reset();

            auto& bus = *cpu.getBus();
            bus.reset();
            bus.accesses.clear();
            bus.pic()->write(1, 0xff);

            cpu.setRegister(Register::CS, phase & 1 ? 0xbc00 : 0xb800);
            cpu.setPrefetchQueue({});

            const uint8_t program[] = {0xb8, 0x34, 0x12, 0x40, 0xf4}; // MOV AX,1234; INC AX; HLT
            for (unsigned n = 0; n < sizeof(program); ++n) {
                bus.cga()->writeMem(n, program[n]);
            }

            ticks(bus, phase);

            cpu.setBusCycleCapture(mode == 1);
            cpu.setCycleLogging(mode == 2);

            unsigned clocks = 0, waits = 0, fetches = 0;
            while (!halted(cpu) && clocks < 500) {
                cpu.run_for(1);
                ++clocks;
                if (mode == 1 && !bus.accesses.empty()) {
                    const auto& cycle = cpu.getBusCycle();
                    const auto& access = bus.accesses.back();
                    if (cycle.ale) {
                        waits = 0;
                    }

                    if (access.operation == BusStatus::InstructionFetch) {
                        waits += cycle.phase == TState::TWait;
                        if (cycle.data_valid) {
                            const auto low = byteDataClock(access.address, access.t1);
                            const auto expected = access.width == 1 ? low - 2 :
                                low + byteDataClock(access.address + 1, access.t1 + (low + 2) * 3);
                            require(waits == expected, "VRAM instruction fetch has exact per-byte Tw timing");
                            ++fetches;
                        }
                    }
                }
            }

            require(halted(cpu) && cpu.getRegister(Register::AX) == 0x1235,
                "CPU executes a program fetched from either CGA aperture");

            if (mode == 0) {
                reference_clocks[phase] = clocks;
            }
            else {
                require(clocks == reference_clocks[phase], "fast, capture and logged VRAM execution agree");
            }

            require(mode != 1 || fetches > 0, "capture exercised CGA instruction fetches");
        }
    }
}

template<class CpuType>
static void cpuTransfers(CpuType& cpu, bool word_cpu, uint16_t port, unsigned run_mode) {
    cpu.reset();
    auto& bus = *cpu.getBus();
    bus.reset();
    bus.accesses.clear();

    // This test does not initialize a BIOS interrupt handler. Suppress the
    // reset PIT interrupt, which can wake NEC HLT even with IF clear.
    bus.pic()->write(1, 0xff);
    cpu.setRegister(Register::CS, 0x1000);
    cpu.setRegister(Register::DS, 0xb800);
    cpu.setRegister(Register::DX, port);

    const uint8_t program[] = {
        0xb8,0x34,0x56,       // MOV AX,5634
        0xef, 0xed,           // OUT DX,AX; IN AX,DX
        0xa3,0x00,0x00,       // MOV [0000],AX (CGA)
        0xa1,0x00,0x00,       // MOV AX,[0000]
        0xa3,0x03,0x00,       // MOV [0003],AX (odd CGA word)
        0xa1,0x03,0x00,       // MOV AX,[0003]
        0x89,0x86,0x00,0x02,  // MOV [BP+0200],AX (SS: motherboard RAM)
        0x8b,0x86,0x00,0x02,  // MOV AX,[BP+0200]
        0xf4
    };

    std::copy(std::begin(program), std::end(program), bus.ram() + 0x10000);

    cpu.setPrefetchQueue({});
    cpu.setBusCycleCapture(run_mode == 1);
    cpu.setCycleLogging(run_mode == 2);

    unsigned cga_waits = 0, ram_waits = 0, word_samples = 0;
    uint32_t latched_address = 0;

    if (run_mode == 0) {
        cpu.run_for(1000);
    }
    else {
        for (unsigned n = 0; n < 1000 && !halted(cpu); ++n) {
            // Each call recreates the adapter host, including in the middle
            // of a converted transfer.
            cpu.run_for(1);

            if (run_mode == 2) {
                cpu.stepToNextInstruction();
            }

            const auto& cycle = cpu.getBusCycle();

            if (cycle.ale) {
                latched_address = cycle.address;
            }

            if (cycle.phase == TState::TWait) {
                cga_waits += latched_address >= 0xb8000 && latched_address < 0xc0000;
                ram_waits += latched_address < 0xb8000 && latched_address >= 0x100;
            }

            if (word_cpu && cycle.data_valid && latched_address == 0xb8000) {
                require(!cycle.bhe && cycle.data == 0x5634, "word cycle capture preserves BHE and all 16 data bits");
                ++word_samples;
            }
        }
    }

    require(halted(cpu) && cpu.getRegister(Register::AX) == 0x5634 &&
        bus.peek(0xb8000) == 0x34 && bus.peek(0xb8001) == 0x56 &&
        bus.peek(0xb8003) == 0x34 && bus.peek(0xb8004) == 0x56 &&
        bus.peek(0x200) == 0x34 && bus.peek(0x201) == 0x56,
        "CPU completes converted port/CGA words and native RAM words without a READY deadlock");

    unsigned io_cycles = 0, aligned_cga_cycles = 0, odd_cga_cycles = 0, ram_cycles = 0;
    const bool word_io = word_cpu && !(port & 1);

    for (const auto& access : bus.accesses) {
        if (access.operation == BusStatus::IoRead || access.operation == BusStatus::IoWrite) {
            ++io_cycles;
            require(access.width == (word_io ? 2u : 1u), "I/O width belongs to the CPU's native bus");
        }
        else if (access.address >= 0xb8000 && access.address <= 0xb8001) {
            ++aligned_cga_cycles;
            require(access.width == (word_cpu ? 2u : 1u), "CGA conversion is outside the CPU BIU");
        }
        else if (access.address >= 0xb8003 && access.address <= 0xb8004) {
            ++odd_cga_cycles;
            require(access.width == 1, "unaligned words remain CPU byte cycles");
        }
        else if (access.address == 0x200 || access.address == 0x201) {
            ++ram_cycles;
            require(access.width == (word_cpu ? 2u : 1u), "motherboard RAM retains the CPU's native width");
        }
    }

    require(io_cycles == (word_io ? 2u : 4u) && aligned_cga_cycles == (word_cpu ? 2u : 4u) && odd_cga_cycles == 4 &&
        ram_cycles == (word_cpu ? 2u : 4u), "word CPUs use one aligned cycle; byte CPUs and unaligned words use two");

    if (run_mode == 1) {
        unsigned expected_waits = 0;
        for (const auto& access : bus.accesses) {
            if (access.address >= 0xb8000 && access.address < 0xc0000) {
                const auto low = byteDataClock(access.address, access.t1);
                expected_waits += low - 2;
                if (access.width == 2) {
                    expected_waits += 2 + byteDataClock(access.address + 1, access.t1 + (low + 2) * 3);
                }
            }
        }

        require(cga_waits == expected_waits && (!word_cpu || word_samples == 2),
            "CPU Tw count matches independently timed CGA bytes and conversion");

        require(ram_waits == 0, "native RAM and ROM bypass conversion waits");
    }
}

static void necDmaCycleLog(marty::nec::GeneratedCpu::Model model, bool halted) {
    xtce::nec::Cpu<Bus> cpu(model);
    cpu.getBus()->reset();
    cpu.getBus()->pic()->write(1, 0xff); // Keep the reset PIT interrupt from waking HLT.
    cpu.reset();
    cpu.setRegister(Register::CS, 0x1000);
    const uint8_t program[] = {0x90, 0xeb, 0xfd};
    std::copy(std::begin(program), std::end(program), cpu.getBus()->ram() + 0x10000);

    if (halted) {
        cpu.getBus()->ram()[0x10000] = 0xf4;
        cpu.run_for(100);
        require(cpu.isHalted(), "DMA logger test starts with a halted CPU");
    }

    cpu.setBusCycleCapture(true);
    cpu.setCycleLogging(true);
    auto* bus = cpu.getBus();
    uint32_t cpu_address = 0, saved_cpu_address = 0;
    bool saw_dma = false, saw_restore = false, saw_dma_transfer = false;

    for (unsigned clock = 0; clock < 64; ++clock) {
        if (clock == 12) {
            auto* dma = bus->dmac();
            dma->write(0x0c, 0);
            dma->write(0x00, 0x56);
            dma->write(0x00, 0x34);
            dma->write(0x01, 0xff);
            dma->write(0x01, 0xff);
            dma->write(0x0b, 0x48);
            dma->write(0x0a, 0);
            dma->setDMARequestLine(0, true);
        }

        const bool dma_s3 = bus->getDMAS3(), restore = bus->getDMADelayedT2(), aen = bus->getAEN();
        const auto dma_address = dma_s3 ? bus->getDMAAddress() & 0xfffff : 0;
        const auto irqs = bus->getIRQLines();
        const auto pit = bus->pitBits();

        cpu.run_for(1);

        if (cpu.getBusCycle().phase == TState::T1) {
            cpu_address = cpu.getBusCycle().address;
        }

        const auto& line = cpu.getCycleLogBuffer().back().text;

        if (line.substr(68, 18).find('d') != std::string::npos) {
            require(aen, "NEC log does not repeat DMA transfer annotations after bus release");
            saw_dma_transfer = true;
        }

        require(line.substr(34, 2) == std::format("{:02X}", irqs) && line.substr(38, 1) == std::format("{:X}", pit),
            "NEC cycle log uses Intel's IRQ and PIT columns with motherboard signals");

        if (dma_s3) {
            saved_cpu_address = cpu_address;
            require(line.substr(2, 12) == std::format("{:05X}:{:05X}:", dma_address, dma_address),
                "NEC cycle log displays the DMA address during takeover");
            saw_dma = true;
        }

        if (restore) {
            require(line.substr(2, 12) == std::format("{:05X}:{:05X}:", saved_cpu_address, saved_cpu_address),
                "NEC cycle log restores the CPU address after DMA");
            saw_restore = true;
        }
    }

    require(saw_dma && saw_restore && saw_dma_transfer, "NEC log exercises DMA takeover, transfer and restoration");
}

int main() {
    nativeMemory();
    cgaByteTiming();
    isaMemory();
    wordIo();
    resetAndDma();
    cgaDmaTiming();
    using Intel = marty::intel::GeneratedCpu;
    using Nec = marty::nec::GeneratedCpu;
    {
        auto interpreted = std::make_unique<Cpu<ObservedBus>>();
        cgaInstructionFetch(*interpreted);
    }

    for (auto model : {Intel::Model::Intel8088, Intel::Model::Intel8086}) {
        auto cpu = std::make_unique<xtce::generated::Cpu<ObservedBus>>(model);
        cgaInstructionFetch(*cpu);
    }

    for (auto model : {Nec::Model::V20, Nec::Model::V30}) {
        auto cpu = std::make_unique<xtce::nec::Cpu<ObservedBus>>(model);
        cgaInstructionFetch(*cpu);
    }

    for (auto model : {Nec::Model::V20, Nec::Model::V30}) {
        necDmaCycleLog(model, false);
        necDmaCycleLog(model, true);
        necInterruptLock(model, 0, false);
        necInterruptLock(model, 10, true);
    }

    for (unsigned run_mode = 0; run_mode < 3; ++run_mode) {
        for (uint16_t port : {0x81, 0x82}) {
            auto interpreted = std::make_unique<Cpu<ObservedBus>>();
            cpuTransfers(*interpreted, false, port, run_mode);
            auto interpreted8086 = std::make_unique<Cpu<ObservedBus, uint16_t, 6>>();
            cpuTransfers(*interpreted8086, true, port, run_mode);

            for (auto model : {Intel::Model::Intel8088, Intel::Model::Intel8086}) {
                auto cpu = std::make_unique<xtce::generated::Cpu<ObservedBus>>(model);
                cpuTransfers(*cpu, model == Intel::Model::Intel8086, port, run_mode);
                require(cpu->model() == model, "Intel model survives reset");
            }

            for (auto model : {Nec::Model::V20, Nec::Model::V30}) {
                auto cpu = std::make_unique<xtce::nec::Cpu<ObservedBus>>(model);
                cpuTransfers(*cpu, model == Nec::Model::V30, port, run_mode);
            }
        }
    }
    std::puts("Motherboard ISA conversion and READY tests passed");
}
