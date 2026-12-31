#pragma once

#include <cassert>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>
#include "Log.h"
#include "cpu_types.h"

#include "Cga.h"
#include "Dmac.h"
#include "Fdc.h"
#include "Keyboard.h"
#include "MachineConfig.h"
#include "Pic.h"
#include "Pit.h"
#include "Ppi.h"
#include "Rtc.h"
#include "XtIde.h"

#define CGA_ADDRESS 0xB8000
// The 32 KiB CPU aperture mirrors CGA's 16 KiB VRAM (address bit 14 is ignored).
#define CGA_APERTURE_SIZE 0x8000

class Bus
{
public:
    explicit Bus(const MachineConfig& config = {});
    void mountFloppy(uint8_t drive, const std::filesystem::path& path);

    uint8_t* ram() { return ram_.data(); }
    [[nodiscard]] size_t ramSize() const { return ram_.size(); }

    // Device accessors
    CGA* cga() { return &cga_; }
    PIC* pic() { return &pic_; }
    PIT* pit() { return &pit_; }
    PPI* ppi() { return &ppi_; }
    FDC* fdc() { return &fdc_; }
    RTC* rtc() { return rtc_.get(); }
    xtce::XtIdeController* xtide() { return &xtide_; }
    DMAC* dmac() { return &dmac_; }

    void enqueueScanCode(const uint8_t scancode) { kb_.enqueueScanCode(scancode); }

    // Read a byte from a physical address without changing bus state.
    // This allows tools (disassembler/UI) to inspect memory (RAM or ROM) directly.
    [[nodiscard]] uint8_t peek(const uint32_t address) const {
        if (address < ram_.size()) {
            return ram_[address];
        }
        if (address >= rom_base_ && address < kAddressSpace) {
            const auto& byte = rom_[address - rom_base_];
            if (byte.kind != RomKind::Empty) {
                return byte.data;
            }
        }
        if (embedded_xub_ && address - xtce::XtIdeController::RomBase < xtce::XtIdeController::RomSize &&
            xtide_.enabled()) {
            return xtce::XtIdeController::romByte(address - xtce::XtIdeController::RomBase);
        }
        if (address >= CGA_ADDRESS && address < CGA_ADDRESS + CGA_APERTURE_SIZE) {
            return cga_.readMem(address - CGA_ADDRESS);
        }
        return 0xff;
    }

    [[nodiscard]] size_t romSize() const { return bios_size_; }

    void reset() {
        std::ranges::fill(ram_, 0);
        dmac_.reset();
        std::ranges::fill(dma_pages_, 0);
        pic_.reset();
        pit_.reset();
        ppi_.reset();
        fdc_.reset();
        xtide_.reset();
        if (rtc_) {
            rtc_->reset();
        }
        kb_.reset();
        cga_.reset();
        pit_phase_ = 2;
        last_counter0_output_ = false;
        last_counter1_output_ = true;
        counter2_output_ = false;
        counter2_gate_ = false;
        speaker_mask_ = false;
        speaker_output_ = false;
        next_speaker_output_ = false;
        speaker_cycle_ = 0;
        address_ = 0;
        bus_status_ = BusStatus::Passive;
        cycle_ = 0;
        cga_wait_pending_ = false;
        cga_ready_cycle_ = 0;
        conversion_phase_ = ConversionPhase::Idle;
        conversion_write_valid_ = false;
        dma_state_ = sIdle;
        passive_or_halt_ = true;
        lock_ = false;
        previous_passive_or_halt_ = true;
        last_non_dma_ready_ = true;
        last_kb_disabled_ = true;
        last_irq6_ = false;
    }

    void stubInit() {
        pic_.stubInit();
        pit_.stubInit();
        pit_phase_ = 2;
        last_counter0_output_ = true;
    }

    void setSpeakerCallback(PcSpeakerCallback callback) { speaker_callback_ = std::move(callback); }

    // Use the same cached level supplied to the speaker callback.
    [[nodiscard]] bool speakerLevel() const { return counter2_output_ && speaker_mask_; }

    void startAccess(const uint32_t address, const BusStatus bus_status, const unsigned width = 1) {
        assert(width == 1 || width == 2);
        startByteAccess(address & addressMask(bus_status), bus_status);
        conversion_phase_ = ConversionPhase::Idle;
        if (width == 2 && needsDataConversion(address_, bus_status)) {
            conversion_phase_ = ConversionPhase::Data;
            conversion_address_ = address_;
            conversion_lane_ = 0;
            conversion_read_data_ = 0;
            conversion_write_valid_ = false;
        }
    }

