// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Daniel Balsom
#include "Bus.h"
#include "bios.h"
#include <algorithm>
#include <format>
#include <fstream>
#include <stdexcept>

namespace {
std::string pathLabel(const std::filesystem::path& path) {
    const auto name = path.u8string();
    return {name.begin(), name.end()};
}

std::vector<uint8_t> readImage(const std::filesystem::path& path, size_t max_bytes) {
    std::ifstream image(path, std::ios::binary | std::ios::ate);
    if (!image) {
        throw std::runtime_error("cannot open image: " + pathLabel(path));
    }
    const std::streamoff length = image.tellg();
    if (length <= 0 || static_cast<uintmax_t>(length) > max_bytes) {
        throw std::runtime_error(std::format("{}: invalid image length ({} bytes)", pathLabel(path), length));
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(length));
    image.seekg(0);
    if (!image.read(reinterpret_cast<char*>(bytes.data()), length)) {
        throw std::runtime_error("cannot read image: " + pathLabel(path));
    }
    return bytes;
}

std::vector<uint8_t> readBios(const MachineConfig& config) {
    if (!config.bios.empty()) {
        return readImage(config.bios, 65536);
    }
    if (config.bios_even.empty()) {
        return {std::begin(U18), std::end(U18)};
    }
    const auto even = readImage(config.bios_even, 32768);
    const auto odd = readImage(config.bios_odd, 32768);
    if (even.size() != odd.size() || (config.bios_address.value_or(0) & 1)) {
        throw std::runtime_error("split BIOS requires equal chip sizes and an even address");
    }
    std::vector<uint8_t> image(even.size() * 2);
    for (size_t i = 0; i < even.size(); ++i) {
        image[2 * i] = even[i];
        image[2 * i + 1] = odd[i];
    }
    return image;
}
} // namespace

Bus::Bus(const MachineConfig& config) : fdc_(config.floppy_types) {
    pit_.setGate(0, true);
    pit_.setGate(1, true);
    pit_.setGate(2, true);
    configureMemory(config);
    fdc_.attachDMAC(&dmac_);
    fdc_.attachPIC(&pic_);
    for (uint8_t i = 0; i < config.floppy.size(); ++i) {
        if (!config.floppy[i].empty()) {
            mountFloppy(i, config.floppy[i]);
        }
    }
    for (unsigned i = 0; i < config.device_vhd.size(); ++i) {
        const auto& path = config.device_vhd[i];
        std::string error;
        if (!path.empty() && !xtide_.mount(i, path, error)) {
            throw std::runtime_error("Cannot mount hard disk '" + pathLabel(path) + "': " + error);
        }
    }

    // XT SW1 reports the number of drives and up to four 64 KiB motherboard banks.
    const unsigned drives = std::count_if(config.floppy_types.begin(), config.floppy_types.end(),
        [](auto type) { return type != FloppyDriveType::None; });
    const auto banks = std::clamp(config.conventional_kib / 64u, 1u, 4u);
    dip_switch1_ = uint8_t(0x20 | ((banks - 1) << 2) | (drives ? 1 | ((drives - 1) << 6) : 0));

    if (!config.nvram.empty()) {
        rtc_ = std::make_unique<RTC>();
        rtc_->attachBackingFile(config.nvram);
        rtc_->configureEquipment({fdc_.installedType(0), fdc_.installedType(1)}, config.conventional_kib);
    }
}

void Bus::mountFloppy(uint8_t drive, const std::filesystem::path& path) {
    const auto type = fdc_.driveType(drive);
    if (type == FloppyDriveType::None) {
        throw std::runtime_error(std::format("Floppy drive {}: is disabled", char('A' + drive)));
    }
    auto image = readImage(path, 1440 * 1024);
    const auto size = image.size();
    if (!fdc_.loadDisk(drive, std::move(image), true)) {
        throw std::runtime_error(std::format("{} ({} bytes) is not a supported raw image for drive {}: ({})",
                                             pathLabel(path), size, char('A' + drive), floppyDriveLabel(type)));
    }
}

void Bus::configureMemory(const MachineConfig& config) {
    if (config.conventional_kib > MachineConfig::kMaxConventionalKiB) {
        throw std::invalid_argument("conventional RAM cannot extend into CGA memory");
    }
    ram_.resize(config.conventional_kib * 1024);
    const auto bios = readBios(config);
    if (bios.size() < 16) {
        throw std::runtime_error("BIOS must contain at least 16 bytes including the reset vector");
    }
    bios_size_ = static_cast<uint32_t>(bios.size());
    const auto reset_base = kAddressSpace - bios_size_;
    const auto base = config.bios_address.value_or(reset_base);
    rom_base_ = std::min(base, reset_base);
    for (const auto& rom : config.roms) {
        rom_base_ = std::min(rom_base_, rom.address);
    }
    // Keep byte-granular presence separate from the data (FFh is a valid ROM byte).
    rom_.assign(kAddressSpace - rom_base_, {});
    mapRom(base, bios, RomKind::Bios);
    if (base != reset_base) {
        mapRom(reset_base, bios, RomKind::Bios);
    }
    for (const auto& rom : config.roms) {
        if (!rom.path.empty()) {
            mapRom(rom.address, readImage(rom.path, kAddressSpace), RomKind::Option);
        }
        else {
            // A chip starts at the first physical address of its parity at or above the base.
            if (!rom.even.empty()) {
                mapRom(rom.address + (rom.address & 1), readImage(rom.even, kAddressSpace / 2), RomKind::Chip, 2);
            }
            if (!rom.odd.empty()) {
                mapRom(rom.address | 1, readImage(rom.odd, kAddressSpace / 2), RomKind::Chip, 2);
            }
        }
    }

    // A replacement at C8000h takes the whole embedded XUB off the bus.
    using Ide = xtce::XtIdeController;
    embedded_xub_ = romKind(Ide::RomBase) == RomKind::Empty && romKind(Ide::RomBase + 1) == RomKind::Empty;
    if (embedded_xub_ && (!config.device_vhd[0].empty() || !config.device_vhd[1].empty())) {
        for (auto address = Ide::RomBase; address < Ide::RomBase + Ide::RomSize; ++address) {
            if (romKind(address) != RomKind::Empty) {
                throw std::runtime_error(std::format("ROM at {:#07x} overlaps the embedded XTIDE ROM", address));
            }
        }
    }
}

void Bus::mapRom(uint32_t base, std::span<const uint8_t> image, RomKind kind, unsigned stride) {
    if (base < rom_base_ || base >= kAddressSpace || image.size() > 1 + (kAddressSpace - 1 - base) / stride) {
        throw std::runtime_error(std::format("invalid 20-bit ROM range at {:#07x}", base));
    }
    auto address = base;
    for (const auto data : image) {
        if (address < ram_.size() || (address >= CGA_ADDRESS && address < CGA_ADDRESS + CGA_APERTURE_SIZE)) {
            throw std::runtime_error(std::format("ROM at {:#07x} overlaps RAM or CGA memory", address));
        }
        auto& slot = rom_[address - rom_base_];
        if (slot.kind != RomKind::Empty) {
            throw std::runtime_error(std::format("ROM at {:#07x} overlaps {}",
                                                 address, slot.kind == RomKind::Bios ? "the BIOS" : "ROM"));
        }
        slot = {data, kind};
        address += stride;
    }
}
