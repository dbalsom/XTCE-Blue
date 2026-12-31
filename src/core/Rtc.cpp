// SPDX-License-Identifier: MIT
// Copyright (C) 2026-2027 Daniel Balsom
#include "Rtc.h"
#include "Log.h"
#include "TemporaryFilePath.h"
#include <algorithm>
#include <chrono>
#include <ctime>
#include <fstream>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace std::chrono;

constexpr auto kDstTransitionTime = hours(2);

// Constructor: Initialize the RTC to the host's local time in 24-hour BCD format.
RTC::RTC() {
    bytes_[kA] = kDivider32768Hz | kPeriodicRate1024Hz;
    bytes_[kB] = k24HourMode; // Leave kBinaryMode clear for packed BCD.
    bytes_[kD] = kValidRamAndTime;

    const auto now = std::time(nullptr);
    const auto* date = std::localtime(&now);

    if (!date) {
        throw std::runtime_error("cannot initialize RTC from local time");
    }

    bytes_[kSeconds] = encode(date->tm_sec);
    bytes_[kMinutes] = encode(date->tm_min);
    bytes_[kHours] = encode(date->tm_hour);
    bytes_[kDayOfWeek] = encode(date->tm_wday + 1);
    bytes_[kDayOfMonth] = encode(date->tm_mday);
    bytes_[kMonth] = encode(date->tm_mon + 1);
    bytes_[kYear] = encode((1900 + date->tm_year) % 100);
    bytes_[kBiosCentury] = encode((1900 + date->tm_year) / 100);
}

// Destructor: Save pending clock and CMOS changes to the backing file on shutdown.
RTC::~RTC() {
    if (dirty_ && !path_.empty()) {
        try {
            save();
        } catch (const std::exception& error) {
            xtce::log::error() << error.what() << '\n';
        }
    }
}

// Create a CMOS image or restore one and advance its running clock by the time spent offline.
void RTC::attachBackingFile(const fs::path& path) {
    if (path.empty()) {
        return;
    }

    if (fs::exists(path)) {
        std::ifstream in(path, std::ios::binary);
        std::array<uint8_t, 64> image;

        if (!in.read(reinterpret_cast<char*>(image.data()), image.size()) ||
            in.peek() != std::ifstream::traits_type::eof() || in.bad()) {
            throw std::runtime_error("cannot read 64-byte CMOS image from " + path.string());
        }

        // Get elapsed seconds since file was last modified
        const auto elapsed = floor<seconds>(fs::file_time_type::clock::now() - fs::last_write_time(path));
        bytes_ = image;
        // Seconds is 0-127, so clear top bit
        bytes_[kSeconds] &= kSecondsMask;
        // Clear UIP flag
        bytes_[kA] &= ~kUpdateInProgress;
        // Set time valid
        bytes_[kD] = kValidRamAndTime;
        reset();

        if (!(bytes_[kB] & kSet) && elapsed.count() > 0) {
            const auto elapsed_rtc_seconds = elapsed.count() * dividerStep() / 128;
            if (elapsed_rtc_seconds > 0) {
                advanceCalendar(elapsed_rtc_seconds);
            }
        }

        path_ = path;

    } else {
        fs::create_directories(fs::absolute(path).parent_path());
        path_ = path;
        save();
    }
}

void RTC::configureEquipment(FloppyDriveTypes types, uint32_t conventional_kib) {
    const auto drives = uint8_t((uint8_t(types[0]) << 4) | uint8_t(types[1]));
    const unsigned count = (types[0] != FloppyDriveType::None) + (types[1] != FloppyDriveType::None);
    // Match the XT's CGA display, empty coprocessor socket and drive count.
    const auto equipment = uint8_t(0x20 | (count ? 1 | ((count - 1) << 6) : 0));
    if (bytes_[0x10] == drives && bytes_[0x14] == equipment &&
        (bytes_[0x15] | (bytes_[0x16] << 8)) == conventional_kib) {
        return;
    }
    bytes_[0x10] = drives;
    bytes_[0x14] = equipment;
    bytes_[0x15] = uint8_t(conventional_kib);
    bytes_[0x16] = uint8_t(conventional_kib >> 8);
    uint16_t sum = 0;
    for (unsigned i = 0x10; i <= 0x2d; ++i) { sum += bytes_[i]; }
    bytes_[0x2e] = uint8_t(sum >> 8);
    bytes_[0x2f] = uint8_t(sum);
    save();
}