    // The CPU drives write data before sampling READY. A converted write must
    // reach both ISA bytes before the CPU's word transfer can complete.
    void driveWriteData(uint16_t value) {
        if (conversion_phase_ != ConversionPhase::Idle && !conversion_write_valid_) {
            conversion_write_data_ = value;
            conversion_write_valid_ = true;
        }
    }

    void tick() {
        _ticks++;
        if (xtide_.enabled()) { xtide_.tick(); }
        if (rtc_) {
            // Each XT bus clock spans three ticks of the 14.31818 MHz crystal.
            rtc_phase_ += 3 * 32768;
            if (rtc_phase_ >= 14318180) {
                rtc_phase_ -= 14318180;
                rtc_->tick();
            }
        }
        cga_.tick3();
        pit_phase_++;

        // Handle PIT updates every 4 CPU cycles.
        if (pit_phase_ == 4) {
            pit_phase_ = 0;
            pit_.tick();
            bool counter0Output = pit_.getOutput(0);
            if (last_counter0_output_ != counter0Output) {
                pic_.setIRQLine(0, counter0Output);
            }
            last_counter0_output_ = counter0Output;

            bool counter1Output = pit_.getOutput(1);
            if (counter1Output && !last_counter1_output_ && !dack0()) {
                dmac_.setDMARequestLine(0, true);
            }
            last_counter1_output_ = counter1Output;

            bool counter2Output = pit_.getOutput(2);
            if (counter2_output_ != counter2Output) {
                counter2_output_ = counter2Output;
                setSpeakerOutput();
                ppi_.setC(5, counter2Output);
                updatePPI();
            }
        }

        if (speaker_cycle_ != 0) {
            --speaker_cycle_;
            if (speaker_cycle_ == 0) {
                speaker_output_ = next_speaker_output_;
                ppi_.setC(4, speaker_output_);
                updatePPI();
            }
        }

        if ((_ticks & 0x3FFF) == 0) {
            // Slow tick = ~3.43ms at 4.77MHz. Good for ticking ms-scale delays.

            // Tick the keyboard. The keyboard needs to be ticked to produce reset bytes after a delay when reset,
            // and to produce type-matic repeat keys.
            kb_.tick();
            if (uint8_t b = 0; ppi_.getB(6) && (pic_.getIRQLines() & 0x02) == 0 && kb_.getScanCode(b)) {
                // PB7 holds the shift register clear and suppresses IRQ1. With
                // the clock running, bytes sent during clear are discarded.
                if (!ppi_.getB(7)) {
                    xtce::log::debug() << std::format("Keyboard generated scancode: {:02X}", b) << std::endl;
                    for (int i = 0; i < 8; ++i) {
                        const auto bit = (b >> i) & 1;
                        ppi_.setA(i, bit != 0);
                    }
                    pic_.setIRQLine(1, true);
                }
            }

            // Tick the FDC. The FDC needs to be ticked to simulate operational delays.
            fdc_.tick();
        }

        // // Handle FDC interrupts
        // if (_fdc.pollIrq()) {
        //     //xtce::log::debug() << "FDC IRQ 6 detected\n" << std::flush;
        //     if (!_lastIRQ6) {
        //         xtce::log::debug() << "FDC IRQ 6 asserted\n" << std::flush;
        //     }
        //     _pic.setIRQLine(6, true);
        //     _lastIRQ6 = true;
        // }
        // else {
        //     _pic.setIRQLine(6, false);
        //     _lastIRQ6 = false;
        // }


        // Set to false to implement 5160s without the U90 fix and 5150s
        // without the U101 fix as described in
        // http://www.vcfed.org/forum/showthread.php?29211-Purpose-of-U90-in-XT-second-revision-board
        bool hasDMACFix = true;

        if (bus_status_ != BusStatus::IoWrite || (address_ & 0x3e0) != 0x000 || !hasDMACFix) {
            last_non_dma_ready_ = nonDMAReady();
        }
        // if (_previousLock && !_lock)
        //     _previousLock = false;
        //_previousLock = _lock;
        switch (dma_state_) {
            case sIdle:
                if (dmac_.getHoldRequestLine()) {
                    dma_state_ = sDREQ;
                }
                break;
            case sDREQ:
                dma_state_ = sHRQ; //(_passiveOrHalt && !_previousLock) ? sHRQ : sHoldWait;
                break;
            case sHRQ:
                //_dmaState = _lastNonDMAReady ? sAEN : sPreAEN;
                if ((passive_or_halt_ || previous_passive_or_halt_) && !lock_ && last_non_dma_ready_ &&
                    dataConversionReady()) {
                    dma_state_ = sAEN;
                }
                break;
            // case sHoldWait:
            //     if (_passiveOrHalt && !_previousLock)
            //         _dmaState = _lastNonDMAReady ? sAEN : sPreAEN;
            //     break;
            // case sPreAEN:
            //     if (_lastNonDMAReady)
            //         _dmaState = sAEN;
            //     break;
            case sAEN:
                dma_state_ = s0;
                break;
            case s0:
                dmac_.setDMARequestLine(0, false);
                dma_state_ = s1;
                break;
            case s1:
                dma_state_ = s2;
                break;
            case s2:
                // Device read/write occurs on S2
                if (dmac_.getActiveChannel() == 2) {
                    // Servicing FDC
                    auto addr = dmaAddressHigh(2) + static_cast<uint32_t>(dmac_.getAddress());

                    if (dmac_.isReading()) {
                        // xtce::log::trace() << std::format("DMAC Channel 2 READ from address {:05X}\n", addr);
                        fdc_.dmaDeviceWrite(peek(addr & 0xFFFFF));
                    }
                    else if (dmac_.isWriting()) {
                        const auto b = fdc_.dmaDeviceRead();
                        // xtce::log::trace() << std::format("DMAC Channel 2 WRITE to address {:02X}->{:05X}\n", b,
                        // addr); DMA uses the same memory map as CPU writes, including CGA VRAM.
                        writeMemoryByte(addr & 0xFFFFF, b);
                    }
                    dmac_.service();
                    if (dmac_.isAtTerminalCount()) {
                        // Notify FDC that DMA operation is complete
                        xtce::log::debug() << std::format(
                            "DMAC Channel 2 terminal count reached at address [{:05X}], page [{:02X}], notifying FDC\n",
                            addr, dma_pages_[2]);
                        fdc_.dmaDeviceEOP();
                    }
                }
                else {
                    dmac_.service();
                }

                dma_state_ = s3;
                break;
            case s3:
                dma_state_ = s4;
                break;
            case s4:
                dma_state_ = sDelayedT1;
                dmac_.dmaCompleted();
                break;
            case sDelayedT1:
                dma_state_ = sDelayedT2;
                cycle_ = 0;
                // A deferred CPU byte selects memory on its delayed T2.
                // Completed accesses must not acquire another wait after DMA.
                cga_ready_cycle_ = 0;
                break;
            case sDelayedT2:
                dma_state_ = sDelayedT3;
                break;
            case sDelayedT3:
                dma_state_ = sIdle;
                break;
            default:
                break;
        }
        previous_passive_or_halt_ = passive_or_halt_;

        last_non_dma_ready_ = nonDMAReady();
        if (conversion_phase_ == ConversionPhase::Idle || (!getAEN() && dmaReady())) {
            ++cycle_;
            if (cga_wait_pending_ && cycle_ == 1 && !getAEN() && dma_state_ != sDelayedT1) {
                // Guessing at data conversion / DMA / CGA interaction here. don't take this as gospel
                cga_ready_cycle_ = 2 + (cga_.memoryWaitTicks() + 2) / 3;
                cga_wait_pending_ = false;
            }
            tickDataConverter();
        }
    }

