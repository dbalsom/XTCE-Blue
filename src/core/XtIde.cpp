// SPDX-License-Identifier: MIT
// Copyright (C) 2022-2026 Daniel Balsom
#include "XtIde.h"
#include "XubRom.inc"

namespace xtce
{

static_assert(sizeof(XubRom) == XtIdeController::RomSize);

bool XtIdeController::mount(const unsigned drive, const std::filesystem::path& path, std::string& error) {
    if (drive >= drives_.size()) {
        error = "Invalid XTIDE drive number.";
        return false;
    }

    auto disk = VhdImage::open(path, error);
    if (!disk) {
        return false;
    }

    drives_[drive].mount(std::move(disk));

    return true;
}

uint8_t XtIdeController::readIO(const uint16_t port) {
    if (!handlesPort(port)) {
        return 0xff;
    }

    const auto offset = port - IoBase;
    if (offset <= 1) {
        return drives_[selected_].readData();
    }

    // XTIDE rev 2 swaps ATA address bits A0 and A3.
    const unsigned reg = (offset & 6) | ((offset >> 3) & 1);
    return reg == 6 && !drives_[selected_].present() ? drive_head_ : drives_[selected_].readRegister(reg);
}

void XtIdeController::writeIO(const uint16_t port, const uint8_t value) {
    if (!handlesPort(port)) {
        return;
    }

    const auto offset = port - IoBase;
    if (offset <= 1) {
        drives_[selected_].writeData(value, offset == 1);
        return;
    }

    const unsigned reg = (offset & 6) | ((offset >> 3) & 1);
    if (reg == 6) {
        selected_ = (value >> 4) & 1;
        drive_head_ = value | 0xa0;
    }

    drives_[selected_].writeRegister(reg, value);
}

uint8_t XtIdeController::romByte(const uint32_t offset) {
    return offset < sizeof(XubRom) ? XubRom[offset] : 0xff;
}

} // namespace xtce
