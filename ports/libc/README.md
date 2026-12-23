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
- From LLVM's compiler-rt come the functions clang calls for `__int128` and
  complex numbers.
- `malloc` is musl's mallocng, one heap with one lock. With goc's C++ runtime,
  `operator new` and `delete` are this `malloc` and `free`.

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
- Locales are musl's: "C" with UTF-8. `setlocale` takes other names but
  collation, number and date formats stay those of "C".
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
