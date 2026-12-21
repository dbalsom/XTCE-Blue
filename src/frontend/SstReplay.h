// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Daniel Balsom
#pragma once

#include <vector>

#include "SingleStep.h"
#include "SstComparison.h"

// Empty-queue captures start at the first code fetch. Prefetched captures
// start at the first QS pulse. Count opcode/prefix pulses to include setup
// instructions and the trailing NOPs used to expose delayed interrupts.
template<class CpuType>
SingleStepResult replaySstCapture(CpuType& cpu, const Moo::Reader::Test& test, std::vector<CpuBusCycle>& trace) {
    const auto& cycles = test.cycles;
    int remaining = 0;
    bool acknowledge = false;
    for (const auto& cycle : cycles) {
        remaining += cycle.queue_op_status == 1;
        // S2:S0 can be passive by T3. Identify INTA at ALE and sample the low
        // byte when READY completes each transfer, including the first INTA.
        if (cycle.pin_bitfield0.ale) {
            acknowledge = static_cast<BusStatus>(cycle.bus_status & 7) == BusStatus::InterruptAcknowledge;
        }
        if (acknowledge && sstTransferComplete(cycle, true)) {
            cpu.getBus()->inta_bytes.push_back(static_cast<uint8_t>(cycle.data_bus));
            acknowledge = false;
        }
    }

    const bool prefetched = !test.init_state.queue.bytes.empty();
    const int limit = static_cast<int>(cycles.size()) + 256;
    cpu.setBusyLine(cycles.front().pin_bitfield0.busy);
    for (int clock = 1; clock <= limit; ++clock) {
        // READY is sampled during this clock. Hold sample zero through startup
        // and release the bus if execution outlasts the recorded inputs.
        const auto i = trace.size();
        cpu.getBus()->ready_line = i >= cycles.size() || cycles[i].pin_bitfield0.ready;
        cpu.run_for(1);
        const auto& pins = cpu.getBusCycle();
        const bool first = pins.queue_status == QueueReadState::FirstByte;
        if (trace.empty() && !(prefetched ? first : pins.ale)) {
            continue;
        }
        if (first && remaining-- == 0) {
            if constexpr (requires { cpu.finishEuWriteback(); }) {
                cpu.finishEuWriteback();
            }
            return {clock, true, static_cast<int>(trace.size())};
        }
        trace.push_back(pins);
        if (i < cycles.size()) {
            cpu.getBus()->irq = cycles[i].pin_bitfield0.intr;
            cpu.setNmiLine(cycles[i].pin_bitfield0.nmi);
            cpu.setBusyLine(cycles[i].pin_bitfield0.busy);
        }
    }
    return {limit, false, static_cast<int>(trace.size())};
}
