#!/usr/bin/env python3
"""build.py: musl for goc. Writes build/ports/libc/:

  include/    the C headers, for other ports: -nostdinc -isystem DIR/include
  objects     the objects, for goc resolve -objects
"""
import argparse
import glob
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))
import gocbuild  # noqa: E402

PKG = "github.com/LoyieKing/goc/ports/libc"
MUSL = os.path.join(gocbuild.ROOT, "third_party", "musl")
OUT = os.path.join(gocbuild.BUILD, "libc")
ARCH = "x86_64"

# musl files that are not used, and why.
LEFT_OUT = {
    # Replaced by src/.
    "src/env/__libc_start_main.c", "src/env/__init_tls.c", "src/env/__reset_tls.c", "src/internal/libc.c",
    "src/internal/vdso.c", "src/thread/pthread_create.c", "src/thread/pthread_join.c", "src/thread/pthread_getattr_np.c",
    "src/thread/pthread_key_create.c", "src/thread/pthread_getspecific.c", "src/thread/pthread_setspecific.c",
    "src/thread/tss_set.c", "src/thread/pthread_cancel.c", "src/thread/pthread_kill.c", "src/thread/pthread_spin_lock.c",
    "src/signal/sigaction.c", "src/signal/raise.c", "src/exit/abort.c", "src/exit/abort_lock.c", "src/fenv/fenv.c",
    "src/process/posix_spawn.c", "src/unistd/setxid.c", "src/linux/setgroups.c",
    "src/malloc/free.c", "src/malloc/lite_malloc.c", "src/malloc/calloc.c", "src/malloc/libc_calloc.c",
    "src/string/memcpy.c", "src/string/memmove.c", "src/string/memset.c", "src/string/memcmp.c", "src/string/bcmp.c",
    "src/string/strlen.c", "src/string/memchr.c",
    # Thread and start-up machinery that nothing here has.
    "src/thread/clone.c", "src/thread/__set_thread_area.c", "src/thread/__unmapself.c", "src/thread/__tls_get_addr.c",
    "src/thread/tls.c", "src/thread/synccall.c", "src/thread/syscall_cp.c", "src/env/__stack_chk_fail.c",
    "src/thread/pthread_setattr_default_np.c",
    # Jumps between stack frames that move.
    "src/setjmp/longjmp.c", "src/setjmp/setjmp.c", "src/signal/siglongjmp.c", "src/signal/sigsetjmp.c",
    "src/signal/sigsetjmp_tail.c", "src/signal/restore.c",
    # Waiting for signals, which the Go runtime receives.
    "src/signal/sigsuspend.c", "src/signal/sigpause.c", "src/signal/sigtimedwait.c", "src/signal/sigwait.c",
    "src/signal/sigwaitinfo.c", "src/signal/sigaltstack.c", "src/unistd/pause.c",
    # Helper threads that need a signal to reach a thread.
    "src/time/timer_create.c", "src/time/timer_delete.c", "src/mq/mq_notify.c",
    # The loader.
    "src/ldso/tlsdesc.c", "src/ldso/dl_iterate_phdr.c",
}
# compiler-rt: what clang calls for __int128, complex numbers and
# __builtin_cpu_supports.
BUILTINS = os.path.join(gocbuild.ROOT, "third_party/llvm-project-19.1.7/compiler-rt/lib/builtins")
BUILTIN_FILES = """absvti2 addvti3 ashlti3 ashrti3 clzti2 cmpti2 ctzti2 divti3 ffsti2 fixdfti fixsfti fixunsdfti
    fixunssfti fixunsxfti fixxfti floattidf floattisf floattixf floatuntidf floatuntisf floatuntixf lshrti3 modti3 muloti4
    multi3 mulvti3 negti2 negvti2 parityti2 popcountti2 subvti3 ucmpti2 udivmodti4 udivti3 umodti3
    divdc3 divsc3 divxc3 muldc3 mulsc3 mulxc3 int_util powidf2 powisf2 powixf2
    muloti4 mulodi4 mulosi4 popcountdi2 popcountsi2 paritydi2 paritysi2 ffsdi2 clzdi2 ctzdi2""".split()
LEFT_OUT_DIRS = ("src/aio/", "src/malloc/oldmalloc/")


def sources():
    """musl's rule: a file of the architecture's directory replaces the
    generic one. Assembly is left out; goc has no use for it."""
    found = {}
    for f in glob.glob("src/*/*.c", root_dir=MUSL) + glob.glob("src/malloc/mallocng/*.c", root_dir=MUSL):
        if f not in LEFT_OUT and not f.startswith(LEFT_OUT_DIRS):
            found[f] = f
    for f in glob.glob("src/*/%s/*.c" % ARCH, root_dir=MUSL):
        generic = f.replace("/%s/" % ARCH, "/")
        if generic not in LEFT_OUT:
            found[generic] = f
    return sorted(found.values())


