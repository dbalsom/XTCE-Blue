#include "src/core/generated_808X/GeneratedCpu.h"
#include "src/core/test_support/FlatBus.h"
#include <array>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using marty::testing::FlatBus;
using Intel = marty::intel::GeneratedCpu;
static uint64_t traceHash = 1469598103934665603ULL;
static void hash(uint64_t v) { traceHash = (traceHash ^ v) * 1099511628211ULL; }

namespace marty::intel {
struct AluTestAccess {
    // Normalize the internal flag representation for old/new trace comparison.
    // This observation runs only in the test host, outside the core.
    static uint16_t internalFlags(const GeneratedCpu& c) {
        return (c.overflow_ ? 0x800 : 0) | (c.sign_ ? 0x80 : 0) |
               (c.zero_ ? 0x40 : 0) | (c.auxiliary_ ? 0x10 : 0) |
               c.parity_ | unsigned(c.carry_);
    }
    template<class Host>
    static uint64_t dispatch(GeneratedCpu& c, Host& host, unsigned clocks) {
        c.beginRun();
        const auto start = c.cycleCount();
        for (unsigned n = 0; n < clocks; ++n) {
            c.clock(host);
        }

        return c.cycleCount() - start;
    }
    static uint16_t pendingWord(const GeneratedCpu& c) {
        if (c.pending_ == GeneratedCpu::invalidMethod) {
            return 0xffff;
        }
        for (uint16_t i = 0; i < 512; ++i) {
            if (c.microcode_methods_[i] == c.pending_) {
                return i;
            }
        }
        std::abort();
    }
    static std::vector<uint64_t> internal(const GeneratedCpu& c) {
        std::vector<uint64_t> s;
        const auto add = [&](auto... fields) { (s.push_back(uint64_t(fields)), ...); };
        add(c.bus_, c.eu_, c.bus_status_, c.last_bus_status_, c.io_segment_, c.io_address_, c.address_bus_,
            c.io_index_, c.io_read_, c.io_write_, c.committed_write_, c.bus_word_, c.last_bus_word_,
            c.bhe_pin_, c.aborted_prefetch_, c.io_requested_, c.prefetching_, c.halt_blocks_prefetch_, c.flushing_,
            c.t4_, c.t5_, c.t6_, c.queue_filled_, c.dequeueing_, c.lock_, c.locking_, c.read_prefix_,
            c.started_, c.next_instruction_, c.ready_, c.intr_line_, c.nmi_line_, c.nmi_pending_,
            c.boundary_checked_, c.trap_, c.all_shadow_, c.boundary_if_, c.inhibit_all_,
            c.flags_writeback_.eu.has_value(), c.flags_writeback_.eu.value_or(0), c.flags_writeback_.logicOpcode,
            c.interrupt_entry_, c.instruction_ip_, c.instruction_cs_, c.next_ip_, c.next_cs_,
            c.next_queue_status_, c.next_queue_byte_, c.last_queue_byte_, c.queue_byte_pin_,
            c.qs0_pin_, c.qs1_pin_, c.loader_, c.next_opcode_, c.next_group_, pendingWord(c),
            c.request_.write, c.request_.acknowledge, c.request_.complete,
            c.request_.segment, c.request_.indexUpdate, c.counter_, c.in_instruction_);
        return s;
    }
    static uint32_t pins(const GeneratedCpu& c) { return c.address_bus_; }

};
}
using Access = marty::intel::AluTestAccess;

static void require(bool condition, const char* what, unsigned slice = 0) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s at slice %u\n", what, slice);
        std::exit(1);
    }
}

struct Frame {
    std::array<uint16_t, 32> registers;
    std::array<uint64_t, 18> state;
    std::vector<uint32_t> queue;
    bool operator==(const Frame&) const = default;
};

// Compare full state at run/step boundaries and record every clock and bus event.
struct Host : marty::testing::FlatBus {
    Intel* cpu;
    unsigned delay, acknowledgements = 0;
    uint64_t accessTick = 0;
    bool inject;
    std::vector<std::array<uint64_t, 6>> events;
    std::vector<Frame> frames;

