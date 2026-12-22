# ports/quickjs

QuickJS compiled by goc and run on goroutine stacks: the port goc is
checked against (test262, the QuickJS test suite, V8 benchmark).

| Path | What |
|------|------|
| `build.sh` | `--flavor ng` (third_party/quickjs-ng, default) or `--flavor bellard`: the engine and the C host through `goc build`, the embed smoke, then `build/<flavor>/qjscli` |
| `patches/` | the gstack patches `build.sh` applies to the QuickJS tree: the stack limit follows the goroutine's `g.stack.hi` |
| `host/` | C compiled by goc: the freestanding libc shim, the CLI host (`qjs:std`, `qjs:os`, workers), the Bellard API adapter |
| `host/arch/` | the shim's ISA-specific part: block copy/fill, `sqrt`, the libm call sequence, 128/64 division (`x86_64.inc`, `aarch64.inc`) |
| `host/asm/` | libm trampolines by GOARCH: `goc_libm_amd64.S` (glibc), `goc_libm_arm64.S` (glibc or libSystem) |
| `host/goc_sys.h` | the Linux x86-64 syscall ABI the host is written against |
| `host/inc/` | minimal libc headers (Linux values) for hosts without Linux headers (macOS) |
| `linuxabi/` | Go package: the Linux x86-64 syscalls the host issues, run on the host OS |
| `embed/` | Go program: the moving-stack smoke, growth sweep, and the goroutine tests |
| `cli/` | Go program: the `qjscli` command |
| `tests/` | `test262.py`, `official.py` (QuickJS tests), `cli_tests.py` (the tests.conf selection) |

```bash
ports/quickjs/build.sh                   # build/qjs/qjscli
ports/quickjs/build.sh --flavor bellard  # build/qjs-bellard/qjscli
ports/quickjs/tests/cli_tests.py
```

Fetch the QuickJS trees as in [third_party/README.md](../../third_party/README.md)
(the CI pins quickjs-ng v0.17.0).

## Goroutines

- **Runtimes run in parallel.** One goroutine per runtime, as many at once as
  you like. `JS_NewRuntime` gives each runtime a C heap of its own
  (`host/runtime_heap.c`, `host/libc_shim_heap.inc`), so they allocate without
  locks; `JS_FreeRuntime` returns all of it to the OS.
- **A runtime may move between goroutines**, also in the middle of a call (a
  host function hands the context to another goroutine and waits for it). C
  locals whose address escapes are on the shadow stack, so the frame chain
  stays valid. Two goroutines must not *execute* in one runtime at the same
  time; that is QuickJS's own rule.
- `Atomics.wait` / `notify` work across runtimes (after `JS_SetCanBlock`): a
  waiter parks its goroutine, not a thread (`host/libc_shim_sync.inc`,
  `linuxabi/futex.go`).
- The C objects of `qjscli` (workers, timers, rejection tracking) are one
  scheduler on one goroutine. They are not part of the above.

`embed/goroutines.go` tests all three on every build.

## Targets

`build.sh` builds for the Go toolchain's target (`go env GOOS GOARCH`):

| Target | Status | Syscalls | Headers | libm |
|---|---|---|---|---|
| linux/amd64 | runs (CI) | raw `syscall` | system glibc | `goc_libm_amd64.S` → glibc |
| darwin/arm64 | runs | `linuxabi` | `host/inc` | `goc_libm_arm64.S` → libSystem |
| linux/arm64 | runs (CI, qemu-aarch64) | `linuxabi` | glibc (`libc6-dev-arm64-cross` when cross-building) | `goc_libm_arm64.S` → glibc |

Cross-building linux/arm64 on an amd64 host (what CI's `qjs-smoke-arm64`
does): `GOARCH=arm64 CC=aarch64-linux-gnu-gcc ./ports/quickjs/build.sh`, with
`gcc-aarch64-linux-gnu libc6-dev-arm64-cross qemu-user qemu-user-binfmt`
installed and `QEMU_LD_PREFIX=/usr/aarch64-linux-gnu` so the binaries run
under qemu. goc itself stays a host binary; clang finds the arm64 glibc
headers through the cross gcc.

Without binfmt (e.g. linux/arm64 from macOS), `QJS_EXEC` is a prefix
`build.sh` and `cli_tests.py` put in front of every run of a built program.
With a Linux user-space runner such as elfuse and a rootfs holding the
cross gcc's `ld-linux-aarch64.so.1`, `libc`, `libm`, `libpthread` plus a
`/bin/sh` and `cat` (test_std.js spawns them; busybox works):

```sh
GOOS=linux GOARCH=arm64 CC=aarch64-linux-gnu-gcc \
  QJS_EXEC="elfuse --sysroot $ROOTFS" ./ports/quickjs/build.sh
QJS_EXEC="elfuse --sysroot $ROOTFS" python3 ports/quickjs/tests/cli_tests.py
```

On a non-Linux host `build.sh` gives clang the cross gcc's
`-print-sysroot`. Both write to `build/qjs`, over a native build.

Portable code is written once. What one instruction set needs is in
`host/arch/<isa>.inc` (picked by the compiler), what one OS needs is behind
`goc_sys.h` (picked by the target), and `build.sh` holds the per-target
table above.

The C is always compiled for a linux triple and written against the Linux
x86-64 syscall ABI (`host/goc_sys.h`: numbers, flags, struct layouts,
`-errno`). On linux/amd64 `goc_sys6` is the `syscall` instruction. Elsewhere it
calls `main.gocGoLinuxSyscall` through a `__go_extern` stub, and `linuxabi`
runs the same call on the host (flags, `struct stat`, `linux_dirent64`, errno
and signal numbers translated; `/proc/self/fd/N` answered with `F_GETPATH` on
darwin). The JavaScript side therefore sees the Linux values of `os.O_*`,
`os.SIG*`, errno and wait statuses on every host, while `os.platform` names
the real one.

On darwin there are no Linux headers: `build.sh` adds
`-DGOC_QJS_DARWIN=1 -nostdlibinc -isystem host/inc`. `Math.sin(1)` prints
the native libm's value on every target.
