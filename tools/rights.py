#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Reads linux-console.bin, which "Check what the console allows" writes: tools/rights.py FILE
One line for each program of the system: its number, name, the memory it lives in, cores,
priorities, the kernel's part of its memory, and those of its system calls that few have."""
import struct, sys
POOLS = ("application", "applet", "system", "system, for devices")
CALLS = {0x2C: "MapPhysicalMemory", 0x4B: "CreateCodeMemory", 0x4C: "ControlCodeMemory", 0x50: "CreateSharedMemory",
         0x51: "MapTransferMemory", 0x6F: "GetSystemInfo", 0x73: "SetProcessMemoryPermission", 0x74: "MapProcessMemory",
         0x77: "MapProcessCodeMemory", 0x79: "CreateProcess", 0x7E: "SetResourceLimit", 0x80: "0x80"}
data = open(sys.argv[1], "rb").read()
at = 0
while at + 16 <= len(data):
    program, size = struct.unpack_from("<QQ", data, at)
    rights = data[at + 16:at + 16 + size]
    at += 16 + size
    if rights[:4] != b"META":
        print("%016x: %d bytes that are no rights" % (program, size))
        continue
    aci, _, acid, acid_size = struct.unpack_from("<4I", rights, 0x70)
    flags, = struct.unpack_from("<I", rights, rights.index(b"ACID", acid, acid + acid_size) + 12)
    start, length = struct.unpack_from("<2I", rights, aci + 0x30)
    cores = priorities = "?"
    calls = set()
    for word, in struct.iter_unpack("<I", rights[aci + start:aci + start + length]):
        if word & 0xF == 0x7:
            cores, priorities = "%d-%d" % (word >> 16 & 255, word >> 24), "%d-%d" % (word >> 10 & 63, word >> 4 & 63)
        elif word & 0x1F == 0xF:
            calls |= {(word >> 29) * 24 + bit for bit in range(24) if word >> (5 + bit) & 1}
    kernel, = struct.unpack_from("<I", rights, 0x14)
    print("%016x %-16s %-12s cores %-5s priorities %-6s %3d MiB  %s" % (
        program, rights[0x20:0x30].split(b"\0")[0].decode(errors="replace"), POOLS[min(flags >> 2 & 15, 3)], cores,
        priorities, kernel >> 20, " ".join(CALLS[call] for call in sorted(calls) if call in CALLS)))
