#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Convert Android's libraries to the console's file of ahead-of-time code:
  python3 -I tools/convert-android.py ARTIFACT-DIRECTORY LIBRARIES OUTPUT

LIBRARIES is a directory that holds the libraries at the places they have in
Android (LIBRARIES/system/lib64/libz.so); `adb pull` can fill it. The artifact is
Kernarium's: it says which libraries there are, and the SHA-256 of each is checked.
The rewriter is the one in build/kernarium, with patches/kernarium/0006: its code
does with less than upstream's, and leaves the FEAT_SHA512 and FEAT_I8MM instructions
that the console's CPU does not have to the engine. tools/make-aot.py makes the
file of version 11 to 28 from the artifact's own code instead; both work."""
import hashlib
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile

MAGIC = b"OUNAOT30"


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    artifact, libraries, output = (pathlib.Path(a).resolve() for a in sys.argv[1:])
    rewriter = pathlib.Path(__file__).resolve().parent.parent / "build/kernarium/tools/aot/rewrite.py"
    functions = pathlib.Path(__file__).resolve().parent / "android-functions"
    manifest = json.loads((artifact / "manifest.json").read_text())
    command = [sys.executable, "-B", str(rewriter), "--root", str(libraries), "--jobs", "8",
               "--licences", str(artifact / "licences.json"),
               "--release-id", manifest["release_id"],
               "--release-manifest-sha256", manifest["release_manifest_sha256"],
               "--system-partition-sha256", manifest["system_partition_sha256"]]
    # Of these libraries only the functions that run are converted: large ones, and those of
    # Android's own services, which run the same whatever the user's programs do.
    only = {file.read_text().split()[0]: file for file in sorted(functions.glob("*.txt"))}
    left_out = (functions / "left-out").read_text().split()
    for library in manifest["libraries"]:
        path = library["path"]
        if path in left_out:
            continue
        file = libraries / path.lstrip("/")
        if not file.is_file():
            sys.exit(f"convert-android: there is no {file}")
        if hashlib.sha256(file.read_bytes()).hexdigest() != library["elf_sha256"]:
            sys.exit(f"convert-android: {file} is not the one of release {manifest['release_id']}")
        if path not in only:
            command += ["--library", path]
    for path, file in only.items():
        command += ["--library", path, "--only", str(file)]
    # Libraries that upstream's artifact does not have: a path and a SHA-256 a line.
    # The path is a name only (the engine knows a library by its pages): that of the display
    # service, /apex/com.android.hardware.graphics.composer, is too long for the file.
    for line in (functions / "whole-libraries").read_text().splitlines():
        path, digest = line.split()
        if hashlib.sha256((libraries / path.lstrip("/")).read_bytes()).hexdigest() != digest:
            sys.exit(f"convert-android: {path} is not the file known")
        command += ["--library", path]
    with tempfile.TemporaryDirectory(dir=output.parent) as work:
        subprocess.run([*command, "--out", work], check=True)
        blob = pathlib.Path(work) / "blob.bin"
        with blob.open("rb") as file:
            if file.read(len(MAGIC)) != MAGIC:
                sys.exit("convert-android: build/kernarium does not have patch 0006")
        shutil.move(blob, output)
    print(f"{output}: {output.stat().st_size} bytes, {command.count('--library')} libraries")


main()
