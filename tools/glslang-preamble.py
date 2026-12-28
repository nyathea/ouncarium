#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""glslangValidator for Mesa's build: adds the option -P (text to put after the
#version line), which the test container's version 12.0 does not have."""
import os
import subprocess
import sys
import tempfile

REAL = "/usr/bin/glslangValidator"

arguments = [a for a in sys.argv[1:] if not a.startswith("-P")]
preamble = "".join(a[2:] + "\n" for a in sys.argv[1:] if a.startswith("-P"))
if not preamble:
    os.execv(REAL, [REAL] + arguments)
source = next(i for i, a in enumerate(arguments)
              if not a.startswith("-") and os.path.isfile(a) and arguments[i - 1] != "-o")
path = arguments[source]
with open(path) as file:
    lines = file.read().splitlines(keepends=True)
version = next(i for i, line in enumerate(lines) if line.startswith("#version"))
lines.insert(version + 1, f"{preamble}#line {version + 2}\n")
with tempfile.TemporaryDirectory() as folder:
    # The stage follows from the name's ending.
    arguments[source] = os.path.join(folder, os.path.basename(path))
    with open(arguments[source], "w") as file:
        file.writelines(lines)
    sys.exit(subprocess.run([REAL, "-I" + os.path.dirname(path)] + arguments).returncode)
