#!/usr/bin/env python3
"""libc_test.py [-j N] [-O LEVEL] [--move] [NAME...]

libc-test, the test suite of musl, against the port. The suite is cloned at
the pinned commit into third_party/libc-test. Fails if a test that is not in
libc-test.expect fails, or one that is there passes.
"""
import argparse
import concurrent.futures
import glob
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
import gocbuild  # noqa: E402
import prog  # noqa: E402
from session import LinkError, Session  # noqa: E402

TREE = os.path.join(gocbuild.ROOT, "third_party", "libc-test")
FLAGS = ["-std=c99", "-D_POSIX_C_SOURCE=200809L", "-w", "-fno-builtin", "-frounding-math", "-Isrc/common"]


def fetch():
    pin = dict(l.strip().split("=", 1) for l in open(os.path.join(HERE, "..", "VERSION")) if "=" in l)
    if not os.path.isdir(TREE):
        tmp = TREE + ".tmp"
        shutil.rmtree(tmp, ignore_errors=True)
        subprocess.run(["git", "clone", "-q", pin["test_url"], tmp], check=True)
        os.rename(tmp, TREE)
    subprocess.run(["git", "-C", TREE, "checkout", "-q", pin["test_commit"]], check=True)


def expected():
    """NAME (or NAME@move): why it fails or cannot run."""
    out = {}
    with open(os.path.join(HERE, "libc-test.expect")) as f:
        for l in f:
            l = l.split("#")[0].strip()
            if l:
                name, _, why = l.partition(": ")
                out[name] = why
    return out


def options():
    """options.h of the api tests, as the Makefile makes it."""
    out = os.path.join(gocbuild.BUILD, "libc-test", "inc", "options.h")
    r = subprocess.run([os.path.join(gocbuild.ROOT, "third_party/llvm-19.1.7-clang-build/bin/clang"), "-E", "-"] + prog.c_args(),
                       stdin=open(os.path.join(TREE, "src/common/options.h.in")), capture_output=True, text=True, check=True)
    text, on, name = "", False, ""
    for l in r.stdout.splitlines():
        if "optiongroups_unistd_end" in l:
            on = True
            continue
        w = l.split()
        if not on or not w or l.startswith("#"):
            continue
        if not name:
            name = w[0]
            if len(w) == 1:
                continue
        text += "#define %s %s\n" % (name, w[-1])
        name = ""
    gocbuild.put(text, out)
    return os.path.dirname(out)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("-j", type=int, default=int(os.environ.get("GOC_JOBS") or 12))
    p.add_argument("-O", default="2")
    p.add_argument("--move", action="store_true")
    p.add_argument("-v", action="store_true", help="print the output of failures")
    p.add_argument("names", nargs="*")
    a = p.parse_args()
    fetch()
    want = expected()
    work = os.path.join(gocbuild.BUILD, "libc-test", "move" if a.move else "run")
    names = sorted(f[4:-2] for d in ("functional", "regression", "math", "musl", "api") for f in glob.glob("src/%s/*.c" % d, root_dir=TREE))
    names = [n for n in names if not n.endswith("_dso") and n != "api/main" and (not a.names or n in a.names)]
    b = gocbuild.Builder(a.j, keep_going=True, quiet=True)
    switches = ["-O" + a.O] + gocbuild.DEFAULT_SWITCHES[1:]

    def unit(name):
        args = prog.c_args() + FLAGS
        if name.startswith("api/"):
            args = prog.c_args() + ["-std=c99", "-pedantic-errors", "-Werror", "-Wno-unused", "-Wno-strict-prototypes", "-Wno-switch-bool", "-D_XOPEN_SOURCE=700", "-Isrc/common", "-I" + inc]
        elif not name.startswith("common/"):
            return gocbuild.Unit("src/%s.c" % name, TREE, "main", args, switches + ["--ir-renames", "main:t_main"])
        return gocbuild.Unit("src/%s.c" % name, TREE, "main", args, switches)

    inc = options()
    common = b.compile_all([unit("common/" + n) for n in ("fdfill", "memfill", "mtest", "path", "print", "rand", "setrlim", "utf8", "vmfill")], "common")
    s = Session(os.path.join(HERE, "libc-test"), [os.path.join(gocbuild.BUILD, "libc", "objects")], work, a.move)

    def test(name):
        if want.get(name, "").startswith("skip"):
            return "skip", ""
        obj, log = b.compile(unit(name))
        if not obj:
            return "FAIL", "compile: " + "\n".join(l for l in log.splitlines()[2:] if "error" in l or "goc build" in l)[:2000]
        if name.startswith("api/"):
            return "ok", ""
        d = os.path.join(work, name.replace("/", "_"))
        shutil.rmtree(d, ignore_errors=True)
        os.makedirs(d)
        exe = os.path.join(d, os.path.basename(name) + ".exe")
        objs = [obj] + common
        if name == "functional/tls_align":  # its other half
            objs.append(b.compile(unit(name + "_dso"))[0])
        try:
            s.link(objs, exe)
        except LinkError as e:
            return "FAIL", str(e)
        try:
            r = subprocess.run([exe], cwd=d, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
        except subprocess.TimeoutExpired as e:
            return "FAIL", "timeout\n" + (e.stdout or b"").decode(errors="replace")[-3000:]
        shutil.rmtree(d, ignore_errors=True)
        return "ok" if r.returncode == 0 else "FAIL", "exit %d\n%s" % (r.returncode, r.stdout.decode(errors="replace")[:3000])

    bad, count = 0, {}
    with concurrent.futures.ThreadPoolExecutor(a.j) as pool:
        for name, (state, log) in zip(names, pool.map(test, names)):
            known = want.get(name) or (a.move and want.get(name + "@move"))
            if known and known.startswith("maybe"):
                state = "either way (%s)" % state
            elif known and state != "skip":
                state = "known failure" if state == "FAIL" else "PASSES NOW"
            group = name.split("/")[0]
            count.setdefault(group, {}).setdefault(state, 0)
            count[group][state] += 1
            if state in ("FAIL", "PASSES NOW"):
                bad += 1
            if state in ("FAIL", "PASSES NOW") or a.v and state != "ok":
                print("%s %s%s" % (state, name, "\n    " + "\n    ".join(log.splitlines()[:12 if a.v else 4]) if log else ""))
    for g, c in sorted(count.items()):
        print("%s: %s" % (g, ", ".join("%d %s" % (n, k) for k, n in sorted(c.items()))))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
