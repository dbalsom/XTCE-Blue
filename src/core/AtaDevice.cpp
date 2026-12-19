// SPDX-License-Identifier: MIT
// Copyright (C) 2022-2026 Daniel Balsom
#include "AtaDevice.h"
#include <algorithm>
#include <string_view>

namespace xtce
{

void AtaDevice::reset() {
    task_ = {};
    task_[1] = 1; // ATA diagnostic signature
    task_[2] = task_[3] = 1;
    task_[6] = 0xa0;
    task_[7] = present() ? Busy : 0;
    geometry_ = disk_ ? disk_->geometry() : DiskGeometry{};
    reset_clocks_ = present() ? ResetClocks : 0;
    transfer_ = Transfer::Idle;
    command_pending_ = service_pending_ = false;
    command_ = features_ = multiple_ = write_mask_ = 0;
    remaining_ = offset_ = 0;
}

uint8_t AtaDevice::readRegister(const unsigned reg) {
    if (!present()) {
        return 0;
    }
    return reg == 0 ? readData() : task_[reg & 7];
}

void AtaDevice::writeRegister(const unsigned reg, const uint8_t value) {
    if (reg == 6) {
        task_[6] = value | 0xa0;
        return;
    }

    if (!present() || (task_[7] & Busy)) {
        return;
    }

    if (reg == 0) {
        writeData(value, false);
    }
    else if (reg == 1) {
        features_ = value;
    }
    else if (reg == 7) {
        command_ = value;
        command_pending_ = true;
        service_pending_ = false;
        transfer_ = Transfer::Idle;
        remaining_ = offset_ = write_mask_ = 0;
        task_[1] = 0;
        task_[7] = Busy;
    }
    else if (!(task_[7] & Drq)) {
        task_[reg & 7] = value;
    }
}

void AtaDevice::fail(const uint8_t error) {
    task_[1] = error;
    task_[7] = Ready | Err;
    transfer_ = Transfer::Idle;
    command_pending_ = service_pending_ = false;
    write_mask_ = 0;
}

void AtaDevice::fail(const DiskError error) {
    fail(static_cast<uint8_t>(error == DiskError::Address ? 0x10 : error == DiskError::ReadOnly ? 0x04 : 0x40));
}

bool AtaDevice::address() {
    lba_mode_ = (task_[6] & 0x40) != 0;
    if (lba_mode_) {
        lba_ = task_[3] | (static_cast<uint32_t>(task_[4]) << 8) | (static_cast<uint32_t>(task_[5]) << 16) |
            (static_cast<uint32_t>(task_[6] & 15) << 24);
    }
    else {
        const auto c = static_cast<uint16_t>(task_[4] | (static_cast<uint16_t>(task_[5]) << 8));
        const auto h = task_[6] & 15;
        const auto s = task_[3];
        if (c >= geometry_.cylinders || h >= geometry_.heads || !s || s > geometry_.sectors) {
            fail(static_cast<uint8_t>(0x10));
            return false;
        }
        lba_ = (static_cast<uint32_t>(c) * geometry_.heads + h) * geometry_.sectors + s - 1;
    }

    if (lba_ >= disk_->sectorCount()) {
        fail(static_cast<uint8_t>(0x10));
        return false;
    }

    return true;
}

void AtaDevice::advance() {
    --remaining_;
    task_[2] = static_cast<uint8_t>(remaining_);
    ++lba_;

    if (lba_mode_) {
        task_[3] = static_cast<uint8_t>(lba_);
        task_[4] = static_cast<uint8_t>(lba_ >> 8);
        task_[5] = static_cast<uint8_t>(lba_ >> 16);
        task_[6] = (task_[6] & 0xf0) | static_cast<uint8_t>((lba_ >> 24) & 15);
    }
    else {
        const auto track = lba_ / geometry_.sectors;
        const auto cylinder = track / geometry_.heads;
        task_[3] = static_cast<uint8_t>(lba_ % geometry_.sectors + 1);
        task_[4] = static_cast<uint8_t>(cylinder);
        task_[5] = static_cast<uint8_t>(cylinder >> 8);
        task_[6] = (task_[6] & 0xf0) | static_cast<uint8_t>(track % geometry_.heads);
    }
}

void AtaDevice::identify() {
    buffer_.fill(0);
    const auto word = [&](const unsigned index, const uint16_t value)
    {
        buffer_[index * 2] = static_cast<uint8_t>(value);
        buffer_[index * 2 + 1] = static_cast<uint8_t>(value >> 8);
    };

    // ATA text strings have a bizarre layout
    const auto text = [&](const unsigned index, const unsigned length, const std::string_view value)
    {
        for (unsigned i = 0; i < length; ++i) {
            buffer_[index * 2 + (i ^ 1)] = i < value.size() ? static_cast<uint8_t>(value[i]) : ' ';
        }
    };

    const auto physical = disk_->geometry();
    word(0, 0x0040);
    word(1, physical.cylinders);
    word(3, physical.heads);
    word(6, physical.sectors);
    word(4, static_cast<uint16_t>(physical.sectors * 512));
    word(5, 512);
    text(10, 20, "XTCE0000000000000001");
    text(23, 8, "1.0");
    text(27, 40, "XTCE-Blue ATA Hard Disk");
    word(47, 0x8001); // one sector per multiple-mode block
    word(49, 0x0200); // LBA, no DMA
    word(53, 1);
    word(54, geometry_.cylinders);
    word(55, geometry_.heads);
    word(56, geometry_.sectors);

    const auto capacity = static_cast<uint32_t>(geometry_.cylinders) * geometry_.heads * geometry_.sectors;

    word(57, static_cast<uint16_t>(capacity));
    word(58, static_cast<uint16_t>(capacity >> 16));
    word(59, static_cast<uint16_t>(0x100 | multiple_));
    word(60, static_cast<uint16_t>(disk_->sectorCount()));
    word(61, static_cast<uint16_t>(disk_->sectorCount() >> 16));

    transfer_ = Transfer::Identify;
    offset_ = 0;
    task_[7] = Ready | Drq;
}

void AtaDevice::execute() {
    if (command_ == 0xec) {
        identify();
        return;
    }

    if (command_ == 0xc6) {
        if (task_[2] > 1) {
            fail(static_cast<uint8_t>(4));
            return;
        }
        multiple_ = task_[2];
        task_[7] = Ready;
        return;
    }

    if (command_ == 0x91) {
        if (!task_[2]) {
            fail(static_cast<uint8_t>(4));
            return;
        }
        const uint8_t heads = (task_[6] & 15) + 1;
        const auto cylinders = disk_->sectorCount() / (static_cast<uint32_t>(heads) * task_[2]);
        if (!cylinders) {
            fail(static_cast<uint8_t>(4));
            return;
        }
        geometry_ = {static_cast<uint16_t>(std::min(cylinders, static_cast<uint32_t>(65535))), heads, task_[2]};
        task_[7] = Ready;
        return;
    }

    if ((command_ & 0xf0) == 0x10) {
        task_[4] = task_[5] = 0;
        task_[7] = Ready;
        return;
    }

    if ((command_ & 0xf0) == 0x70) {
        if (address()) {
            task_[7] = Ready;
        }
        return;
    }

    switch (command_) {
        case 0x20:
        case 0x21:
            transfer_ = Transfer::Read;
            break;
        case 0x30:
        case 0x31:
            transfer_ = Transfer::Write;
            break;
        case 0x40:
        case 0x41:
            transfer_ = Transfer::Verify;
            break;
        case 0xc4:
        case 0xc5:
            if (!multiple_) {
                fail(static_cast<uint8_t>(4));
                return;
            }
            transfer_ = command_ == 0xc4 ? Transfer::Read : Transfer::Write;
            break;
        default:
            fail(static_cast<uint8_t>(4));
            return;
    }

    if (!address()) {
        return;
    }

    remaining_ = task_[2] ? task_[2] : 256;
    if (transfer_ == Transfer::Write) {
        if (disk_->readOnly()) {
            fail(DiskError::ReadOnly);
            return;
        }
        offset_ = 0;
        task_[7] = Ready | Drq;
    }
    else {
        service();
    }
}

void AtaDevice::service() {
    if (lba_ >= disk_->sectorCount() ||
        (!lba_mode_ && lba_ >= static_cast<uint32_t>(geometry_.cylinders) * geometry_.heads * geometry_.sectors)) {
        fail(DiskError::Address);
        return;
    }

    const auto result =
        transfer_ == Transfer::Write ? disk_->writeSector(lba_, buffer_) : disk_->readSector(lba_, buffer_);

    if (result != DiskError::None) {
        fail(result);
        return;
    }

    offset_ = 0;
    if (transfer_ == Transfer::Read) {
        task_[7] = Ready | Drq;
        return;
    }
    advance();

    if (!remaining_) {
        transfer_ = Transfer::Idle;
        task_[7] = Ready;
        return;
    }

    if (transfer_ == Transfer::Verify) {
        service_pending_ = true;
    }
    else {
        if (lba_ >= disk_->sectorCount() ||
            (!lba_mode_ && lba_ >= static_cast<uint32_t>(geometry_.cylinders) * geometry_.heads * geometry_.sectors)) {
            fail(DiskError::Address);
            return;
        }
        task_[7] = Ready | Drq;
    }
}

uint8_t AtaDevice::readData() {
    if (!(task_[7] & Drq) || (transfer_ != Transfer::Read && transfer_ != Transfer::Identify)) {
        return 0;
    }

    const auto value = buffer_[offset_++];
    if (offset_ == buffer_.size()) {
        if (transfer_ == Transfer::Identify) {
            transfer_ = Transfer::Idle;
            task_[7] = Ready;
        }
        else {
            advance();
            task_[7] = remaining_ ? Busy : Ready;
            service_pending_ = remaining_ != 0;
            if (!remaining_) {
                transfer_ = Transfer::Idle;
            }
        }
    }

    return value;
}

void AtaDevice::writeData(const uint8_t value, const bool high) {
    if (!(task_[7] & Drq) || transfer_ != Transfer::Write) {
        return;
    }

    if (high) {
        write_hi_ = value;
        write_mask_ |= 2;
    }
    else {
        write_lo_ = value;
        write_mask_ |= 1;
    }

    if (write_mask_ == 3) {
        buffer_[offset_++] = write_lo_;
        buffer_[offset_++] = write_hi_;
        write_mask_ = 0;
        if (offset_ == buffer_.size()) {
            task_[7] = Busy;
            service_pending_ = true;
        }
    }
}

void AtaDevice::tick() {
    // Execute timed reset by draining reset clock counter
    if (reset_clocks_) {
        if (!--reset_clocks_) {
            task_[7] = Ready;
        }
        return;
    }

    // Execute pending commands and service requests
    if (command_pending_) {
        command_pending_ = false;
        execute();
    }
    else if (service_pending_) {
        service_pending_ = false;
        service();
    }
}

} // namespace xtce
