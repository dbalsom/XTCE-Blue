// SPDX-License-Identifier: MIT
// Copyright (C) 2026-2027 Daniel Balsom
#pragma once

#include <filesystem>

namespace xtce {

// Reserves a filename in a new directory beside the destination. The caller can
// write to path() and rename it over the destination before this object goes out of scope.
class TemporaryFilePath {
public:
    explicit TemporaryFilePath(const std::filesystem::path& destination);
    ~TemporaryFilePath();
    TemporaryFilePath(const TemporaryFilePath&) = delete;
    TemporaryFilePath& operator=(const TemporaryFilePath&) = delete;

    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path directory_;
    std::filesystem::path path_;
};

} // namespace xtce
