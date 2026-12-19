// SPDX-License-Identifier: MIT
#include "../src/core/XtIde.h"
#include "../src/core/Bus.h"
#include <algorithm>
#include "HardDiskTestImage.h"
using namespace xtce;

static void ready(XtIdeController& c) {
    for (unsigned i = 0; i < AtaDevice::ResetClocks; ++i) {
        c.tick();
    }
}

static void command(XtIdeController& c, uint8_t cmd, uint32_t lba, uint8_t count = 1, unsigned drive = 0) {
    c.writeIO(0x306, uint8_t(0xe0 | (drive << 4) | (lba >> 24)));
    c.writeIO(0x302, count); c.writeIO(0x30a, uint8_t(lba));
    c.writeIO(0x304, uint8_t(lba >> 8)); c.writeIO(0x30c, uint8_t(lba >> 16));
    c.writeIO(0x30e, cmd); c.tick();
}

static std::array<uint8_t,512> read(XtIdeController& c) {
    std::array<uint8_t,512> data{};
    diskRequire((c.readIO(0x30e) & 0x89) == 8, "read DRQ and no BSY/ERR");

    for (unsigned i=0; i<512; ++i) {
        data[i] = c.readIO(0x300 + (i & 1));
    }

    c.tick();
    return data;
}

static void write(XtIdeController& c, const std::array<uint8_t,512>& data) {
    diskRequire((c.readIO(0x30e) & 0x89) == 8, "write DRQ and no BSY/ERR");
    // Both byte orders occur in XTIDE BIOS routines.
    for (unsigned i=0; i<512; i+=2) {
        c.writeIO(0x301, data[i+1]); c.writeIO(0x300, data[i]);
    }

    c.tick();
}

class FaultDisk final : public HardDisk {
public:
    DiskGeometry geometry() const override { return {1,1,17}; }
    uint32_t sectorCount() const override { return 17; }
    bool readOnly() const override { return false; }
    DiskError readSector(uint32_t, std::span<uint8_t,512>) override { return DiskError::Io; }
    DiskError writeSector(uint32_t, std::span<const uint8_t,512>) override { return DiskError::Io; }
};

