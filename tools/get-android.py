#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Gets Android from GitHub, as the program does on the console (apps/boot/android.cpp). This is
for work on it without a console (tools/boot-android.sh, tools/convert-android.py), or for a
console without a network:

  python3 tools/get-android.py                  in build/sdcard
  python3 tools/get-android.py /Volumes/SWITCH  on the SD card itself

Android is the LineageOS that the Kernarium project builds and publishes. This works on
macOS, Linux and Windows, and needs Python 3.9 or newer and curl. It downloads 1.2 GB, which
stay in build/downloads and may be deleted afterwards.

  --disk GIB   the size of the disk for tools/boot-android.sh; the console does not use it"""
import argparse
import hashlib
import json
import lzma
import pathlib
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import uuid
import zlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
RELEASE = "lineage24-mainline6.18-4k-20261224-los24-r44"
KERNARIUM = "https://github.com/imxieyi/Kernarium/releases/download/andarium-1.4/"
OUNCARIUM = "https://github.com/nyathea/ouncarium/releases/download/android-los24-r44/"
SYSTEM = (KERNARIUM + RELEASE + ".tar.gz", "a257459c84193f7665f8bdc6c71c4d87b4d2f3ba4c509ab223b0c03d62e8fb97")
# Android's libraries, converted ahead of time for the console's CPU (tools/convert-android.py). A new one gets a new
# name, because earlier versions still look for theirs.
CODE = (OUNCARIUM + "aot-20261229.bin.xz", "c03c7d8eb0d3628fb76aeabbc7e16cf8664d2948d8bafa33d61bc6361abbb92a")
CODE_SHA256 = "9d481da334f8b7ccb346efd8bc5a43a542b97d9a320e581850e77299fbd6d552"
# The same as Kernarium has it, which is slower and comes instead when the first is missing.
OTHER_CODE = (KERNARIUM + RELEASE + "-aot.tar.gz", "3068d6843a42ffdd7382a392e45bbe4c590b73b1806be6fddbbb6763b1e0d470")
SECTOR, ENTRY = 512, 128


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as file:
        while piece := file.read(1 << 22):
            digest.update(piece)
    return digest.hexdigest()


def download(source):
    """The file, or None when the server does not have it."""
    url, expected = source
    file = ROOT / "build/downloads" / url.rpartition("/")[2]
    if not file.exists():
        file.parent.mkdir(parents=True, exist_ok=True)
        part = file.with_name(file.name + ".part")
        print(f"Getting {url}", flush=True)
        # Goes on where an earlier try stopped.
        result = subprocess.run(["curl", "-fL", "--progress-bar", "-C", "-", "-w", "%{http_code}", "-o", str(part), url],
                                stdout=subprocess.PIPE, text=True)
        if result.stdout.strip() == "404":
            return None
        if result.returncode != 0:
            sys.exit(f"The download stopped (curl: {result.returncode}). Run this again to go on with it.")
        part.replace(file)
    if sha256(file) != expected:
        sys.exit(f"{file} is not the file that is expected. Delete it and run this again.")
    return file


def kernel_options(system, layout, command_line):
    """Those that start Android, but for the names of its disks."""
    start = next(part["start_bytes"] for part in layout["system_disk"]["partitions"]
                 if part["name"] == "init_boot")
    # The ramdisk is in the system disk's init_boot partition, behind a header that has its
    # size (boot image version 4).
    with open(system, "rb") as disk:
        disk.seek(start)
        header = disk.read(44)
    kernel, ramdisk = struct.unpack("<II", header[8:16])
    version, = struct.unpack("<I", header[40:44])
    assert header[:8] == b"ANDROID!" and kernel == 0 and version == 4
    # audit=1 logs every system call that SELinux looks at. Refusals are logged without it.
    options = [option for option in command_line.split() if option != "audit=1"]
    return " ".join([f"initrd_offset={start + 4096} initrd_size={ramdisk} root=/dev/ram0 rootfstype=ramfs", *options])


def partition_table(disk, size):
    """The bytes of the partition tables, by where they go."""
    count = disk["partition_entry_count"]
    entries = bytearray()
    for part in disk["partitions"]:
        first = part["start_bytes"]
        # The last partition takes what is left.
        length = part["size_bytes"] or size - disk["trailing_free_bytes"] - first
        assert first % disk["alignment_bytes"] == length % SECTOR == 0 and length > 0
        entries += struct.pack("<16s16sQQQ72s", uuid.UUID(part["type_guid"]).bytes_le,
                               uuid.UUID(part["unique_guid"]).bytes_le, first // SECTOR,
                               (first + length) // SECTOR - 1, 0, part["name"].encode("utf-16-le"))
    entries = bytes(entries).ljust(count * ENTRY, b"\0")
    last = size // SECTOR - 1
    blocks = -(-len(entries) // SECTOR)

    def header(own, other, where):
        fields = [b"EFI PART", 0x10000, 92, 0, 0, own, other, 2 + blocks, last - blocks - 1,
                  uuid.UUID(disk["disk_guid"]).bytes_le, where, count, ENTRY, zlib.crc32(entries)]
        form = "<8sIIIIQQQQ16sQIII"
        fields[3] = zlib.crc32(struct.pack(form, *fields))
        return struct.pack(form, *fields)

    protective = bytes(446) + struct.pack("<B3sB3sII", 0, b"\0\2\0", 0xEE, b"\xff" * 3, 1,
                                          min(last, 0xFFFFFFFF)) + bytes(48) + b"\x55\xaa"
    return {0: protective, SECTOR: header(1, last, 2), 2 * SECTOR: entries,
            (last - blocks) * SECTOR: entries, last * SECTOR: header(last, 1, last - blocks)}


def disk_recipe(layout, gib):
    """How the console makes the disk that Android writes to (apps/boot/disk.cpp): its size,
    then pieces with their offset, their length and how many bytes of it follow, all as 64-bit
    numbers. The rest of a piece is zeros. What no piece has can be anything, such as old data
    of the SD card. Android makes its filesystems itself at its first start."""
    disk = layout["data_disk"]
    limits = disk["capacity_gib"]
    gib = gib or limits["default"]
    if not limits["minimum"] <= gib <= limits["maximum"]:
        sys.exit(f"The disk must have {limits['minimum']} to {limits['maximum']} GiB.")
    size = gib << 30
    pieces = [(offset, len(data), data) for offset, data in partition_table(disk, size).items()]
    for part in disk["partitions"]:
        # Without its start, a filesystem that was there once is gone.
        pieces.append((part["start_bytes"], min(part["size_bytes"] or size, 4 << 20), b""))
    return struct.pack("<Q", size) + b"".join(
        struct.pack("<QQQ", offset, length, len(data)) + data for offset, length, data in pieces)


def unpack(archive, wanted):
    """Copies files of an archive to where `wanted` says."""
    left = dict(wanted)
    with tarfile.open(archive, "r|gz") as files:
        for member in files:
            target = left.pop(member.name.removeprefix("./"), None)
            if target is not None:
                with files.extractfile(member) as source, open(target, "wb") as file:
                    shutil.copyfileobj(source, file, 1 << 22)
            if not left:
                return
    sys.exit(f"{archive} does not have {', '.join(left)}.")


def get_system(card, gib):
    archive = download(SYSTEM)
    if archive is None:
        sys.exit("GitHub does not have this version of Android any more.")
    print("Unpacking Android", flush=True)
    with tempfile.TemporaryDirectory() as work:
        layout, command_line = pathlib.Path(work, "layout"), pathlib.Path(work, "options")
        part = card / "system.img.part"
        unpack(archive, {f"{RELEASE}/guest/system.img": part,
                         f"{RELEASE}/guest/partition-layout.json": layout,
                         f"{RELEASE}/boot/kernel-command-line.txt": command_line})
        partitions = json.loads(layout.read_text())
        (card / "options.txt").write_text(kernel_options(part, partitions, command_line.read_text()) + "\n")
        (card / "data.recipe").write_bytes(disk_recipe(partitions, gib))
        part.replace(card / "system.img")


def get_code(card):
    target = card / "aot.bin"
    if target.exists() and sha256(target) == CODE_SHA256:
        return
    part = card / "aot.bin.part"
    archive = download(CODE)
    if archive is not None:
        print("Unpacking the code of its libraries", flush=True)
        with lzma.open(archive) as source, open(part, "wb") as file:
            shutil.copyfileobj(source, file, 1 << 22)
        if sha256(part) != CODE_SHA256:
            sys.exit(f"{part} is damaged. Is the card full?")
    else:
        archive = download(OTHER_CODE)
        if archive is None:
            print("Android's libraries will be translated as they run, which is slower.")
            return
        print("Converting the code of its libraries", flush=True)
        with tempfile.TemporaryDirectory() as work:
            unpack(archive, {f"{RELEASE}-aot/{name}": pathlib.Path(work, name) for name in ("artifact.json", "manifest.json", "blob.bin")})
            subprocess.run([sys.executable, "-I", str(ROOT / "tools/make-aot.py"), work, str(part)], check=True)
    part.replace(target)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("card", nargs="?", type=pathlib.Path, default=ROOT / "build/sdcard", help=argparse.SUPPRESS)
    parser.add_argument("--disk", type=int, metavar="GIB", help=argparse.SUPPRESS)
    arguments = parser.parse_args()
    if shutil.which("curl") is None:
        sys.exit("This needs curl.")
    if arguments.card != ROOT / "build/sdcard" and not arguments.card.is_dir():
        sys.exit(f"There is no {arguments.card}.")
    card = arguments.card / "switch/ouncarium/android"
    card.mkdir(parents=True, exist_ok=True)
    get_system(card, arguments.disk)
    get_code(card)
    print(f"\nAndroid is in {card}")


main()
