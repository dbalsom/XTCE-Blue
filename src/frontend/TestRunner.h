// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Daniel Balsom
#pragma once

#include <string>
#include <string_view>
#include <vector>
#include <filesystem>
#include <algorithm>
#include <charconv>
#include <cctype>
#include <fstream>
#include <iostream>
#include <unordered_map>

#include <zlib.h>

#include "interpreted_808X/Cpu.h"
#include "CpuSelection.h"
#include "generated_808X/Cpu.h"
#include "generated_VX0/Cpu.h"
#include "test_support/SstBus.h"
#include "mooreader.h"

class TestRunner
{
public:
    explicit TestRunner(CpuSelection selection = {}, std::string_view mode = "auto") : selection_(selection) {
        validateMachineCpu(selection);
        if (mode != "auto" && mode != "architecture" && mode != "cycles") {
            throw std::invalid_argument("Test mode must be auto, architecture or cycles");
        }
        cycle_validation_ = mode == "cycles" || (mode == "auto" && cpuFamily(selection.model) == CpuFamily::Intel);
    }

    // Collect .MOO and .MOO.gz files, skipping the instruction-timed interrupt suite.
    void addFiles(const std::filesystem::path& path, int first_opcode = -1, int last_opcode = 255) {
        namespace fs = std::filesystem;
        const fs::path p = fs::absolute(path);
        const auto isInstructionTimed = [](const fs::path& component) {
            return std::ranges::equal(component.u8string(), std::string_view{"tin_instruction"}, {},
                                      [](unsigned char c) { return std::tolower(c); });
        };
        if (!fs::exists(p) || std::ranges::any_of(p.lexically_normal(), isInstructionTimed)) {
            return;
        }

        if (report_base_.empty()) {
            report_base_ = fs::is_directory(p) ? p : p.parent_path();
        }
        auto add = [&](const fs::path& file) {
            const auto name = file.filename().string();
            if (!matchesExtension(name)) {
                return;
            }
            if (first_opcode >= 0) {
                // NEC extended opcodes use four hex digits, e.g. 0F10.MOO.gz.
                const auto length = name.find('.');
                if ((length != 2 && length != 4) ||
                    !std::all_of(name.begin(), name.begin() + length, [](unsigned char c) { return std::isxdigit(c); })) {
                    return;
                }
                int opcode = 0;
                std::from_chars(name.data(), name.data() + 2, opcode, 16);
                if (opcode < first_opcode || opcode > last_opcode) {
                    return;
                }
            }
            files_.push_back(file);
        };

        if (fs::is_regular_file(p)) {
            add(p);
        }
        else if (fs::is_directory(p)) {
            for (fs::recursive_directory_iterator it(p), end; it != end; ++it) {
                if (it->is_regular_file()) {
                    add(it->path());
                }
                else if (isInstructionTimed(it->path().filename())) {
                    it.disable_recursion_pending();
                }
            }
        }
    }

    void listFiles() const {
        for (const auto& f : files_) {
            std::cout << f.string() << "\n";
        }
    }

    bool runAllTests(size_t max_tests = 0);
    // Access collected files
    const std::vector<std::filesystem::path>& files() const { return files_; }

private:
    CpuSelection selection_;
    bool cycle_validation_ = true;
    bool intel_v2_capture_ = false;
    using NecCpu = xtce::nec::Cpu<SstBus>;
    bool runTestFile(const std::filesystem::path& filepath, size_t max_tests = 0);
    template<class CpuType> bool runTest(CpuType& cpu, const Moo::Reader::Test& test, const std::string& filename);
    template<class CpuType> bool runCases(Moo::Reader& reader, const std::filesystem::path& filepath, size_t max_tests);

    // Summary reporting
    size_t total_files_run_ = 0;
    size_t total_tests_run_ = 0;
    size_t per_file_tests_run_ = 0;
    size_t total_passed_ = 0;
    size_t total_failed_ = 0;
    size_t total_flag_failed_ = 0;

    struct FailureDetail
    {
        std::string file; // base filename
        int cycles_taken; // cycles executed
        size_t test_index; // test index
        std::string test_name; // test name
        std::string test_hash;
        std::string message; // human-readable failure message
        std::vector<uint16_t> regs; // snapshot of REG16 registers in Moo::REG16 order
        std::deque<std::string> cycle_logs; // per-cycle logs (if any)
    };

    std::vector<FailureDetail> failure_details_;

    struct FileSummary
    {
        size_t total = 0;
        size_t passed = 0;
        size_t failed = 0;
        size_t reg_failed = 0;
        size_t mem_failed = 0;
        size_t flag_failed = 0; // special-case register failures for FLAGS
        size_t ip_failed = 0;
        size_t timing_failed = 0;
        size_t bus_failed = 0;
        size_t queue_failed = 0;
        size_t timeout_failed = 0;
        size_t details_saved = 0;
    };

    std::unordered_map<std::string, FileSummary> file_summaries_;

    void printSummary() const;

    static bool matchesExtension(const std::string& filename) {
        // Case-insensitive check for suffixes .moo and .moo.gz
        std::string s = filename;
        std::ranges::transform(s, s.begin(), [](unsigned char c) { return std::tolower(c); });
        if (s.size() >= 4 && s.substr(s.size() - 4) == ".moo") {
            return true;
        }
        if (s.size() >= 7 && s.substr(s.size() - 7) == ".moo.gz") {
            return true;
        }
        return false;
    }

    static bool isGzipFile(const std::string& path) {
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            return false;
        }

        unsigned char m0 = 0, m1 = 0;
        in.read(reinterpret_cast<char*>(&m0), 1);
        in.read(reinterpret_cast<char*>(&m1), 1);
        return in && m0 == 0x1F && m1 == 0x8B;
    }

    static std::vector<std::uint8_t> readGzipFile(const std::string& path) {
        const gzFile f = gzopen(path.c_str(), "rb");
        if (!f) {
            throw std::runtime_error("Failed to open gzip file: " + path);
        }

        std::vector<std::uint8_t> data;
        constexpr std::size_t kChunkSize = 4096;
        std::uint8_t buf[kChunkSize];

        while (true) {
            const int n = gzread(f, buf, static_cast<unsigned>(kChunkSize));
            if (n < 0) {
                int err_num = 0;
                const char* err_str = gzerror(f, &err_num);
                gzclose(f);
                throw std::runtime_error(
                    std::string("gzread() failed: ") + (err_str ? err_str : "unknown error")
                    );
            }
            if (n == 0) {
                break; // EOF
            }
            data.insert(data.end(), buf, buf + n);
        }

        gzclose(f);
        return data;
    }

    static std::vector<std::uint8_t> readFileMaybeGzipped(const std::string& path) {
        if (isGzipFile(path)) {
            return readGzipFile(path);
        }

        std::ifstream in(path, std::ios::binary);
        if (!in) {
            throw std::runtime_error("Failed to open file: " + path);
        }

        std::vector<std::uint8_t> data(
            (std::istreambuf_iterator<char>(in)),
            std::istreambuf_iterator<char>()
            );
        return data;
    }

    std::vector<std::filesystem::path> files_;
    std::filesystem::path report_base_;
};
