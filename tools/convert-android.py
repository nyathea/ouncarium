#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Convert Android's libraries to the console's file of ahead-of-time code:
  python3 tools/convert-android.py ARTIFACT-DIRECTORY LIBRARIES OUTPUT

LIBRARIES is a directory that holds the libraries at the places they have in
Android (LIBRARIES/system/lib64/libz.so); `adb pull` can fill it. The artifact is
Kernarium's: it says which libraries there are, and the SHA-256 of each is checked.
Kernarium's tools/aot/rewrite.py (in build/kernarium, which build.sh makes) finds the
functions of each library, and convert/ makes the code, as it does for apps on the
console. This builds it for this computer, with the compiler `c++` or $CXX.
tools/make-aot.py makes the slower file of version 11 to 28 from the artifact's own
code instead."""
import array
import collections
import concurrent.futures
import hashlib
import json
import os
import pathlib
import struct
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
KERNARIUM = ROOT / "build/kernarium"
FUNCTIONS = ROOT / "tools/android-functions"
sys.path.insert(0, str(KERNARIUM / "tools/aot"))
import a64decode  # noqa: E402
import elf64  # noqa: E402
import rewrite  # noqa: E402

MAGIC = b"OUNAOT30"
VERSION = 5
HEAD = RECORD = 256
PAGE = 4096


class Source(rewrite.Library):
    """A library's functions and their instructions, without any code made of them."""

    def _plan_charges(self):
        return {}

    def _plan_function(self, function):
        pass


def build_converter(work):
    """The program of tools/convert-library.cpp for this computer."""
    table, program = work / "a64_table.inc", work / "convert-library"
    subprocess.run([sys.executable, "-B", str(ROOT / "tools/make-a64-table.py"), str(KERNARIUM), str(table)], check=True)
    compiler = os.environ.get("CXX", "c++")
    clang = "clang" in subprocess.run([compiler, "--version"], capture_output=True, text=True, check=True).stdout
    sources = [ROOT / "tools/convert-library.cpp",
               *(ROOT / "convert" / f"{name}.cpp" for name in ("assembler", "decode", "plan", "unit"))]
    subprocess.run([compiler, "-std=c++20", "-O2",
                    "-fconstexpr-steps=200000000" if clang else "-fconstexpr-ops-limit=1000000000",
                    f"-I{ROOT}", f"-I{KERNARIUM / 'darwin'}", f"-I{work}", *map(str, sources), "-o", str(program)],
                   check=True)
    return program


def find_libraries(artifact, libraries):
    """The path and the file of each, and the functions to convert where that is not all."""
    manifest = json.loads((artifact / "manifest.json").read_text())
    # Of these libraries only the functions that run are converted: large ones, and those of
    # Android's own services, which run the same whatever the user's programs do.
    only = {file.read_text().split()[0]: file for file in sorted(FUNCTIONS.glob("*.txt"))}
    left_out = (FUNCTIONS / "left-out").read_text().split()
    known = {library["path"]: library["elf_sha256"] for library in manifest["libraries"]
             if library["path"] not in left_out}
    # Libraries that upstream's artifact does not have: a path and a SHA-256 a line.
    # The path is a name only (the engine knows a library by its pages): that of the display
    # service, /apex/com.android.hardware.graphics.composer, is too long for the file.
    whole = dict(line.split() for line in (FUNCTIONS / "whole-libraries").read_text().splitlines())
    paths = [path for path in known if path not in only] + [*only, *whole]
    found = []
    for path in paths:
        file = libraries / path.lstrip("/")
        if not file.is_file():
            sys.exit(f"convert-android: there is no {file}")
        lines = only[path].read_text().split() if path in only else [None, None]
        digest = known.get(path) or whole.get(path) or lines[1]
        if hashlib.sha256(file.read_bytes()).hexdigest() != digest:
            sys.exit(f"convert-android: {file} is not the one of release {manifest['release_id']}")
        found.append((path, file, frozenset(int(at, 16) for at in lines[2:]) if path in only else None))
    return manifest, found


