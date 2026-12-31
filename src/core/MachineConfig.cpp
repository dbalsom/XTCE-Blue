// SPDX-License-Identifier: MIT
// Copyright (C) 2026-2027 Daniel Balsom
#include "MachineConfig.h"
#include "../third_party/tomlplusplus/toml.hpp"
#include <algorithm>
#include <format>
#include <fstream>
#include <initializer_list>
#include <stdexcept>

namespace fs = std::filesystem;

namespace {

const toml::table& asTable(const toml::node& node, std::string_view section,
                           const std::initializer_list<std::string_view> allowed) {

    const auto* table = node.as_table();

    if (!table) { throw std::runtime_error(std::format("{} must be a table", section)); }

    for (const auto& [key, value] : *table) {
        if (std::find(allowed.begin(), allowed.end(), key.str()) == allowed.end()) {
            throw std::runtime_error(std::format("unknown key '{}' in {}", key.str(), section));
        }
    }

    return *table;
}

fs::path readPath(const toml::table& table, std::string_view key, const fs::path& directory) {
    const auto* node = table.get(key);
    if (!node) { return {}; }
    const auto* value = node->as_string();

    if (!value || value->get().empty() || value->get().find('\0') != std::string::npos) {
        throw std::runtime_error(std::format("{} must be a nonempty file path", key));
    }

    return (directory / pathFromUtf8(value->get())).lexically_normal();
}

std::optional<uint32_t> readAddress(const toml::table& table) {
    const auto* node = table.get("address");
    if (!node) { return std::nullopt; }
    const auto* address = node->as_integer();

    if (!address || address->get() < 0 || address->get() > 0xfffff) {
        throw std::runtime_error("address must be an integer in the range 0x00000..0xFFFFF");
    }

    return static_cast<uint32_t>(address->get());
}

MachineConfig readConfig(const fs::path& file) {
    std::ifstream input(file, std::ios::binary);
    if (!input) { throw std::runtime_error("cannot open configuration file"); }
    const auto root = toml::parse(input);
    asTable(root, "configuration", {"bios", "rom", "storage", "memory"});

    MachineConfig config;
    const auto directory = file.parent_path();

    if (const auto* node = root.get("memory")) {
        const auto& table = asTable(*node, "memory", {"conventional_kib"});
        if (const auto* size = table.get("conventional_kib")) {
            const auto* value = size->as_integer();
            if (!value || value->get() < 0 || value->get() > MachineConfig::kMaxConventionalKiB) {
                throw std::runtime_error(std::format("memory.conventional_kib must be an integer from 0 to {}",
                                                     MachineConfig::kMaxConventionalKiB));
            }
            config.conventional_kib = static_cast<uint32_t>(value->get());
        }
    }

    if (const auto* node = root.get("bios")) {
        const auto& table = asTable(*node, "bios", {"path", "even", "odd", "address"});
        config.bios = readPath(table, "path", directory);
        config.bios_even = readPath(table, "even", directory);
        config.bios_odd = readPath(table, "odd", directory);

        if (config.bios_even.empty() != config.bios_odd.empty()) {
            throw std::runtime_error("split BIOS requires both bios.even and bios.odd");
        }

        if (!config.bios.empty() && !config.bios_even.empty()) {
            throw std::runtime_error("choose either bios.path or the bios.even and bios.odd pair");
        }
        config.bios_address = readAddress(table);
    }

    if (const auto* node = root.get("rom")) {
        const auto* list = node->as_array();
        if (!list) {
            throw std::runtime_error("use [[rom]] for each ROM mapping");
        }

        for (const auto& item : *list) {
            const auto& table = asTable(item, "rom", {"path", "address", "even", "odd"});
            const auto address = readAddress(table);
            auto path = readPath(table, "path", directory);
            auto even = readPath(table, "even", directory);
            auto odd = readPath(table, "odd", directory);

            if (!address) {
                throw std::runtime_error("each [[rom]] requires an address");
            }

            if (path.empty() && even.empty() && odd.empty()) {
                throw std::runtime_error("each [[rom]] requires a path, even chip, or odd chip");
            }

            if (!path.empty() && (!even.empty() || !odd.empty())) {
                throw std::runtime_error("choose either rom.path or individual rom.even and rom.odd chips");
            }
            config.roms.push_back({std::move(path), *address, std::move(even), std::move(odd)});
        }
    }

    if (const auto* node = root.get("storage")) {
        const auto& table = asTable(*node, "storage", {"floppy0", "floppy1", "floppy0_type", "floppy1_type",
                                                      "nvram", "device0_vhd", "device1_vhd"});
        for (size_t i = 0; i < config.floppy.size(); ++i) {
            const auto key = std::format("floppy{}", i);
            config.floppy[i] = readPath(table, key, directory);
            if (const auto* type = table.get(key + "_type")) {
                const auto name = type->value<std::string_view>();
                if (name == "360k") { config.floppy_types[i] = FloppyDriveType::K360; }
                else if (name == "1.2m") { config.floppy_types[i] = FloppyDriveType::M1200; }
                else if (name == "720k") { config.floppy_types[i] = FloppyDriveType::K720; }
                else if (name == "1.44m") { config.floppy_types[i] = FloppyDriveType::M1440; }
                else if (name == "none") { config.floppy_types[i] = FloppyDriveType::None; }
                else {
                    throw std::runtime_error(std::format(
                        "storage.{}_type must be '360k', '1.2m', '720k', '1.44m' or 'none'", key));
                }
            }
        }
        config.nvram = readPath(table, "nvram", directory);
        config.device_vhd[0] = readPath(table, "device0_vhd", directory);
        config.device_vhd[1] = readPath(table, "device1_vhd", directory);
    }

    return config;
}
} // namespace

MachineConfig loadMachineConfig(const fs::path& file, const fs::path& app_directory) {
    auto path = file;
    if (path.empty()) {
        for (const char* name : {"xtce.toml", "xtce.default.toml"}) {
            if (fs::exists(name)) { path = name; break; }
            if (!app_directory.empty() && fs::exists(app_directory / name)) {
                path = app_directory / name;
                break;
            }
        }
        if (path.empty()) { return {}; }
    }

    path = fs::absolute(path);
    const auto name = path.u8string();
    const std::string label(name.begin(), name.end());

    try {
        return readConfig(path);
    } catch (const toml::parse_error& error) {
        const auto pos = error.source().begin;
        throw std::runtime_error(std::format("{}:{}:{}: {}", label, pos.line, pos.column, error.description()));
    } catch (const std::runtime_error& error) {
        throw std::runtime_error(label + ": " + error.what());
    }
}
