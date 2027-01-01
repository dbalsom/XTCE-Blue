// SPDX-License-Identifier: MIT
// Copyright (C) 2026-2027 Daniel Balsom
#include "../src/gui/FloppyDrop.h"
#include "../src/core/Fdc.h"
#include <imgui/imgui.h>
#include <imgui/backends/imgui_impl_sdlrenderer3.h>
#include <stdexcept>

static void check(bool ok, const char* message) {
    if (!ok) { throw std::runtime_error(message); }
}

int main(int argc, char** argv) {
    // Exercise real ImGui hit testing and the embedded PNGs without a window.
    check(SDL_Init(0), SDL_GetError());
    auto* surface = SDL_CreateSurface(640, 400, SDL_PIXELFORMAT_RGBA32);
    check(surface, SDL_GetError());
    auto* renderer = SDL_CreateSoftwareRenderer(surface);
    check(renderer, SDL_GetError());
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().DisplaySize = {640, 400};
    check(ImGui_ImplSDLRenderer3_Init(renderer), "SDL renderer backend");

    FDC fdc;
    check(fdc.loadDisk(1, std::vector<uint8_t>(1440 * 1024)), "load a 3.5-inch image in Auto drive B");
    FloppyDrop drop;
    drop.init(renderer);
    std::string error;

    const auto frame = [&]() {
        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui::NewFrame();
        error.clear();
        auto result = drop.draw(fdc, error);
        ImGui::Render();
        SDL_SetRenderDrawColor(renderer, 20, 30, 50, 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);
        return result;
    };

    const auto send = [&](SDL_EventType type, float x = 0, const char* path = nullptr) {
        SDL_DropEvent event{};
        event.type = type;
        event.x = x;
        event.y = 200;
        event.data = path;
        drop.handle(event);
    };

    const auto file = [&]() { send(SDL_EVENT_DROP_FILE, 0, "disk.img"); };

    frame();
    send(SDL_EVENT_DROP_BEGIN);
    send(SDL_EVENT_DROP_POSITION, 243);
    frame();
    send(SDL_EVENT_DROP_POSITION, 397);
    frame();

    if (argc == 2) {
        check(SDL_SavePNG(surface, argv[1]), "save preview");
    }

    file();
    check(!frame(), "wait for the end of the file batch");

    send(SDL_EVENT_DROP_COMPLETE);
    auto result = frame();

    check(result && result->drive == 1 && result->path == "disk.img", "last hovered drive receives the drop");
    check(!frame(), "mount only once");

    send(SDL_EVENT_DROP_BEGIN);
    send(SDL_EVENT_DROP_POSITION, 243);
    file();
    send(SDL_EVENT_DROP_COMPLETE);
    result = frame();
    check(result && result->drive == 0, "one-frame drop selects A");

    send(SDL_EVENT_DROP_BEGIN);
    send(SDL_EVENT_DROP_POSITION, 243);
    frame();
    send(SDL_EVENT_DROP_COMPLETE);
    check(!frame() && error.empty(), "drag leave cancels without an error");

    send(SDL_EVENT_DROP_BEGIN);
    send(SDL_EVENT_DROP_POSITION, 320);
    file();
    send(SDL_EVENT_DROP_COMPLETE);
    check(!frame() && !error.empty(), "gap between targets rejects the drop");

    send(SDL_EVENT_DROP_BEGIN);
    send(SDL_EVENT_DROP_POSITION, 397);
    file();
    file();
    send(SDL_EVENT_DROP_COMPLETE);
    check(!frame() && !error.empty(), "reject a multi-file drop as a unit");

    // Some SDL backends only report a file and never send DROP_POSITION.
    send(SDL_EVENT_DROP_BEGIN);
    file();
    send(SDL_EVENT_DROP_COMPLETE);
    check(!frame() && error.empty(), "wait for a click when there is no drag position");

    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(243, 200);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);

    result = frame();
    check(result && result->drive == 0, "a click chooses the unpositioned file's destination");

    send(SDL_EVENT_DROP_BEGIN);
    file();
    send(SDL_EVENT_DROP_COMPLETE);
    frame();
    io.AddKeyEvent(ImGuiKey_Escape, true);
    check(!frame() && error.empty(), "Escape cancels the drive chooser");
    io.AddKeyEvent(ImGuiKey_Escape, false);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    check(!frame(), "clicking after Escape cannot mount the cancelled image");

    fdc = FDC({FloppyDriveType::None, FloppyDriveType::K720});
    send(SDL_EVENT_DROP_BEGIN);
    send(SDL_EVENT_DROP_POSITION, 320);
    file();
    send(SDL_EVENT_DROP_COMPLETE);
    result = frame();
    check(result && result->drive == 1, "a lone B target stays B when centered");

    fdc = FDC({FloppyDriveType::None, FloppyDriveType::None});
    send(SDL_EVENT_DROP_BEGIN);
    file();
    send(SDL_EVENT_DROP_COMPLETE);
    check(!frame() && !error.empty(), "disabled drives cannot receive a file");

    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui::DestroyContext();

    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
    SDL_Quit();
}
