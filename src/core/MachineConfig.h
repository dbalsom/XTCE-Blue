// SPDX-License-Identifier: MIT
// Copyright (C) 2026-2027 Daniel Balsom
#pragma once
#include "FloppyConfig.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

inline std::filesystem::path pathFromUtf8(std::string_view value) {
    return std::filesystem::path(std::u8string(value.begin(), value.end()));
}

struct RomConfig {
    std::filesystem::path path;
    uint32_t address;
    std::filesystem::path even;
    std::filesystem::path odd;
};

struct MachineConfig {
    // XTCE can populate RAM right up to the CGA aperture at B8000h.
    static constexpr uint32_t kMaxConventionalKiB = 0xb8000 / 1024;
    uint32_t conventional_kib = kMaxConventionalKiB;
    std::filesystem::path bios;
    std::filesystem::path bios_even;
    std::filesystem::path bios_odd;
    std::optional<uint32_t> bios_address;
    std::vector<RomConfig> roms;
    FloppyDriveTypes floppy_types = kDefaultFloppyDrives;
    std::array<std::filesystem::path, 2> floppy;
    std::filesystem::path nvram;
    std::array<std::filesystem::path, 2> device_vhd;
};

// An explicit file is required to exist. Otherwise try xtce.toml in the
// working and application directories, then try xtce.default.toml in the same order.
MachineConfig loadMachineConfig(const std::filesystem::path& file, const std::filesystem::path& app_directory);