// Write the full CMOS image to a temporary file before replacing the backing file.
void RTC::save() {
    if (path_.empty()) {
        return;
    }

    const xtce::TemporaryFilePath image(path_);
    std::ofstream out(image.path(), std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes_.data()), static_cast<std::streamsize>(bytes_.size()));
    out.close();

    if (!out) {
        throw std::runtime_error("cannot save CMOS image to " + path_.string());
    }

    fs::rename(image.path(), path_);
    dirty_ = false;
}

// Reset the RTC.
// Selects the seconds register, clears interrupt flags, and disables interrupt and square-wave output.
void RTC::reset() {
    index_ = kSeconds;
    bytes_[kB] &= ~(kInterruptSourceMask | kSquareWaveEnable);
    bytes_[kC] = 0;
}

// Returns the number of divider counts per crystal tick, or zero when the divider is stopped.
unsigned RTC::dividerStep() const {
    // DV selects where the external 32.768 kHz crystal feeds the divider.
    switch (bytes_[kA] & kDividerSelectMask) {
        case kDivider4194304Hz:
            return 1;
        case kDivider1048576Hz:
            return 4;
        case kDivider32768Hz:
            return 128;
        default:
            return 0;   // Reserved test modes and divider reset.
    }
}

// Report enabled events in register C. The XT has no IRQ8 line.
bool RTC::interruptPending() const {
    return (bytes_[kB] & bytes_[kC] & kInterruptSourceMask) != 0;
}

// Read the selected byte. Reading register C also clears the pending interrupt flags.
uint8_t RTC::read() {
    if (index_ == kA) {
        // The RTC sets UIP about 244 microseconds before it starts updating the time and date
        // registers (eight cycles at 32.768 kHz). UIP stays set until the update finishes.
        const auto step = dividerStep();
        const unsigned update_window = step == 128 ? 72 * 128 : 2064;
        const bool updating = step && !(bytes_[kB] & kSet) && phase_ >= kDividerPeriod - update_window;
        return bytes_[kA] | (updating ? kUpdateInProgress : 0);
    }

    if (index_ == kC) {
        const uint8_t flags = bytes_[kC] | (interruptPending() ? kInterruptRequestFlag : 0);
        bytes_[kC] = 0;
        return flags;
    }
    return bytes_[index_];
}

// Apply the selected register's write rules.
void RTC::write(uint8_t value) {
    if (index_ == kC || index_ == kD) {
        return;
    }
    if (index_ == kA) {
        value &= ~kUpdateInProgress;
    } else if (index_ == kSeconds) {
        value &= kSecondsMask;
    }
    if (index_ == kB && (value & kSet)) {
        value &= ~kUpdate;
    }
    if (index_ == kA && (value & kDividerResetMask) == kDividerResetMask) {
        phase_ = kDividerPeriod / 2;
    }
    if (bytes_[index_] != value) {
        bytes_[index_] = value;
        dirty_ = true;

        // Defer the BIOS shutdown byte until the next regular save or clean exit.
        if (index_ != kShutdownStatus) {
            try {
                save();
            } catch (const std::exception& error) {
                // Guest I/O cannot throw through the CPU. Retry on the next save.
                xtce::log::error() << error.what() << '\n';
            }
        }
    }
}

// Convert a clock field from register B's selected format to an integer.
unsigned RTC::decode(const uint8_t value) const {
    return bytes_[kB] & kBinaryMode ? value : (value >> 4) * 10 + (value & kBcdUnitsMask);
}

// Convert an integer to the binary or packed BCD format selected by register B.
uint8_t RTC::encode(const unsigned value) const {
    return static_cast<uint8_t>(bytes_[kB] & kBinaryMode ? value : (value / 10) * 16 + value % 10);
}

// Return the clock change still due at 2 AM today, or zero if none is due.
hours RTC::daylightSavingAdjustment(const sys_days today, const unsigned weekday, const seconds time_of_day) const {
    if (!(bytes_[kB] & kDaylightSavingEnable) || time_of_day >= kDstTransitionTime) {
        return hours::zero();
    }

    // RTC weekday 1 is Sunday. It is the last Sunday if next week is in the next month.
    const auto month = year_month_day(today).month();
    if (weekday != 1 || year_month_day(today + days(7)).month() == month) {
        return hours::zero();
    }

    if (month == April) {
        return hours(1);
    }

    if (month == October && !repeated_hour_) {
        return hours(-1);
    }

    return hours::zero();
}

