// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Daniel Balsom
#include "../src/core/StubBus.h"
#include <cstdio>
#include <cstdlib>
#include <type_traits>
#include <utility>

using marty::testing::FlatBus;
using QuietBus = marty::testing::TransferBus<false>;

template<class T, class = void> struct HasActivity : std::false_type {};
template<class T> struct HasActivity<T, std::void_t<decltype(std::declval<T>().ticks),
                                                  decltype(std::declval<T>().accesses)>> : std::true_type {};
static_assert(HasActivity<FlatBus>::value && !HasActivity<StubBus>::value);
static_assert(!std::is_polymorphic_v<FlatBus> && !std::is_polymorphic_v<StubBus>);
static_assert(std::is_same_v<decltype(std::declval<StubBus>().read()), uint8_t>);

static void require(bool condition, const char* message) {
    if (!condition) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

template<class Bus> static void transfers() {
    Bus bus;
    require(bus.ready() && bus.ramSize() == 0x100000, "flat RAM and READY defaults");
    for (uint32_t address : {0u, 1u, 0xffffu, 0x10000u, 0xffffeu, 0xfffffu, 0x1fffffu}) {
        bus.startAccess(address, BusStatus::MemoryWrite, 2);
        bus.write(0xa512);
        require(bus.memory[address & 0xfffff] == 0x12 && bus.memory[(address + 1) & 0xfffff] == 0xa5,
                "little-endian word writes wrap at the memory boundary");
        bus.startAccess(address, BusStatus::MemoryRead, 2);
        require(bus.read() == 0xa512, "word read retains both lanes");
        bus.startAccess(address, BusStatus::MemoryWrite, 1);
        bus.write(0x34);
        bus.startAccess(address, BusStatus::MemoryRead, 2);
        require(bus.read() == 0xa534, "byte writes retain the adjacent byte");
    }
    bus.startAccess(0x1ffff, BusStatus::IoRead, 2);
    require(bus.read() == 0xffff && bus.byteAddress(0) == 0xffff && bus.byteAddress(1) == 0,
            "word port reads default high and wrap at 16 bits");
    const auto memory = bus.memory;
    bus.startAccess(0xffff, BusStatus::IoWrite, 2);
    bus.write(0x9876);
    require(bus.memory == memory, "port writes do not change memory");
    bus.startAccess(0x1ffff, BusStatus::InterruptAcknowledge, 2);
    require(bus.read() == 0xffff && bus.byteAddress(1) == 0, "default acknowledge response and wrapping");
}

template<class Bus> static void fetchPolicies() {
    Bus bus;
    bus.setMemory(0xfffff, 0x00);
    bus.setMemory(0, 0xab);
    bus.startAccess(0xfffff, BusStatus::InstructionFetch, 2);
    require(bus.read() == 0xab00, "ordinary instruction fetch reads wrapped RAM");
    bus.setInstructionFetchBytes(1);
    require(bus.read() == 0x9000, "RAM allowance can end between word lanes; zero is a real instruction byte");
    bus.startAccess(0x12345, BusStatus::InstructionFetch, 2);
    require(bus.read() == 0x9090, "exhausted allowance returns NOP after a branch");
    bus.startAccess(0xfffff, BusStatus::MemoryRead, 2);
    require(bus.read() == 0xab00, "fetch policy never affects data reads");

    const std::vector<uint8_t> stream{0xf3, 0x00, 0x34};
    bus.setInstructionStream(stream, 1);
    bus.startAccess(0x789ab, BusStatus::InstructionFetch, 2);
    require(bus.read() == 0x3400, "stream skips prefetched bytes and overrides exhausted RAM allowance");
    require(bus.read() == 0x9090, "exhausted stream supplies NOPs");
    bus.setInstructionStream(stream, 2);
    require(bus.read() == 0x9034, "stream can end between word lanes");
    bus.setInstructionStream(stream, stream.size());
    require(bus.read() == 0x9090, "fully prefetched stream starts at NOP fallback");
    bus.clearInstructionFetch();
    bus.startAccess(0xfffff, BusStatus::InstructionFetch, 2);
    require(bus.read() == 0xab00, "clearing policy restores RAM fetching");
    bus.setInstructionStream(stream, 0);
    bus.reset();
    bus.startAccess(0xfffff, BusStatus::InstructionFetch, 2);
    require(bus.read() == 0 && bus.memory[0] == 0, "reset clears memory and every fetch policy");
}

static void activity() {
    FlatBus bus;
    bus.startAccess(3, BusStatus::MemoryRead, 1);
    bus.read();
    require(bus.accesses.empty(), "access capture is opt-in");
    bus.capture = true;
    bus.startAccess(0xfffff, BusStatus::MemoryWrite, 2);
    bus.write(0x3412);
    require(bus.accesses.size() == 2 && bus.accesses[0].address == 0xfffff &&
            bus.accesses[0].value == 0x12 && bus.accesses[0].write && !bus.accesses[0].port &&
            bus.accesses[1].address == 0 && bus.accesses[1].value == 0x34, "capture records both memory lanes");
    bus.startAccess(0xffff, BusStatus::IoRead, 2);
    bus.read();
    require(bus.accesses.size() == 4 && bus.accesses[2].port && !bus.accesses[2].write &&
            bus.accesses[3].address == 0, "capture records wrapped port reads");
    bus.startAccess(0xffff, BusStatus::IoWrite, 2);
    bus.write(0xabcd);
    require(bus.accesses.size() == 6 && bus.accesses[4].write && bus.accesses[4].port &&
            bus.accesses[4].value == 0xcd && bus.accesses[5].value == 0xab, "capture records port write values");
    bus.startAccess(0xfffff, BusStatus::InstructionFetch, 2);
    bus.read();
    require(bus.accesses.size() == 6, "prefetches are excluded from data access capture");
    bus.irq = true;
    bus.tick(); bus.tick(); bus.setLock(true); bus.setPassiveOrHalt(false);
    require(bus.ticks == 2 && bus.locked && !bus.passive && bus.interruptPending(), "activity and IRQ signals");
    bus.reset();
    require(bus.accesses.empty() && !bus.capture && !bus.irq && !bus.locked && bus.passive && bus.ticks == 0,
            "reset clears captured activity and signals");
}

static void byteAdapter() {
    StubBus bus;
    bus.startAccess(0x1fffff, BusStatus::MemoryWrite); bus.write(0x56);
    bus.startAccess(0xfffff, BusStatus::MemoryRead);
    require(bus.read() == 0x56, "XTCE byte adapter shares memory wrapping");
    bus.setInstructionFetchBytes(0);
    bus.startAccess(0xfffff, BusStatus::InstructionFetch);
    require(bus.read() == 0x90, "XTCE byte adapter shares RAM allowance");
    const std::vector<uint8_t> stream{0x77, 0x88};
    bus.setInstructionStream(stream, 1);
    require(bus.read() == 0x88 && bus.read() == 0x90, "XTCE byte adapter shares sequential stream");
    bus.tick(); bus.setLock(true); bus.setPassiveOrHalt(false);
    require(!bus.interruptPending() && !bus.getDMA(), "untracked XTCE defaults");
    bus.reset();
    bus.startAccess(0xfffff, BusStatus::InstructionFetch);
    require(bus.read() == 0, "XTCE reset delegates to shared implementation");
}

int main() {
    transfers<FlatBus>(); transfers<QuietBus>();
    fetchPolicies<FlatBus>(); fetchPolicies<QuietBus>();
    activity(); byteAdapter();
    std::puts("Shared test-bus transfers, fetch policies, activity, reset and XTCE byte adapter passed.");
}
