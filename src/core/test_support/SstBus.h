// SPDX-License-Identifier: MIT
#pragma once
#include <deque>

#include "FlatBus.h"

// Shared SST adapter: retain ordered operand and I/O accesses for every core.
struct SstBus : marty::testing::BasicFlatBus<true> {
    bool ready_line = true;
    std::deque<uint8_t> inta_bytes;

    void reset() {
        BasicFlatBus::reset();
        ready_line = true;
        inta_bytes.clear();
    }

    bool ready() const { return ready_line; }

    uint8_t read() {
        if (bus_status != BusStatus::InterruptAcknowledge) {
            return readByte();
        }
        if (inta_bytes.empty()) {
            return 0x20; // Default TIN response without a recorded acknowledge.
        }
        const auto data = inta_bytes.front();
        inta_bytes.pop_front();
        return data;
    }
    void write(uint8_t value) { writeByte(value); }

    // No motherboard devices are attached. These signals feed Intel diagnostics.
    bool getAEN() const { return false; }
    bool getDMA() const { return false; }
    int getDMAS() const { return 0; }
    bool getDMAS3() const { return false; }
    uint32_t getDMAAddress() const { return 0; }
    bool getDMADelayedT2() const { return false; }
    uint8_t pitBits() const { return 0; }
    BusStatus getBusOperation() const { return bus_status; }
    uint32_t getIRQLines() const { return 0; }
    void stubInit() {}
};