def headers():
    """The installed headers, and version.h for musl itself."""
    inc = os.path.join(OUT, "include")
    for d in ("include", "arch/generic", "arch/" + ARCH):
        base = os.path.join(MUSL, d)
        for f in glob.glob("**/*.h", root_dir=base, recursive=True):
            if d == "include" or f.startswith("bits/"):
                gocbuild.install(os.path.join(base, f), os.path.join(inc, f))
    for f in glob.glob("**/*.h", root_dir=os.path.join(HERE, "include"), recursive=True):
        gocbuild.install(os.path.join(HERE, "include", f), os.path.join(inc, f))
    types = subprocess.run(["sed", "-f", "tools/mkalltypes.sed", "arch/%s/bits/alltypes.h.in" % ARCH, "include/alltypes.h.in"],
                           cwd=MUSL, check=True, capture_output=True, text=True).stdout
    gocbuild.put(types, os.path.join(inc, "bits/alltypes.h"))
    with open(os.path.join(MUSL, "arch", ARCH, "bits/syscall.h.in")) as f:
        calls = f.read()
    gocbuild.put(calls + "".join(l.replace("__NR_", "SYS_") + "\n" for l in calls.splitlines() if "__NR_" in l),
                 os.path.join(inc, "bits/syscall.h"))
    with open(os.path.join(MUSL, "VERSION")) as f:
        gocbuild.put('#define VERSION "%s"\n' % f.read().strip(), os.path.join(OUT, "internal/version.h"))
    return inc


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("-j", type=int, help="compiles at once")
    p.add_argument("-O", default="2", help="optimization level")
    p.add_argument("--out", help="name of the object list (default: objects)", default="objects")
    a = p.parse_args()
    subprocess.run([os.path.join(HERE, "fetch.sh")], check=True, stdout=subprocess.DEVNULL)
    inc = headers()
    switches = ["-O" + a.O] + gocbuild.DEFAULT_SWITCHES[1:]
    # The first line is musl's own (its configure script).
    base = ["-std=c99", "-nostdinc", "-ffreestanding", "-frounding-math", "-fno-strict-aliasing", "-fexcess-precision=standard",
            "-fno-builtin", "-w", "-D_XOPEN_SOURCE=700", "-I" + os.path.join(HERE, "arch"),
            "-Iarch/" + ARCH, "-Iarch/generic", "-I" + os.path.join(OUT, "internal"), "-Isrc/include", "-Isrc/internal", "-Iinclude", "-I" + inc]
    # Mathematical functions raise the exceptions that C asks for.
    math = base + ["-ffp-exception-behavior=strict"]
    units = [gocbuild.Unit(f, MUSL, PKG, math if f.startswith(("src/math/", "src/complex/", "src/fenv/")) else base) for f in sources()]
    ours = [f for f in sorted(os.listdir(os.path.join(HERE, "src"))) if f.endswith(".c")]
    units += [gocbuild.Unit(os.path.join(HERE, "src", f), MUSL, PKG, base + ["-Isrc/malloc/mallocng"]) for f in ours]
    c_args = ["-nostdinc", "-isystem", gocbuild.RESOURCE, "-I" + BUILTINS, "-w"]
    units += [gocbuild.Unit(f + ".c", BUILTINS, PKG, c_args) for f in sorted(set(BUILTIN_FILES))]
    # Atomic operations on more than 8 bytes, behind a mutex that parks.
    with_libc = c_args + ["-isystem", inc, "-D_LIBATOMIC_USE_PTHREAD"]
    units += [gocbuild.Unit(f, BUILTINS, PKG, with_libc) for f in ("atomic.c", "cpu_model/x86.c")]
    memops = os.path.join(gocbuild.ROOT, "cmd/goc/memops/memops.c")
    fast = [s if not re.fullmatch("-O[01]", s) else "-O1" for s in switches]
    units.append(gocbuild.Unit(memops, MUSL, PKG, ["-nostdinc", "-fno-builtin"] + ["-DGOC_" + f for f in ("memcpy", "memmove", "memset", "memcmp", "bcmp")], fast))
    for u in units:
        u.switches = u.switches if u.switches is not gocbuild.DEFAULT_SWITCHES else switches
        if u.src != memops:
            u.switches = switches
    b = gocbuild.Builder(a.j)
    objs = b.compile_all(units, "libc")
    gocbuild.write_list(os.path.join(OUT, a.out), PKG, objs)


if __name__ == "__main__":
    main()
