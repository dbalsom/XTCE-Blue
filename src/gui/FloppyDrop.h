// SPDX-License-Identifier: MIT
// Copyright (C) 2026-2027 Daniel Balsom
#pragma once

#include "../core/FloppyConfig.h"
#include <SDL3/SDL.h>
#include <array>
#include <optional>
#include <string>

class FDC;

struct FloppyMount {
    uint8_t drive;
    std::string path;
};

class FloppyDrop {
public:
    void init(SDL_Renderer* renderer);
    void handle(const SDL_DropEvent& event);
    std::optional<FloppyMount> draw(const FDC& fdc, std::string& error);

private:
    // Renderer-owned textures indexed by the installed drive's CMOS type code.
    std::array<SDL_Texture*, static_cast<size_t>(FloppyDriveType::M1440) + 1> icons_{};
    std::optional<SDL_FPoint> position_;
    std::string path_;
    unsigned files_ = 0;
    bool dragging_ = false;
    bool released_ = false;
};
