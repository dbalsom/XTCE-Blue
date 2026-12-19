// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Daniel Balsom
#include "HardDisk.h"
#include <cerrno>
#include <cstring>

namespace xtce {
namespace {
bool seek(std::FILE* const f, const int64_t offset, const int origin = SEEK_SET) {
// TODO: Rewrite all this with some portable API
#ifdef _WIN32
    return _fseeki64(f, offset, origin) == 0;
#else
    return fseeko(f, static_cast<off_t>(offset), origin) == 0;
#endif
}
int64_t tell(std::FILE* const f) {
#ifdef _WIN32
    return _ftelli64(f);
#else
    return ftello(f);
#endif
}
std::FILE* openFile(const std::filesystem::path& p, const bool read_only) {
#ifdef _WIN32
    return _wfopen(p.c_str(), read_only ? L"rb" : L"r+b");
#else
    return std::fopen(p.c_str(), read_only ? "rb" : "r+b");
#endif
}
uint64_t bigEndian(const uint8_t* p, unsigned count) {
    uint64_t value = 0;
    while (count--) { value = (value << 8) | *p++; }
    return value;
}
}

std::unique_ptr<VhdImage> VhdImage::open(const std::filesystem::path& path, std::string& error) {
    error.clear();
    auto disk = std::unique_ptr<VhdImage>(new VhdImage);
    std::error_code ec;

    const auto status = std::filesystem::status(path, ec);
    if (ec || !std::filesystem::is_regular_file(status)) {
        error = ec ? ec.message() : "Not a regular file.";
        return {};
    }

    // On Windows, filesystem::status reflects FILE_ATTRIBUTE_READONLY in the
    // write permission bits. Also honor POSIX mode bits when running as root(?)
    // please don't do that though.
    using P = std::filesystem::perms;
    disk->read_only_ = (status.permissions() & (P::owner_write | P::group_write | P::others_write)) == P::none;
    disk->file_ = openFile(path, disk->read_only_);

    if (!disk->file_ && !disk->read_only_ && (errno == EACCES || errno == EPERM)) {
        disk->read_only_ = true; // ACLs may deny writes even when mode bits allow them.
        disk->file_ = openFile(path, true);
    }
    if (!disk->file_) {
        error = std::strerror(errno);
        return {};
    }

    // No deferred stdio read cache: truncation/I/O failures must reach the guest.
    std::setvbuf(disk->file_, nullptr, _IONBF, 0);
    if (!seek(disk->file_, 0, SEEK_END)) {
        error = "Cannot seek in VHD."; return {};
    }

    const auto length = tell(disk->file_);
    if (length < 1024 || (length - 512) % 512 != 0 || !seek(disk->file_, -512, SEEK_END)) {
        error = "Invalid fixed VHD length.";
        return {};
    }

    std::array<uint8_t, 512> footer{};
    if (std::fread(footer.data(), 1, footer.size(), disk->file_) != footer.size()) {
        error = "Cannot read VHD footer.";
        return {};
    }

    const auto be = [&](const unsigned offset, const unsigned size) { return bigEndian(footer.data() + offset, size); };
    uint32_t checksum = 0;

    for (unsigned i = 0; i < footer.size(); ++i) {
        if (i < 64 || i >= 68) { checksum += footer[i]; }
    }

    if (std::memcmp(footer.data(), "conectix", 8) || !(be(8, 4) & 2) || be(12, 4) != 0x10000 ||
        be(16, 8) != UINT64_MAX || be(60, 4) != 2 || be(64, 4) != static_cast<uint32_t>(~checksum)) {
        error = "Invalid VHD footer/checksum or unsupported type (only fixed VHD is supported).";
        return {};
    }

    const auto bytes = be(48, 8);
    if (bytes != static_cast<uint64_t>(length - 512) || bytes / 512 > (static_cast<uint64_t>(1) << 28)) {
        error = "VHD capacity does not match its payload or exceeds LBA28.";
        return {};
    }

    disk->sectors_ = static_cast<uint32_t>(bytes / 512);
    disk->geometry_ = {static_cast<uint16_t>(be(56, 2)), footer[58], footer[59]};

    const auto g = disk->geometry_;
    if (!g.cylinders || !g.heads || g.heads > 16 || !g.sectors ||
        static_cast<uint64_t>(g.cylinders) * g.heads * g.sectors > disk->sectors_) {
        error = "Invalid ATA geometry in VHD footer.";
        return {};
    }

    return disk;
}

VhdImage::~VhdImage() { if (file_) { std::fclose(file_); } }
DiskError VhdImage::readSector(const uint32_t lba, const std::span<uint8_t, 512> data) {
    if (lba >= sectors_) {
        return DiskError::Address;
    }

    std::clearerr(file_);

    if (!seek(file_, static_cast<uint64_t>(lba) * 512) || std::fread(data.data(), 1, 512, file_) != 512) {
        return DiskError::Io;
    }
    return DiskError::None;
}
DiskError VhdImage::writeSector(const uint32_t lba, const std::span<const uint8_t, 512> data) {
    if (read_only_) {
        return DiskError::ReadOnly;
    }
    if (lba >= sectors_) {
        return DiskError::Address;
    }

    std::clearerr(file_);

    if (!seek(file_, static_cast<uint64_t>(lba) * 512) || std::fwrite(data.data(), 1, 512, file_) != 512 ||
        std::fflush(file_) != 0) {
        return DiskError::Io;
    }

    return DiskError::None;
}
}