    bool ready() {
        return dmaReady() && nonDMAReady() && dataConversionReady() &&
            (conversion_phase_ == ConversionPhase::Idle || !getAEN());
    }

    // Complete the native CPU transfer. ISA words were already transferred by
    // the converter while READY was low; reads here consume its latched data.
    // Motherboard RAM and ROM accept either width in the original CPU cycle.
    uint16_t readTransfer(uint32_t address, unsigned width, BusStatus operation) {
        assert(width == 1 || width == 2);
        const uint32_t mask = addressMask(operation);
        address &= mask;
        if (width == 2 && needsDataConversion(address, operation)) {
            assert(conversion_phase_ == ConversionPhase::Complete && address == conversion_address_);
            return conversion_read_data_;
        }
        if (operation == BusStatus::IoRead) {
            assert(width == 1 && address == address_ && operation == bus_status_);
            return read();
        }
        uint16_t value = 0;
        for (unsigned lane = 0; lane < width; ++lane) {
            value |= uint16_t(peek((address + lane) & mask)) << (8 * lane);
        }
        return value;
    }

    void writeTransfer(uint32_t address, uint16_t value, unsigned width, BusStatus operation) {
        assert(width == 1 || width == 2);
        const uint32_t mask = addressMask(operation);
        address &= mask;
        if (width == 2 && needsDataConversion(address, operation)) {
            assert(conversion_phase_ == ConversionPhase::Complete && address == conversion_address_);
            assert(conversion_write_valid_ && value == conversion_write_data_);
            return;
        }
        if (operation == BusStatus::IoWrite) {
            assert(width == 1 && address == address_ && operation == bus_status_);
            write(uint8_t(value));
            return;
        }
        for (unsigned lane = 0; lane < width; ++lane) {
            writeMemoryByte((address + lane) & mask, uint8_t(value >> (8 * lane)));
        }
    }