int main() {
    TestVhd image, second;
    std::string error;
    std::array<uint8_t,512> pattern{}; pattern.fill(0x5a);
    {
        XtIdeController c;

        diskRequire(!c.enabled() && c.readIO(0x300)==0xff, "disabled controller is open bus");
        diskRequire(c.mount(0,image.path,error) && c.mount(1,second.path,error), error.c_str());
        diskRequire(c.readIO(0x30e)==0x80, "reset is busy"); ready(c);

        command(c,0xec,0); auto id=read(c);
        diskRequire(id[98]==0 && id[99]==2 && id[94]==1 && id[95]==0x80, "IDENTIFY advertises LBA, PIO and block size one");
        diskRequire((unsigned(id[120]) | (unsigned(id[121])<<8))==TestVhd::Sectors, "IDENTIFY capacity");

        command(c,0x20,16,2); auto a=read(c); auto b=read(c);
        diskRequire(a[1]==17 && b[1]==16 && c.readIO(0x302)==0, "LBA read crosses track and consumes count");

        c.writeIO(0x306,0xa0); c.writeIO(0x302,2); c.writeIO(0x30a,17); c.writeIO(0x304,0); c.writeIO(0x30c,0);
        c.writeIO(0x30e,0x21); c.tick();
        diskRequire(read(c)==a && read(c)==b, "CHS and LBA address same sectors across head boundary");

        command(c,0x30,67,2); write(c,pattern); pattern[0]=0xa5; write(c,pattern);
        diskRequire((c.readIO(0x30e)&0x89)==0, "write completes without lingering DRQ");

        command(c,0x20,68); diskRequire(read(c)==pattern, "write/read round trip across cylinder");
        command(c,0x20,68,1,1); diskRequire(read(c)!=pattern, "drive selection isolates storage");
        command(c,0x20,0,0); for(unsigned i=0;i<256;++i) { read(c); }
        diskRequire(c.readIO(0x302)==0 && !(c.readIO(0x30e)&0x89), "zero sector count transfers 256 sectors");

        command(c,0xc4,0); diskRequire(c.readIO(0x308)==4, "multiple requires SET MULTIPLE MODE");
        command(c,0xc6,0); command(c,0xc5,10); write(c,pattern); command(c,0xc4,10); diskRequire(read(c)==pattern,"multiple mode round trip");
        command(c,0x40,0,0); for(unsigned i=0;i<256;++i)c.tick();
        diskRequire(!(c.readIO(0x30e)&0x89), "verify requires no host data transfer");

        command(c,0x20,TestVhd::Sectors); diskRequire(c.readIO(0x308)==0x10,"out of bounds reports IDNF");
        command(c,0xff,0); diskRequire(c.readIO(0x308)==4,"unknown command aborts");
        command(c,0x30,5); c.writeIO(0x301,0xaa); c.reset(); ready(c);
        command(c,0x30,5); pattern.fill(0x77); write(c,pattern);
        command(c,0x20,5); diskRequire(read(c)==pattern,"reset clears partial word latch");
        c.mount(1,std::make_unique<FaultDisk>()); ready(c);
        command(c,0x20,0,1,1); diskRequire(c.readIO(0x308)==0x40 && (c.readIO(0x30e)&1),"read errors reach guest");
        command(c,0x30,0,1,1); write(c,pattern); diskRequire(c.readIO(0x308)==0x40 && (c.readIO(0x30e)&1),"write errors reach guest");
    }

    auto disk=VhdImage::open(image.path,error); diskRequire(bool(disk),error.c_str());
    std::array<uint8_t,512> actual{};

    diskRequire(disk->readSector(5,actual)==DiskError::None && actual==pattern,"writes persist after reopening");
    diskRequire(disk->writeSector(TestVhd::Sectors,pattern)==DiskError::Address,"footer cannot be written as a sector");

    disk.reset(); image.readOnly(true);
    {
        XtIdeController c; diskRequire(c.mount(0,image.path,error),error.c_str()); ready(c);
        diskRequire(c.readOnly(0),"filesystem read-only attribute is honored");

        command(c,0x30,5); diskRequire(c.readIO(0x308)==4 && (c.readIO(0x30e)&9)==1,"read-only write aborts without DRQ");
        c.writeIO(0x300,0); c.writeIO(0x301,0);
        command(c,0x20,5); diskRequire(read(c)==pattern,"read-only content unchanged");
    }

    image.readOnly(false);

    {
        Bus bus;
        diskRequire(bus.peek(0xc8000)==0xff,"ROM disabled without disk");
        diskRequire(bus.xtide()->mount(0,image.path,error),error.c_str());

        unsigned sum = 0;
        for(unsigned i=0; i<XtIdeController::RomSize; ++i) {
            sum+=bus.peek(0xc8000+i);
        }

        diskRequire(bus.peek(0xc8000)==0x55 && bus.peek(0xc8001)==0xaa && bus.peek(0xc8002)==24 && (sum&255)==0,"embedded ROM header and checksum");

        bus.reset(); diskRequire(bus.peek(0xc8000)==0x55 && bus.peek(0xcb000)==0xff,"reset retains mount and ROM is bounded");

        const auto wait = [&] {
            for (unsigned i=0; i<16 && !bus.ready(); ++i) {
                bus.tick();
            }
            diskRequire(bus.ready(),"ISA conversion completes");
        };

        bus.startAccess(0xc8000,BusStatus::InstructionFetch,2); wait();
        diskRequire(bus.readTransfer(0xc8000,2,BusStatus::InstructionFetch)==0xaa55,"word fetch sees option ROM");

        bus.startAccess(0xc8000,BusStatus::MemoryWrite,2); bus.driveWriteData(0); wait();
        bus.writeTransfer(0xc8000,0,2,BusStatus::MemoryWrite);
        diskRequire(bus.peek(0xc8000)==0x55 && bus.peek(0xc8001)==0xaa,"CPU writes cannot alter ROM");

        ready(*bus.xtide()); command(*bus.xtide(),0xec,0);
        bus.startAccess(0x300,BusStatus::IoRead,2); wait();
        diskRequire(bus.readTransfer(0x300,2,BusStatus::IoRead)==0x0040,"ISA word read consumes low and high data bytes");

        bus.startAccess(0x300,BusStatus::IoRead,2); wait();
        diskRequire(bus.readTransfer(0x300,2,BusStatus::IoRead)==16,"word conversion advances exactly two bytes");

        bus.reset(); ready(*bus.xtide());

        bus.xtide()->writeIO(0x306,0xf0); bus.xtide()->writeIO(0x30e,0xec); bus.xtide()->tick();
        diskRequire(bus.xtide()->readIO(0x30e)==0,"missing slave is not busy or data-ready");
    }

    // Report host read failure(s) after mounting
    auto truncated=VhdImage::open(second.path,error); diskRequire(bool(truncated),error.c_str());

    std::filesystem::resize_file(second.path,512);
    diskRequire(truncated->readSector(TestVhd::Sectors-1,actual)==DiskError::Io,"truncated backing file reports host I/O error");
    truncated.reset();

    // Corrupt footer and truncated payload must fail before exposing a device.
    TestVhd invalid;
    {
        std::fstream f(invalid.path,std::ios::in|std::ios::out|std::ios::binary);
        f.seekp(-1,std::ios::end);
        f.put(1);
    }
    diskRequire(!VhdImage::open(invalid.path,error),"bad footer checksum rejected");

    std::filesystem::resize_file(invalid.path,511);
    diskRequire(!VhdImage::open(invalid.path,error),"truncated VHD rejected");

    std::puts("XTIDE ATA, VHD persistence, filesystem read-only, reset, and ROM tests passed.");
}
