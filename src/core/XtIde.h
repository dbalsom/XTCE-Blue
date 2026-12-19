// SPDX-License-Identifier: MIT
// Copyright (C) 2022-2026 Daniel Balsom
// Port of MartyPC's devices/hdc/xtide.rs.
#pragma once
#include "AtaDevice.h"

namespace xtce
{

class XtIdeController
{
public:
    static constexpr uint16_t IoBase = 0x300;
    static constexpr uint32_t RomBase = 0xc8000, RomSize = 12288;

    bool mount(unsigned drive, const std::filesystem::path& path, std::string& error);
    void mount(const unsigned drive, std::unique_ptr<HardDisk> disk) {
        if (drive < drives_.size()) {
            drives_[drive].mount(std::move(disk));
        }
    }
    bool enabled() const { return drives_[0].present() || drives_[1].present(); }
    bool readOnly(const unsigned drive) const { return drive < drives_.size() && drives_[drive].readOnly(); }
    void reset() {
        selected_ = 0;
        drive_head_ = 0xa0;
        for (auto& d : drives_) {
            d.reset();
        }
    }
    void tick() {
        for (auto& d : drives_) {
            d.tick();
        }
    }
    bool handlesPort(const uint16_t port) const {
        if (!enabled() || port < IoBase || port > IoBase + 14) {
            return false;
        }
        const auto offset = port - IoBase;
        return offset == 1 || (offset & 1) == 0;
    }
    uint8_t readIO(uint16_t port);
    void writeIO(uint16_t port, uint8_t value);
    static uint8_t romByte(uint32_t offset);

private:
    std::array<AtaDevice, 2> drives_{};
    unsigned selected_ = 0;
    uint8_t drive_head_ = 0xa0;
};

} // namespace xtce
