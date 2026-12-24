# ports/libc

musl 1.2.5 compiled by goc: a C library whose threads are goroutines. C code
that uses it needs no cgo; its frames are on goroutine stacks, and waiting in
it parks the goroutine.

| Path | What |
|------|------|
| `VERSION`, `fetch.sh [TARBALL]` | the pinned release; downloads it to `third_party/musl` and applies `patches/` |
| `build.py` | compiles it: `build/ports/libc/include` (headers) and `build/ports/libc/objects` (the list for `goc resolve -objects`) |
| `arch/` | two headers in front of musl's own for the architecture: where a thread's data is, and which system calls are not the kernel's |
| `src/` | C in place of musl's start-up, thread, key and signal code, and the system calls that become Go calls |
| `*.go` | Go package `libc`: parking and waking (the futex), sleeping, blocking system calls, signals, start-up |
| `tests/` | `test.sh`: the port's own tests, also at `-O0` and on moving stacks; `libc_test.py`: musl's suite libc-test, with the reasons for what fails in `libc-test.expect` |
| `../tools/` | shared by the ports: compiling with a cache by content, linking one program (`prog.py`) or the many of a test suite (`session.py`) |

```bash
ports/libc/build.py
ports/tools/prog.py ports/libc/tests/smoke -o /tmp/smoke
ports/libc/tests/test.sh
```

A program imports `github.com/LoyieKing/goc/ports/libc` for its `init`, which
runs before the C++ constructors of the packages that import it. It calls
`libc.Flush()` before it ends, or ends with `libc.Exit(code)`.

Linux only, and only amd64 so far: arm64 needs a `src/fenv.c` and has not been
built.

## How it fits

- musl is treated as if goroutines were an architecture. `__pthread_self()`
  is a struct in goc's thread-local storage of the goroutine; the locks,
  condition variables, semaphores, barriers and stdio's file locks are musl's
  own algorithms on a futex written in Go (`thread.go`).
