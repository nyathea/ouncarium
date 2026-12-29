#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Refuse a console program with an instruction that would end its process.

A program started over a game runs with that game's system call rights, and one
call outside them ends the process silently. The rights below are the ones
NX2PC read from a Mario Kart World process on hardware
(tools/check-svc.py of NX2PC); 0x80 is what libounce's own console window
uses. libounce links wrappers that this project
never reaches; each is named here with the reason, so a new one fails.

The same goes for a read of the virtual counter or of an ID register from EL0.
"""
import struct
import sys

ALLOWED = set(range(0x01, 0x2A)) | {0x34, 0x35, 0x80}

# {call: (wrapper, why it is never reached)}
UNREACHED = {
    0x52: ("svcUnmapTransferMemory",
           "tmemClose() calls it only for memory that svcMapTransferMemory"
           " (0x51) mapped, and that wrapper is not linked"),
    0x2C: ("svcMapPhysicalMemory", "console_check.cpp calls it only when the host game's signed rights have it"),
    0x2D: ("svcUnmapPhysicalMemory", "the same"),
}


# op0<0>:op1:CRn:CRm:op2 of an MRS
CNTVCT_EL0 = 0x5F02
ID_REGISTERS = 0x4000  # op0 3, op1 0, CRn 0


def main():
    data = open(sys.argv[1], "rb").read()
    shoff, = struct.unpack_from("<Q", data, 0x28)
    size, count, _ = struct.unpack_from("<HHH", data, 0x3A)
    heads = [struct.unpack_from("<IIQQQQIIQQ", data, shoff + i * size) for i in range(count)]
    symbols = []
    for head in heads:
        if head[1] != 2:
            continue
        strings = heads[head[6]]
        for at in range(head[4], head[4] + head[5], 24):
            name, info, _, _, value, length = struct.unpack_from("<IBBHQQ", data, at)
            if value and info & 15 in (0, 2):
                start = strings[4] + name
                text = data[start:data.index(b"\0", start)].decode()
                if text and not text.startswith("$"):
                    symbols.append((value, text))
    symbols.sort()
    failed = False
    present = set()
    for head in heads:
        if head[1] != 1 or not head[2] & 4:
            continue
        for at in range(0, head[5] - 3, 4):
            word, = struct.unpack_from("<I", data, head[4] + at)
            register = word >> 5 & 0x7FFF
            if word & 0xFFF00000 == 0xD5300000 and (
                    register == CNTVCT_EL0 or register & 0x7F80 == ID_REGISTERS):
                address = head[3] + at
                owner = next((n for v, n in reversed(symbols) if v <= address), "?")
                print(f"{sys.argv[1]}: {owner} reads a system register that EL0 may not")
                failed = True
            if word & 0xFFE0001F != 0xD4000001:
                continue
            call = word >> 5 & 0xFFFF
            present.add(call)
            if call in ALLOWED:
                continue
            address = head[3] + at
            owner = next((n for v, n in reversed(symbols) if v <= address), "?")
            if UNREACHED.get(call, ("",))[0] == owner:
                continue
            print(f"{sys.argv[1]}: system call {call:#04x} in {owner} is not allowed in the host game")
            failed = True
    if {0x51, 0x52} <= present:
        print(f"{sys.argv[1]}: 0x52 is reachable now that 0x51 is linked")
        failed = True
    return failed


if __name__ == "__main__":
    sys.exit(main())
