// SPDX-License-Identifier: MIT
// Copyright (C) 2026-2027 Daniel Balsom
#include "TemporaryFilePath.h"
#include "Log.h"
#include <chrono>
#include <string>

namespace fs = std::filesystem;

namespace xtce {

TemporaryFilePath::TemporaryFilePath(const fs::path& destination) {
    const auto base = fs::absolute(destination);
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    constexpr unsigned maxAttempts = 64;

    for (unsigned attempt = 0; attempt < maxAttempts; ++attempt) {
        directory_ = base;
        directory_ += ".tmp";
        if (attempt > 0) {
            directory_ += "-" + std::to_string(stamp) + "-" + std::to_string(attempt);
        }
        path_ = directory_ / "data";

        std::error_code ec;
        if (fs::create_directory(directory_, ec)) {
            return;
        }
        if (ec && ec != std::errc::file_exists) {
            throw fs::filesystem_error("cannot reserve temporary directory", directory_, ec);
        }
    }

    throw fs::filesystem_error("temporary filenames exhausted", base, std::make_error_code(std::errc::file_exists));
}

TemporaryFilePath::~TemporaryFilePath() {
    std::error_code ec;
    fs::remove(path_, ec);
    fs::remove(directory_, ec);
    if (ec) {
        try {
            log::warn() << "Cannot clean up temporary directory " << directory_ << ": " << ec.message() << '\n';
        } catch (...) {
            // Logging a cleanup failure must also be safe during stack unwinding.
        }
    }
}

} // namespace xtce
