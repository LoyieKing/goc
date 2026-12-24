# ports/libcxx

LLVM 19.1.7's libc++ compiled by goc, on [ports/libc](../libc/README.md): the
C++20 standard library without exceptions and RTTI. `std::thread` starts a
goroutine; mutexes, condition variables, `std::atomic::wait`, latches and
futures park one.

| Path | What |
|------|------|
| `build.py` | builds `ports/libc`, then libc++ and what it needs of libc++abi, from `third_party/llvm-project-19.1.7`: `build/ports/libcxx/include` and `build/ports/libcxx/objects` (the list for `goc resolve -objects`). It changes two headers: the value of a `std::format` argument keeps its types in separate members instead of a union, so that a pointer to a local buffer is corrected when the stack moves; and `vector`'s `push_back` and `emplace_back` call the case with room the likely one, as later versions do |
| `site/` | libc++'s configuration, and what a failed assertion does |
| `libcxx.go` | Go package `libcxx`: a program imports it, so that the library's constructors (`std::cout`, ...) run before its own |
| `tests/test.sh` | the port's own test, on 32 goroutines, at `-O2` and `-O0`, on one processor and on moving stacks |
| `tests/std_test.py` | libc++'s own tests, with the reasons for what fails in `std.expect` |
| `../tools/cxxflags.py` | the clang arguments for a file that includes the library's headers |

```bash
ports/libcxx/build.py
ports/tools/prog.py ports/libcxx/tests/smoke -o /tmp/smoke --lib libc --lib libcxx
ports/libcxx/tests/test.sh
ports/libcxx/tests/std_test.py            # an hour with 12 jobs
ports/libcxx/tests/std_test.py --move     # the same on moving stacks
ports/libcxx/tests/std_test.py -v std/containers/sequences
```

What a program can notice compared with a standard library elsewhere is in
[Differences from standard C / C++](../libc/README.md#differences-from-standard-c--c).

## Using it from another build system

The clang arguments are these and in this order, because libc++'s headers
include the C ones with `#include_next`:

```
-nostdinc -nostdinc++ -isystem build/ports/libcxx/include
-isystem third_party/llvm-19.1.7-clang-build/lib/clang/19/include
-isystem build/ports/libc/include
```

No macros are needed; `__config_site` has them. musl defines no macro of its
own, so code that asks for `__GLIBC__` takes its other branch. musl declares
GNU extensions only with `_GNU_SOURCE`, which clang defines for C++.

goc names the internal symbols of an object (`static` functions and data)
after the path of its source file. A build that compiles one file twice, with
different macros, into one Go package gets duplicate symbols from the linker;
give the second one a file of its own that includes the first.