def convert(job):
    """A library's code, and what the file's list has to say of it."""
    index, (path, file, only), program, work = job
    data = file.read_bytes()
    elf = elf64.Elf(data)
    library = Source(index, path, elf, a64decode.Decoder(a64decode.DEFAULT_TABLE),
                     rewrite.read_layout(rewrite.LAYOUT_HEADER), only=only)
    text = library.segment
    pages = b"".join(data[text.offset + at - text.vaddr:text.offset + at - text.vaddr + PAGE].ljust(PAGE, b"\0")
                     for at in range(library.table_base, library.table_end, PAGE))
    functions, words = array.array("I"), array.array("I")
    for one in library.functions:
        functions.extend((one.start, one.end))
        words.extend(library.words[at] for at in range(one.start, one.end, 4))
    source, made = work / f"{index}.in", work / f"{index}.out"
    with source.open("wb") as out:
        out.write(struct.pack("<5I", library.table_base, library.table_end, len(library.functions), len(words),
                              len(pages) // PAGE))
        for part in (functions.tobytes(), words.tobytes(), rewrite.page_hashes(pages), pages):
            out.write(part)
    subprocess.run([str(program), str(source), str(made)], check=True)
    source.unlink()
    with made.open("rb") as file:
        _, table, steps, count, _ = struct.unpack("<5I", file.read(20))
        digests = struct.unpack(f"<{count}Q", file.read(8 * count))
    return {"path": path.encode(), "sha256": bytes.fromhex(elf.sha256), "build_id": elf.build_id[:24],
            "table_base": library.table_base, "table_end": library.table_end, "text_end": text.vaddr + text.filesz,
            "instructions": len(words), "table": table, "steps": steps, "digests": digests, "file": made,
            "at": 20 + 8 * count, "size": made.stat().st_size - 20 - 8 * count}


def up(value, to=PAGE):
    return (value + to - 1) // to * to


def write_blob(output, manifest, entrance, libraries):
    """The layout is in build/kernarium/darwin/cpu/arm64/aot/aot_runtime.cpp."""
    enter = up(HEAD + RECORD * len(libraries), 64)
    end = up(enter + len(entrance))
    for library in libraries:
        library["place"] = end
        end = up(end + library["size"])
    # A page's short hash leads to its library, when no other page has the same.
    places = collections.defaultdict(list)
    for index, library in enumerate(libraries):
        for page, digest in enumerate(library["digests"]):
            if digest:
                places[digest].append((index, page))
    slots = 16
    while 3 * slots < 5 * sum(map(len, places.values())):
        slots *= 2
    slot = [(0, 0, 0)] * slots
    for digest, where in places.items():
        if len(where) == 1:
            at = digest % slots
            while slot[at][0]:
                at = (at + 1) % slots
            slot[at] = (digest, *where[0])
    front = bytearray(up(enter + len(entrance)))
    struct.pack_into("<8s8I", front, 0, MAGIC, VERSION, HEAD, len(libraries), RECORD, enter, end, slots, 0)
    struct.pack_into("96s32s32s", front, 0x30, manifest["release_id"].encode(),
                     bytes.fromhex(manifest["release_manifest_sha256"]),
                     bytes.fromhex(manifest["system_partition_sha256"]))
    front[enter:enter + len(entrance)] = entrance
    for index, library in enumerate(libraries):
        if len(library["path"]) >= 96:
            sys.exit(f"convert-android: the name {library['path'].decode()} is too long")
        table = library["place"] + library["table"]
        struct.pack_into("<96s32s24sQQIIIIQIIII", front, HEAD + RECORD * index, library["path"], library["sha256"],
                         library["build_id"], library["table_base"], library["table_end"], table,
                         (library["table_end"] - library["table_base"]) // 4, 1, len(library["digests"]),
                         library["text_end"], library["instructions"], library["steps"], library["place"], table)
    with output.open("wb") as out:
        out.write(front)
        for library in libraries:
            out.seek(library["place"])
            with library["file"].open("rb") as file:
                file.seek(library["at"])
                out.write(file.read())
        out.seek(end)
        for one in slot:
            out.write(struct.pack("<QII", *one))
        out.truncate(up(end + 16 * slots))


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    artifact, libraries, output = (pathlib.Path(a).resolve() for a in sys.argv[1:])
    manifest, found = find_libraries(artifact, libraries)
    with tempfile.TemporaryDirectory(dir=output.parent) as folder:
        work = pathlib.Path(folder)
        program = build_converter(work)
        entrance = subprocess.run([str(program), "--entrance"], capture_output=True, check=True).stdout
        jobs = [(index, one, program, work) for index, one in enumerate(found)]
        # The largest first, so that none of them is alone at the end.
        jobs.sort(key=lambda job: -job[1][1].stat().st_size)
        with concurrent.futures.ProcessPoolExecutor(min(8, os.cpu_count() or 1)) as pool:
            made = dict(zip((job[0] for job in jobs), pool.map(convert, jobs)))
        write_blob(output, manifest, entrance, [made[index] for index in sorted(made)])
    print(f"{output}: {output.stat().st_size} bytes, {len(made)} libraries, "
          f"{sum(one['instructions'] for one in made.values())} instructions, "
          f"{sum(one['steps'] for one in made.values())} left to the engine")


if __name__ == "__main__":
    main()
