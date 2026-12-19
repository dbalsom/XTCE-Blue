// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Daniel Balsom
// Fixed VHD handling adapted from MartyPC's vhd.rs.
#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <span>
#include <string>

namespace xtce {
struct DiskGeometry {
    uint16_t cylinders = 0;
    uint8_t heads = 0, sectors = 0;
};
enum class DiskError { None, Address, ReadOnly, Io };

// Sector storage is separate from the ATA task file and bus adapter.
class HardDisk {
public:
    virtual ~HardDisk() = default;
    virtual DiskGeometry geometry() const = 0;
    virtual uint32_t sectorCount() const = 0;
    virtual bool readOnly() const = 0;
    virtual DiskError readSector(uint32_t lba, std::span<uint8_t, 512> data) = 0;
    virtual DiskError writeSector(uint32_t lba, std::span<const uint8_t, 512> data) = 0;
};

class VhdImage final : public HardDisk {
public:
    static std::unique_ptr<VhdImage> open(const std::filesystem::path& path, std::string& error);
    ~VhdImage() override;
    VhdImage(const VhdImage&) = delete;
    VhdImage& operator=(const VhdImage&) = delete;
    DiskGeometry geometry() const override { return geometry_; }
    uint32_t sectorCount() const override { return sectors_; }
    bool readOnly() const override { return read_only_; }
    DiskError readSector(uint32_t lba, std::span<uint8_t, 512> data) override;
    DiskError writeSector(uint32_t lba, std::span<const uint8_t, 512> data) override;
private:
    VhdImage() = default;
    std::FILE* file_ = nullptr;
    DiskGeometry geometry_{};
    uint32_t sectors_ = 0;
    bool read_only_ = false;
};
}
