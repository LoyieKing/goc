# V8

Work in progress; the plan is [docs/design/v8.md](../../docs/design/v8.md).
There are two parts: the patches that let V8's C++ code run on a stack that
moves, with the tools to compare a patched V8 (built with its own clang) with an
ordinary one; and V8 compiled by goc into Go objects.

| | |
|---|---|
| `VERSION` | the V8 commit everything here is for |
| `patches/` | applied in order on top of it |
| `fetch.sh [DIR]` | V8, its dependencies, and a second tree with the patches (about 6 GB each) |
| `build.sh base\|dual\|instr [TARGET…]` | build `d8` or other targets |
| `test.sh base\|dual\|instr\|goc SUITE…` | run V8's test suites |
| `compare.py BASE.json OTHER.json` | tests that fail in only one of two runs |
| `bench/bench.sh BASE_D8 OTHER_D8 [ROUNDS]` | Octane, and the cost of calls between JavaScript and C++ |
| `compile.py [FILTER]` | V8's C++ files compiled by goc, against `../libcxx` |
| `link.sh [goc\|gocmove]` | `d8` as a Go program (`d8/`) from those objects, for `test.sh` |
| `dual_stack_amd64.s`, `v8.go` | Go package `v8`: where V8 changes stacks, in assembly that Go's traceback understands |
| `preempt_amd64.go`, `.s` | lets Go preempt JavaScript |
| `src/` | C in place of generated assembly: the builtins |
| `include/` | the few headers of the Linux kernel V8 wants and musl lacks |
| `tests/smoke` | V8 in a Go program: scripts on many goroutines, isolates that change goroutines, endless loops while Go stops the world |

A full check of the patches:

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
./link.sh goc                   # d8 as a Go program
./test.sh goc mjsunit && ./compare.py $r/x64.base.mjsunit.json $r/x64.goc.mjsunit.json
```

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
- JavaScript that runs for long does not keep Go from stopping the world: a
  handler in front of Go's for the preemption signal makes the next stack check
  of generated code call C++ (`preempt_amd64.go`). Not with
  `GODEBUG=asyncpreemptoff=1`, which turns the signal off.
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

To change it, edit `v8-goc` and export with
`git -C v8-goc diff --full-index $(cat VERSION)`.