    void write(uint8_t data) {
        if (bus_status_ == BusStatus::IoWrite) {
            if (rtc_ && address_ == 0x70) {
                rtc_->select(data);
                return;
            }
            if (rtc_ && address_ == 0x71) {
                rtc_->write(data);
                return;
            }
            if (xtide_.handlesPort(uint16_t(address_))) {
                xtide_.writeIO(uint16_t(address_), data);
                return;
            }
            // IO write
            switch (address_ & 0x3e0) {
                case 0x00:
                    dmac_.write(address_ & 0x0f, data);
                    break;
                case 0x20:
                    pic_.write(address_ & 1, data);
                    break;
                case 0x40:
                    pit_.write(address_ & 3, data);
                    break;
                case 0x60:
                    ppi_.write(address_ & 3, data);
                    updatePPI();
                    break;
                case 0x80:
                    // Don't ask me why the DMA page registers are ordered this way.
                    switch (address_) {
                        case 0x87:
                            dma_pages_[0] = data;
                            break;
                        case 0x83:
                            dma_pages_[1] = data;
                            break;
                        case 0x81:
                            xtce::log::debug() << std::format("Write to DMA page register 2: {:02X}\n", data);
                            dma_pages_[2] = data;
                            break;
                        case 0x82:
                            dma_pages_[3] = data;
                            break;
                        default:
                            break;
                    }
                    break;
                case 0xa0:
                    nmi_enabled_ = (data & 0x80) != 0;
                    break;
                case 0x3C0:
                    cga_.writeIO(address_ & 0x0F, data);
                    break;
                case 0x3E0:
                    fdc_.writeIO(address_ & 7, data);
                    break;

                default:
                    break;
            }
        }

        else {
            writeMemoryByte(address_, data);
        }
    }

    uint8_t read() {
        if (bus_status_ == BusStatus::IoRead && xtide_.handlesPort(uint16_t(address_))) {
            return xtide_.readIO(uint16_t(address_));
        }
        if (bus_status_ == BusStatus::InterruptAcknowledge) {
            // Interrupt acknowledge
            const auto i = pic_.interruptAcknowledge();
            if (i != 0xFF && i != 0x08) {
                xtce::log::trace() << "Interrupt acknowledge: vector " << std::hex << static_cast<int>(i) << std::dec
                                   << "\n"
                                   << std::flush;
            }
            return i;
        }
        if (bus_status_ == BusStatus::IoRead) {
            if (rtc_ && (address_ == 0x70 || address_ == 0x71)) {
                return address_ == 0x71 ? rtc_->read() : 0xff;
            }
            // IO read

            // noisy trace debug
            // xtce::log::trace() << "IO read from port " << std::hex << _address << std::dec << "\n" << std::flush;

            // Read from IO port
            switch (address_ & 0x3e0) {
                case 0x00:
                    return dmac_.read(address_ & 0x0f);
                case 0x20:
                    return pic_.read(address_ & 1);
                case 0x40:
                    {
                        const uint8_t b = pit_.read(address_ & 3);
                        // xtce::log::trace() << "PIT read from port " << std::hex << (_address & 3)
                        //     << ": " << std::hex << static_cast<int>(b) << std::dec << "\n";
                        return b;
                    }
                case 0x60:
                    {
                        // xtce::log::trace() << "PPI read from port " << std::hex << (_address & 3) << std::dec <<
                        // "\n";
                        const uint8_t b = ppi_.read(address_ & 3);
                        updatePPI();
                        return b;
                    }
                case 0x80:
                    switch (address_) {
                        case 0x87:
                            return dma_pages_[0];
                        case 0x83:
                            return dma_pages_[1];
                        case 0x81:
                            return dma_pages_[2];
                        case 0x82:
                            return dma_pages_[3];
                        default:
                            break;
                    }
                    break;
                case 0x3C0:
                    return cga_.readIO(address_ & 0x0F);
                case 0x3E0:
                    return fdc_.readIO(address_ & 7);
                default:
                    // xtce::log::trace() << "Unhandled IO read from port " << std::hex << _address << std::dec << "\n";
                    return 0xFF;
            }
        }

        return peek(address_);
    }

