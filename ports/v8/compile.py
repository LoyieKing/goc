#!/usr/bin/env python3
"""compile.py [FILTER]: V8's C++ files, compiled by goc against ports/libcxx.

build.sh has to have built d8 with V8's own clang first: that generates the
sources (Torque, bytecodes, the snapshot), and its ninja files say which files
d8 consists of and with which switches. Writes build/ports/v8/objects, for goc
resolve -objects. With FILTER, only the files whose path contains it, and no
list.
"""
import argparse
import json
import os
import shlex
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))
import cxxflags  # noqa: E402
import gocbuild  # noqa: E402

PKG = "github.com/LoyieKing/goc/ports/v8"
V8 = os.environ.get("V8_GOC") or os.path.join(gocbuild.ROOT, "third_party", "v8", "v8-goc")
# V8's libc++ (ports/libcxx is in its place), and BoringSSL, which has only
# SHA-256 to do: V8 has its own, which the patch chooses for goc.
LEAVE_OUT = ("third_party/libc++/", "third_party/libc++abi/", "third_party/boringssl/")
# What of the switches says something about the program. The others are about
# warnings, debug information, and V8's own clang and its sysroot. Without
# -fno-math-errno, sin and sqrt are calls that may set errno: no inlining.
KEEP = ("-D", "-U", "-I", "-std=", "-m", "-fno-delete-null-pointer-checks", "-fno-math-errno", "-ffp-contract=")
DROP = ("-m64", "-D_FORTIFY_SOURCE", "-D_LIBCPP_", "-D_LIBCXXABI_", "-DCR_", "-DLIBCXX", "-D_GLIBCXX",
        # Objects collected in a section of the ELF linker: goc has none.
        "-DCPPGC_ENABLE_OBJECT_SECTION_GCINFO")


def ninja(out, *args):
    return subprocess.run([os.path.join(V8, "third_party/ninja/ninja"), *args], cwd=out, check=True, capture_output=True, text=True).stdout


def link_inputs(out, target):
    """The object files ninja links into target, also by way of archives."""
    objs, seen, todo = [], set(), [target]
    while todo:
        more = []
        lines = ninja(out, "-t", "query", *todo).splitlines()
        todo, on = [], False
        for l in lines:
            if l.startswith("  "):
                if not l.startswith("    "):
                    on = l.startswith("  input:")
                elif on and not l.strip().startswith("|"):
                    more.append(l.strip())
        for f in more:
            if f not in seen:
                seen.add(f)
                if f.endswith(".o"):
                    objs.append(f)
                elif f.endswith(".a"):
                    todo.append(f)
    return objs


def units(out, target, switches):
    """V8's files, and src/api.cc of this package with the switches of d8."""
    commands = {x["output"]: x for x in json.loads(ninja(out, "-t", "compdb"))}
    common = cxxflags.args()[1:] + ["-idirafter", os.path.join(HERE, "include"), "-w"]
    for o in link_inputs(out, target):
        x = commands[o]
        src = x["file"]
        if any(d in src for d in LEAVE_OUT) or not src.endswith((".cc", ".cpp", ".c")):
            continue
        words = shlex.split(x["command"])
        if "-fexceptions" in words:
            sys.exit("compile.py: %s needs exceptions" % src)
        args, skip = [], False
        for w in words[1:]:
            if skip:
                skip = False
            elif w in ("-mllvm", "-Xclang"):
                skip = True
            elif w.startswith(KEEP) and not w.startswith(DROP) and "third_party/libc++" not in w:
                args.append(w)
        if src.endswith(".c"):
            args = [w for w in args if not w.startswith("-std=c++")]
        yield gocbuild.Unit(src, out, PKG, args + common, switches)
        if src.endswith("src/d8/d8.cc"):
            yield gocbuild.Unit(os.path.join(HERE, "src", "api.cc"), out, PKG, args + common, switches)


def blob(out):
    """V8's builtins out of the assembly mksnapshot wrote. Returns the file to
    compile for them. The assembly has nothing but data and labels."""
    parts, cur = {}, None
    with open(os.path.join(out, "gen", "embedded.S")) as f:
        for l in f:
            l = l.strip()
            if l.startswith("v8_") and l.endswith(":"):
                cur = parts.setdefault(l[:-1], bytearray())
            elif l.startswith((".octa", ".byte", ".long", ".quad")):
                n = {".octa": 16, ".byte": 1, ".long": 4, ".quad": 8}[l[:5]]
                for w in l[5:].split(","):
                    cur += int(w, 0).to_bytes(n, "little")
            elif l.startswith(".balign") and cur:
                cur += bytes(-len(cur) % int(l.split()[1]))
    dst = os.path.join(gocbuild.BUILD, "v8", "gen")
    size = {}
    for part in "code", "data":
        name = "v8_Default_embedded_blob_%s_" % part
        size[part] = int.from_bytes(parts["v8_Default_embedded_blob_%s_size_" % part][:4], "little")
        assert len(parts[name]) >= size[part], part
        gocbuild.put(bytes(parts[name][:size[part]]), os.path.join(dst, "embedded_%s.bin" % part))
    return gocbuild.Unit("src/blob.c", HERE, PKG, cxxflags.args("c23") + ["--embed-dir=" + dst, "-DEMBEDDED_CODE_SIZE=%d" % size["code"]])


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("filter", nargs="?", default="")
    p.add_argument("-j", type=int, help="compiles at once")
    p.add_argument("-k", action="store_true", help="go on after a failure")
    p.add_argument("-O", default="3", help="optimization level (V8's own build has 3)")
    p.add_argument("--gn-out", default="x64.dual", help="V8's build directory in out/")
    p.add_argument("--target", default="d8")
    p.add_argument("--show", action="store_true", help="print the switches of the first file and stop")
    a = p.parse_args()
    out = os.path.join(V8, "out", a.gn_out)
    switches = ["-O" + a.O] + gocbuild.DEFAULT_SWITCHES[1:]
    us = [u for u in [blob(out), *units(out, a.target, switches)] if a.filter in u.src]
    if a.show:
        print(us[0].src, *us[0].args, sep="\n")
        return
    b = gocbuild.Builder(a.j, keep_going=a.k)
    objs = b.compile_all(us, "v8")
    print("v8: %d MB; slowest %s" % (sum(map(os.path.getsize, objs)) >> 20, ", ".join("%s %.0f s" % (os.path.basename(f), t) for t, f in sorted(b.times, reverse=True)[:5])))
    if b.failed:
        sys.exit(1)
    if not a.filter:
        gocbuild.write_list(os.path.join(gocbuild.BUILD, "v8", "objects"), PKG, objs)


if __name__ == "__main__":
    main()
