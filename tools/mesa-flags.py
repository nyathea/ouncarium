#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""mesa-flags.py MESA HOST: the compiler options for a source that uses Mesa's
driver interface, one on each line, as Mesa itself was built (tools/build-mesa.sh)."""
import json
import os
import shlex
import sys

mesa, host = sys.argv[1:]
with open(os.path.join(mesa, host, "compile_commands.json")) as file:
    command = next(entry["command"] for entry in json.load(file) if entry["file"].endswith("/u_upload_mgr.c"))
for option in shlex.split(command):
    if option.startswith("-D") and not option.startswith(("-D_GNU_SOURCE", "-D__SWITCH")):
        print(option)
    elif option.startswith("-I") and not option.startswith("-I/"):
        print("-isystem" + os.path.normpath(os.path.join(mesa, host, option[2:])))
print("-isystem" + os.path.join(mesa, "src", "src", "virtio"))
