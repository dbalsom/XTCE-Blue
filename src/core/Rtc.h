// SPDX-License-Identifier: MIT
// Copyright (C) 2026-2027 Daniel Balsom
#pragma once

#include "FloppyConfig.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>

// Motorola MC146818 RTC
// Optional AT-compatible clock and CMOS on the XT, with a 32.768 kHz crystal
// and 64 directly addressed bytes backed by an NVRAM file.
//
// References:
// https://www.cpcwiki.eu/imgs/b/b5/Mc146818.pdf
// https://wiki.osdev.org/RTC
// https://wiki.osdev.org/CMOS#Getting_Current_Date_and_Time_from_RTC
class RTC {
public:
    RTC();
    ~RTC();
    RTC(const RTC&) = delete;
    RTC& operator=(const RTC&) = delete;

    void attachBackingFile(const std::filesystem::path& path);
    void configureEquipment(FloppyDriveTypes types, uint32_t conventional_kib);
    void reset();

    // The low six address bits select the RTC or CMOS byte for the next read or write.
    void select(const uint8_t index) { index_ = index & kAddressMask; }

    uint8_t read();
    void write(uint8_t value);
    void tick();
    bool interruptPending() const;

private:
    // The 22-stage divider rolls over once per calendar update.
    static constexpr unsigned kDividerPeriod = 1u << 22;

    // RTC and CMOS byte indices in bytes_.
    static constexpr unsigned kSeconds = 0x00;
    static constexpr unsigned kAlarmSeconds = 0x01;
    static constexpr unsigned kMinutes = 0x02;
    static constexpr unsigned kAlarmMinutes = 0x03;
    static constexpr unsigned kHours = 0x04;
    static constexpr unsigned kAlarmHours = 0x05;
    static constexpr unsigned kDayOfWeek = 0x06;
    static constexpr unsigned kDayOfMonth = 0x07;
    static constexpr unsigned kMonth = 0x08;
    static constexpr unsigned kYear = 0x09;
    static constexpr unsigned kA = 0x0a, kB = 0x0b, kC = 0x0c, kD = 0x0d;
    static constexpr unsigned kShutdownStatus = 0x0f;
    static constexpr unsigned kBiosCentury = 0x32;

    // RTC register masks and field values.
    static constexpr uint8_t kAddressMask = 0x3f;
    static constexpr uint8_t kBcdUnitsMask = 0x0f;
    static constexpr uint8_t kSecondsMask = 0x7f;
    static constexpr uint8_t kHourPm = 0x80; // Hours register, set for PM in 12-hour mode.
    static constexpr uint8_t kAlarmMatchAnyMask = 0xc0;

    static constexpr uint8_t kUpdateInProgress = 0x80; // Register A, UIP.
    static constexpr uint8_t kDividerSelectMask = 0x70; // Register A, DV2-DV0.
    static constexpr uint8_t kDivider4194304Hz = 0x00;
    static constexpr uint8_t kDivider1048576Hz = 0x10;
    static constexpr uint8_t kDivider32768Hz = 0x20;
    static constexpr uint8_t kDividerResetMask = 0x60; // DV2 and DV1 both set hold the divider in reset.
    static constexpr uint8_t kRateSelectMask = 0x0f; // Register A, RS3-RS0.
    static constexpr uint8_t kPeriodicRate1024Hz = 0x06;

    static constexpr uint8_t kSet = 0x80;
    // Register B enables and register C flags use the same bits for each interrupt source.
    static constexpr uint8_t kPeriodic = 0x40, kAlarm = 0x20, kUpdate = 0x10;
    static constexpr uint8_t kInterruptSourceMask = kPeriodic | kAlarm | kUpdate;
    static constexpr uint8_t kSquareWaveEnable = 0x08;
    static constexpr uint8_t kBinaryMode = 0x04; // Register B, clear for packed BCD.
    static constexpr uint8_t k24HourMode = 0x02; // Register B, clear for 12-hour mode.
    static constexpr uint8_t kDaylightSavingEnable = 0x01;

    static constexpr uint8_t kInterruptRequestFlag = 0x80; // Register C, IRQF.
    static constexpr uint8_t kValidRamAndTime = 0x80; // Register D, VRT.

    // Battery-backed RTC (CMOS) memory
    std::array<uint8_t, 64> bytes_{};

    uint8_t index_ = kSeconds;
    unsigned phase_ = 0;
    bool repeated_hour_ = false;
    bool dirty_ = false;

    std::filesystem::path path_;

    unsigned dividerStep() const;
    unsigned decode(uint8_t value) const;
    uint8_t encode(unsigned value) const;
    std::chrono::hours daylightSavingAdjustment(std::chrono::sys_days today, unsigned weekday,
                                               std::chrono::seconds time_of_day) const;
    void advanceCalendar(int64_t elapsed);
    void save();
};