    Host(Intel& c, unsigned d, bool interrupts) : cpu(&c), delay(d), inject(interrupts) {}
    void event(unsigned kind, uint64_t value = 0) {
        events.push_back({ticks, kind, address, static_cast<unsigned>(bus_status), width, value});
    }
    void startAccess(uint32_t address, BusStatus bus_status, unsigned width) {
        FlatBus::startAccess(address, bus_status, width);
        accessTick = ticks;
        event(0);
    }
    bool ready() const { return ticks - accessTick >= delay; }
    uint16_t read() {
        uint16_t value;
        if (bus_status == BusStatus::InterruptAcknowledge) {
            value = 0x20;
            if (++acknowledgements % 2 == 0) {
                irq = false;
            }
        }
        else {
            value = FlatBus::read();
        }
        event(1, value);
        return value;
    }
    void write(uint16_t value) { event(2, value); FlatBus::write(value); }
    void setLock(bool value) { event(3, value); FlatBus::setLock(value); }
    void setPassiveOrHalt(bool value) { event(4, value); FlatBus::setPassiveOrHalt(value); }
    Frame frame() const {
        Frame frame{};
        std::copy_n(cpu->registers_, 32, frame.registers.begin());
        frame.state = {cpu->cycleCount(), cpu->instructionCount(), cpu->microcode_pointer_,
                       cpu->microcode_return_, unsigned(cpu->state_), cpu->queue_bytes_,
                       unsigned(cpu->alu_), unsigned(cpu->alu_input_), ::Access::internalFlags(*cpu),
                       cpu->carry_latch_, cpu->nx_, cpu->rni_, cpu->skip_rni_,
                       cpu->f1_, cpu->super_zero_, cpu->interrupt_pending_,
                       cpu->queueStatus(), cpu->queueByte()};
        for (size_t n = 0; n < cpu->queue.size(); ++n) {
            const auto& entry = cpu->queue.entry(n);
            frame.queue.push_back((uint32_t(entry.address) << 8) | entry.data);
        }
        return frame;
    }
    void tick() {
        Frame current = frame();
        for (auto v : current.registers) {
            hash(v);
        }
        for (auto v : current.state) {
            hash(v);
        }
        for (auto v : current.queue) {
            hash(v);
        }
        for (auto v : ::Access::internal(*cpu)) {
            hash(v);
        }
        frames.push_back(std::move(current));
        FlatBus::tick();
        if (inject) {
            if (ticks == 350) {
                irq = true;
            }
            if (ticks == 1200) {
                cpu->setNmiLine(true);
            }
            if (ticks == 1201) {
                cpu->setNmiLine(false);
            }
        }
    }
};

static void initialize(Intel& cpu, Host& host) {
    cpu.sr(1) = 0x1000;
    cpu.sr(2) = 0x2000;
    cpu.sr(3) = 0x3000;
    cpu.sr(0) = 0x4000;
    cpu.rw(4) = 0xfffe;
    cpu.rw(6) = 0x800;
    cpu.rw(7) = 0x900;
    // Arithmetic loops, memory, READY, LOCK, REP, near CALL/RET, port I/O,
    // IRQ/NMI/IRET and HLT. CALL and branch targets are ordinary dispatches.
    const std::vector<uint8_t> program{
        0xbb,3,0, 0xb8,0x34,0x12, 0xf7,0xe3, // MOV BX,3; MOV AX,1234; MUL BX
        0xba,0,0, 0xb8,0x56,0x34, 0xf7,0xf3, // DX=0; AX=3456; DIV BX
        0x01,0xd8, 0xd1,0xc0,                // ADD AX,BX; ROL AX,1
        0xa3,0,2, 0xf0,0xff,0x06,0,2,        // MOV [0200],AX; LOCK INC [0200]
        0xb9,3,0, 0xf3,0xa4,                 // CX=3; REP MOVSB
        0xe8,9,0,                           // CALL subroutine after idle loop
        0xe4,0x80,0xe6,0x80,0xfb,0x90,0xf4,  // IN; OUT; STI; NOP; HLT
        0xeb,0xfd,                          // Return to HLT after an interrupt
        0x43,0xc3};                         // INC BX; RET
    std::copy(program.begin(), program.end(), host.memory.begin()+0x10000);
    host.memory[0x15000] = 0x40; // INC AX
    host.memory[0x15001] = 0xcf; // IRET
    for (unsigned vector : {2u, 0x20u}) {
        host.memory[vector*4+2] = 0;
        host.memory[vector*4+3] = 0x15;
    }
    for (unsigned n = 0; n < 32; ++n) {
        host.memory[0x30800 + n] = uint8_t(n * 7);
    }
}

static void check(Intel::Model model, unsigned delay, bool interrupts, unsigned slice) {
    Intel reference(model), candidate(model);
    Host a(reference, delay, interrupts), b(candidate, delay, interrupts);
    initialize(reference, a);
    initialize(candidate, b);
    unsigned iteration = 0;
    while (a.ticks < 2400) {
        const unsigned count = std::min<unsigned>(slice ? slice : 1 + ((iteration * 17) % 71), 2400-a.ticks);
        reference.beginRun();
        for (unsigned n = 0; n < count; ++n) {
            // Alternate plain single clocks and SST snapshot clocks to verify
            // both ways of entering/leaving the individual-word executor.
            if (iteration % 2) {
                reference.clock(a);
            }
            else {
                Intel::Cycle pins;
                reference.clockWithCycles(a, pins);
            }
        }
        require(candidate.runFor(b, count) == count, "exact run budget", slice);
        require(a.frame() == b.frame(), "EU/register state at run/step boundaries", slice);
        require(Access::internal(reference) == Access::internal(candidate), "internal state at run/step boundaries", slice);
        require(a.frames == b.frames, "per-clock BIU/queue state", slice);
        require(a.events == b.events, "bus events, timing, lock and ports", slice);
        require(a.memory == b.memory, "memory contents", slice);
        a.frames.clear(); b.frames.clear();
        a.events.clear(); b.events.clear();
        ++iteration;
    }
    require(reference.halted() && candidate.halted(), "program reached HLT", slice);
    require(!interrupts || (a.acknowledgements == 2 && b.acknowledgements == 2), "IRQ acknowledged", slice);
}

