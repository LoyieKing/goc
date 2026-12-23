# V8

Work in progress; the plan is [docs/design/v8.md](../../docs/design/v8.md).
What is here so far runs with V8's own clang, not with goc yet: the patches
that let V8's C++ code run on a stack that moves, and the tools to compare a
patched V8 with an ordinary one.

| | |
|---|---|
| `VERSION` | the V8 commit everything here is for |
| `patches/` | applied in order on top of it |
| `fetch.sh [DIR]` | V8, its dependencies, and a second tree with the patches (about 6 GB each) |
| `build.sh base\|dual\|instr [TARGET…]` | build `d8` or other targets |
| `test.sh base\|dual\|instr SUITE…` | run V8's test suites |
| `compare.py BASE.json OTHER.json` | tests that fail in only one of two runs |
| `bench/bench.sh BASE_D8 OTHER_D8 [ROUNDS]` | Octane, and the cost of calls between JavaScript and C++ |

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
