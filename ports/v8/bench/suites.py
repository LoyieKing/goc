#!/usr/bin/env python3
"""suites.py V8_TREE OUT: Octane, Kraken and SunSpider from V8's tree as
scripts of one file each, which any engine with print runs.

OUT/octane.js is run.js with its loads in place (and a read for zlib): it
prints "Name: score" for each benchmark and the total. OUT/kraken/*.js and OUT/sunspider/*.js are the
tests wrapped as bench/sunspider-wrap.py does (a Kraken test's data stays
outside the timed function): each prints "<name> <ms per run> <runs>", the
best of 5 batches after 150 ms of warm-up.
"""
import importlib.util
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location(
    "wrap", os.path.join(HERE, "..", "..", "..", "bench", "sunspider-wrap.py"))
wrap = importlib.util.module_from_spec(spec)
spec.loader.exec_module(wrap)


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def octane(src, out):
    run = read(os.path.join(src, "run.js"))
    load = re.compile(r"^load\(base_dir \+ '([^']+)'\);$", re.M)
    # zlib's Emscripten code takes the shell's read when it sees a shell; only
    # d8 has one, and the benchmark never calls it.
    head = 'if (typeof read === "undefined") globalThis.read = function () { throw new Error("read"); };\n'
    write(os.path.join(out, "octane.js"), head + load.sub(lambda m: read(os.path.join(src, m[1])), run))


def tests(src, out, data):
    names = read(os.path.join(src, "LIST")).split()
    for name in names:
        head = read(os.path.join(src, name + "-data.js")) + "\n" if data else ""
        body = read(os.path.join(src, name + ".js"))
        write(os.path.join(out, name + ".js"), head + wrap.HEAD + body + "\n}\n" + wrap.FOOT % name)
    return names


def main():
    tree, out = sys.argv[1], sys.argv[2]
    data = os.path.join(tree, "test", "benchmarks", "data")
    octane(os.path.join(data, "octane"), out)
    k = tests(os.path.join(data, "kraken"), os.path.join(out, "kraken"), True)
    s = tests(os.path.join(data, "sunspider"), os.path.join(out, "sunspider"), False)
    print("suites: octane, %d kraken, %d sunspider in %s" % (len(k), len(s), out))


if __name__ == "__main__":
    main()