    bool interruptPending() { return pic_.interruptPending(); }

    [[nodiscard]] int pitBits() const {
        return (pit_phase_ == 1 || pit_phase_ == 2 ? 1 : 0) + (counter2_gate_ ? 2 : 0) + (pit_.getOutput(2) ? 4 : 0);
    }

    void setPassiveOrHalt(const bool v) { passive_or_halt_ = v; }

    [[nodiscard]] bool getAEN() const {
        return dma_state_ == sAEN || dma_state_ == s0 || dma_state_ == s1 || dma_state_ == s2 || dma_state_ == s3 ||
            dma_state_ == sWait || dma_state_ == s4;
    }

    [[nodiscard]] uint8_t getDMA() const { return dmac_.getRequestLines() | (dack0() ? 0x10 : 0); }

    [[nodiscard]] BusStatus getBusOperation() const {
        switch (dma_state_) {
            case s2:
                return BusStatus::MemoryRead;
            case s3:
                return BusStatus::IoWrite;
            default:
                return BusStatus::Passive;
        }
    }

    [[nodiscard]] bool getDMAS3() const { return dma_state_ == s3; }
    [[nodiscard]] bool getDMADelayedT2() const { return dma_state_ == sDelayedT2; }

    [[nodiscard]] uint32_t getDMAAddress() const {
        return dmaAddressHigh(dmac_.getActiveChannel()) + dmac_.getAddress();
    }

    void setLock(bool lock) { lock_ = lock; }
    [[nodiscard]] uint8_t getIRQLines() const { return pic_.getIRQLines(); }

    [[nodiscard]] uint8_t getDMAS() const {
        if (dma_state_ == sAEN || dma_state_ == s0 || dma_state_ == s1 || dma_state_ == s2 || dma_state_ == s3 ||
            dma_state_ == sWait) {
            return 3;
        }
        if (dma_state_ == sHRQ || dma_state_ == sHoldWait || dma_state_ == sPreAEN) {
            return 1;
        }
        return 0;
    }

    [[nodiscard]] uint8_t getCGA() const { return cga_.masterClockPhase() >> 2; }

private:
    enum class ConversionPhase
    {
        Idle,
        Data,
        Recovery,
        NextByte,
        Complete
    };

    static uint32_t addressMask(BusStatus operation) {
        return operation == BusStatus::IoRead || operation == BusStatus::IoWrite ? 0xffff : 0xfffff;
    }

    bool isIsaMemory(uint32_t address) const {
        if (address < ram_.size()) {
            return false;
        }
        // Split chips occupy native sockets. A lone chip still selects the
        // word, with the other lane returning open bus. Linear options use ISA.
        const auto kind = romKind(address);
        return kind == RomKind::Option || (kind == RomKind::Empty && romKind(address ^ 1) != RomKind::Chip);
    }

    bool needsDataConversion(uint32_t address, BusStatus operation) const {
        if (operation == BusStatus::IoRead || operation == BusStatus::IoWrite) {
            return true;
        }
        if (operation == BusStatus::MemoryRead || operation == BusStatus::MemoryWrite ||
            operation == BusStatus::InstructionFetch) {
            return isIsaMemory(address) || isIsaMemory((address + 1) & 0xfffff);
        }
        return false;
    }

