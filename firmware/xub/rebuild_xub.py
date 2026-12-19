#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (C) 2026-2027 Daniel Balsom

"""Assemble the XTCE-Blue XT option ROM and package the corresponding XUB source."""

import argparse
import hashlib
import re
import subprocess
import tempfile
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile

HERE = Path(__file__).resolve().parent
SOURCE_TREE = HERE / "source"
BIOS = SOURCE_TREE / "XTIDE_Universal_BIOS"
ROM_SIZE = 12288


def xt_options():
    """Use XUB's include paths and large XT defines without requiring make."""
    variables = {}
    for line in (BIOS / "makefile").read_text().splitlines():
        match = re.match(r"(\w+)\s*(\+?=)\s*(.*)", line)
        if match:
            name, operation, value = match.groups()
            value = value.partition("#")[0].strip()
            if operation == "+=":
                value = (variables.get(name, "") + " " + value).strip()
            variables[name] = value

    def expand(value):
        return re.sub(r"\$\((\w+)\)", lambda m: expand(variables[m[1]]), value)

    for path in expand(variables["HEADERS"]).split():
        yield "-I" + path
    for flag in expand(variables["DEFINES_XT_LARGE"]).split():
        yield "-D" + flag

def assemble(nasm):
    with tempfile.TemporaryDirectory(prefix="xtce-xub-") as temp:
        binary = Path(temp) / "ide_xtl.bin"
        command = [
            nasm, "Src/Main.asm", "-f", "bin", "-Ox",
            "-D__DATE__=\"2025-02-01\"",  # Keep the ROM identical across builds.
            f"-DBIOS_SIZE={ROM_SIZE}", "-DXTCE_BLUE", *xt_options(), "-o", str(binary),
        ]
        subprocess.run(command, cwd=BIOS, check=True)
        data = bytearray(binary.read_bytes())

    if data[:3] != bytes((0x55, 0xAA, ROM_SIZE // 512)) or data[6:12] != b"XUB210":
        raise ValueError("unexpected XUB XT ROM header")

    # One XT-IDE rev 2 controller at 0300h/0308h, IRQ disabled, floppy first.
    if data[0x48:0x4A] != bytes([1, 0]) or data[0x4E:0x54] != bytes.fromhex("00 03 08 03 08 00"):
        raise ValueError("unexpected XUB XT controller configuration")
    if data[0x54:0x56] != bytes.fromhex("1c 00") or data[0x5A:0x5C] != bytes.fromhex("1c 00"):
        raise ValueError("expected automatic translation and block mode for both drives")
    if len(data) >= ROM_SIZE:
        raise ValueError("no room for the option ROM checksum")

    data.extend(bytes(ROM_SIZE - len(data)))
    data[-1] = (-sum(data)) & 0xFF
    return data

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--nasm", default="nasm")
    parser.add_argument(
        "--source-archive", type=Path,
        default=HERE.parent.parent / "packaging/xub/xub-r631-source.zip",
        help="destination ZIP for binary distributions",
    )
    args = parser.parse_args()

    if args.output.resolve() == args.source_archive.resolve():
        parser.error("--output and --source-archive must be different files")

    data = assemble(args.nasm)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(data)
    print(f"{args.output}: {len(data)} bytes, SHA-256 {hashlib.sha256(data).hexdigest()}")

    args.source_archive.parent.mkdir(parents=True, exist_ok=True)
    outputs = {args.output.resolve(), args.source_archive.resolve()}
    with ZipFile(args.source_archive, "w", ZIP_DEFLATED) as archive:
        archive.write(__file__, "rebuild_xub.py")
        for path in sorted(SOURCE_TREE.rglob("*")):
            if path.is_file() and path.resolve() not in outputs:
                archive.write(path, path.relative_to(HERE))
    print(f"Packaged XUB source in {args.source_archive}")

if __name__ == "__main__":
    main()
