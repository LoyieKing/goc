#!/usr/bin/env python3
"""re2_test.py [options] [TEST...]

RE2's own tests: all of its Makefile, or TEST such as parse_test. --quick
leaves out the Makefile's BIGTESTS.
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.join(HERE, "..", "..", "tools"), os.path.join(HERE, "..")]
import build  # noqa: E402
import gocbuild  # noqa: E402
import gtest  # noqa: E402


def main():
    p = gtest.parser(__doc__)
    p.add_argument("--quick", action="store_true")
    a = p.parse_args()
    with open(os.path.join(build.TREE, "Makefile")) as f:
        text = f.read()
    tests = a.tests
    if not tests:
        for name in ("TESTS", "BIGTESTS")[:1 if a.quick else 2]:
            tests += re.findall(r"obj/test/(\w+)", re.search(r"^%s=\\\n((?:\t.*\n)+)" % name, text, re.M).group(1))
    sw, clang = gtest.switches(a), build.args()
    b = gocbuild.Builder(a.j)
    support = b.compile_all(gtest.framework(clang, sw) + gtest.framework(clang, sw, main=False)
                            + [gocbuild.Unit(f, build.TREE, "main", clang + gtest.INCLUDE, sw) for f in build.files("TESTOFILES")], "test support")
    objs = b.compile_all([gocbuild.Unit("re2/testing/%s.cc" % t, build.TREE, "main", clang + gtest.INCLUDE, sw) for t in tests], "tests")
    gtest.run_all(a, ("libc", "libcxx", "abseil", "re2"), os.path.join(HERE, "main"), os.path.join(gocbuild.BUILD, "re2-test"),
                  [(t, support + [o]) for t, o in zip(tests, objs)])


if __name__ == "__main__":
    main()
