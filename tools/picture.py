#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""picture.py RAW WIDTH OUTPUT.png: a picture from RGBA pixels, as
tools/boot-android.sh writes them."""
import struct, sys, zlib

raw, width, output = open(sys.argv[1], "rb").read(), int(sys.argv[2]), sys.argv[3]
height = len(raw) // (4 * width)
chunk = lambda kind, data: struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
lines = b"".join(b"\0" + raw[y * width * 4:(y + 1) * width * 4] for y in range(height))
with open(output, "wb") as file:
    file.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)) +
               chunk(b"IDAT", zlib.compress(lines, 6)) + chunk(b"IEND", b""))
