#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Make the console's file of ahead-of-time code from Kernarium's artifact:
  python3 -I tools/make-aot.py ARTIFACT-DIRECTORY OUTPUT

The artifact runs FEAT_SHA512 and FEAT_I8MM instructions as they are, which the
console's CPU does not have. Upstream catches the fault of the second kind in a
signal handler; a Horizon process ends at it. So each of them becomes a branch to
three new instructions, in the padding between the libraries, that leave for the
engine as the rewriter's own code does at an instruction it does not take
(tools/aot/rewrite.py: _exit_to): the engine has software for both. The magic
changes too, so that nothing takes the one file for the other
(patches/kernarium/0005)."""
import bisect
import hashlib
import json
import pathlib
import re
import struct
import sys

MAGIC, OUR_MAGIC = b"UMLAOT20", b"OUNAOT20"
RECORD = 256
GROUP_WORDS, GROUP_RECORD = 16, 20
STEP_EXIT = 16
STEP_EXIT_WORD = 0xD280005B  # movz x27, #2
BRANCH_REACH = 1 << 27
SHA512 = (
    (0xFFE0FC00, 0xCE608000),  # SHA512H
    (0xFFE0FC00, 0xCE608400),  # SHA512H2
    (0xFFE0FC00, 0xCE608800),  # SHA512SU1
    (0xFFFFFC00, 0xCEC08000),  # SHA512SU0
)
I8MM = (
    (0xBFC0F400, 0x0F00F000), (0xBFC0F400, 0x0F80F000), (0xBFE0FC00, 0x0E809C00),
    (0xFFE0FC00, 0x4E80A400), (0xFFE0FC00, 0x6E80A400), (0xFFE0FC00, 0x4E80AC00),
)


def fail(text):
    sys.exit(f"make-aot: {text}")


def branch(source, target):
    distance = target - source
    if not -BRANCH_REACH <= distance < BRANCH_REACH:
        fail("a branch does not reach")
    return 0x14000000 | (distance >> 2 & 0x3FFFFFF)


def word_at(blob, at):
    return struct.unpack_from("<I", blob, at)[0]


def matches(word, forms):
    return any(word & mask == value for mask, value in forms)


class Library:
    def __init__(self, blob, record):
        (self.table_base, self.table_end, self.table, self.words) = \
            struct.unpack_from("<QQII", blob, record + 152)
        self.unit, self.hashes = struct.unpack_from("<II", blob, record + 200)
        self.pages = struct.unpack_from("<I", blob, record + 180)[0]
        self.path = blob[record:record + 96].rstrip(b"\0").decode()
        self.blob = blob

    def entries(self):
        """(place of the native code, guest offset) of each instruction."""
        found = []
        for group in range((self.words + GROUP_WORDS - 1) // GROUP_WORDS):
            record = self.table + GROUP_RECORD * group
            steps = self.blob[record:record + GROUP_WORDS]
            if not any(steps):
                continue
            anchor = record + struct.unpack_from("<i", self.blob, record + GROUP_WORDS)[0]
            for index, step in enumerate(steps):
                if step == 0:
                    continue
                at = anchor + 4 * step
                if at >= self.table:  # the group has a row of branches
                    row = word_at(self.blob, at)
                    if row >> 26 != 5:
                        fail(f"{self.path}: a row without a branch")
                    offset = row & 0x3FFFFFF
                    at += 4 * (offset - (1 << 26) if offset >> 25 else offset)
                found.append((at, self.table_base + 4 * (GROUP_WORDS * group + index)))
        found.sort()
        return found


def main():
    source, output = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
    artifact = json.loads((source / "artifact.json").read_text())
    manifest = json.loads((source / "manifest.json").read_text())
    blob = bytearray((source / "blob.bin").read_bytes())
    if hashlib.sha256(blob).hexdigest() != artifact["blob"]["sha256"]:
        fail("blob.bin is not the one that artifact.json names")
    if blob[:8] != MAGIC:
        fail("unknown kind of blob")
    count, records, _, hash_at = struct.unpack_from("<4I", blob, 16)
    libraries = [Library(blob, records + RECORD * index) for index in range(count)]
    by_path = {entry["path"]: entry for entry in manifest["libraries"]}

    # The padding after each unit.
    room = []
    for index, library in enumerate(libraries):
        end = library.unit + by_path[library.path]["unit_bytes"]
        limit = libraries[index + 1].unit if index + 1 < count else hash_at
        end = (end + 3) & ~3
        if any(blob[end:limit]):
            fail(f"{library.path}: something lies behind its unit")
        room.append([end, limit])

    replaced = {"SHA512": 0, "I8MM": 0}
    for library in libraries:
        code = bytes(blob[library.unit:library.table])
        kinds = by_path[library.path]["inlined_by_kind"]
        wanted = sum(number for kind, number in kinds.items() if kind.startswith("SHA512"))
        known = {library.unit + place if place < library.unit else place: guest
                 for guest, place in by_path[library.path]["i8mm"]["native"]}
        sites = {}
        if wanted:
            for match in re.finditer(rb"[\x60-\x7f\xc0]\xce", code):
                at = match.start() - 2
                if at % 4 == 0 and matches(word_at(code, at), SHA512):
                    sites[library.unit + at] = "SHA512"
            if len(sites) != wanted:
                fail(f"{library.path}: {len(sites)} SHA512 instructions, not {wanted}")
        for at in known:
            if not matches(word_at(blob, at), I8MM):
                fail(f"{library.path}: no I8MM instruction at {at:#x}")
            sites[at] = "I8MM"
        if not sites:
            continue
        step_exit = library.unit + STEP_EXIT
        if word_at(blob, step_exit) != STEP_EXIT_WORD:
            fail(f"{library.path}: no exit where one should be")
        entries = library.entries()
        places = [place for place, _ in entries]
        for at, kind in sorted(sites.items()):
            guest = entries[bisect.bisect_right(places, at) - 1][1]
            # Upstream says where its I8MM instructions come from, which proves
            # the way to find it out for the others.
            if known.get(at, guest) != guest:
                fail(f"{library.path}: {at:#x} is not of {guest:#x}")
            for space in room:
                if space[1] - space[0] >= 12 and \
                        max(abs(space[0] - at), abs(space[0] - step_exit)) < BRANCH_REACH - 64:
                    break
            else:
                fail("no room for an exit")
            stub = space[0]
            space[0] += 12
            struct.pack_into("<3I", blob, stub,
                             0xD280001A | (guest & 0xFFFF) << 5,          # movz x26
                             0xF2A0001A | (guest >> 16 & 0xFFFF) << 5,    # movk x26
                             branch(stub + 8, step_exit))
            struct.pack_into("<I", blob, at, branch(at, stub))
            replaced[kind] += 1
    blob[:8] = OUR_MAGIC
    output.write_bytes(blob)
    print(f"{output}: {len(blob)} bytes, {count} libraries; to the engine: "
          f"{replaced['SHA512']} SHA512, {replaced['I8MM']} I8MM")


main()
