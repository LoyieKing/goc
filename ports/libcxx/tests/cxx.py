#!/usr/bin/env python3
"""cxx.py: a C++ compiler driver as libc++'s test suite expects one, on goc.
GOC_SESSION is the directory of a saved session (ports/tools/session.py),
GOC_TEST_O the optimization level."""
import os
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools"))
import gocbuild  # noqa: E402
from session import LinkError, Session  # noqa: E402

CLANG = os.path.join(gocbuild.ROOT, "third_party", "llvm-19.1.7-clang-build", "bin", "clang++")


def main():
    out, sources, objects, args, link = "a.out", [], [], [], True
    words = iter(sys.argv[1:])
    for a in words:
        if a in ("-E", "-fsyntax-only", "--version", "-dM", "-S", "--precompile", "-v", "-###"):
            os.execv(CLANG, [CLANG] + sys.argv[1:])
        elif a == "-o":
            out = next(words)
        elif a == "-c":
            link = False
        elif a in ("-include", "-isystem", "-I", "-D", "-Xclang", "-x", "-mllvm"):
            args += [a, next(words)]
        elif a.startswith("-O") or a.startswith("-l") or a.startswith("-L") or a in ("-pthread",):
            pass
        elif a.endswith((".cpp", ".cc")) and not a.startswith("-"):
            sources.append(a)
        elif a.endswith(".o") and not a.startswith("-"):
            objects.append(a)
        else:
            args.append(a)
    switches = ["-O" + os.environ.get("GOC_TEST_O", "2")] + gocbuild.DEFAULT_SWITCHES[1:] + ["--pkg", "main", "--ir-renames", "main:t_main"]
    tmp = tempfile.mkdtemp(prefix="goc-cxx.", dir=os.path.dirname(os.path.abspath(out)))
    try:
        for i, src in enumerate(sources):
            obj = os.path.abspath(out) if not link else os.path.join(tmp, "%d_%s.goobj" % (i, os.path.basename(src)))
            r = subprocess.run([gocbuild.GOC, "build", src, "-o", obj] + switches + ["--"] + args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
            if r.returncode:
                sys.stderr.write("goc-compile-failed\n" + r.stdout)
                return 1
            for l in r.stdout.splitlines():
                if "warning:" in l:
                    print(l)
            objects.append(obj)
        if link:
            how = Session.load(os.environ["GOC_SESSION"]).link(objects, os.path.abspath(out))
            if how == "full":
                print("goc-full-link")
    except LinkError as e:
        sys.stderr.write("goc-link-failed\n%s\n" % e)
        return 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
