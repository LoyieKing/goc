#!/usr/bin/env python3
"""summarize.py OUT: the tables of a compare.sh run, in Markdown.

Octane: the median score of each benchmark over the rounds (higher is
faster), and their geometric mean over the benchmarks every engine finished.
Kraken and SunSpider: the median ms per run, and the geometric mean over the
tests every engine finished (lower is faster). Ratios are to the native d8.
"""
import glob
import math
import os
import re
import statistics
import sys

ENGINES = ["native", "goc-d8", "goc-go", "v8go", "goc-qjs"]


def runs(out, suite, engine):
    return sorted(glob.glob(os.path.join(out, "%s-%s-r*.txt" % (suite, engine))))


def parse(path, pattern):
    found, rss, bad = {}, [], 0
    for line in open(path, errors="replace"):
        line = line.strip()
        if line.startswith("RSS "):
            rss.append(int(line.split()[1]))
        elif line.startswith("EXIT ") and line != "EXIT 0":
            bad += 1
        else:
            m = pattern.match(line)
            if m:
                found[m[1]] = float(m[2])
    return found, rss, bad


def medians(out, suite, pattern):
    table, rss, bad = {}, {}, {}
    for e in ENGINES:
        values, peaks, b = {}, [], 0
        for path in runs(out, suite, e):
            found, r, x = parse(path, pattern)
            for k, v in found.items():
                values.setdefault(k, []).append(v)
            peaks += r
            b += x
        table[e] = {k: statistics.median(v) for k, v in values.items()}
        rss[e], bad[e] = (max(peaks) if peaks else 0), b
    return table, rss, bad


def geomean(xs):
    return math.exp(sum(math.log(x) for x in xs) / len(xs)) if xs else float("nan")


def suite_table(title, table, keys, higher, unit):
    print("### %s\n" % title)
    print("| | " + " | ".join(ENGINES) + " |")
    print("|---" * (len(ENGINES) + 1) + "|")
    common = [k for k in keys if all(k in table[e] for e in ENGINES)]
    for k in keys:
        cells = []
        for e in ENGINES:
            v = table[e].get(k)
            cells.append("—" if v is None else ("%.0f" % v if higher else "%.2f" % v))
        print("| %s | %s |" % (k, " | ".join(cells)))
    means = {e: geomean([table[e][k] for k in common]) for e in ENGINES}
    print("| **geomean (%d)** | %s |" % (len(common), " | ".join(
        ("%.0f" if higher else "%.2f") % means[e] for e in ENGINES)))
    base = means["native"]
    print("| **vs native** | %s |\n" % " | ".join(
        "%.3f" % ((means[e] / base) if higher else (base / means[e])) for e in ENGINES))
    print("%s; the ratio row is the speed relative to the native d8 (higher is faster).\n" % unit)
    return means


def main():
    out = sys.argv[1]
    octane, orss, obad = medians(out, "octane", re.compile(r"^([A-Za-z0-9]+): ([0-9.]+)$"))
    keys = [k for k in octane["native"]]
    suite_table("Octane", octane, keys, True, "Scores, median of the rounds")
    for s in ("kraken", "sunspider"):
        t, _, bad = medians(out, s, re.compile(r"^([a-z0-9-]+) ([0-9.]+) [0-9]+$"))
        if not t["native"]:
            continue
        suite_table(s.capitalize(), t, sorted(t["native"]), False, "ms per run, median of the rounds")
        if any(bad.values()):
            print("Runs that failed: %s\n" % bad)
    print("### Peak RSS of an Octane run (MiB)\n")
    print("| " + " | ".join(ENGINES) + " |")
    print("|---" * len(ENGINES) + "|")
    print("| " + " | ".join("%.0f" % (orss[e] / 1024) for e in ENGINES) + " |\n")
    if any(obad.values()):
        print("Octane runs that failed: %s\n" % obad)
    embed = {}
    for e in ("goc-go", "v8go"):
        p = os.path.join(out, "embed-%s.txt" % e)
        if os.path.exists(p):
            for line in open(p):
                m = re.match(r"^EMBED (\S+)\s+([0-9.]+) ns/op", line)
                if m:
                    embed.setdefault(m[1], {})[e] = float(m[2])
    if embed:
        print("### From Go (ns per operation, lower is faster)\n")
        print("| | goc-go | v8go | goc-go / v8go |\n|---|---|---|---|")
        for k, v in embed.items():
            g, c = v.get("goc-go"), v.get("v8go")
            print("| %s | %.0f | %.0f | %.2f |" % (k, g or 0, c or 0, (g / c) if g and c else float("nan")))
        print()
    for e in ("goc-go", "v8go"):
        p = os.path.join(out, "parallel-%s.txt" % e)
        if os.path.exists(p):
            print("Parallel, %s:\n\n```\n%s```\n" % (e, "".join(l for l in open(p) if l.startswith("PARALLEL"))))


if __name__ == "__main__":
    main()
