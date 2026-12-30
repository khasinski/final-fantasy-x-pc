#!/usr/bin/env python3
"""Compare the alignment that Clang assumes for the game's variables with their real addresses.

    python3 tests/check_x64_align.py BUILD_FOLDER

The variables lie where the PS2 had them (port/data/ee_symbols.S), often not on a multiple of 16. On x86-64 Clang takes
every array of 16 bytes or more to be aligned to 16 and may use movaps, which faults. Such a declaration needs
FFX_EE_ALIGN(n). This compiles every unit of an x86-64 Clang build to LLVM IR, without optimization, and reads the
alignment from there, so it does not depend on which instructions the optimizer happened to choose.
Alignment assumed through a pointer cast is not covered: that needs a run on a real x86-64 processor (Rosetta and
some emulators do not fault).
"""
import json, os, re, shlex, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
GLOBAL = re.compile(r'^@"?([\w.]+)"? = external .*?global .*, align (\d+)', re.M)


def assumed(entry):
    args = shlex.split(entry["command"])
    at = args.index("-o")
    del args[at:at + 2]
    args.remove("-c")
    args += ["-S", "-emit-llvm", "-Xclang", "-disable-llvm-passes", "-o", "-"]
    run = subprocess.run(args, cwd=entry["directory"], capture_output=True, text=True)
    return entry["file"], run.returncode, run.stderr, [(n, int(a)) for n, a in GLOBAL.findall(run.stdout)], \
        'target triple = "x86_64' in run.stdout


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    text = (ROOT / "port/data/ee_symbols.S").read_text()
    address = {n: int(a, 16) for n, a in re.findall(r'^\s*at \w+, "([^"]+)", (0x[0-9a-fA-F]+)', text, re.M)}
    units = [e for e in json.loads((Path(sys.argv[1]) / "compile_commands.json").read_text()) if e["file"].endswith(".c")]
    seen, wrong = set(), {}
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        for file, code, errors, variables, x64 in pool.map(assumed, units):
            if code or not x64:
                sys.exit(f"check_x64_align: {file}: " + (errors if code else "not an x86-64 Clang build"))
            for name, align in variables:
                if name in address:
                    seen.add(name)
                    if address[name] % align:
                        wrong.setdefault(name, (align, os.path.relpath(file, ROOT)))
    for name, (align, file) in sorted(wrong.items()):
        real = address[name] & -address[name]
        print(f"  {name} at {address[name]:#x}: aligned to {real}, Clang assumes {align} ({file})")
    if not seen:
        sys.exit("check_x64_align: no variable of the game found")
    print(f"check_x64_align: {len(units)} units, {len(seen)} variables, {len(wrong)} wrong")
    return bool(wrong)


if __name__ == "__main__":
    sys.exit(main())
