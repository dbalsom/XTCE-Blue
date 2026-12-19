// SPDX-License-Identifier: MIT
#include "../src/core/Machine.h"
#include "../src/core/Log.h"
#include <algorithm>
#include "HardDiskTestImage.h"
#include "fixtures/xtide_boot.h"

static void boot(CpuSelection selection, bool read_only, unsigned drive) {
    TestVhd image;
    auto code = xtide_boot;
    code[509] = read_only ? 1 : 0;
    {
        std::fstream out(image.path, std::ios::binary | std::ios::in | std::ios::out);
        out.write(reinterpret_cast<const char*>(code.data()), code.size());
    }

    image.readOnly(read_only);

    auto machine = std::make_unique<Machine>(selection);

    std::string error;
    diskRequire(machine->getBus()->xtide()->mount(drive, image.path, error), error.c_str());

    machine->run();

    const uint64_t limit = 120 * 4772727ull;

    while (machine->cycleCount() < limit && machine->ram()[0x500] != 0xa5 && machine->ram()[0x501] != 0xff) {
        machine->run_for(30000);
    }

    std::printf("%s drive %u %s: stage=%02x failure=%02x AX=%02x%02x cycles=%llu\n",
        machine->getCpuName().c_str(),drive,read_only?"read-only":"writable",machine->ram()[0x500],machine->ram()[0x501],
        machine->ram()[0x503],machine->ram()[0x502],static_cast<unsigned long long>(machine->cycleCount()));
    std::fflush(stdout);

    if (machine->ram()[0x500] != 0xa5) {
        for (unsigned row=0; row<25; ++row) {
            for (unsigned col=0; col<80; ++col) {
                const auto ch=machine->peekPhysical(0xb8000+row*160+col*2);
                std::putchar(ch>=32 && ch<127 ? ch : ' ');
            }
            std::putchar('\n');
        }
    }

    diskRequire(machine->ram()[0x500] == 0xa5 && machine->ram()[0x501] != 0xff,"XUB must boot and complete INT 13h read/write probe");

    machine.reset();

    auto disk=xtce::VhdImage::open(image.path,error);
    diskRequire(bool(disk),error.c_str());

    std::array<uint8_t,512> sector{};
    diskRequire(disk->readSector(16,sector)==xtce::DiskError::None,"reopen boot-test VHD");
    diskRequire(sector[0]==(read_only?16:0xa5) && sector[1]==(read_only?17:0x5a),"INT 13h changes persist only on writable media");
}

static void floppyBoot() {
    auto machine = std::make_unique<Machine>();
    std::vector<uint8_t> floppy(360*1024);
    const uint8_t code[] = {0xfa,0x31,0xc0,0x8e,0xd8,0xc6,0x06,0x00,0x05,0xa5,0xf4,0xeb,0xfd};
    std::copy(std::begin(code),std::end(code),floppy.begin());

    // Set boot marker
    floppy[510]=0x55;
    floppy[511]=0xaa;

    diskRequire(machine->getBus()->fdc()->loadDisk(0,floppy,true),"mount floppy boot probe");
    machine->run();

    while(machine->cycleCount()<120*4772727ull && machine->ram()[0x500]!=0xa5) {
        machine->run_for(30000);
    }
    diskRequire(machine->ram()[0x500]==0xa5 && machine->peekPhysical(0xc8000)==0xff,"floppy boots with XTIDE and XUB absent");

    std::puts("Floppy boot without XTIDE passed.");
}

int main(int argc,char** argv) {
    xtce::log::ScopedLevel silence(xtce::log::Level::Warn);
    const CpuSelection selections[] = {
        {CpuExecution::Interpreted,CpuModel::Intel8088}, {CpuExecution::Generated,CpuModel::Intel8088},
        {CpuExecution::Generated,CpuModel::Intel8086}, {CpuExecution::Generated,CpuModel::NecV20},
        {CpuExecution::Generated,CpuModel::NecV30}, {CpuExecution::Interpreted,CpuModel::Intel8086}};

    if(argc>1) {
        const auto index = std::atoi(argv[1]);
        diskRequire(index >= 0 && index < int(std::size(selections)), "invalid CPU test index");
        boot(selections[index],argc>2 && std::atoi(argv[2])!=0,argc>3 && std::atoi(argv[3])!=0 ? 1 : 0);
        return 0;
    }

    for(auto s:selections) {
        boot(s,false,0); boot(s,true,0);
    }

    boot(selections[1],false,1);
    floppyBoot();
}
