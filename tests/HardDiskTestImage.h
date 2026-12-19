// SPDX-License-Identifier: MIT
#pragma once

#include "../src/core/HardDisk.h"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <vector>
#include <cstdio>
#include <cstdlib>

inline void diskRequire(bool value, const char* message) {
    if (!value) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct TestVhd {
    std::filesystem::path path;
    static constexpr uint32_t Sectors = 16 * 4 * 17;

    // Make a test VHD
    TestVhd() {
        path = std::filesystem::temp_directory_path() /
            ("xtce-vhd-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".vhd");
        std::vector<uint8_t> bytes(Sectors * 512 + 512);

        for (uint32_t i = 0; i < Sectors * 512; ++i) {
            bytes[i] = uint8_t((i / 512) ^ i);
        }

        auto* f = bytes.data() + Sectors * 512;
        std::copy_n("conectix", 8, f);

        auto be = [&](unsigned offset, unsigned count, uint64_t v) {
            while (count) { f[offset + --count] = uint8_t(v); v >>= 8; }
        };

        be(8, 4, 2); be(12, 4, 0x10000); be(16, 8, UINT64_MAX);
        be(40, 8, Sectors * 512); be(48, 8, Sectors * 512);
        be(56, 2, 16); f[58] = 4; f[59] = 17; be(60, 4, 2);
        uint32_t sum = 0;

        for (unsigned i = 0; i < 512; ++i) {
            sum += f[i];
        }

        be(64, 4, ~sum);

        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());

        diskRequire(bool(out), "create temporary VHD");
    }

    void readOnly(bool value) {
        using P = std::filesystem::perms;
        std::filesystem::permissions(path, P::owner_write | P::group_write | P::others_write,
            value ? std::filesystem::perm_options::remove : std::filesystem::perm_options::add);
    }

    ~TestVhd() { std::error_code ec; std::filesystem::permissions(path, std::filesystem::perms::owner_write,
        std::filesystem::perm_options::add, ec); std::filesystem::remove(path, ec); }
};
