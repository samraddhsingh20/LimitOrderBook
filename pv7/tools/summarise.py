#!/usr/bin/env python3
"""Reduces a file from tools/measure.sh to: median of the runs (lowest to highest run)."""
import re
import statistics
import sys
from collections import defaultdict

LATENCY = re.compile(r"^(.+?)\s+\d+\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)$")
BOOKS = ["stl-malloc", "stl-arena", "book-malloc", "book-plain-arena", "book"]
latency = defaultdict(list)
burst = defaultdict(lambda: defaultdict(list))  # (depth, book) -> counter -> one value per run
simulated = {}
throughput = []
queues = []

for line in open(sys.argv[1]):
    line = line.rstrip()
    if m := LATENCY.match(line):
        latency[m[1].strip()].append([int(m[i]) for i in range(2, 7)])
    elif m := re.match(r"burst (\d+) (\S+) (.*)", line):
        for name, value in re.findall(r"(\w+) ([\d.]+)(?= |$)", m[3]):
            if name != "checksum":
                burst[int(m[1]), m[2]][name].append(float(value))
    elif m := re.match(r"simulated (\d+) (\S+) L1 ([\d.]+) L2 ([\d.]+)", line):
        simulated[int(m[1]), m[2]] = {"L1": [float(m[3])], "L2": [float(m[4])]}
    elif m := re.match(r"throughput ([\d.]+)", line):
        throughput.append(float(m[1]))
    elif m := re.match(r"queue_throughput ring ([\d.]+) mutex ([\d.]+)", line):
        queues.append((float(m[1]), float(m[2])))


def show(values, digits=0):
    return f"{statistics.median(values):.{digits}f} ({min(values):.{digits}f} to {max(values):.{digits}f})"


def misses(table, counter):
    """Misses per command without the replay loop's, and the change against two baselines."""
    print(f"\n{counter}, misses per command" + (" (SIMULATED)" if table is simulated else ""))
    print(f"{'resting':>7} {'book':17}{'misses':>8}{'vs book-malloc':>16}{'vs stl-malloc':>15}")
    for depth in sorted({d for d, _ in table}):
        net = {
            b: statistics.median(table[depth, b][counter])
            - statistics.median(table[depth, "none"][counter])
            for b in BOOKS
        }

        def change(book, base):
            # A percentage of almost nothing means nothing.
            return "-" if net[base] < 0.1 else f"{100 * (net[book] / net[base] - 1):+.0f}%"

        for b in BOOKS:
            print(f"{depth:>7} {b:17}{net[b]:>8.2f}"
                  f"{change(b, 'book-malloc') if b.startswith('book') else '':>16}"
                  f"{change(b, 'stl-malloc'):>15}")


print(f"{len(next(iter(latency.values())))} runs. Median of the runs (lowest to highest). Latency in ns.\n")
print(f"{'':42}{'p50':>28}{'p99':>28}{'p99.9':>30}{'worst of all runs':>19}")
for name, runs in latency.items():
    print(f"{name:42}{show([r[0] for r in runs]):>28}{show([r[2] for r in runs]):>28}"
          f"{show([r[3] for r in runs]):>30}{max(r[4] for r in runs):>19}")
if throughput:
    print(f"\nengine throughput, million commands/s: {show(throughput, 1)}")
if queues:
    print(f"queue throughput, million items/s: ring {show([q[0] for q in queues], 1)}, "
          f"mutex {show([q[1] for q in queues], 1)}")

if burst:
    print("\nns per command in a burst, and speed-up over stl-malloc in the same run")
for (depth, book), values in burst.items():
    if book != "none":
        ns = values["ns_per_command"]
        base = burst[depth, "stl-malloc"]["ns_per_command"]
        print(f"{depth:>7} {book:17}{show(ns, 1):>26}{show([a / b for a, b in zip(base, ns)], 2):>26}")

for counter in ("L1D_refill", "L2D_refill", "L2D_refill_read", "L1D_read_misses", "last_level_misses"):
    if any(counter in v for v in burst.values()):
        misses(burst, counter)
if simulated:
    misses(simulated, "L1")
    misses(simulated, "L2")
