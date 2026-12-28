#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Convert Kernarium's Mach-O arm64 assembly to ELF.

The upstream sources stay untouched. This writes converted copies of a
directory tree's .S/.inc/.h files, keeping their relative layout so their
relative #includes still resolve. Only the object-format directives change:

  * `__SEG,__sect,...` section names become ELF section names
  * `.private_extern` becomes `.hidden`

and, for a console build, the counter that the gadgets read becomes the
physical one (--counter; host/compat/include/ounce_host_counter.h says why).

Symbols keep Mach-O's leading underscore here, because upstream uses `_uml_x`
and `uml_x` as two namespaces and renames only one of them with the
preprocessor. tools/assemble.py drops the underscore from the object's symbol
table afterwards. No other instruction is touched.
"""
import argparse
import pathlib
import re
import sys

TEXT = re.compile(r"__TEXT\s*,\s*__(\w+)(?:\s*,\s*[\w+]+)*")
DATA = re.compile(r"__DATA(?:_CONST)?\s*,\s*__(\w+)(?:\s*,\s*[\w+]+)*")


def text_section(match):
    name = match.group(1)
    if name == "text":
        return '.text,"ax",%progbits'
    if name in ("const", "cstring", "literal16", "literal8", "literal4"):
        return '.rodata,"a",%progbits'
    return f'.text.{name},"ax",%progbits'


def data_section(match):
    name = match.group(1)
    if match.group(0).startswith("__DATA_CONST") or name == "const":
        return f'.data.rel.ro.{name},"aw",%progbits'
    return f'.data.{name},"aw",%progbits'


def convert(text, counter):
    text = TEXT.sub(text_section, text)
    text = DATA.sub(data_section, text)
    text = text.replace(".private_extern", ".hidden")
    text = re.sub(r"\bcntvct_el0\b", counter, text)
    text = re.sub(r"^(\s*)\.const\b\s*$", r"\1.section .rodata", text, flags=re.M)
    return re.sub(r"^\s*\.subsections_via_symbols\s*$", "", text, flags=re.M)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=pathlib.Path)
    parser.add_argument("output", type=pathlib.Path)
    parser.add_argument("--extra", nargs=2, action="append", default=[],
                        metavar=("FROM", "TO"),
                        help="a generated file to convert as well")
    parser.add_argument("--counter", default="cntvct_el0")
    args = parser.parse_args()
    jobs = [(path, args.output / path.relative_to(args.source))
            for path in sorted(args.source.rglob("*"))
            if path.suffix in (".S", ".inc", ".h")]
    jobs += [(pathlib.Path(a), pathlib.Path(b)) for a, b in args.extra]
    for source, target in jobs:
        converted = convert(source.read_text(), args.counter)
        if target.exists() and target.read_text() == converted:
            continue
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(converted)
    return 0


if __name__ == "__main__":
    sys.exit(main())
