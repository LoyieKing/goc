# V8

Work in progress; the plan is [docs/design/v8.md](../../docs/design/v8.md).
There are three parts: the patches that let V8's C++ code run on a stack that
moves, with the tools to compare a patched V8 (built with its own clang) with an
ordinary one; V8 compiled by goc into Go objects; and the Go package `v8` to use
it from Go.

| | |
|---|---|
| `VERSION` | the V8 commit everything here is for |
| `patches/` | applied in order on top of it |
| `fetch.sh [DIR]` | V8, its dependencies, and a second tree with the patches (about 6 GB each) |
| `build.sh base\|dual\|instr [TARGET…]` | build `d8` or other targets |
| `test.sh base\|dual\|instr\|goc SUITE…` | run V8's test suites |
| `compare.py BASE.json OTHER.json` | tests that fail in only one of two runs |
| `bench/bench.sh BASE_D8 OTHER_D8 [ROUNDS]` | Octane, and the cost of calls between JavaScript and C++ |
| `bench/compare.sh OUT` | Octane, Kraken and SunSpider on a native `d8`, goc's `d8`, this package, [v8go](https://github.com/tommie/v8go) and goc's QuickJS, and what a Go program does with an engine; `bench/summarize.py OUT` makes the tables |
| `compile.py [FILTER]` | V8's C++ files compiled by goc, against `../libcxx` |
| `link.sh [goc\|gocmove]` | `d8` as a Go program (`d8/`) from those objects, for `test.sh` |
| `v8.go`, `isolate.go`, `context.go`, `value.go`, `function.go` | Go package `v8`: the API |
| `src/api.cc` | its C++ side |
| `dual_stack_amd64.s` | where V8 changes stacks, in assembly that Go's traceback understands |
| `preempt_amd64.go`, `.s` | lets Go preempt JavaScript |
| `src/blob.c` | C in place of generated assembly: the builtins |
| `include/` | the few headers of the Linux kernel V8 wants and musl lacks |
| `tests/smoke` | V8 in a Go program: scripts on many goroutines, isolates that change goroutines, endless loops while Go stops the world |
| `tests/api` | tests of the Go package; `-bench` measures its calls |

## The Go package

```go
iso := v8.NewIsolate(v8.Options{HeapLimit: 64 << 20})
defer iso.Close()
ctx := iso.NewContext()
ctx.Global().Set("greet", ctx.NewFunction("greet", func(call *v8.Call) (v8.Value, error) {
	return v8.String("hello " + call.Arg(0).String()), nil
}))
defer iso.CancelOn(request.Context())()
v, err := ctx.Eval(`greet("world")`, "main.js")
```

It stays close to V8: isolates, contexts, values, functions, promises. Go
values are converted only where the program says so (`v8.String`,
`Value.Float64`, …; `ParseJSON` and `JSON` for whole trees). The package comment
in `v8.go` has the rules about goroutines and errors. In short:

| | |
|---|---|
| Goroutines | one isolate is used by one goroutine at a time, any one; a second one panics. Isolates run in parallel |
| Exceptions | an `*Error` in Go, with message, place and stack |
| Errors of Go functions | thrown in JavaScript as an `Error`; `errors.Is` and `errors.As` find them again in the `*Error` |
| Panics of Go functions | the same, as a `*PanicError`. JavaScript can catch it. V8's C++ frames cannot be unwound, so the panic does not go on in Go |
| `runtime.Goexit` in a Go function | cannot be stopped: the goroutine ends and the isolate cannot be used any more, nor freed |
| Ending a script | `Isolate.Terminate` from any goroutine, or `Isolate.CancelOn(ctx)` |
| Memory | `Options.HeapLimit` ends the script, `Options.BufferLimit` makes `ArrayBuffer` throw |

The limits are not a sandbox. Like Chrome's tabs, V8 ends the whole process in
some cases that no embedder can handle: an array beyond the largest size
(`'x'.repeat(2 ** 28).split('')`), a built-in function that needs more than 3 GB
over the heap limit at once, or no memory from the system. Scripts from people
you do not trust belong in a process of their own.

What it does not have: ES modules (`import`), code caches and snapshots, object
templates with interceptors, the inspector, and a report of promises that are
rejected and never looked at. V8 is built without WebAssembly, `Intl` and
`Temporal`.

## Checking the patches

A full check:

```bash
./fetch.sh
./build.sh base && ./build.sh dual && ./build.sh instr
./test.sh base mjsunit gc test262
./test.sh dual mjsunit gc test262 check
./test.sh instr mjsunit
r=../../third_party/v8/results
./compare.py $r/x64.base.mjsunit.json $r/x64.dual.mjsunit.json   # and so on
```

## With goc

```bash
./build.sh dual                 # generates sources; its ninja files list what d8 consists of
../libcxx/build.py              # libc and libc++
./compile.py                    # about 1200 files; results are cached by content
../tools/prog.py tests/smoke -o /tmp/smoke --lib libc --lib libcxx --lib v8 -- -I$V8_GOC/include
/tmp/smoke
../tools/prog.py tests/api -o /tmp/api --lib libc --lib libcxx --lib v8
/tmp/api
./link.sh goc                   # d8 as a Go program
./test.sh goc mjsunit && ./compare.py $r/x64.base.mjsunit.json $r/x64.goc.mjsunit.json
```

`D8_CPUPROFILE=FILE d8 …` writes a CPU profile for `go tool pprof`. The time in
generated code is at `runningJavaScript`, under the C++ that entered it.