    void startByteAccess(uint32_t address, BusStatus operation) {
        address_ = address;
        bus_status_ = operation;
        cycle_ = 0;
        cga_wait_pending_ = address >= CGA_ADDRESS && address < CGA_ADDRESS + CGA_APERTURE_SIZE &&
            (operation == BusStatus::MemoryRead || operation == BusStatus::MemoryWrite ||
             operation == BusStatus::InstructionFetch);
        cga_ready_cycle_ = 0;
    }

    bool dataConversionReady() const {
        return conversion_phase_ == ConversionPhase::Idle || conversion_phase_ == ConversionPhase::Complete;
    }

    void tickDataConverter() {
        switch (conversion_phase_) {
            case ConversionPhase::Data:
                {
                    // T1 and T2 precede the data phase. I/O can also add Tw through
                    // nonDMAReady(); memory on ISA uses the same byte sequencing.
                    const bool writing = bus_status_ == BusStatus::IoWrite || bus_status_ == BusStatus::MemoryWrite;
                    if (cycle_ < 2 || !nonDMAReady() || (writing && !conversion_write_valid_)) {
                        return;
                    }
                    if (writing) {
                        write(uint8_t(conversion_write_data_ >> (8 * conversion_lane_)));
                    }
                    else {
                        conversion_read_data_ |= uint16_t(read()) << (8 * conversion_lane_);
                    }
                    conversion_phase_ = conversion_lane_ == 0 ? ConversionPhase::Recovery : ConversionPhase::Complete;
                    break;
                }
            case ConversionPhase::Recovery:
                // Finish the low byte's T4 before starting the high byte's T1.
                conversion_phase_ = ConversionPhase::NextByte;
                break;
            case ConversionPhase::NextByte:
                conversion_lane_ = 1;
                startByteAccess((conversion_address_ + 1) & addressMask(bus_status_), bus_status_);
                conversion_phase_ = ConversionPhase::Data;
                break;
            default:
                break;
        }
    }

    void writeMemoryByte(uint32_t address, uint8_t data) {
        if (address < ram_.size()) {
            ram_[address] = data;
        }
        else if (address >= CGA_ADDRESS && address < CGA_ADDRESS + CGA_APERTURE_SIZE) {
            cga_.writeMem(address - CGA_ADDRESS, data);
        }
    }

    [[nodiscard]] bool dmaReady() const {
        if (dma_state_ == s1 || dma_state_ == s2 || dma_state_ == s3 || dma_state_ == sWait || dma_state_ == s4 ||
            dma_state_ == sDelayedT1 || dma_state_ == sDelayedT2 /*|| _dmaState == sDelayedT3*/) {
            return false;
        }
        return true;
    }

    [[nodiscard]] bool nonDMAReady() const {
        if (bus_status_ == BusStatus::IoRead || bus_status_ == BusStatus::IoWrite) {
            return cycle_ > 2; // System board adds a wait state for onboard IO devices
        }
        // Before T2 there is no MEMR/MEMW strobe; DMA can still steal T1.
        // A pending selection during DMA stays unready until delayed T2.
        return cga_wait_pending_ ? cycle_ == 0 : cycle_ >= cga_ready_cycle_;
    }

    [[nodiscard]] bool dack0() const {
        return dma_state_ == s1 || dma_state_ == s2 || dma_state_ == s3 || dma_state_ == sWait;
    }

    void setSpeakerOutput() {
        const bool o = !(counter2_output_ && speaker_mask_);

        const auto pit_ticks = pit_.getTicks();
        // Headless execution may not attach an audio output callback.
        if (speaker_callback_) {
            speaker_callback_(pit_ticks, counter2_output_, speaker_mask_);
        }

        if (next_speaker_output_ != o) {
            if (speaker_output_ == o) {
                speaker_cycle_ = 0;
            }
            else {
                speaker_cycle_ = o ? 3 : 2;
            }
            next_speaker_output_ = o;
        }
    }

