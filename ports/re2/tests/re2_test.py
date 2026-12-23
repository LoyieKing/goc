#!/usr/bin/env python3
"""re2_test.py [-j N] [-O LEVEL] [--objects NAME] [--move] [--quick] [TEST...]

RE2's own tests (all of its Makefile, or TEST such as parse_test), with
GoogleTest from the V8 tree. --move runs them on a Go runtime that moves
goroutine stacks all the time; --quick leaves out the Makefile's BIGTESTS.
"""
import argparse
import concurrent.futures
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.join(HERE, "..", "..", "tools"), os.path.join(HERE, "..")]
import build  # noqa: E402
import gocbuild  # noqa: E402
from session import Session  # noqa: E402

GTEST = os.path.join(gocbuild.V8, "third_party", "googletest", "src", "googletest")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("-j", type=int, default=12)
    p.add_argument("-O", default="2")
    p.add_argument("--objects", default="objects", help="name of the ports' object lists")
    p.add_argument("--move", action="store_true")
    p.add_argument("--quick", action="store_true")
    p.add_argument("--timeout", type=int, default=3600)
    p.add_argument("tests", nargs="*")
    a = p.parse_args()
    with open(os.path.join(build.TREE, "Makefile")) as f:
        text = f.read()
    tests = []
    for name in ("TESTS", "BIGTESTS")[:1 if a.quick else 2]:
        tests += re.findall(r"obj/test/(\w+)", re.search(r"^%s=\\\n((?:\t.*\n)+)" % name, text, re.M).group(1))
    if a.tests:
        tests = a.tests
    sw = ["-O" + a.O] + gocbuild.DEFAULT_SWITCHES[1:]
    clang = build.args() + ["-I" + os.path.join(GTEST, "include")]
    b = gocbuild.Builder(a.j)
    # main is the Go program's; the C one is t_main.
    support = b.compile_all([gocbuild.Unit("src/" + f, GTEST, "main", clang + ["-I" + GTEST], sw + ["--ir-renames", "main:t_main"])
                             for f in ("gtest-all.cc", "gtest_main.cc")]
                            + [gocbuild.Unit(f, build.TREE, "main", clang, sw) for f in build.files("TESTOFILES")], "test support")
    objs = b.compile_all([gocbuild.Unit("re2/testing/%s.cc" % t, build.TREE, "main", clang, sw) for t in tests], "tests")
    work = os.path.join(gocbuild.BUILD, "re2-test", ("move" if a.move else "run") + "-O" + a.O)
    lists = [os.path.join(gocbuild.BUILD, n, a.objects) for n in ("libc", "libcxx", "abseil", "re2")]
    start = time.time()
    s = Session(os.path.join(HERE, "main"), lists, os.path.join(work, "session"), a.move)
    print("packages: %.1f s" % (time.time() - start))

    def one(t, obj):
        exe = os.path.join(work, t)
        t0 = time.time()
        how = s.link(support + [obj], exe)
        t1 = time.time()
        with open(exe + ".log", "w") as log:
            try:
                code = subprocess.run([exe], stdout=log, stderr=subprocess.STDOUT, timeout=a.timeout, cwd=work).returncode
            except subprocess.TimeoutExpired:
                code = "timeout"
        with open(exe + ".log", errors="replace") as f:
            out = f.read()
        m = re.search(r"^\[  PASSED  \] (\d+) test", out, re.M)
        n = int(m.group(1)) if m else 0
        ok = code == 0 and n > 0 and "[  FAILED  ]" not in out
        return ok, "%s %-22s %3d passed, link %.1f s (%s), run %.1f s" % ("PASS" if ok else "FAIL", t, n, t1 - t0, how, time.time() - t1), "" if ok else "exit %s\n%s" % (code, out[-5000:])

    bad = 0
    with concurrent.futures.ThreadPoolExecutor(a.j) as pool:
        for f in concurrent.futures.as_completed([pool.submit(one, t, o) for t, o in zip(tests, objs)]):
            ok, line, log = f.result()
            bad += not ok
            print(line + ("\n" + log if log else ""), flush=True)
    print("%d of %d test programs passed" % (len(tests) - bad, len(tests)))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