- System calls musl marks as cancellation points (`read`, `write`, `poll`,
  `accept`, `open`, `fsync`, `waitpid`, ... and here also stdio's) go through
  Go's `syscall.Syscall6`: if one blocks, other goroutines go on. All others are
  the bare instruction and hold their thread while they run: `stat`, `unlink`,
  `rename`, `mkdir`, `getdents`, `ftruncate`, `mmap`, `ioctl`, `flock`,
  `sendfile`, ...
- `memcpy`, `memmove`, `memset` and `memcmp` are goc's own
  (`cmd/goc/memops/memops.c`), not musl's: musl's are written for a compiler
  without vector types, and a goc program has no ifunc to pick a version at
  load time. Copies of 128 bytes and more align the destination and move four
  32-byte groups per iteration; on x86-64 those groups are one AVX2
  instruction each where the CPU and the operating system have it (asked
  once, with `cpuid` and `xgetbv`, as Go's `internal/cpu` does), and two SSE2
  instructions where they do not. A goc program itself stays baseline
  x86-64.

  | GB/s on a Ryzen 9 7900X | 1 KiB | 8 KiB | 64 KiB | 1 MiB |
  |---|---|---|---|---|
  | this `memcpy`, AVX2 | 94 | 112 | 57 | 48 |
  | this `memcpy`, SSE2 | 55 | 59 | 59 | 46 |
  | glibc 2.35 | 97 | 109 | 60 | 27 |

  Medians of three runs on one core. Past the second-level cache this one is
  the faster, because glibc's non-temporal stores there do not pay off on this
  machine. Under 128 bytes nothing is dispatched and the two are the same
  code (17 to 20 GB/s at 48 bytes, 24 to 27 at 100); there glibc's own small
  path is still ahead, 18 and 41. Dispatching the 33-to-127 range as well was
  measured and is slower: the call costs more there than the wider move saves.
- From LLVM's compiler-rt come the functions clang calls for `__int128`,
  complex numbers, and atomic operations on more than 8 bytes, which take a
  mutex.
- `malloc` is musl's mallocng behind a cache (`src/malloc.c`): 32 shards, one
  picked by the goroutine, hold freed blocks of up to 128 KiB, at most 4 MiB
  each. A block of 128 KiB or more gets a mapping of its own from mallocng and
  belongs to no size class; up to 8 of those, 32 MiB in all, are held in a
  cache beside the shards, and a request takes one whose block is no more than
  half as large again as it asks for. mallocng alone has one lock and unmaps
  memory eagerly. With goc's C++ runtime, `operator new` and `delete` are this
  `malloc` and `free`.

  The large cache is what a buffer grown by doubling needs: Kraken's
  `json-stringify-tinderbox` went from 19.3 ms a run to 13.3 (a native d8 does
  9.6), because its 215860 minor faults -- a fresh zeroed mapping at every
  step -- became 11225, which is what the native one takes as well. Those
  32 MiB stay resident; nothing here is returned to the kernel until the
  program ends.

  | ns for one `free` and `malloc` (Ryzen 9 7900X) | port | mallocng alone | glibc 2.35 |
  |---|---|---|---|
  | 16-143 bytes, 1 / 8 goroutines | 34 / 156 | 41 / 1488 | 12 / 15 |
  | 16 bytes-32 KiB | 47 / 86 | 1036 / 1176 | 53 / 69 |
  | 40-56 KB | 60 / 223 | 64 / 1518 | 153 / 213 |

## Differences from standard C / C++

What a C or C++ program can notice. "Standard" is C17, C++20 and POSIX.

### Start and end of the program

- `main` is Go's. Nothing runs when it returns: output that stdio still
  buffers is lost unless the program calls `libc.Flush()` first, and
  functions given to `atexit` run only in `exit` (`libc.Exit`).
- Destructors of C++ globals and function-local statics never run, not even in
  `exit`: other goroutines may still use the objects.
- `abort` without a handler, and a `SIGABRT` from outside, print Go's traceback
  and end the process with status 2, not with the signal.

### Threads

- A goroutine is a thread: `pthread_self`, `errno`, `thread_local`, thread keys
  and the owner of a mutex belong to the goroutine. `gettid` and mutex owners
  are made-up numbers above every kernel id.
- `pthread_create` starts a goroutine. Its attributes other than "detached"
  (stack size and address, scheduling, affinity) have no effect; stacks grow.
- Every goroutine has the policy `SCHED_OTHER`, priority 0 and nice value 0, and
  may run on all processors of the process; attempts to change that for a
  goroutine fail with `EPERM`. Where 0 stands for the caller (`sched_*`,
  `setpriority`), it is the kernel thread the goroutine happens to be on.
- `pthread_cancel` and `pthread_kill` with a signal fail with `ENOSYS`: nothing
  interrupts a goroutine from outside.
- `pthread_exit` on a goroutine C did not create ends that goroutine, without
  the cleanup handlers.
- On goroutines C did not create, destructors of `thread_local` variables and of
  thread keys run some time after the goroutine ended, on another goroutine,
  and not at all if the program ends first.
- `pthread_getattr_np` works for the caller only, and the stack it describes
  moves when it grows.
- Nothing preempts a loop in C that calls no function: it keeps its processor.
  When `GOMAXPROCS` goroutines spin like that, no other goroutine runs and no
  timer fires. A loop that waits for another thread has to call
  `sched_yield`, a sleep or a lock.
- Condition variables may wake without a reason more often than elsewhere.
- `fork`, `vfork` and `clone` fail with `ENOSYS`, and so does `wordexp`, which
  uses `fork`. `posix_spawn`, `popen` and `system` work, with Go's
  `syscall.ForkExec`; they ignore the signal attributes.
- No priority inheritance or ceilings (`pthread_mutexattr_setprotocol` fails).
- Not there, so that using them is a link error: `setjmp`/`longjmp`,
  `ucontext`, `timer_create`, `mq_notify`, asynchronous I/O (`aio_*`).
- `dlopen` always fails.

### Signals

- A handler runs on a goroutine some time after the signal arrived, not on top
  of the code that was running. It therefore does not interrupt a system
  call (`EINTR`), and need not be async-signal-safe. `siginfo_t` has only
  `si_signo`; the context is null. `raise` and `abort` call it directly.
- Handlers for `SIGSEGV`, `SIGBUS`, `SIGFPE`, `SIGILL`, `SIGTRAP`, `SIGSYS`,
  `SIGSTKFLT`, `SIGURG` and `SIGPROF` are refused with `ENOTSUP`: the Go
  runtime needs these signals.
- Signal masks do nothing. There is no `sigwait`, `sigsuspend`, `pause` or
  `sigaltstack`.

### Numbers, text and time

- `fesetround` accepts only `FE_TONEAREST`, and `fesetenv` ignores the rounding
  mode. Floating-point exception flags
  belong to the operating system's thread and may change at any call.
- Locales are musl's: "C" with UTF-8. `setlocale` and `std::locale` take any
  other name, but collation, character classes and the formats of numbers,
  money and dates stay those of "C".
- `strftime` and what C++ builds on it print the century of the year 0 with
  `%EC` as `00`, as `%C` does; glibc prints `0`.
- `exp10l` and `pow10l` are up to 2.2 ulp off; musl on amd64 has an assembly
  version of what they use.
- `CLOCK_REALTIME` and `CLOCK_MONOTONIC` are read through the Go runtime.

### Memory

- A program that defines its own `malloc` uses it for its own calls; the
  library goes on with its own. What `strdup`, `getline` and the like return
  must then not go to the program's `free`.
- `operator new` that finds no memory calls the new handler if there is one
  and otherwise ends the program ("goc: operator new: out of memory"). There
  are no exceptions, so there is no `std::bad_alloc`.

### The C++ library (ports/libcxx)

It is LLVM 19's libc++ in C++20 mode, built without exceptions and RTTI. What
follows from that is the same as for libc++ with these switches on any other
platform; it is listed because C++ without exceptions is not standard C++.

- Where the standard says that a function throws (`vector::at`, `std::stoi`,
  `optional::value`, a bad `std::format` string, a `std::filesystem` function
  without an `error_code`, a `std::mutex` that cannot be locked, `ios::exceptions`,
  ...) the program ends: a line such as "out_of_range was thrown in
  -fno-exceptions mode with message ..." on standard error, then Go's traceback,
  status 2.
- `std::current_exception()` is null and `std::uncaught_exceptions()` is 0.
  `std::make_exception_ptr` aborts. So does destroying a `std::promise` that has
  no value while its `std::future` still exists ("broken promise").
- `std::basic_format_arg` is 160 bytes instead of 48 (the value 144 instead
  of 32): its value keeps every type in a member of its own instead of one
  union, so that a pointer to a local buffer that `std::format` has is
  corrected when the stack moves. The class has no layout that a program can
  rely on, but `sizeof` shows it.
- An exception that a callback would throw cannot be stored or carried to
  another thread: `std::async` and `std::packaged_task` only return values.
- Without RTTI there is no `std::any::type`, `std::function::target` and
  `target_type`, `std::get_deleter`, `std::dynamic_pointer_cast`, and no
  `std::type_index` of a type. `std::any_cast`, `std::function` and
  `std::use_facet` work.
- Not there, because LLVM 19 calls them experimental: `std::jthread`,
  `std::stop_token`, `std::osyncstream`, the parallel algorithms
  (`std::execution`), and the time zones of `<chrono>` (`std::chrono::locate_zone`,
  `zoned_time`). Modules (`import std`) are not built.
- `std::thread` is a goroutine, `std::this_thread::get_id` names the goroutine,
  and everything above about `pthread_*` holds for `<thread>`, `<mutex>`,
  `<condition_variable>` and `thread_local`. `std::thread::hardware_concurrency` is
  the number of processors, not `GOMAXPROCS`.
- When the program ends, `std::cout` is not flushed (`libc.Flush()` does it), and
  a global `std::ofstream` is not closed or flushed.
- `std::locale` accepts any name; all behave like "C" with UTF-8.
- `std::filesystem` and file streams call the kernel as C does: most of these
  calls hold their thread while they run (see "How it fits").
- Library assertions are off, as is libc++'s default. With
  `-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST` (or `EXTENSIVE`,
  `DEBUG`) a failed one prints its message and aborts with Go's traceback.
