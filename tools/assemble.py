#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Assemble one converted upstream .S file into an ELF object.

    assemble.py --binutils PREFIX -o OUT -- clang ARGS... file.S

Runs the compiler, then renames every global `_name` to `name`, which is what
C and C++ call it in ELF. An undefined assembler-local label (`L...`) would be
an error in Mach-O and a silent undefined symbol in ELF, so it is an error
here too.
"""
import argparse
import os
import subprocess
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binutils", required=True)
    parser.add_argument("-o", "--output", required=True)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    raw = args.output + ".raw"
    subprocess.run(command + ["-c", "-o", raw], check=True)
    listing = subprocess.run([args.binutils + "nm", raw], check=True,
                             capture_output=True, text=True).stdout
    renames, stray = [], []
    for line in listing.splitlines():
        kind, name = line.split()[-2:]
        if kind == "U" and not name.startswith("_"):
            stray.append(name)
        if name.startswith("_") and (kind.isupper() or kind in "vw"):
            renames.append(f"{name} {name[1:]}")
    if stray:
        sys.exit(f"{args.output}: undefined labels: {' '.join(stray[:10])}"
                 f" ({len(stray)} in all)")
    with tempfile.NamedTemporaryFile("w", suffix=".syms", delete=False) as table:
        table.write("\n".join(renames) + "\n")
    try:
        subprocess.run([args.binutils + "objcopy",
                        f"--redefine-syms={table.name}", raw, args.output],
                       check=True)
    finally:
        os.unlink(table.name)
        os.unlink(raw)
    return 0


if __name__ == "__main__":
    sys.exit(main())
