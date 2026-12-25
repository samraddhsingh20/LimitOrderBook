#!/usr/bin/env python3
"""The lowest and highest server for each figure, from many output files of tools/measure.sh.

    tools/ranges.py results/arm/*-stock.txt

Each server counts once, by the median of its runs. tools/summarise.py shows one server.
"""
import collections
import re
import statistics
import sys


def medians(path):
    """Every figure in one file: its name, and the median of the runs."""
    runs = collections.defaultdict(list)
    for line in open(path):
        line = line.rstrip()
        if m := re.match(r"(\S.*?)\s{2,}\d+\s+(\d+)\s+\d+\s+(\d+)\s+(\d+)\s+\d+$", line):
            for i, percentile in enumerate(("p50", "p99", "p99.9")):
                runs[f"{m[1]}, {percentile}, us"].append(int(m[i + 2]) / 1000)
        elif m := re.match(r"throughput ([\d.]+)", line):
            runs["engine, million commands/s"].append(float(m[1]))
        elif m := re.match(r"queue_throughput ring ([\d.]+) mutex ([\d.]+)", line):
            runs["ring, million items/s"].append(float(m[1]))
            runs["mutex, million items/s"].append(float(m[2]))
            runs["ring / mutex"].append(float(m[1]) / float(m[2]))
        elif m := re.match(r"burst (\d+) (\S+) (.*)", line):
            for name, value in re.findall(r"(ns_per_command|L\w+) ([\d.]+)", m[3]):
                runs[m[1], m[2], name].append(float(value))
    return {name: statistics.median(values) for name, values in runs.items()}


servers = [medians(path) for path in sys.argv[1:]]


def show(name, values):
    print(f"{name:66}{min(values):8.2f} to {max(values):.2f}   middle {statistics.median(values):.2f}")


print(len(servers), "servers")
for name in servers[0]:
    if isinstance(name, str):
        show(name, [s[name] for s in servers])

COMPARISONS = (("book", "book-malloc"), ("book-plain-arena", "book-malloc"),
               ("book-plain-arena", "book"), ("stl-arena", "stl-malloc"), ("book", "stl-malloc"))
bursts = [name for name in servers[0] if not isinstance(name, str)]
for metric in dict.fromkeys(name[2] for name in bursts):
    for depth in dict.fromkeys(name[0] for name in bursts):
        def net(server, book):
            # Misses without the replay loop's. Time is left as it is.
            loop = 0 if metric == "ns_per_command" else server[depth, "none", metric]
            return server[depth, book, metric] - loop

        for book in ("stl-malloc", "book-malloc", "book-plain-arena", "book"):
            show(f"{metric}, {depth} orders, {book}", [net(s, book) for s in servers])
        for book, base in COMPARISONS:
            # A percentage of almost nothing means nothing. Some servers report no L2 events.
            changes = [100 * (net(s, book) / net(s, base) - 1) for s in servers if net(s, base) > 0.1]
            if changes:
                show(f"{metric}, {depth} orders, {book} against {base}, %", changes)
