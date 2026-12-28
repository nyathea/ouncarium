#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""tools/ouncevk-memory.py LIBRARY: OunceVK keeps no memory ahead of need.

While 512 MiB of heap are free, the driver holds up to 256 MiB of cleared memory for a
later vkAllocateMemory (nvkmd_nvgpu_native_chunk_reserve.c), and 128 MiB of free memory
more. Here that is RAM Android's programs do not get. The function that asks whether the
heap has room for it says no; what is freed is still kept up to 128 MiB. The library is
linked into one object with this name local to it, so the linker cannot replace it."""
import pathlib
import struct
import sys

path = pathlib.Path(sys.argv[1])
data = path.read_bytes()
old = struct.pack("<12I", 0xa9be7bfd, 0xd2800000, 0x910003fd, 0x910063e1, 0xf9000fff, 0x94000000,
                  0xf9400fe1, 0xb24073e0, 0xa8c27bfd, 0xeb00003f, 0x1a9f97e0, 0xd65f03c0)
new = struct.pack("<2I", 0x52800000, 0xd65f03c0) + old[8:]  # mov w0, #0; ret
if data.count(new) == 1 and old not in data:
    sys.exit(0)
if data.count(old) != 1:
    sys.exit(f"{path}: nvkmd_nvgpu_native_chunk_reserve_heap_allows is not the function known")
path.write_bytes(data.replace(old, new))
