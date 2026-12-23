#!/usr/bin/env python3
"""std_test.py [-j N] [-O LEVEL] [--move] [--out FILE] [DIR...]

libc++'s own tests (libcxx/test/std, or the given directories below
libcxx/test) against the port, with lit and the suite's own rules for what
applies without exceptions and RTTI.
Prints the results per chapter; fails if a test that is not in std.expect
fails, or one that is there passes. FILE gets lit's JSON.
"""
import argparse
import collections
import json
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
import cxxflags  # noqa: E402
import gocbuild  # noqa: E402
from session import Session  # noqa: E402

LIBCXX = os.path.join(gocbuild.ROOT, "third_party", "llvm-project-19.1.7", "libcxx")

CONFIG = """
import os, site
site.addsitedir({utils!r})
import libcxx.test.format, libcxx.test.params, libcxx.test.config, libcxx.test.features
config.name = "goc-libcxx"
config.test_source_root = {source!r}
config.test_format = libcxx.test.format.CxxStandardLibraryTest()
config.recursiveExpansionLimit = 10
config.test_exec_root = {work!r}
os.environ["GOC_SESSION"] = {session!r}
os.environ["GOC_TEST_O"] = {level!r}
for k, v in {{
    "%{{libcxx-dir}}": {libcxx!r}, "%{{include-dir}}": {include!r}, "%{{target-include-dir}}": {include!r}, "%{{lib-dir}}": "/nowhere",
    "%{{module-dir}}": "/nowhere", "%{{test-tools-dir}}": "/nowhere",
    "%{{flags}}": "", "%{{compile_flags}}": {flags!r}, "%{{link_flags}}": "", "%{{exec}}": "%{{executor}} --execdir %T -- ",
}}.items():
    config.substitutions.append((k, v))
libcxx.test.config.configure(libcxx.test.params.DEFAULT_PARAMETERS, libcxx.test.features.DEFAULT_FEATURES, config, lit_config)
"""


def expected():
    """[(pattern, reason)]: std.expect has "PATTERN: REASON" lines; a pattern
    is a regular expression for the whole name."""
    out = []
    with open(os.path.join(HERE, "std.expect")) as f:
        for l in f:
            l = l.strip()
            if l and not l.startswith("#"):
                name, _, why = l.partition(": ")
                out.append((re.compile(name), why))
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("-j", type=int, default=int(os.environ.get("GOC_JOBS") or 12))
    p.add_argument("-O", default="2")
    p.add_argument("--move", action="store_true")
    p.add_argument("--out")
    p.add_argument("-v", action="store_true", help="print the output of new failures")
    p.add_argument("dirs", nargs="*")
    a = p.parse_args()
    kind = ("move" if a.move else "run") + "-O" + a.O
    work = os.path.join(gocbuild.BUILD, "libcxx-test", kind)
    os.makedirs(work, exist_ok=True)
    s = Session(os.path.join(HERE, "std"), [os.path.join(gocbuild.BUILD, n, "objects") for n in ("libc", "libcxx")], os.path.join(work, "session"), a.move)
    s.save()
    source = os.path.join(LIBCXX, "test")
    cfg = os.path.join(work, "lit.site.cfg.py")
    flags = [f for f in cxxflags.args()[1:]] + ["-I", os.path.join(LIBCXX, "test", "support")]
    with open(cfg, "w") as f:
        f.write(CONFIG.format(utils=os.path.join(LIBCXX, "utils"), source=source, work=os.path.join(work, "exec"), session=s.work,
                              level=a.O, libcxx=LIBCXX, include=cxxflags.LIBCXX, flags=" ".join(flags)))
    out = os.path.abspath(a.out or os.path.join(work, "results.json"))
    dirs = [os.path.join(source, d) for d in a.dirs or ["std"]]
    params = ["compiler=" + os.path.join(HERE, "cxx.py"), "std=c++20", "enable_exceptions=False", "enable_rtti=False",
              "enable_experimental=False", "target_triple=x86_64-unknown-linux-musl"]
    # The lit of the same release; its configuration is not next to the tests.
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", PYTHONPATH=os.path.join(LIBCXX, "..", "llvm", "utils", "lit"))
    main = os.path.join(work, "main.py")
    with open(main, "w") as f:
        f.write("import lit.discovery, sys\nfrom lit.main import main\n"
                "if __name__ == '__main__':\n    main({'config_map': {%r: %r}})\n" % (os.path.realpath(os.path.join(source, "lit.cfg.py")), cfg))
    cmd = [sys.executable, main, "-q", "-j", str(a.j), "--timeout", "300", "-o", out] + [w for x in params for w in ("--param", x)] + dirs
    subprocess.run(cmd, env=env, stdout=None if a.v else subprocess.DEVNULL)
    report(out, a.v)


def report(out, verbose):
    with open(out) as f:
        tests = json.load(f)["tests"]
    want, used = expected(), collections.Counter()
    table = collections.defaultdict(collections.Counter)
    bad = 0
    for t in sorted(tests, key=lambda t: t["name"]):
        name = t["name"].split(" :: ", 1)[1]
        chapter = "/".join(name.split("/")[:2])
        code = t["code"]
        why = next((i for i, (r, _) in enumerate(want) if r.fullmatch(name)), None)
        if code in ("FAIL", "TIMEOUT", "UNRESOLVED", "XPASS"):
            if why is None:
                bad += 1
                print("%s %s" % (code, name))
            else:
                used[why] += 1
                code = "known failure"
        table[chapter][code] += 1
    for i, (r, reason) in enumerate(want):
        if used[i]:
            print("%4d known: %s: %s" % (used[i], r.pattern, reason))
    total = collections.Counter()
    for c, n in sorted(table.items()):
        total.update(n)
        print("%-28s %s" % (c, ", ".join("%d %s" % (v, k) for k, v in sorted(n.items()))))
    print("%-28s %s" % ("all", ", ".join("%d %s" % (v, k) for k, v in sorted(total.items()))))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
