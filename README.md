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
 - Motorola MC146818 RTC with battery-backed CMOS RAM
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

## Machine configuration

Copy [xtce.example.toml](xtce.example.toml) to `xtce.toml` or select a file for one run.

```sh
xtce-blue --config machines/dos/xtce.toml
xtce-blue --config machines/dos/xtce.toml --floppy0 install.img --benchmark
```

Without `--config`, XTCE checks the working directory and then the application
directory for `xtce.toml`. If neither exists, it checks the same directories
for `xtce.default.toml`. The first match supplies all settings. Omitted settings
use the built-in defaults. XTCE can start without any configuration file.

Paths in TOML are relative to the file containing them. The options `--bios`,
`--floppy0`, `--floppy1`, `--hdd0` and `--hdd1` override individual image paths
for one run and use the working directory. The GUI and `--benchmark` use the
same settings. The `run-tests` subcommand skips machine configuration.

```toml
[memory]
conventional_kib = 640

[storage]
floppy0_type = '360k'
floppy1_type = 'none'
# floppy0 = 'floppy/boot.img'
# device0_vhd = 'hdd/system.vhd'
# device1_vhd = 'hdd/data.vhd'
# nvram = 'state/xt.nvram'
```

### RAM and ROMs

`memory.conventional_kib` sets the amount of RAM starting at address zero, in
whole KiB from 0 to 736. The default of 736 provides memory all the way up to
the start of CGA memory at `0xB8000`. This is incompatible with an MDA card.

The default system BIOS is GLaBIOS, which is embedded. 

Use `[bios]` with `path` for a linear image (16 bytes to 64 KiB), or `even` and
`odd` for equal-sized chip dumps for 16-bit systems.

The image ends at `0xFFFFF`. An optional `address` maps it at another
base as well, keeping the reset vector available. Split BIOS images require
an even base.

Add a `[[rom]]` table for each read-only option ROM. Give a 20-bit `address`
and either a linear `path` or one or both of `even` and `odd`. Each chip starts
at the first address of its parity at or above the base and supplies every
other byte. Split chips use native word transfers on 16-bit CPUs. Linear
options use the 8-bit ISA bus. Mappings must fit the address space and leave
RAM, CGA and other ROM bytes clear.

```toml
[bios]
path = 'roms/system.bin'

[[rom]]
address = 0xD0000
path = 'roms/option.bin'
```

### CMOS NVRAM

Set `storage.nvram` to enable an AT-compatible clock and 64-byte CMOS image
at ports `70h` and `71h`. XTCE creates a missing file and its parent directories,
initializes the clock from local time, and advances it across restarts. At startup
XTCE updates the drive types, equipment byte, conventional memory size and
checksum. Guest writes survive reset and exit. The XT has no IRQ8 line, so
software must poll the clock. Omit `nvram` to keep the original XT port decoding.

## Floppy image mounting

Use `storage.floppy0` and `storage.floppy1` or the corresponding command-line
options to mount raw floppy images in drives A and B before booting.

```
xtce-blue --cpu-core generated --cpu-model v20 --floppy0 "path/to/Disk01.img"
xtce-blue --floppy0 boot.img --floppy1 data.img
```

Use `storage.floppy0_type` and `storage.floppy1_type` to set the drive types
independently. Omit the type to accept any of the supported image sizes.

To swap disks while XTCE is running, drag a single floppy image into the
window and release it over the highlighted drive. If your system doesn't
report the drag position, click a drive after dropping the image or press
Esc to cancel.

The Media menu can replace, eject or change write protection on either drive.
Images start write-protected. Floppy writes stay in memory.

| Type | Supported raw image sizes in KiB |
| --- | --- |
| `'360k'` | 160, 180, 320, 360 |
| `'1.2m'` | 160, 180, 320, 360, 1200 |
| `'720k'` | 720 |
| `'1.44m'` | 720, 1440 |
| `'none'` | Drive disabled |

## Hard disk image mounting

Use `storage.device0_vhd` and `storage.device1_vhd` or `--hdd0` and `--hdd1`
to mount fixed VHD images as either drive 0 or drive 1, respectively.

```
xtce-blue --hdd0 "path/to/dos.vhd"
xtce-blue --cpu-model v20 --hdd0 "dos.vhd" --hdd1 "data.vhd"
```

Guest writes update the VHD immediately, there is no buffering or write-
confirmation.

To protect an image, set its filesystem read-only attribute or remove write
permissions before mounting it. Such images remain readable and guest writes 
return a disk error. There is no separate emulator write-protection option.
Access mode is determined at mount time.

Mounting either VHD enables the controller at I/O address `300h` and the
embedded XUB r631 ROM at `C8000h`. Both drives are autodetected. An explicit
ROM at `C8000h` replaces the entire embedded ROM. Without a VHD, the controller
and embedded ROM are absent.

Only fixed VHD images with 512-byte sectors are supported. Dynamic VHDs and
raw HDD images (.IMG) are not supported.

See [XUB firmware README](firmware/xub/README.md) for details on the bundled XUB.

# Special Thanks To:

 - reenigne for creating XTCE, and decoding the 8088/8086 microcode
 - Ken Shirriff for his invaluable analysis of the 8088/8086 silicon
 - dreNorteR for his extensive assistance decoding the V20/V30 microcode
 - Omar Cornut for the excellent Dear ImGui library
 - Blargg for the Blip_Buffer waveform synthesis library
 - Mark Gillard for [toml++](https://github.com/marzer/tomlplusplus)
 - 640KB for the excellent [GLaBIOS](https://glabios.org/)- 
 - The XTIDE Universal BIOS Team for the excellent XUB BIOS
