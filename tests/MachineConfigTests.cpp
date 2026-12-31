// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Daniel Balsom
#include "Machine.h"
#include "HardDiskTestImage.h"
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;

namespace {
void check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void writeFile(const fs::path& path, std::string_view bytes) {
    std::ofstream out(path, std::ios::binary);
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

struct Workspace {
    fs::path previous = fs::current_path();
    fs::path root = fs::temp_directory_path() /
        ("xtce-config-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Workspace() {
        check(fs::create_directory(root), "create unique test directory");
        fs::create_directory(root / "app");
        fs::current_path(root);
        root = fs::current_path();
    }
    ~Workspace() {
        std::error_code ec;
        fs::current_path(previous, ec);
        fs::remove_all(root, ec);
    }
};

void expectFailure(auto action, std::string_view message) {
    try {
        action();
    }
    catch (const std::exception& error) {
        if (std::string_view(error.what()).find(message) != std::string_view::npos) {
            return;
        }
        throw;
    }
    throw std::runtime_error("expected failure: " + std::string(message));
}

void discovery(const fs::path& app) {
    const auto defaults = loadMachineConfig({}, app);
    Machine machine({}, defaults);

    check(machine.ramSize() == 0xb8000 && machine.romSize() == 8192 && machine.peekPhysical(0xffff0) == 0xea,
          "missing configuration preserves XT RAM and GLaBIOS");
    check(!machine.getBus()->rtc() && !machine.getBus()->xtide()->enabled(), "optional devices start absent");

    writeFile(app / "xtce.default.toml", "[memory]\nconventional_kib=128");
    check(loadMachineConfig({}, app).conventional_kib == 128, "shipped default");

    writeFile("xtce.default.toml", "[memory]\nconventional_kib=256");
    check(loadMachineConfig({}, app).conventional_kib == 256, "working directory default");

    writeFile(app / "xtce.toml", "[memory]\nconventional_kib=384");
    check(loadMachineConfig({}, app).conventional_kib == 384, "application config beats defaults");

    writeFile("xtce.toml", "[memory]\nconventional_kib=512");
    check(loadMachineConfig({}, app).conventional_kib == 512, "working directory wins");
    check(loadMachineConfig(app / "xtce.toml", app).conventional_kib == 384, "explicit path wins");
    expectFailure([&] { loadMachineConfig("absent.toml", app); }, "cannot open configuration file");
}

void invalidSettings() {
    const auto bad = [](std::string_view source, std::string_view message) {
        writeFile("bad.toml", source);
        expectFailure([] { loadMachineConfig("bad.toml", {}); }, message);
    };
    bad("[storage\n", "bad.toml:1:");
    bad("[storage]\nsecond_vhd='data.vhd'", "unknown key");
    bad("[storage]\nfloppy0_type='2.88m'", "floppy0_type");
    bad("[storage]\nfloppy1=false", "floppy1");
    bad("[storage]\nnvram=''", "nvram");
    bad("[bios]\naddress=0x100000", "0xFFFFF");
    bad("[bios]\neven='chip'", "both bios.even and bios.odd");
    bad("[bios]\npath='file'\neven='low'\nodd='high'", "either bios.path");
    bad("[[rom]]\npath='chip'", "requires an address");
    bad("[[rom]]\naddress=0xc8000", "requires a path");
    bad("[[rom]]\naddress=0xc8000\npath='file'\nodd='chip'", "either rom.path");
    for (const auto* value : {"737", "-1", "512.5", "'512'"}) {
        bad(std::string("[memory]\nconventional_kib=") + value, "memory.conventional_kib");
    }
}

void checkMemoryAndRoms(const fs::path& app) {
    // Jump from the reset vector to an INT 19h in the option ROM.
    std::string bios(16, '\x90');
    bios.replace(0, 5, "\xea\x00\x00\x00\xc8", 5);
    writeFile(app / "bios.bin", bios);
    writeFile(app / "boot.bin", "\xcd\x19");
    writeFile(app / "low.bin", "ABC");
    writeFile(app / "high.bin", "12");
    writeFile(app / "roms.toml", R"(
[memory]
conventional_kib = 512
[bios]
path = 'bios.bin'
address = 0xe0000
[[rom]]
address = 0xc8000
path = 'boot.bin'
[[rom]]
address = 0xd0000
even = 'low.bin'
[[rom]]
address = 0xd0000
odd = 'high.bin'
)");
    auto config = loadMachineConfig("app/roms.toml", {});
    for (const auto selection : {CpuSelection{CpuExecution::Interpreted, CpuModel::Intel8088},
                                 CpuSelection{CpuExecution::Interpreted, CpuModel::Intel8086},
                                 CpuSelection{CpuExecution::Generated, CpuModel::Intel8088},
                                 CpuSelection{CpuExecution::Generated, CpuModel::Intel8086},
                                 CpuSelection{CpuExecution::Generated, CpuModel::NecV20},
                                 CpuSelection{CpuExecution::Generated, CpuModel::NecV30}}) {

        Machine machine(selection, config);

        auto& bus = *machine.getBus();
        for (auto address : {0x7ffff, 0x80000, 0xc8000, 0xd0000, 0xffff0}) {
            bus.startAccess(address, BusStatus::MemoryWrite);
            bus.write(0x42);
        }

        check(machine.ramSize() == 512 * 1024 && bus.peek(0x7ffff) == 0x42 && bus.peek(0x80000) == 0xff,
              "configured RAM limit and open bus");

        bus.startAccess(0x80000, BusStatus::MemoryRead, 2);
        check(!bus.ready(), "missing RAM is byte-wide ISA space");
        check(bus.peek(0xc8000) == 0xcd && bus.peek(0xe0000) == 0xea && bus.peek(0xffff0) == 0xea,
              "read-only option ROM, system BIOS and reset mirror");
        check(bus.peek(0xd0000) == 'A' && bus.peek(0xd0001) == '1' && bus.peek(0xd0004) == 'C' &&
              bus.peek(0xd0005) == 0xff, "independent ROM chip lanes");

        bus.startAccess(0xd0004, BusStatus::MemoryRead, 2);
        check(bus.ready() && bus.readTransfer(0xd0004, 2, BusStatus::MemoryRead) == 0xff43,
              "a lone chip selects a native word with open bus on the missing lane");

        machine.resetMachine();
        check(bus.peek(0x7ffff) == 0 && bus.peek(0x80000) == 0xff, "reset preserves RAM size");

        machine.setSoftwareInterruptBreakpoint(0x19);
        machine.run();
        machine.run_for(3000);
        check(machine.breakpointHit(), "CPU executes the configured BIOS and option ROM");
    }

    config.roms[0].address = 0xd0004;
    expectFailure([&] { Machine rejected({}, config); }, "overlaps ROM");

    config.roms[0].address = 0xb8000;
    expectFailure([&] { Machine rejected({}, config); }, "CGA");

    config.roms[0].address = 0xe0000;
    expectFailure([&] { Machine rejected({}, config); }, "overlaps the BIOS");

    config.roms[0].address = 0xfffff;
    expectFailure([&] { Machine rejected({}, config); }, "20-bit ROM range");

    writeFile(app / "even.bin", "abcdefgh");
    writeFile(app / "odd.bin", "12345678");
    writeFile(app / "pair.toml", "[bios]\neven='even.bin'\nodd='odd.bin'\n[memory]\nconventional_kib=0");
    config = loadMachineConfig(app / "pair.toml", {});
    Machine split({}, config);
    check(split.ramSize() == 0 && split.peekPhysical(0) == 0xff && split.peekPhysical(0xffff0) == 'a' &&
          split.peekPhysical(0xfffff) == '8', "split BIOS and empty RAM");

    writeFile(app / "odd.bin", "short");
    expectFailure([&] { Machine rejected({}, config); }, "equal chip sizes");
}

void checkStorage(const fs::path& app) {
    writeFile(app / "a.img", std::string(360 * 1024, '\0'));
    writeFile(app / "b.img", std::string(1440 * 1024, '\0'));
    writeFile(app / "storage.toml", R"(
[memory]
conventional_kib = 512
[storage]
floppy0_type = '360k'
floppy1_type = '1.44m'
floppy0 = 'a.img'
floppy1 = 'b.img'
nvram = 'state/xt.nvram'
device0_vhd = 'master.vhd'
device1_vhd = 'slave.vhd'
)");
    auto config = loadMachineConfig(app / "storage.toml", {});
    TestVhd image;
    fs::copy_file(image.path, app / "master.vhd");
    fs::copy_file(image.path, app / "slave.vhd");
    check(config.device_vhd[1] == app / "slave.vhd" && config.nvram == app / "state/xt.nvram",
          "resolve paths relative to TOML");
    {
        Machine machine({}, config);
        auto& bus = *machine.getBus();
        check(bus.xtide()->enabled() && bus.peek(0xc8000) == 0x55 && bus.peek(0xc8001) == 0xaa,
              "configured VHD enables embedded XUB");
        check(bus.fdc()->driveType(0) == FloppyDriveType::K360 && bus.fdc()->driveType(1) == FloppyDriveType::M1440 &&
              bus.fdc()->isWriteProtected(0) && bus.fdc()->isWriteProtected(1), "both floppy drives mounted");
        expectFailure([&] { machine.mountFloppy(1, app / "a.img"); }, "drive B:");
        check(bus.fdc()->hasDisk(1) && machine.configuration().floppy[1] == app / "b.img",
              "failed replacement preserves previous media");

        machine.ejectFloppy(1);
        check(!bus.fdc()->hasDisk(1) && machine.configuration().floppy[1].empty(), "eject B");
        check(fs::file_size(config.nvram) == 64, "create CMOS file and its directory");

        const auto cmos = [&](uint8_t index) {
            bus.startAccess(0x70, BusStatus::IoWrite);
            bus.write(index);
            bus.startAccess(0x71, BusStatus::IoRead);
            return bus.read();
        };

        check(cmos(0x10) == 0x14 && (cmos(0x14) & 0xc1) == 0x41 && cmos(0x15) == 0 && cmos(0x16) == 2,
              "RTC equipment reflects the configured drives and RAM");

        unsigned sum = 0;
        for (unsigned i = 0x10; i <= 0x2d; ++i) {
            sum += cmos(i);
        }

        check(sum == (cmos(0x2e) << 8 | cmos(0x2f)), "CMOS checksum");

        bus.startAccess(0x70, BusStatus::IoWrite);
        bus.write(0xbf);
        bus.startAccess(0x71, BusStatus::IoWrite);
        bus.write(0x56);
        machine.resetMachine();
        check(cmos(0x3f) == 0x56 && bus.fdc()->hasDisk(0), "guest writes and media survive reset");
    }

    config.device_vhd[0].clear();
    writeFile(app / "custom.bin", "\xcd\x19");
    config.roms.push_back({app / "custom.bin", 0xc8000});

    {
        Machine reopened({}, config);
        auto& bus = *reopened.getBus();
        bus.rtc()->select(0x3f);
        check(bus.rtc()->read() == 0x56, "guest CMOS write survives reopening");
        check(bus.xtide()->enabled() && bus.peek(0xc8000) == 0xcd && bus.peek(0xc8002) == 0xff,
              "slave alone enables the controller and explicit ROM replaces all of XUB");
    }

    config.roms[0].address = 0xc9000;
    expectFailure([&] { Machine rejected({}, config); }, "overlaps the embedded XTIDE ROM");

    config.roms.clear();
    writeFile(config.nvram, "short");
    expectFailure([&] { Machine rejected({}, config); }, "64-byte CMOS image");
    check(fs::file_size(config.nvram) == 5, "do not overwrite malformed CMOS");

    config.device_vhd[1] = app / "a.img";
    expectFailure([&] { Machine rejected({}, config); }, "Cannot mount hard disk");

    writeFile("types.toml", "[storage]\nfloppy0_type='720k'\nfloppy1_type='none'");
    Machine single({}, loadMachineConfig("types.toml", {}));
    expectFailure([&] { single.mountFloppy(1, app / "b.img"); }, "disabled");

    auto& bus = *single.getBus();
    bus.fdc()->writeIO(PORT_DATA, OPC_CHECK_STATUS);
    bus.fdc()->writeIO(PORT_DATA, 1);
    check((bus.fdc()->readIO(PORT_DATA) & (ST3_READY | ST3_TRACK0)) == 0,
          "disabled B has no readiness or track-zero signal");

    bus.startAccess(0x61, BusStatus::IoWrite);
    bus.write(8);
    bus.startAccess(0x62, BusStatus::IoRead);
    check((bus.read() & 0x0c) == 0, "XT switches report a single drive");
    check(bus.fdc()->loadDisk(0, std::vector<uint8_t>(720 * 1024)), "720 KiB media accepted");
    check(!bus.fdc()->loadDisk(0, std::vector<uint8_t>(1440 * 1024)), "HD media rejected in DD drive");

    writeFile("types.toml", "[storage]\nfloppy0_type='1.2m'\nfloppy1_type='360k'");
    Machine high_density({}, loadMachineConfig("types.toml", {}));

    check(high_density.getBus()->fdc()->loadDisk(0, std::vector<uint8_t>(1200 * 1024)), "1.2 MB drive");
}
} // namespace

int main() {
    try {
        Workspace workspace;
        discovery(workspace.root / "app");
        invalidSettings();
        checkMemoryAndRoms(workspace.root / "app");
        checkStorage(workspace.root / "app");
    }
    catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