    void updatePPI() {
        // Apply keyboard control lines at the port access, so even a short
        // acknowledge pulse clears the shift register before the next read.
        const bool kb_disabled = !ppi_.getB(6);
        if (kb_disabled != last_kb_disabled_) {
            kb_.setClockLineState(!kb_disabled);
            last_kb_disabled_ = kb_disabled;
        }
        if (ppi_.getB(7)) {
            // Clear is level-sensitive, not just a rising-edge action.
            pic_.setIRQLine(1, false);
            for (int i = 0; i < 8; ++i) {
                ppi_.setA(i, false);
            }
        }

        const bool speakerMask = ppi_.getB(1);
        if (speakerMask != speaker_mask_) {
            speaker_mask_ = speakerMask;
            setSpeakerOutput();
        }
        counter2_gate_ = ppi_.getB(0);
        pit_.setGate(2, counter2_gate_);

        if (!ppi_.getB(3)) {
            // Present switches 1 to 4
            ppi_.setC(0, (dip_switch1_ & 0x01) != 0);
            ppi_.setC(1, (dip_switch1_ & 0x02) != 0);
            ppi_.setC(2, (dip_switch1_ & 0x04) != 0);
            ppi_.setC(3, (dip_switch1_ & 0x08) != 0);
        }
        else {
            // Present switches 5 to 8
            ppi_.setC(0, (dip_switch1_ & 0x10) != 0);
            ppi_.setC(1, (dip_switch1_ & 0x20) != 0);
            ppi_.setC(2, (dip_switch1_ & 0x40) != 0);
            ppi_.setC(3, (dip_switch1_ & 0x80) != 0);
        }
    }

    [[nodiscard]] uint32_t dmaAddressHigh(const int channel) const {
        // The XT DMA controller drives only A16-A19 above its 16-bit address.
        return static_cast<uint32_t>(dma_pages_[channel & 3] & 0x0f) << 16;
    }

    enum DMAState
    {
        sIdle,
        sDREQ,
        sHRQ,
        sHoldWait,
        sPreAEN,
        sAEN,
        s0,
        s1,
        s2,
        s3,
        sWait,
        s4,
        sDelayedT1,
        sDelayedT2,
        sDelayedT3,
    };

    static constexpr uint32_t kAddressSpace = 1u << 20;
    enum class RomKind : uint8_t { Empty, Bios, Option, Chip };
    struct RomByte {
        uint8_t data{};
        RomKind kind = RomKind::Empty;
    };
    RomKind romKind(uint32_t address) const {
        return address >= rom_base_ && address < kAddressSpace ? rom_[address - rom_base_].kind : RomKind::Empty;
    }
    void configureMemory(const MachineConfig& config);
    void mapRom(uint32_t base, std::span<const uint8_t> image, RomKind kind, unsigned stride = 1);
    std::vector<uint8_t> ram_;
    std::vector<RomByte> rom_;
    uint32_t rom_base_{};
    uint32_t bios_size_{};
    bool embedded_xub_ = true;
    uint32_t address_;
    BusStatus bus_status_;
    int cycle_;
    bool cga_wait_pending_ = false;
    int cga_ready_cycle_ = 0;
    ConversionPhase conversion_phase_ = ConversionPhase::Idle;
    uint32_t conversion_address_ = 0;
    unsigned conversion_lane_ = 0;
    uint16_t conversion_read_data_ = 0;
    uint16_t conversion_write_data_ = 0;
    bool conversion_write_valid_ = false;
    DMAC dmac_;
    PIC pic_;
    PIT pit_;
    PPI ppi_;
    CGA cga_;
    FDC fdc_;
    std::unique_ptr<RTC> rtc_;
    uint32_t rtc_phase_ = 0;
    xtce::XtIdeController xtide_;
    Keyboard kb_;
    uint8_t dip_switch1_{};
    int pit_phase_;
    bool last_counter0_output_;
    bool last_irq6_{false};
    bool last_counter1_output_;
    bool counter2_output_;
    bool counter2_gate_;
    bool speaker_mask_;
    bool speaker_output_;
    bool next_speaker_output_;
    uint16_t dma_address_;
    int dma_cycles_;
    int dma_type_;
    int speaker_cycle_;
    uint8_t dma_pages_[4];
    bool nmi_enabled_;
    bool passive_or_halt_;
    DMAState dma_state_;
    bool lock_;
    bool previous_passive_or_halt_;
    bool last_non_dma_ready_;
    bool last_kb_disabled_{true};
    PcSpeakerCallback speaker_callback_{nullptr};
    uint64_t _ticks{0};
};
