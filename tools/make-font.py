#!/usr/bin/env python3
"""Makes runtime/terminal/font.inc from the guest kernel's source: Terminus 16x32
(lib/fonts/font_ter16x32.c) and which character each of its glyphs is
(drivers/tty/vt/cp437.uni). The result is kept in the repository."""
import re, sys
from pathlib import Path

root = Path(__file__).resolve().parent.parent
tree = root / "build/kernel-tree/src"
source = (tree / "lib/fonts/font_ter16x32.c").read_text()
data = [int(b, 16) for b in re.findall(r"0x([0-9a-f]{2})\b", source[source.index("FONTDATAMAX, 0 }, {"):])]
assert len(data) == 256 * 64
characters = {}
for line in (tree / "drivers/tty/vt/cp437.uni").read_text().splitlines():
    if line.startswith("0x"):
        glyphs, *codes = line.split("#")[0].split()
        for code in codes:
            for part in [code]:
                characters.setdefault(int(part[2:], 16), int(glyphs, 16))
# Close enough: heavy and rounded lines, typographic quotes and dashes, arrows.
for codes, like in (("256d", "250c"), ("256e", "2510"), ("2570", "2514"), ("256f", "2518"), ("2501", "2500"), ("2503", "2502"),
                    ("2010 2011 2012 2013 2014 2015 2212", "2d"), ("2018 2019 201b", "27"), ("201c 201d", "22"), ("2026", "2e"),
                    ("a0 2007 202f", "20"), ("2192", "3e"), ("2190", "3c"), ("2713 2714", "221a"), ("25cf", "2022")):
    for code in codes.split():
        if int(like, 16) in characters:
            characters.setdefault(int(code, 16), characters[int(like, 16)])
out = ["// SPDX-License-Identifier: GPL-2.0", "// Made by tools/make-font.py from Linux: Terminus 16x32 and code page 437.",
       "constexpr std::uint16_t font_rows[256][32] = {"]
for glyph in range(256):
    rows = [data[glyph * 64 + 2 * r] << 8 | data[glyph * 64 + 2 * r + 1] for r in range(32)]
    out.append("\t{" + ",".join("%#x" % r if r else "0" for r in rows) + "},")
out += ["};", "// By character.", "constexpr struct { char32_t character; std::uint8_t glyph; } font_characters[] = {"]
pairs = ["{%#x,%d}" % pair for pair in sorted(characters.items())]
out += ["\t" + ",".join(pairs[at:at + 10]) + "," for at in range(0, len(pairs), 10)] + ["};", ""]
(root / "runtime/terminal/font.inc").write_text("\n".join(out))
print(len(characters), "characters")
