// SPDX-License-Identifier: MIT
// Copyright (C) 2022-2026 Daniel Balsom
// Port of MartyPC's devices/ata.
#pragma once
#include "HardDisk.h"

namespace xtce {

class AtaDevice {
public:
    static constexpr uint32_t ResetClocks = 954546; // ceil(200 ms * 14.31818 MHz / 3)
    void mount(std::unique_ptr<HardDisk> disk) { disk_ = std::move(disk); reset(); }
    bool present() const { return static_cast<bool>(disk_); }
    bool readOnly() const { return disk_ && disk_->readOnly(); }
    void reset();
    void tick();
    uint8_t readRegister(unsigned reg);
    void writeRegister(unsigned reg, uint8_t value);
    uint8_t readData();
    void writeData(uint8_t value, bool high);

private:
    enum class Transfer { Idle, Identify, Read, Write, Verify };
    static constexpr uint8_t Err = 1, Drq = 8, Ready = 0x50, Busy = 0x80;
    void execute();
    bool address();
    void advance();
    void fail(uint8_t error);
    void fail(DiskError error);
    void identify();
    void service();
    std::unique_ptr<HardDisk> disk_;
    DiskGeometry geometry_{};
    std::array<uint8_t, 8> task_{};
    std::array<uint8_t, 512> buffer_{};
    Transfer transfer_ = Transfer::Idle;
    uint32_t reset_clocks_ = 0, lba_ = 0;
    uint16_t remaining_ = 0, offset_ = 0;
    uint8_t command_ = 0, features_ = 0, multiple_ = 0;
    uint8_t write_lo_ = 0, write_hi_ = 0, write_mask_ = 0;
    bool command_pending_ = false, service_pending_ = false, lba_mode_ = false;
};

} // namespace xtce