// Advance the time and date by elapsed seconds, applying daylight-saving changes when enabled.
void RTC::advanceCalendar(const int64_t elapsed) {
    // The chip counts years modulo 100 and treats year 00 as a leap year.
    // The century at 32h is ordinary battery-backed RAM maintained by the BIOS.
    const year_month_day date = year(2000 + static_cast<int>(decode(bytes_[kYear]))) /
                                month(decode(bytes_[kMonth])) / day(decode(bytes_[kDayOfMonth]));

    const bool twelve_hour = !(bytes_[kB] & k24HourMode);
    unsigned hour = decode(bytes_[kHours] & ~kHourPm);

    if (twelve_hour) {
        hour = hour % 12 + ((bytes_[kHours] & kHourPm) ? 12 : 0);
    }

    if (!date.ok() || hour >= 24 || decode(bytes_[kMinutes]) >= 60 || decode(bytes_[kSeconds]) >= 60) {
        // Firmware can write the calendar registers individually.
        return;
    }

    auto today = sys_days(date);
    auto time_of_day = hours(hour) + minutes(decode(bytes_[kMinutes])) + seconds(decode(bytes_[kSeconds]));
    unsigned weekday = decode(bytes_[kDayOfWeek]);
    auto remaining = seconds(elapsed);

    while (remaining > seconds::zero()) {
        const auto adjustment = daylightSavingAdjustment(today, weekday, time_of_day);
        const auto boundary = adjustment == hours::zero() ? hours(24) : kDstTransitionTime;
        const auto step = std::min(remaining, boundary - time_of_day);

        time_of_day += step;
        remaining -= step;

        if (time_of_day == kDstTransitionTime && adjustment != hours::zero()) {
            time_of_day += adjustment;
            if (adjustment < hours::zero()) {
                repeated_hour_ = true;
            }
        } else if (time_of_day == hours(24)) {
            time_of_day = seconds::zero();
            weekday = weekday % 7 + 1;
            repeated_hour_ = false;
            today += days(1);

            if (today == sys_days(year(2100) / January / 1)) {
                today = sys_days(year(2000) / January / 1);
            }
        }
    }

    const year_month_day ymd(today);
    const hh_mm_ss hms(time_of_day);
    hour = static_cast<unsigned>(hms.hours().count());
    bytes_[kSeconds] = encode(static_cast<unsigned>(hms.seconds().count()));
    bytes_[kMinutes] = encode(static_cast<unsigned>(hms.minutes().count()));

    if (twelve_hour) {
        bytes_[kHours] = encode(hour % 12 ? hour % 12 : 12) | (hour >= 12 ? kHourPm : 0);
    } else {
        bytes_[kHours] = encode(hour);
    }

    bytes_[kDayOfWeek] = encode(weekday);
    bytes_[kDayOfMonth] = encode(static_cast<unsigned>(ymd.day()));
    bytes_[kMonth] = encode(static_cast<unsigned>(ymd.month()));
    bytes_[kYear] = encode(static_cast<int>(ymd.year()) % 100);
    dirty_ = true;
}

// Advance one 32.768 kHz crystal cycle and set any periodic, update, or alarm flags due.
void RTC::tick() {
    const auto step = dividerStep();
    if (!step) {
        return;
    }
    const auto previous = phase_;
    phase_ = (phase_ + step) % kDividerPeriod;

    unsigned rate = bytes_[kA] & kRateSelectMask;
    if (rate) {
        // With the 32 kHz crystal, rates 1 and 2 alias rates 8 and 9.
        if (step == 128 && rate <= 2) {
            rate += 7;
        }
        if ((phase_ >> (rate + 6)) != (previous >> (rate + 6))) {
            bytes_[kC] |= kPeriodic;
        }
    }

    if (phase_ < previous && !(bytes_[kB] & kSet)) {
        advanceCalendar(1);
        bytes_[kC] |= kUpdate;

        // An alarm field with both high bits set matches any value for that field.
        const auto matchesAlarm = [this](const unsigned alarm, const unsigned current) {
            const auto value = bytes_[alarm];
            return (value & kAlarmMatchAnyMask) == kAlarmMatchAnyMask || value == bytes_[current];
        };

        if (matchesAlarm(kAlarmSeconds, kSeconds) && matchesAlarm(kAlarmMinutes, kMinutes) &&
            matchesAlarm(kAlarmHours, kHours)) {
            bytes_[kC] |= kAlarm;
        }
    }
}
