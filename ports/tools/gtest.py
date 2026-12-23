"""Test programs with GoogleTest from the V8 tree, on goroutine stacks."""
import argparse
import concurrent.futures
import os
import re
import subprocess
import sys
import time

import gocbuild
from session import LinkError, Session

SRC = os.path.join(gocbuild.V8, "third_party", "googletest", "src")
# Death tests fork, which a Go program cannot: nodeath.h turns them off.
INCLUDE = ["-I" + os.path.join(SRC, d, "include") for d in ("googletest", "googlemock")] + [
    "-include", os.path.join(os.path.dirname(os.path.abspath(__file__)), "nodeath.h")]
# The Go program's main calls the C one under this name.
MAIN = ["--ir-renames", "main:t_main"]


def parser(doc):
    p = argparse.ArgumentParser(description=doc, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("-j", type=int, default=int(os.environ.get("GOC_JOBS") or 12))
    p.add_argument("-O", default="2", help="optimization level of the tests")
    p.add_argument("--objects", default="objects", help="name of the ports' object lists")
    p.add_argument("--move", action="store_true", help="on a Go runtime that moves goroutine stacks all the time")
    p.add_argument("--timeout", type=int, default=1800)
    p.add_argument("tests", nargs="*")
    return p


def switches(a):
    return ["-O" + a.O] + gocbuild.DEFAULT_SWITCHES[1:]


def framework(clang, sw, main=True):
    """GoogleTest and GoogleMock; main: only their main function."""
    d = os.path.join(SRC, "googlemock")
    clang = clang + INCLUDE + ["-I" + d, "-I" + os.path.join(SRC, "googletest")]
    if main:
        return [gocbuild.Unit("src/gmock_main.cc", d, "main", clang, sw + MAIN)]
    return [gocbuild.Unit("src/gmock-all.cc", d, "main", clang, sw), gocbuild.Unit("src/gtest-all.cc", os.path.join(SRC, "googletest"), "main", clang, sw)]


def expected(path):
    """{test program: (failing cases, reason)} from "PROGRAM CASE,...: REASON"
    lines; CASE is * if the program cannot run."""
    out = {}
    with open(path) as f:
        for l in f:
            if l.strip() and not l.startswith("#"):
                head, _, why = l.strip().partition(": ")
                name, cases = head.split(None, 1)
                old = out.get(name, (set(), []))
                out[name] = (old[0] | {c.strip() for c in cases.split(",")}, old[1] + [why])
    return out


def run_all(a, libs, main, work, programs, known=None, env=None, env_of=None):
    """Links and runs programs: [(name, objects or None)]. Ends the process
    with status 1 if anything but the known cases failed, or one of them
    passed."""
    known = known or {}
    work = os.path.join(work, ("move" if a.move else "run") + "-O" + a.O)
    start = time.time()
    s = Session(main, [os.path.join(gocbuild.BUILD, n, a.objects) for n in libs], os.path.join(work, "session"), a.move)
    print("packages: %.1f s" % (time.time() - start), flush=True)
    count = {"passed": 0, "failed": 0, "skipped": 0}

    def one(name, objs):
        cases, why = known.get(name, (set(), []))
        if objs is None:
            return cases == {"*"}, "%s %s: does not compile%s" % ("KNOWN" if cases == {"*"} else "FAIL", name, ": " + why[0] if why else ""), ""
        exe = os.path.join(work, name)
        t0 = time.time()
        try:
            how = s.link(objs, exe)
        except (LinkError, RuntimeError) as e:
            return cases == {"*"}, "%s %s: does not link" % ("KNOWN" if cases == {"*"} else "FAIL", name), str(e)
        t1 = time.time()
        with open(exe + ".log", "w") as log:
            try:
                code = subprocess.run([exe], stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT, timeout=a.timeout, cwd=work,
                                      env=dict(os.environ, **(env or {}), **(env_of or {}).get(name, {}))).returncode
            except subprocess.TimeoutExpired:
                code = "timeout"
        t2 = time.time()
        os.unlink(exe)
        with open(exe + ".log", errors="replace") as f:
            out = f.read()
        m = re.search(r"^\[  PASSED  \] (\d+) test", out, re.M)
        skipped = set(re.findall(r"^\[  SKIPPED \] (\S+)$", out, re.M))
        failed = set(re.findall(r"^\[  FAILED  \] ([\w/]+\.[\w/]+)", out, re.M))
        n = int(m.group(1)) if m else 0
        count["passed"] += n
        count["failed"] += len(failed)
        count["skipped"] += len(skipped)
        # A program that died printed no summary.
        ok = m is not None and failed == cases and (code == 0) == (not failed) or m is None and cases == {"*"}
        if "[=====" not in out and not cases:  # not GoogleTest: it says by its status alone
            ok = code == 0
        word = "FAIL" if not ok else "KNOWN" if cases else "PASS"
        line = "%-5s %-34s %3d passed, %d failed, %d skipped; link %.1f s (%s), run %.1f s" % (word, name, n, len(failed), len(skipped), t1 - t0, how, t2 - t1)
        for w in why if ok else ():
            line += "\n      " + w
        return ok, line, "" if ok else "exit %s, failed: %s\n%s" % (code, " ".join(sorted(failed)) or "-", out[-4000:])

    bad = 0
    with concurrent.futures.ThreadPoolExecutor(a.j) as pool:
        for f in concurrent.futures.as_completed([pool.submit(one, n, o) for n, o in programs]):
            ok, line, log = f.result()
            bad += not ok
            print(line + ("\n" + log if log else ""), flush=True)
    print("%d of %d test programs as expected; %d tests passed, %d failed, %d skipped"
          % (len(programs) - bad, len(programs), count["passed"], count["failed"], count["skipped"]))
    sys.exit(1 if bad else 0)
