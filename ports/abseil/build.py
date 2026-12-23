#!/usr/bin/env python3
"""build.py [--tree DIR]: Abseil for goc, all of it that has code and no
tests. DIR is its source, by default the one in the V8 tree (ports/v8/fetch.sh;
V8_DIR if that is elsewhere), which has V8's own changes. Needs ports/libcxx.
Writes build/ports/abseil/objects.

Programs compile against it with -I DIR.
"""
import argparse
import glob
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))
import cxxflags  # noqa: E402
import gocbuild  # noqa: E402

PKG = "github.com/LoyieKing/goc/ports/abseil"
TREE = os.path.join(gocbuild.V8, "third_party", "abseil-cpp")
NOT_LIBRARY = re.compile(r"_test[_.]|_test_|test_|_testing|benchmark|mock|/testing/|fuzz|print_hash_of|_gentables|gaussian_distribution_gen|status_matchers|_win\.cc"
                         r"|chi_square|scoped_set_env|stack_consumption")


def sources(tree):
    return sorted(f for f in glob.glob("absl/**/*.cc", root_dir=tree, recursive=True) if not NOT_LIBRARY.search(f))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("-j", type=int, help="compiles at once")
    p.add_argument("-O", default="2", help="optimization level")
    p.add_argument("--out", default="objects", help="name of the object list")
    p.add_argument("--tree", default=TREE)
    a = p.parse_args()
    switches = ["-O" + a.O] + gocbuild.DEFAULT_SWITCHES[1:]
    units = []
    for f in sources(a.tree):
        extra = ["-maes", "-msse4.1"] if "randen_hwaes" in f else []
        units.append(gocbuild.Unit(f, a.tree, PKG, cxxflags.args() + ["-w", "-I.", "-DNDEBUG"] + extra, switches))
    objs = gocbuild.Builder(a.j).compile_all(units, "abseil")
    gocbuild.write_list(os.path.join(gocbuild.BUILD, "abseil", a.out), PKG, objs)


if __name__ == "__main__":
    main()
