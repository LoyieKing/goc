#!/usr/bin/env python3
"""build.py: LLVM's libc++, and what it needs of libc++abi, for goc. Builds
ports/libc first. Writes build/ports/libcxx/:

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


# The value of a std::format argument is a union of all types, among them
# const char *, string_view and handle (a pointer to the argument). A pointer
# in a union does not show in the frame map: when the stack moves while
# std::format has the address of a local buffer, the copy in the union still
# points into the old stack. As separate members the pointers have their
# types. A value takes 144 bytes instead of 32. __handle has no default
# constructor: it stays in a union of its own, whose type in the IR is its.
FORMAT_ARG_UNION = ("""  union {
    monostate __monostate_;""", """  // goc: not a union, see ports/libcxx/build.py.
    monostate __monostate_;""", """    __handle __handle_;
  };
""", """    union {
      __handle __handle_;
    };
""")


# Appending to a vector that has room is the likely case, as libc++ itself says
# from LLVM 21 on. Without it the code that grows the vector is inlined, which
# makes push_back too large to be inlined in turn.
VECTOR_APPEND = ("  if (__end < this->__end_cap()) {\n    __construct_one_at_end(",
                 "  if (__builtin_expect(__end < this->__end_cap(), 1)) { // goc\n    __construct_one_at_end(")

# header: (old text, new text, how often it is there)
PATCHES = {
    os.path.join("__format", "format_arg.h"): [FORMAT_ARG_UNION[0:2] + (1,), FORMAT_ARG_UNION[2:4] + (1,)],
    "vector": [VECTOR_APPEND + (3,)],
}


def patched(f, data):
    for old, new, n in PATCHES[f]:
        if data.count(old) != n:
            sys.exit("libcxx: %s changed, see PATCHES" % f)
        data = data.replace(old, new)
    return data


def headers():
    inc = os.path.join(LLVM, "libcxx", "include")
    for f in glob.glob("**/*", root_dir=inc, recursive=True):
        if os.path.isfile(os.path.join(inc, f)) and not f.endswith((".in", "CMakeLists.txt")):
            with open(os.path.join(inc, f), "rb") as src:
                data = src.read()
            if f in PATCHES:
                data = patched(f, data.decode()).encode()
            gocbuild.put(data, os.path.join(OUT, "include", f))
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
    subprocess.run([os.path.join(HERE, "..", "libc", "build.py"), "-O", a.O, "--out", a.out] + (["-j", str(a.j)] if a.j else []), check=True)
    headers()
    base = cxxflags.args("c++23") + ["-w", "-fvisibility-inlines-hidden", "-D_LIBCPP_BUILDING_LIBRARY", "-D_LIBCPP_REMOVE_TRANSITIVE_INCLUDES",
                                     "-DLIBCXX_BUILDING_LIBCXXABI"]
    switches = ["-O" + a.O] + gocbuild.DEFAULT_SWITCHES[1:]
    units = [gocbuild.Unit(f + ".cpp", os.path.join(LLVM, "libcxx", "src"), PKG, base + ["-I."], switches) for f in SOURCES]
    units += [gocbuild.Unit(f + ".cpp", os.path.join(LLVM, "libcxxabi", "src"), PKG,
                            base + ["-D_LIBCXXABI_BUILDING_LIBRARY", "-I" + os.path.join(LLVM, "libcxx", "src")], switches) for f in ABI]
    b = gocbuild.Builder(a.j)
    gocbuild.write_list(os.path.join(OUT, a.out), PKG, b.compile_all(units, "libcxx"))
    if b.times:
        print("libcxx: slowest " + ", ".join("%s %.1f s" % (n, t) for t, n in sorted(b.times)[:-6:-1]))


if __name__ == "__main__":
    main()