static void transfers(Intel::Model model, unsigned delay, unsigned alignment) {
    Intel reference(model), candidate(model);
    Host a(reference, delay, false), b(candidate, delay, false);
    initialize(reference, a); initialize(candidate, b);
    const std::vector<uint8_t> program{
        0xb8,0x34,0x92,             // MOV AX,9234: nonzero upper lane for byte writes.
        0xa2,0x01,0x02,             // MOV [0201],AL
        0xa3,0x02,0x02,             // MOV [0202],AX (aligned word)
        0xa3,0x05,0x02,             // MOV [0205],AX (unaligned word)
        0xb8,0,0,
        0xa0,0x01,0x02,             // MOV AL,[0201] (odd byte lane)
        0xa1,0x02,0x02,             // MOV AX,[0202]
        0xa1,0x05,0x02,             // MOV AX,[0205]
        0xe6,0x81,0xe7,0x80,0xe7,0x83, // OUT byte/word to odd and even ports.
        0xe4,0x81,0xe5,0x80,0xe5,0x83, // IN byte/word from odd and even ports.
        0xf4};
    if (alignment) { a.memory[0x10000] = 0x90; b.memory[0x10000] = 0x90; }
    std::copy(program.begin(), program.end(), a.memory.begin()+0x10000+alignment);
    std::copy(program.begin(), program.end(), b.memory.begin()+0x10000+alignment);
    bool wordSeen = false, byteSeen = false;
    for (unsigned n = 0; n < 1600; ++n) {
        Intel::Cycle pins;
        reference.clockWithCycles(a, pins);
        if (n % 3) {
            candidate.runFor(b, 1);
        }
        else {
            candidate.clock(b);
        }
        // Add captured pins to the cross-build trace, beyond internal state.
        hash(pins.address); hash(pins.data); hash(pins.segment); hash(pins.memory);
        hash(pins.io); hash(pins.status); hash(static_cast<uint8_t>(pins.t)); hash(pins.queueByte);
        hash(pins.ale); hash(pins.lock); hash(pins.qs0); hash(pins.qs1); hash(pins.bhe);
        require(a.frame() == b.frame(), "transfer architectural state");
        require(Access::internal(reference) == Access::internal(candidate), "transfer internal state");
        require(a.frames == b.frames && a.events == b.events, "transfer clock and bus events");
        for (const auto& event : a.events) {
            if (event[1] == 0 && event[3] != static_cast<unsigned>(BusStatus::InstructionFetch)) {
                // startAccess excluding fetch.
                wordSeen |= event[4] == 2;
                byteSeen |= event[4] == 1;
            }
            for (auto field : event) {
                hash(field);
            }
        }
        a.frames.clear(); b.frames.clear(); a.events.clear(); b.events.clear();
    }
    require(reference.halted() && candidate.halted(), "transfer program halts");
    require(a.memory == b.memory, "transfer memory");
    require(a.memory[0x30201] == 0x34 && a.memory[0x30202] == 0x34 &&
            a.memory[0x30203] == 0x92 && a.memory[0x30205] == 0x34 &&
            a.memory[0x30206] == 0x92, "aligned/unaligned store bytes");
    require(byteSeen && wordSeen == (model == Intel::Model::Intel8086), "model-specific bus widths exercised");
}

int main() {
    for (auto model : {Intel::Model::Intel8088, Intel::Model::Intel8086}) {
        for (unsigned delay : {0u, 6u}) {
            for (bool interrupts : {false, true}) {
                for (unsigned slice : {0u, 1u, 2u, 3u, 4u, 5u, 17u, 64u, 2400u}) {
                    check(model, delay, interrupts, slice);
                }
            }
        }
    }
    std::printf("Original 72-case trace hash: %016llx\n", static_cast<unsigned long long>(traceHash));
    unsigned cases = 0;
    for (auto model : {Intel::Model::Intel8088, Intel::Model::Intel8086}) {
        for (unsigned delay : {0u, 6u}) {
            for (unsigned alignment : {0u, 1u}) {
                transfers(model, delay, alignment);
                ++cases;
            }
        }
    }
    std::printf("Passed %u byte-lane and aligned/unaligned transfer cases.\n", cases);
    std::printf("Extended trace hash: %016llx\n", static_cast<unsigned long long>(traceHash));
}
