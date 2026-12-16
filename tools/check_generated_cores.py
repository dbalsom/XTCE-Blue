"""Compare fresh marty_codegen C++ exports with XTCE-Blue's CPU cores."""

import argparse
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CORE = ROOT / "src" / "core"

def check(generator):
    differences = []

    def compare(local, source):
        if not local.is_file() or not source.is_file():
            differences.append(f"Missing file: {local if not local.is_file() else source}")
        elif local.read_text(encoding="utf-8") != source.read_text(encoding="utf-8"):
            differences.append(f"Differs: {local.relative_to(ROOT)}")

    with tempfile.TemporaryDirectory() as temp:
        for family, directory in [("808x", "generated_808X"), ("vx0", "generated_VX0")]:
            export = Path(temp) / family

            subprocess.run(
                ["cargo", "run", "--quiet", "--locked", "--", "--cpu", family,
                 "--generator", "cpp", "--output-dir", str(export)],
                cwd=generator, check=True,
            )

            sources = {file.name: file for file in export.iterdir() if file.is_file()}

            # The Intel CLI emits only the tables and dispatch. Its runtime is a separate, hand-written template.
            if family == "808x":
                sources["GeneratedCpu.h"] = generator / "cpp/808x/GeneratedCpu.h"

            local_dir = CORE / directory

            # Cpu.h adapts the generated runtime to XTCE's motherboard bus.
            local_names = {p.name for p in local_dir.iterdir() if p.is_file() and p.name != "Cpu.h"}

            for name in sorted(local_names | sources.keys()):
                compare(local_dir / name, sources.get(name, export / name))

    for name in ("IntelFlagsWriteback.h", "PrefetchQueue.h", "execution_control.h"):
        compare(CORE / name, generator / "cpp/808x" / name)

    compare(CORE / "cpu_types.h", generator / "cpp/cpu_types.h")
    return differences


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--generator", type=Path, default=ROOT.parent / "marty_codegen")
    args = parser.parse_args()
    differences = check(args.generator.resolve())
    if differences:
        raise SystemExit("\n".join(differences))

    print("Intel 808x and NEC Vx0 C++ cores match marty_codegen.")
