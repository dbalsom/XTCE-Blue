![XTCE-Blue Logo](/images/XTCE-Blue_Logo_01.svg)

XTCE-Blue is a cycle-accurate IBM PC emulator with microcode-based, cycle-exact emulation of the Intel 8088 and NEC V20 CPUs.

It started as a fork of [reenigne's XTCE 8088 CPU emulation core](https://github.com/reenigne/reenigne/tree/master/8088/xtce)
providing video emulation, an SDL3 interface and an ImGui-based debugger. Several bugs within XTCE were also fixed.

It eventually incorporated [my own microcode disassembly]([https://github.com/dbalsom/x86_microcode](https://github.com/dbalsom/x86_microcode/tree/main/v20)) of the NEC V20 and V30 microcode and research into bus timings.

XTCE-Blue integrates several device implementations ported from [MartyPC](https://github.com/dbalsom/martypc), including its precise, overscan-aware CGA emulation.

XTCE-Blue is one of the very few PC emulators that can run the final 'lake' effect in the demo [Area 5150](https://www.pouet.net/prod.php?which=91938).

![8088mph_01](/images/8088mph_01.png)
![area5150_01](/images/lake_effect_01.png)

## V20/V30 support

XTCE-Blue now has microcode-based V20 and V30 emulation, the results of the [successful decoding of the NEC V20 microcode](https://martypc.blogspot.com/2026/09/decoding-nec-v20-microcode.html).

8080 emulation mode is supported and has been validated with `8080EXER.COM` against a real V20 CPU.

## Goals
 - Create a clean, well-commented C++ reference emulator for cycle-accurate emulation of the IBM PC/XT.
 - Demonstrate a modern debugging GUI with ImGui for a PC emulator
 - Run 8088 MPH and Area 5150!

## Non-Goals

 - Be a long-term project
   - I don't intend to give up development of my flagship emulator, [MartyPC](https://github.com/dbalsom/martypc). 
     MartyPC has over three years of blood sweat and tears poured into it, and I will continue to improve it into the future.
   - Once XTCE-Blue has proven accurate enough to run the ultimate gauntlet of Area 5150, development on it will likely stop. 
     - You are encouraged to submit PRs to improve the emulator's accuracy, but issues lacking a PR will unlikely be addressed.
     - You are strongly encouraged to fork the entire project to make the emulator of your dreams!

## Debugger Features

 - CPU status display with registers, flags, prefetch queue contents, microcode state and more
   - Stepping by CPU cycle or by instruction boundaries (a bit glitchy still).
   - Single code execution breakpoint (CS:IP)
 - Memory viewer
 - VRAM viewer
 - Stack display
 - Instruction disassembly display
 - Video card status display
 - 
## Hardware Implementation Status

Currently, XTCE-Blue has emulation of the following devices:

 - Microcode-based Intel 8088/8086 CPU
 - Microcode-based NEC V20/V30 CPU
 - Intel 8253 Programmable Interrupt Timer
 - Intel 8259 Programmable Interrupt Controller
 - Intel 8255 Programmable Peripheral Interface
 - Intel 8237 Programmable DMA Controller
 - IBM Color Graphics Adapter
 - IBM Floppy Disk Controller (NEC u765) 
 - XT-IDE revision 2 controller with two ATA PIO drives
 - IBM Model F Keyboard

What it is currently lacking:

 - Serial Port(s)
 - Parallel Ports(s)
 - Game Port

## CPU core selection

The default CPU core is **generated-8088**. The **generated** core compiles Intel microcode
into a C++ word switch. The hope was that this would be significantly faster than microcode interpretation; 
unfortunately it isn't. It's still slightly faster though due to ALU call specialization.

The original **interpreted** core from XTCE remains available with `--cpu-core interpreted`:

You can select the core at runtime via:

```
xtce-blue --cpu-core interpreted --cpu-model 8088 
xtce-blue --cpu-core interpreted --cpu-model 8086
xtce-blue --cpu-core generated --cpu-model 8088
xtce-blue --cpu-core generated --cpu-model 8086
xtce-blue --cpu-core generated --cpu-model v20
xtce-blue --cpu-core generated --cpu-model v30
```

## Single-step tests

XTCE-Blue passes my [8088](https://github.com/SingleStepTests/8088), 
[8086]([8088](https://github.com/SingleStepTests/8086) and [V20](https://github.com/SingleStepTests/v20)
SingleStepTest CPU test suites, 100%, for every cycle trace, including all undefined flags.

You can run a SST suite with `run-tests --test-path <file-or-directory> --test-max 0`.
For every CPU core, `--test-mode architecture` checks registers, all FLAGS bits,
final RAM, and the ordered memory and I/O accesses. `--test-mode cycles` also
checks clock timing and bus/queue signals.

All cores replay MOO 1.2 captures through the recorded instruction boundaries,
including multi-instruction sequences and cycle-timed interrupts. In both modes
the runner drives `READY` from the first recorded clock, so the CPU inserts
wait states for stalled transfers. Each `INTA` read returns the low byte
recorded when that transfer completed. For example, Acid88 supplies `FFh`
on the first acknowledge and `08h` on the second. Older files run with
`READY` high and use the default `20h` interrupt response.
Omit `--opcode-start` and `--opcode-end` for named captures such as Acid88.

For the Intel 8086 v2 corpus, select either 8086 core and point the runner at
`v2` or `v2_undefined`.

```sh
xtce-blue --cpu-model 8088 run-tests --test-path /path/to/8088/v3/acid88/acid88.MOO.gz --test-mode cycles --test-max 0
xtce-blue --cpu-model 8086 run-tests --test-path /path/to/8086/v2 --test-mode cycles --test-max 0
xtce-blue --cpu-model 8086 run-tests --test-path /path/to/8086/v2_undefined --test-mode cycles --test-max 0
xtce-blue --cpu-model v30 run-tests --test-path /path/to/v30/v1/full --test-mode cycles --test-max 0
```

### Optional NEC minimal suites in CTest

With `XTCE_BUILD_TESTS=ON`, set either or both paths to the local `minimal`
directories for V20 v2 and V30 v1. Leave a path empty to omit that test.
The standalone tests need no SST files.

```sh
cmake -S . -B build -DXTCE_BUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Release \
  -DXTCE_V20_SST_MINIMAL_DIR=/path/to/v20/v2/minimal \
  -DXTCE_V30_SST_MINIMAL_DIR=/path/to/v30/v1/minimal
cmake --build build --config Release --target xtce-blue
ctest --test-dir build -C Release -L sst --output-on-failure
```

`sst_v20_minimal` and `sst_v30_minimal` run every case in cycle mode. They pass
`--include-tin-instruction` to include the instruction-timed interrupt captures
that `run-tests` skips by default. Each test fails if the runner reports any mismatch.

## Floppy Image mounting

Use `--floppy0` to mount a raw floppy image in drive A: before booting:

```
xtce-blue --cpu-core generated --cpu-model v20 --floppy0 "path/to/Disk01.img"
```

## Hard disk image mounting

Use `--hdd0` and optionally `--hdd1` to mount fixed VHD images as the XTIDE
primary and secondary drive before booting:

```
xtce-blue --hdd0 "path/to/dos.vhd"
xtce-blue --cpu-model v20 --hdd0 "dos.vhd" --hdd1 "data.vhd"
```

Guest write are immediately written to the VHD with no buffering. 

To protect an image, set its filesystem read-only attribute or remove write
permissions before mounting it. Such images remain readable and guest writes 
return a disk error. There is no separate emulator write-protection option.
Access mode is determined at mount time.

Supplying either HDD option enables the controller at I/O address `300h` and
the embedded XUB r631 ROM at `C8000h`. Both drives are autodetected.

Without HDD options the controller and ROM are absent.

Only fixed VHD images with 512-byte sectors are supported. Dynamic VHDs and
raw HDD images (.IMG) are not supported.

See [XUB firmware README](firmware/xub/README.md) for details on the bundled XUB.

# Special Thanks To:

 - reenigne for creating XTCE, and decoding the 8088/8086 microcode
 - Ken Shirriff for his invaluable analysis of the 8088/8086 silicon
 - dreNorteR for his extensive assistance decoding the V20/V30 microcode
 - Omar Cornut for the excellent Dear ImGui library
 - Blargg for the Blip_Buffer waveform synthesis library
 - 640KB for the excellent [GLaBIOS](https://glabios.org/)- 
 - The XTIDE Universal BIOS Team for the excellent XUB BIOS