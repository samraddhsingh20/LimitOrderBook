#!/usr/bin/env python3
"""Reduces a file from tools/measure.sh to: median of the runs (lowest to highest run)."""
import re
import statistics
import sys
from collections import defaultdict

LATENCY = re.compile(r"^(.+?)\s+\d+\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)$")
latency = defaultdict(list)
speed = defaultdict(list)
throughput = []

for line in open(sys.argv[1]):
    line = line.rstrip()
    if m := LATENCY.match(line):
        latency[m[1].strip()].append([int(m[i]) for i in range(2, 7)])
    elif m := re.match(r"speed (\d+) (\w+) ns_per_command ([\d.]+)", line):
        speed[int(m[1]), m[2]].append(float(m[3]))
    elif m := re.match(r"throughput ([\d.]+)", line):
        throughput.append(float(m[1]))


def show(values, digits=0):
    return f"{statistics.median(values):.{digits}f} ({min(values):.{digits}f} to {max(values):.{digits}f})"


print(f"{len(throughput)} runs. Median of the runs (lowest to highest). Latency in ns.\n")
print(f"{'':32}{'p50':>26}{'p99':>26}")
for name, runs in latency.items():
    print(f"{name:32}{show([r[0] for r in runs]):>26}{show([r[2] for r in runs]):>26}")
print(f"\nthroughput, million commands/s: {show(throughput, 1)}")
print("\nns per command, and speed-up over malloc in the same run")
for (depth, book), values in speed.items():
    ratios = [a / b for a, b in zip(speed[depth, "malloc"], values)]
    print(f"{depth:>7} {book:7}{show(values, 1):>26}{show(ratios, 2):>26}")
