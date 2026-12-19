// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Daniel Balsom
#pragma once
#include "Bus.h"
#include <array>
#include <string>

// Shared startup mounting for the interactive frontend and headless benchmark.
inline bool mountHardDisks(Bus& bus, const std::array<std::string, 2>& filenames, std::string& error) {
    for (unsigned drive = 0; drive < filenames.size(); ++drive) {
        const auto& name = filenames[drive];
        if (name.empty()) {
            continue;
        }

        const std::filesystem::path path(std::u8string(name.begin(), name.end()));
        if (!bus.xtide()->mount(drive, path, error)) {
            error = "Cannot mount hard disk '" + name + "': " + error;
            return false;
        }
    }

    return true;
}
