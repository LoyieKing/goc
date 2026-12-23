#!/usr/bin/env python3
"""build.py: RE2 for goc. Needs third_party/re2 (fetch.sh) and ports/abseil.
Writes build/ports/re2/objects.

Programs compile against it with -I third_party/re2.
"""
import argparse
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))
import cxxflags  # noqa: E402
import gocbuild  # noqa: E402

PKG = "github.com/LoyieKing/goc/ports/re2"
TREE = os.path.join(gocbuild.ROOT, "third_party", "re2")
ABSEIL = os.path.join(gocbuild.V8, "third_party", "abseil-cpp")


def args(abseil=ABSEIL):
    return cxxflags.args() + ["-w", "-DNDEBUG", "-I.", "-I" + abseil]


def files(name):
    """The sources of a list of objects in RE2's Makefile."""
    with open(os.path.join(TREE, "Makefile")) as f:
        text = f.read()
    return [o + ".cc" for o in re.findall(r"obj/(\S+?)\.o", re.search(r"^%s=\\\n((?:\t.*\n)+)" % name, text, re.M).group(1))]


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("-j", type=int, help="compiles at once")
    p.add_argument("-O", default="2", help="optimization level")
    p.add_argument("--out", default="objects", help="name of the object list")
    p.add_argument("--abseil", default=ABSEIL, help="Abseil's source")
    a = p.parse_args()
    switches = ["-O" + a.O] + gocbuild.DEFAULT_SWITCHES[1:]
    units = [gocbuild.Unit(f, TREE, PKG, args(a.abseil), switches) for f in files("OFILES")]
    objs = gocbuild.Builder(a.j).compile_all(units, "re2")
    gocbuild.write_list(os.path.join(gocbuild.BUILD, "re2", a.out), PKG, objs)


if __name__ == "__main__":
    main()
