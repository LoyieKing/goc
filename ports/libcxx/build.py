#!/usr/bin/env python3
"""build.py: LLVM's libc++, and what it needs of libc++abi, for goc. Builds
ports/libc first if it is not there. Writes build/ports/libcxx/:

  include/    the headers (flags for clang: ports/tools/cxxflags.py)
  objects     the objects, for goc resolve -objects, next to those of libc
"""
import argparse
import glob
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))
import cxxflags  # noqa: E402
import gocbuild  # noqa: E402

PKG = "github.com/LoyieKing/goc/ports/libcxx"
LLVM = os.path.join(gocbuild.ROOT, "third_party", "llvm-project-19.1.7")
OUT = os.path.join(gocbuild.BUILD, "libcxx")

# Of libcxx/src: not new.cpp (operator new is in goc's C++ runtime, on malloc).
SOURCES = """algorithm any atomic barrier bind call_once charconv chrono condition_variable condition_variable_destructor
    error_category exception expected fstream functional future hash ios ios.instantiations iostream legacy_pointer_safety
    locale memory memory_resource mutex mutex_destructor new_handler new_helpers optional ostream print random random_shuffle
    regex ryu/d2fixed ryu/d2s ryu/f2s shared_mutex stdexcept string strstream system_error thread typeinfo valarray
    variant vector verbose_abort filesystem/filesystem_clock filesystem/filesystem_error filesystem/path filesystem/directory_entry
    filesystem/directory_iterator filesystem/operations""".split()
# Of libcxxabi/src: not exceptions, RTTI, and what goc's C++ runtime has (guards,
# thread_local destructors, pure virtual functions).
ABI = """abort_message cxa_aux_runtime cxa_default_handlers cxa_demangle cxa_handlers cxa_noexception cxa_vector
    stdlib_exception stdlib_stdexcept stdlib_typeinfo""".split()


def headers():
    inc = os.path.join(LLVM, "libcxx", "include")
    for f in glob.glob("**/*", root_dir=inc, recursive=True):
        if os.path.isfile(os.path.join(inc, f)) and not f.endswith((".in", "CMakeLists.txt")):
            gocbuild.install(os.path.join(inc, f), os.path.join(OUT, "include", f))
    for f in ("__config_site", "__assertion_handler"):
        gocbuild.install(os.path.join(HERE, "site", f), os.path.join(OUT, "include", f))
    for f in ("cxxabi.h", "__cxxabi_config.h"):
        gocbuild.install(os.path.join(LLVM, "libcxxabi", "include", f), os.path.join(OUT, "include", f))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("-j", type=int, help="compiles at once")
    p.add_argument("-O", default="2", help="optimization level")
    p.add_argument("--out", default="objects", help="name of the object list")
    a = p.parse_args()
    if not os.path.exists(os.path.join(gocbuild.BUILD, "libc", a.out)):
        subprocess.run([os.path.join(HERE, "..", "libc", "build.py"), "-O", a.O, "--out", a.out] + (["-j", str(a.j)] if a.j else []), check=True)
    headers()
    base = cxxflags.args("c++23") + ["-w", "-fvisibility-inlines-hidden", "-D_LIBCPP_BUILDING_LIBRARY", "-D_LIBCPP_REMOVE_TRANSITIVE_INCLUDES",
                                     "-DLIBCXX_BUILDING_LIBCXXABI"]
    switches = ["-O" + a.O] + gocbuild.DEFAULT_SWITCHES[1:]
    units = [gocbuild.Unit(f + ".cpp", os.path.join(LLVM, "libcxx", "src"), PKG, base + ["-I.", "-I" + os.path.join(HERE, "compat")], switches) for f in SOURCES]
    units += [gocbuild.Unit(f + ".cpp", os.path.join(LLVM, "libcxxabi", "src"), PKG,
                            base + ["-D_LIBCXXABI_BUILDING_LIBRARY", "-I" + os.path.join(LLVM, "libcxx", "src")], switches) for f in ABI]
    b = gocbuild.Builder(a.j)
    gocbuild.write_list(os.path.join(OUT, a.out), PKG, b.compile_all(units, "libcxx"))
    if b.times:
        print("libcxx: slowest " + ", ".join("%s %.1f s" % (n, t) for t, n in sorted(b.times)[:-6:-1]))


if __name__ == "__main__":
    main()
