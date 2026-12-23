#!/usr/bin/env python3
"""prog.py DIR -o BINARY [--lib NAME...] [-O LEVEL] [-- CLANG ARGS]

Builds a Go program with C and C++ files against the ports: compiles the files
of DIR into package main, settles all symbols, and runs go build. NAME is a
port that has been built (default: libc). DIR needs a go.mod that finds
github.com/LoyieKing/goc/ports, and must import the Go package of each port.
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gocbuild  # noqa: E402

LIBC = os.path.join(gocbuild.BUILD, "libc")
RESOURCE = os.path.join(gocbuild.ROOT, "third_party/llvm-19.1.7-clang-build/lib/clang/19/include")


def c_args():
    """For C against the libc port."""
    return ["-nostdinc", "-isystem", RESOURCE, "-isystem", os.path.join(LIBC, "include")]


def libs(names, objects="objects"):
    return [os.path.join(gocbuild.BUILD, n, objects) for n in names]


def main():
    argv, clang = sys.argv[1:], []
    if "--" in argv:
        i = argv.index("--")
        argv, clang = argv[:i], argv[i + 1:]
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("dir")
    p.add_argument("-o", required=True)
    p.add_argument("-O", default="2")
    p.add_argument("-j", type=int)
    p.add_argument("--lib", action="append", default=[])
    p.add_argument("--objects", default="objects", help="name of the ports' object lists")
    a = p.parse_args(argv)
    d = os.path.abspath(a.dir)
    names = a.lib or ["libc"]
    units = []
    for f in sorted(os.listdir(d)):
        if f.endswith((".c", ".cc", ".cpp")):
            args = c_args()
            if not f.endswith(".c"):
                import cxxflags
                args = cxxflags.args()
            units.append(gocbuild.Unit(f, d, "main", args + clang, ["-O" + a.O] + gocbuild.DEFAULT_SWITCHES[1:]))
    objs = gocbuild.Builder(a.j).compile_all(units, os.path.basename(d))
    resolve, build = gocbuild.link(d, libs(names, a.objects), os.path.abspath(a.o), extra=[("main", o) for o in objs])
    print("%s: resolve %.1f s, go build %.1f s" % (a.o, resolve, build))


if __name__ == "__main__":
    main()
