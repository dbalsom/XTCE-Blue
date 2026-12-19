# Embedded XTIDE Universal BIOS

## Source and license

[`source/`](source/) contains the BIOS, assembly library and build tools from revision 631 of the
[upstream SVN repository](https://www.xtideuniversalbios.org/svn/xtideuniversalbios/trunk).

The `XTCE_BLUE` build flag selects the XTCE-Blue controller and boot settings in
[`Main.asm`](source/XTIDE_Universal_BIOS/Src/Main.asm). Without that flag the upstream defaults apply.

XUB is copyright 2009–2010 Tomi Tilli and the XTIDE Universal BIOS Team.
See the [GPL-2.0-or-later license](source/license.txt) and [copyright notices](source/Copyrights.txt).

## Rebuilding

With Python 3 and NASM on your path, run this from the repository root.

```sh
python firmware/xub/rebuild_xub.py --output build/ide_xtl.bin
```

The script uses the upstream `DEFINES_XT_LARGE` settings, the checked-in revision and a fixed
build date. It validates the configuration, pads the ROM with zeros, sets the option  ROM checksum
and prints the final SHA-256.

The script also packages the source tree and rebuild script in
`packaging/xub/xub-r631-source.zip`. Use `--source-archive` to choose another destination
and `--nasm` to specify the assembler path.

To rebuild from the ZIP alone, extract it and run this in the extracted directory.

```sh
python rebuild_xub.py --output ide_xtl.bin --source-archive rebuilt-source.zip
```

To rebuild the boot test fixture separately, run
`nasm -f bin tests/fixtures/xtide_boot.asm -o build/xtide_boot.bin`.
