#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Reads cpu-profile.bin: tools/profile.py FILE [PROCESS-NAME] [FROM TO]
What the guest CPUs did, of the main threads with that name or of all. FROM and TO are
seconds since Android was up. Columns: share, and milliseconds of one CPU."""
import collections, struct, sys
KINDS = ("Linux", "engine", "ahead of time", "translated", "interpreting", "building", "translating",
         "links", "finding", "binding", "refilling", "mapping", "dispatching", "atomics")
data = open(sys.argv[1], "rb").read()
magic, size, count, rounds, took = struct.unpack_from("<8s4Q", data)
assert magic == b"OUNCPRO3" and size == 32
rest = sys.argv[2:]
name = rest.pop(0) if len(rest) % 2 else None
low, high = (float(x) for x in rest) if rest else (0, 1e9)
kinds, tasks, runs = collections.Counter(), collections.Counter(), collections.defaultdict(collections.Counter)
for ms, thread, process, cpu, doing, _, comm in struct.iter_unpack("<IIIBBH16s", data[40:40 + count * size]):
    if not low <= ms / 1000 < high: continue
    comm = comm.split(b"\0")[0].decode(errors="replace")
    tasks[comm + ("" if thread == process else " (thread)")] += 1
    if name and not (thread == process and comm.endswith(name[-15:])): continue
    kinds[doing] += 1; runs[thread][doing] += 1; runs[thread].setdefault("from", ms / 1000)
step = took / max(rounds, 1)
total = sum(kinds.values())
print("%d samples, one each %.2f ms" % (total, step))
if not name: print("tasks (ms):", ", ".join("%s %.0f" % (t, n * step) for t, n in tasks.most_common(25)))
for k, n in kinds.most_common(): print("%5.1f%% %7.0f  %s" % (100 * n / total, n * step, KINDS[k]))
if name:
    for thread, c in runs.items():
        print("process %d from %.1f s:" % (thread, c.pop("from")), ", ".join("%s %.0f" % (KINDS[k], n * step) for k, n in c.most_common()))