With one CPU (`GOMAXPROCS=1`, which is what Go chooses in a container limited to
one, or under `taskset`), V8's background compilations and JavaScript take turns
of up to 10 ms, as C++ gives way only when the Go scheduler asks for it. A large
program's first run then takes longer: the first frame of Octane's Mandreel, on
one core, takes 144 ms, but 121 ms with `GOMAXPROCS=2`, where the kernel takes
the turns, 113 ms with 8, and 115 ms with `--single-threaded`, which does
without background work.

V8's libc++ and BoringSSL are left out: `../libcxx` is in the place of the
first, and the patch chooses V8's own SHA-256 instead of the second.

What the patch changes only for goc (`__GOC__`):

- Positions on the C++ stack (`GetCurrentStackPosition`, `GetStackStart`) are
  positions on an imaginary stack that starts at a fixed place, as deep as the
  real ones. V8 compares them with limits it keeps, and a goroutine's stack
  moves.
- V8's garbage collector for C++ objects (cppgc) scans the C++ stack for
  pointers. With goc that is the goroutine stack, by distance from its start,
  and the goroutine's shadow stack (`goc_shadow_block` in `goc.h`), where
  variables are whose address is known elsewhere. The part of the shadow stack
  that the collector itself uses is scanned, too, so an object may live until
  the next collection. Scanning the stacks of other goroutines is a fatal error
  (V8 only does it with `v8_enable_conservative_stack_scanning`).
- The words of those stacks reach the collectors as integers
  (`heap::base::StackVisitor::VisitWord`), and become pointers only once they
  are known to be in cppgc's cage or in a block of V8's traced handles. Go's
  collector sees the pointer-typed values in the frames of goc's code, and a
  dead word of a goroutine stack can be the address of a Go object freed since:
  Go's collector would find it and stop with "found pointer to free object".
- JavaScript that runs for long does not keep Go from stopping the world: a
  handler in front of Go's for the preemption signal makes the next stack check
  of generated code call C++ (`preempt_amd64.go`). Not with
  `GODEBUG=asyncpreemptoff=1`, which turns the signal off.
- Go walks the stack of a thread that SIGQUIT or SIGPROF interrupted in
  JavaScript from the frame where it entered generated code: a handler in front
  of Go's gives Go's a copy of the context with the program counter at
  `runningJavaScript` and the stack pointer at the return address of
  `DualStackEnter` (`preempt_amd64.go`). Tracebacks show the C++ and Go frames
  below the JavaScript, and CPU profiles count its time there instead of at
  `runtime._ExternalCode`. A fault in generated code (a bug of V8) is not
  handled so: Go's traceback stops at its unknown program counter.
- The stack start an embedder gives with `StackStartScope` or
  `StackStartMarker` is ignored: scanning goes up to the start of the goroutine.

## Patches

`0001-dual-stack.patch`: with the gn argument `v8_enable_dual_stack`,
generated code (JIT code, builtins, bytecode handlers, regexp code) runs on a
stack of its own, which never moves; C++ code stays on the caller's stack.
`src/execution/dual-stack.h` describes how. On arm64 it also keeps generated
code away from x28, which is Go's `g`.

Two ways to find a mistake in it, or code of a new V8 version that it misses:

- `d8 --check-dual-stack` looks for addresses of the C++ stack in the JS stack
  and the registers at every call from generated code to C++, and aborts if
  there is one. Such an address would be wrong after the C++ stack has moved.
- The `instr` build aborts when any C++ function is entered on the JS stack,
  which finds calls that do not switch stacks. One test fails there,
  `regress-381390367`: a signal arrives while JavaScript runs, and V8 handles
  signals on the stack where they arrive.

It also corrects a mistake of V8 that has nothing to do with goc: TurboFan drops
the interrupt check of loops that run at most 5000 times, but when such a loop
had none (one that fills a new array), it dropped that of the surrounding loop.
`for (;;) new Array(1000).fill(1.5)` could then not be terminated, also in V8
built with its own clang. `loop-unrolling-reducer.cc` now looks for the check
that belongs to the loop.

To change it, edit `v8-goc` and export with
`git -C v8-goc diff --full-index $(cat VERSION)`.

## Another version of V8

1. Put the commit into `VERSION` and run `fetch.sh` with a new directory
   (`V8_DIR` for all other scripts): the old tree stays for comparison.
   `fetch.sh` stops where the patch does not apply. Finish by hand in
   `v8-goc.tmp`: `git apply --index --reject`, resolve the `*.rej` files.
2. `build.sh base`, `dual`, `instr`. New gn arguments and changed defaults show
   up here.
3. Look for new code that the patch has to cover, before running tests:
   - calls between generated code and C++: `GeneratedCode`, `CallCFunction`,
     `CEntry`;
   - uses of the stack position: `GetCurrentStackPosition`, `GetStackStart`,
     `StackGuard`, `heap::base::Stack`;
   - whether the mistake in `loop-unrolling-reducer.cc` has been corrected.
4. The full check above. A test that fails in `dual` or `instr` and not in
   `base` is a gap in the patch.
5. Export the patch, then `compile.py -k`. What fails is usually a header musl
   does not have (`include/`), a builtin of a newer clang, or a dependency that
   V8 has added (`LEAVE_OUT` in `compile.py`). Look at the notes it prints.
6. `tests/smoke`, `tests/api` and `test.sh goc mjsunit gc test262`, then the
   same on moving stacks: `link.sh gocmove` with a `go` from
   `test/stackmove.sh`.
