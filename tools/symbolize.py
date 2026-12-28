#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Name the addresses in a report.

symbolize.py < FILE
	kernel+0x... addresses, as build/linux/boot prints them, and the program+0x... ones
	of the console's log.
symbolize.py CRASH_REPORT LOG
	kaiHEN's crash report of Ouncarium. LOG is the program's linux-*.txt of the same
	run, which has the kernel's address. Both programs must be the ones in build."""
import bisect
import os
import re
import subprocess
import sys
from pathlib import Path

root = Path(__file__).resolve().parent.parent
nm = os.environ.get("DEVKITPRO", "/opt/devkitpro") + "/devkitA64/bin/aarch64-none-elf-nm"
LINKED_AT = 0xC00000000  # the kernel's address in its file


class Symbols:
	def __init__(self, path, base=0):
		text = subprocess.run([nm, "-n", "-C", str(path)], capture_output=True, text=True, check=True).stdout
		self.entries = []
		for line in text.splitlines():
			fields = line.split(None, 2)
			if len(fields) == 3 and fields[1].lower() in "tw":
				self.entries.append((int(fields[0], 16) - base, fields[2]))
		self.starts = [start for start, _ in self.entries]

	def name(self, offset):
		at = bisect.bisect_right(self.starts, offset) - 1
		if at < 0:
			return "?"
		return f"{self.entries[at][1][:90]}+{offset - self.starts[at]:#x}"


def main():
	kernel = Symbols(root / "build/kernel/vmlinux", LINKED_AT)
	if len(sys.argv) < 2:
		console = root / "build/horizon/ouncarium.elf"
		parts = {"kernel": kernel, "program": Symbols(console) if console.exists() else None}
		for line in sys.stdin:
			sys.stdout.write(re.sub(r"(kernel|program)\+0x([0-9a-f]+)", lambda match:
				f"{match.group(0)} {parts[match.group(1)].name(int(match.group(2), 16))}"
				if parts[match.group(1)] else match.group(0), line))
		return
	report = open(sys.argv[1], errors="replace").read()
	start = code = 0
	if len(sys.argv) > 2:
		found = re.search(r"kernel at (0x[0-9a-f]+), code (0x[0-9a-f]+)", open(sys.argv[2], errors="replace").read())
		if found:
			start, code = int(found.group(1), 16), int(found.group(2), 16)
	# The report counts the kernel's code among the program's modules.
	image = re.search(rf"^\s*(m\d+) {start:016x}-", report, re.M) if start else None
	module = re.search(r"^\s*m0 .* (ouncarium) build", report, re.M)
	program = Symbols(root / f"build/horizon/{module.group(1)}.elf") if module else None

	def own(match):
		return f"{match.group(0)} {program.name(int(match.group(1), 16))}" if program else match.group(0)

	def absolute(match):
		offset = int(match.group(0), 16) - start
		return f"{match.group(0)} kernel:{kernel.name(offset)}" if 0 <= offset < code else match.group(0)

	for line in report.splitlines():
		# Places in code only: registers, backtraces and thread states.
		if not re.match(r"\s+([0-9a-f]{64}|>?[0-9a-f]{8} )", line):
			line = re.sub(r"\bm0\+([0-9a-f]+)", own, line)
			if image:
				line = re.sub(rf"\b{image.group(1)}\+([0-9a-f]+)",
					lambda match: f"{match.group(0)} kernel:{kernel.name(int(match.group(1), 16))}", line)
			line = re.sub(r"\b[0-9a-f]{16}\b", absolute, line)
		print(line)


main()
