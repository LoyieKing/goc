#!/usr/bin/env bash
# End-to-end cases: C through bin/goc into Go objects, linked into Go
# programs and run. Usage: test/e2e/run.sh [case...] (default: all).
#
#   realbody   one C file at -O0; the .gocobj verifies; the magic sentinel survives
#   repro      two -O2 builds give identical .gocobj/.goobj; 10 conversions agree
#   goabi      Go -> C through the ABIInternal thunks (scalars, aggregates, stack args)
#   go_extern  C -> Go stubs, including stack growth
#   go_extern_gc  C -> Go calls that allocate and run GCs while C frames hold
#              stack pointers
#   go_extern_abi  strings, slices, interfaces and structs by value through
#              go_extern stubs (byval, indirect, sret, Go stack arguments)
#   multipkg   C in packages other than main; a duplicate C symbol is refused
#   alias      second names of C data and variadic functions, across objects and
#              packages; goc resolve --out, which leaves its input alone
#   sret       struct results through a hidden pointer while the stack grows
#   gostruct   Go calling C functions with random struct parameters and results
#              (gostruct/gen), checked field by field while stacks grow and GCs run
#   stalearg   Go stack pointers reaching C in by-value structs, stack arguments
#              and pointer vectors, used after the stack moved (-O0/-O1/-O3)
#   godecl     goc go refuses Go declarations that do not match the C function
#   memops     the memcpy, memset... goc go supplies when the C defines none
#   sptrstore  a Go stack pointer kept in C globals: a compile error
#   stackstore --check-stack-stores: a Go stack address stored through a T * is
#              FATAL at its line; without the switch there is no check
#   crossg     C locals read from another goroutine
#   gptr       C reading and writing Go memory: Go objects only C frames hold,
#              pointer stores, copies and fills into Go objects under a
#              collector that never stops, checked with GODEBUG=gccheckmark=1
#   shadowstack  stable C local addresses across goroutines (the shadow stack)
#   outfield   a callee writes a stack pointer into the caller's stack struct
#              (out parameter, sret, arrays, nested, by Go), the stack moves
#   libcall    the stack moves in a call the backend makes for an operation
#              (__int128 division and conversion, fmod, floor)
#   taint      frame addresses through integer arithmetic (p - x, masks, xor,
#              uintptr_t arrays) kept across calls that move the stack
#   fault      nil dereferences in C recover as Go runtime errors; a wild
#              address is fatal
#   panic      Go panics and Goexit through C frames, recovered by Go; an
#              unrecovered one dies with a traceback through C
#   stress     C recursion in every stack-check tier while GCs move goroutine stacks
#   retptr     returned stack pointers at -O2 and -O3
#   stackptr   a stack pointer passed as a stack argument, callee grows the stack
#   callback   C function pointers to Go closures and from Go
#   cfunc      cfunc's unit tests (trampolines mapped from the executable, written
#              fallback, plan errors), with the Go under test
#   gofunc     Go func values called from C through gofunc(F)
#   extmod     a goc package in another module; a cgo package there is skipped
#   dynpool    two objects bump one --fast-stack-alloca pool; one pool in the binary
#   poolpanic  panics through C frames with dynamic allocas, pool and malloc
#   poolgo     many goroutines in C with dynamic allocas at once, pool and malloc
#   poolseg    the pool growing in segments: deep frames, boundaries, panics,
#              the limit (--shadow-stack-max), RSS given back (linux)
#   vla        variable-length arrays (scopes, loops, stack growth), pool and malloc
#   varargs    long double and 16-byte aligned structs as variadic arguments, the
#              stack pointer at either multiple of 8 (-O0/-O2)
#   manyfuncs  600 functions in one object
#   cxx        C++ on a moving stack: this, references, lambdas, objects returned
#              and passed, virtual functions, member pointers, templates
#   cxxinit    global constructors: order, before Go's variables, never destroyed
#   cxxguard   function-local statics initialised by many goroutines at once
#   cxxtls     thread_local and __thread, one per goroutine; dead goroutines
#   cxxnew     every operator new and delete, goc's and the program's own
#   cxxodr     one copy of inline functions, vtables, template statics; weak and
#              strong definitions across files and packages
#   cxxcoro    C++20 coroutines, resumed on other goroutines too
#   cxxerr     C++ goc refuses: exceptions, RTTI, Go calling C++ linkage, ...
#   cxxbuild   C++ through goc build, goc resolve and go build -toolexec
#              (these are in cxx_cases.sh)
#   cpuprof    a CPU profile of small C functions: every stack reaches main.main
#   lines      C file/line numbers in Go tracebacks, inlined frames
#   arm64      the linux/arm64 corpus (arm64/run.sh)
#   arm64-stress, arm64-retptr, arm64-stackargs, arm64-go_extern,
#   arm64-go_extern_gc, arm64-go_extern_abi, arm64-callback, arm64-cfunc, arm64-gofunc, arm64-extmod, arm64-multipkg, arm64-sret, arm64-gostruct, arm64-stalearg, arm64-memops, arm64-stackmove,
#   arm64-sptrstore, arm64-crossg, arm64-gptr, arm64-outfield, arm64-libcall, arm64-taint, arm64-fault, arm64-panic,
#   arm64-stackptr, arm64-dynpool, arm64-poolpanic, arm64-poolgo, arm64-poolseg, arm64-vla,
#   arm64-cxx, arm64-cxxinit, arm64-cxxguard, arm64-cxxtls, arm64-cxxnew, arm64-cxxodr,
#   arm64-cxxcoro
#              under qemu-aarch64, or natively on an arm64 host
#
# arm64 cases need go1.21+; without qemu-aarch64 (on an amd64 host) they are
# skipped unless ARM64_REQUIRE_QEMU=1. Cases without --arch build for the
# host (goc's default target).
set -euo pipefail
# shellcheck source=../lib.sh
source "$(cd "$(dirname "$0")/.." && pwd)/lib.sh"
E="$ROOT/test/e2e"
B="$ROOT/build/test"
fail() { echo "FAIL $*" >&2; exit 1; }

# The switches `goc build` defaults to, for goc go (which defaults to -O3 cptr).
PLAIN=(--no-default-ptr-color --no-fast-stack-alloca)

# gogo NAME DIR [goc go switches]: build DIR into $B/NAME/NAME, objects in $B/NAME.
gogo() {
  local name="$1" dir="$2"
  shift 2
  mkdir -p "$B/$name"
  "$GOC" go "$dir" -o "$B/$name/$name" --objdir "$B/$name" "$@" >"$B/$name/build.log" 2>&1 \
    || { tail -30 "$B/$name/build.log" >&2; fail "$name: goc go"; }
}

verify() { "$GOC" tool objdump verify "$@"; }

# run2 BIN PATTERN [runner]: run twice (default GOMAXPROCS, then 1); stdout must match.
run2() {
  local bin="$1" pat="$2" r=("${@:3}")
  "${r[@]}" "$bin" | tee "$bin.run.log" || fail "$bin: exit status $?"
  grep -q "$pat" "$bin.run.log" || fail "$bin: no $pat"
  GOMAXPROCS=1 "${r[@]}" "$bin" | grep -q "$pat" || fail "$bin (GOMAXPROCS=1): exit status $?, or no $pat"
}

goversion_ok() {
  local v m
  v="$(go env GOVERSION)"
  m="${v#go1.}"
  m="${m%%[!0-9]*}"
  if [[ -n "$m" ]] && (( m < 21 )); then
    echo "SKIP $1: goc supports arm64 from go1.21 ($v)"
    return 1
  fi
}

QEMU="$(command -v qemu-aarch64 || command -v qemu-aarch64-static || true)"
# An arm64 host (darwin/arm64, linux/arm64) runs the arm64 cases natively:
# the "emulator" is env(1), which just executes them.
[[ "$(go env GOHOSTARCH)" == arm64 ]] && QEMU=env
qemu_ok() {
  goversion_ok "$1" || return 1
  if [[ -z "$QEMU" ]]; then
    [[ -z "${ARM64_REQUIRE_QEMU:-}" ]] || fail "$1: no qemu-aarch64"
    echo "SKIP $1: no qemu-aarch64"
    return 1
  fi
}

# GOC_STACK_MOVE=1: every program runs on a Go runtime that moves goroutine
# stacks at almost every prologue (test/stackmove.sh).
stackmove_go() {
  [[ -x "$B/stackmove-go/go" ]] || "$ROOT/test/stackmove.sh" "$B/stackmove-go"
}
if [[ -n "${GOC_STACK_MOVE:-}" && -z "${GOC_PREBUILT:-}" ]]; then
  rm -rf "$B/stackmove-go"
  stackmove_go
  export PATH="$B/stackmove-go:$PATH"
fi

case_realbody() {
  local o="$B/realbody"
  mkdir -p "$o"
  "$GOC" build "$E/realbody/realbody.c" -o "$o/realbody.goobj" 2>&1 | tee "$o/build.log"
  verify "$o/realbody.gocobj"
  # The sentinel is one immediate only in amd64 code (goc build targets
  # the host).
  if [[ "$(go env GOHOSTARCH)" == amd64 ]]; then
    grep -q 'magic 0x28C0DE42' "$o/build.log" || fail "realbody: magic sentinel missing"
  fi
  echo "PASS realbody"
}

case_repro() {
  local o="$B/repro" d i
  rm -rf "$o"
  mkdir -p "$o/a" "$o/b"
  for d in a b; do
    "$GOC" build "$E/repro/repro.c" -o "$o/$d/repro.goobj" -O2 >"$o/$d/build.log" 2>&1 \
      || { cat "$o/$d/build.log" >&2; fail "repro: build"; }
  done
  for f in repro.gocobj repro.goobj; do
    cmp "$o/a/$f" "$o/b/$f" || fail "repro: $f differs between two builds"
  done
  for i in $(seq 10); do
    "$GOC" tool convert -in "$o/a/repro.gocobj" -o "$o/conv$i.goobj" -symabis "$o/conv$i.symabis"
    cmp "$o/conv1.goobj" "$o/conv$i.goobj" && cmp "$o/conv1.symabis" "$o/conv$i.symabis" \
      || fail "repro: conversion $i differs"
  done
  echo "PASS repro"
}

case_goabi() {
  # goabi.c is linux/amd64 host code (inline syscall and %fs:-8).
  if [[ "$(go env GOHOSTOS)/$(go env GOHOSTARCH)" != linux/amd64 ]]; then
    echo "SKIP goabi: needs a linux/amd64 host"
    return 0
  fi
  gogo goabi "$E/goabi" -O0 "${PLAIN[@]}"
  go tool nm "$B/goabi/goabi.goobj" >"$B/goabi/nm.txt"
  for s in goabi_add2 goabi_add2.impl goabi_addl; do
    grep -q " T main\.$s\$" "$B/goabi/nm.txt" || fail "goabi: no main.$s"
  done
  "$B/goabi/goabi" | tee "$B/goabi/run.log"
  grep -q '^PASS goabi' "$B/goabi/run.log" || fail "goabi"
}

case_go_extern() {
  gogo go_extern "$E/go_extern" -O0 "${PLAIN[@]}"
  grep -q 'go_extern: 4 stubs' "$B/go_extern/build.log" || fail "go_extern: not 4 stubs"
  go tool nm "$B/go_extern/go_extern.goobj" | grep -q ' T main\.go_extern_probe$' || fail "go_extern: no probe"
  "$B/go_extern/go_extern" | tee "$B/go_extern/run.log"
  grep -q '^PASS go_extern' "$B/go_extern/run.log" || fail "go_extern"
}

case_go_extern_gc() {
  local O
  for O in 0 2; do
    gogo go_extern_gc "$E/go_extern_gc" -O$O "${PLAIN[@]}"
    grep -q 'go_extern: 1 stubs' "$B/go_extern_gc/build.log" || fail "go_extern_gc: not 1 stub"
    verify "$B/go_extern_gc/go_extern_gc.gocobj"
    run2 "$B/go_extern_gc/go_extern_gc" '^PASS go_extern_gc'
  done
}

# go_extern_abi: 16 stubs, at -O0 and -O2 with the plain switches and with
# goc go's defaults (-O3, cptr).
case_go_extern_abi() {
  local O
  for O in 0 2 default; do
    if [[ $O == default ]]; then
      gogo go_extern_abi "$E/go_extern_abi"
    else
      gogo go_extern_abi "$E/go_extern_abi" -O$O "${PLAIN[@]}"
    fi
    grep -q 'go_extern: 17 stubs' "$B/go_extern_abi/build.log" || fail "go_extern_abi: not 16 stubs"
    verify "$B/go_extern_abi/go_extern_abi.gocobj"
    run2 "$B/go_extern_abi/go_extern_abi" '^PASS go_extern_abi'
  done
}

case_sret() {
  local O
  for O in 0 2; do
    gogo sret "$E/sret" -O$O "${PLAIN[@]}"
    verify "$B/sret/sret.gocobj"
    run2 "$B/sret/sret" '^PASS sret'
  done
}

# gostruct_run NAME [goc go switches] [-- runner...]: programs from three seeds,
# 80 C functions each. A failure names the function; gen with the same seed
# writes it again. GOC_GOSTRUCT_SEEDS overrides the seeds.
gostruct_run() {
  local name="$1" O seed sw=() r=() src="$B/$1/src"
  shift
  while [[ $# -gt 0 && "$1" != -- ]]; do sw+=("$1"); shift; done
  [[ $# -gt 0 ]] && shift
  r=("$@")
  mkdir -p "$src"
  # Its own module: the repository's go.mod asks for a newer Go than the
  # oldest one the e2e runs with.
  mkdir -p "$B/$name/gensrc"
  cp "$E/gostruct/gen/main.go" "$B/$name/gensrc/main.go"
  printf 'module goc.local/gostructgen\n\ngo 1.18\n' >"$B/$name/gensrc/go.mod"
  (cd "$B/$name/gensrc" && go build -o "$B/$name/gen" .)
  printf 'module goc.local/gostruct\n\ngo 1.18\n' >"$src/go.mod"
  cp "$E/gostruct/main.go.txt" "$src/main.go"
  for seed in ${GOC_GOSTRUCT_SEEDS:-1 2 3}; do
    "$B/$name/gen" -seed "$seed" "$src"
    for O in 0 default; do
      if [[ $O == default ]]; then
        gogo "$name" "$src" ${sw[@]+"${sw[@]}"}
      else
        gogo "$name" "$src" -O$O "${PLAIN[@]}" ${sw[@]+"${sw[@]}"}
      fi
      verify "$B/$name/funcs.gocobj"
      ${r[@]+"${r[@]}"} "$B/$name/$name" >"$B/$name/run.log" 2>&1 && grep -q '^PASS gostruct' "$B/$name/run.log" \
        || { head -20 "$B/$name/run.log" >&2; fail "$name: seed $seed, -O$O"; }
    done
  done
  echo "PASS $name"
}
case_gostruct() { gostruct_run gostruct; }
case_arm64-gostruct() {
  qemu_ok "arm64 gostruct" || return 0
  gostruct_run gostruct-arm64 --arch arm64 -- timeout 600 "$QEMU"
}

# godecl: each line of bad/main.go with a BAD comment is reported with its
# text, and nothing else is.
case_godecl() {
  local arch log want text line n=0
  gogo godecl "$E/godecl"
  run2 "$B/godecl/godecl" '^PASS godecl'
  mkdir -p "$B/godecl-bad"
  for arch in amd64 arm64; do
    [[ $arch == arm64 ]] && { goversion_ok "godecl arm64" || continue; }
    log="$B/godecl-bad/$arch.log" n=0
    if "$GOC" go "$E/godecl/bad" --goos linux --arch "$arch" -o "$B/godecl-bad/bad" >"$log" 2>&1; then
      fail "godecl bad ($arch): built"
    fi
    while IFS=: read -r line want; do
      text="${want#* // BAD}"
      [[ "$text" == -* ]] && { [[ "$text" == "-$arch "* ]] || continue; }
      text="${text#* }"
      n=$((n + 1))
      grep "bad/main\.go:$line:" "$log" | grep -qF "$text" \
        || { cat "$log" >&2; fail "godecl bad ($arch): line $line: no \"$text\""; }
    done < <(grep -n '^func .* // BAD' "$E/godecl/bad/main.go")
    [[ "$(grep -c 'bad/main\.go:[0-9]' "$log")" == "$n" && $n -gt 5 ]] \
      || { cat "$log" >&2; fail "godecl bad ($arch): want $n errors"; }
  done
  echo "PASS godecl bad"
}

case_memops() {
  local O
  for O in 0 default; do
    if [[ $O == default ]]; then
      gogo memops "$E/memops"
    else
      gogo memops "$E/memops" -O$O "${PLAIN[@]}"
    fi
    run2 "$B/memops/memops" '^PASS memops'
  done
}
case_arm64-memops() {
  qemu_ok "arm64 memops" || return 0
  gogo memops-arm64 "$E/memops" --arch arm64
  run2 "$B/memops-arm64/memops-arm64" '^PASS memops' timeout 600 "$QEMU"
}

# stalearg: each pointer reaches C through memory and is used after grow.
case_stalearg() {
  local O
  for O in 0 1 3; do
    gogo stalearg "$E/stalearg" -O$O
    run2 "$B/stalearg/stalearg" '^PASS stalearg'
  done
}
case_arm64-stalearg() {
  qemu_ok "arm64 stalearg" || return 0
  local O
  for O in 0 3; do
    gogo stalearg-arm64 "$E/stalearg" --arch arm64 -O$O
    run2 "$B/stalearg-arm64/stalearg-arm64" '^PASS stalearg' timeout 600 "$QEMU"
  done
}

# stackmove: pointers in argument registers, by-value structs and slice
# headers, always on the stack-moving runtime. Every bug it has found needed a
# stack move inside one particular prologue.
stackmove_case() {
  local name="$1" O
  shift
  goversion_ok "$name" || return 0
  rm -rf "$B/$name-case-go"
  "$ROOT/test/stackmove.sh" "$B/$name-case-go"
  for O in 0 2 3; do
    PATH="$B/$name-case-go:$PATH" gogo "$name" "$E/stackmove" -O$O "${PLAIN[@]}" "${ARCH[@]}"
    verify "$B/$name/stackmove.gocobj"
    timeout 120 "$@" "$B/$name/$name" | grep -q '^PASS stackmove' || fail "$name: -O$O"
  done
  PATH="$B/$name-case-go:$PATH" gogo "$name" "$E/stackmove" "${ARCH[@]}"
  timeout 120 "$@" "$B/$name/$name" | grep -q '^PASS stackmove' || fail "$name: default switches"
  echo "PASS $name"
}
case_stackmove() {
  ARCH=()
  stackmove_case stackmove
}
case_arm64-stackmove() {
  qemu_ok "arm64 stackmove" || return 0
  ARCH=(--arch arm64)
  stackmove_case stackmove-arm64 "$QEMU"
}

# sptrstore_rejected NAME SWITCHES...: the shadow stack moves only C locals,
# so a Go caller's stack address kept in a C global is a compile error
# (docs/design/shadow-stack.md §9).
sptrstore_rejected() {
  local name="$1" log="$B/$1/build.log"
  shift
  mkdir -p "$B/$name"
  if "$GOC" go "$E/sptrstore" -o "$B/$name/$name" --objdir "$B/$name" "$@" >"$log" 2>&1; then
    fail "$name $*: built; want the sptr escape error"
  fi
  grep -Eq 'sptrstore\.c:[0-9]+:[0-9]+: error: sptr escape: a goroutine stack address cannot be kept' "$log" \
    || { tail -20 "$log" >&2; fail "$name $*: no sptr escape error"; }
  grep -q "in function 'sptrstore_probe'" "$log" || fail "$name $*: error not in sptrstore_probe"
  echo "PASS $name (rejected: $*)"
}

case_sptrstore() {
  local O
  for O in 0 2 default; do
    local sw=(-O$O "${PLAIN[@]}")
    [[ $O == default ]] && sw=()
    sptrstore_rejected sptrstore "${sw[@]}"
  done
  # A color error names the local and its line although a build keeps only
  # line tables (the pipeline reruns the frontend with -g).
  local log="$B/sptrstore/pinned.log"
  if "$GOC" build --default-ptr-color cptr "$E/sptrstore/testdata/pinned.c" \
      -o "$B/sptrstore/pinned.goobj" >"$log" 2>&1; then
    fail "sptrstore pinned.c: built; want an escape error"
  fi
  grep -Eq "pinned\.c:12:17: error: address of local 'h' .*holds Go pointers" "$log" \
    || { tail -20 "$log" >&2; fail "sptrstore pinned.c: error without its location or name"; }
}

# stackstore: every mistake in stackstore.c dies at the line its BAD comment is
# on; the same stores into the right memory do not.
case_stackstore() {
  local O name line out
  for O in 0 2 default; do
    local sw=(-O$O --default-ptr-color cptr --no-fast-stack-alloca)
    [[ $O == default ]] && sw=()
    gogo stackstore "$E/stackstore" --check-stack-stores ${sw[@]+"${sw[@]}"}
    "$B/stackstore/stackstore" fine | grep -q '^PASS stackstore fine' || fail "stackstore fine (-O$O)"
    for name in global copy callee shadow xchg; do
      line="$(grep -n "BAD $name " "$E/stackstore/stackstore.c" | cut -d: -f1)"
      out="$B/stackstore/$name.log"
      if "$B/stackstore/stackstore" "$name" >"$out" 2>&1; then
        fail "stackstore $name (-O$O): not caught"
      fi
      grep -Eq "^goc FATAL stack store: .*stackstore\.c:$line:[0-9]+: the address of a Go stack variable" "$out" \
        || { head -20 "$out" >&2; fail "stackstore $name (-O$O): no message for line $line"; }
    done
  done
  gogo stackstore "$E/stackstore"
  "$B/stackstore/stackstore" fine >/dev/null || fail "stackstore without the switch"
  ! grep -q 'goc FATAL stack store' "$B/stackstore/stackstore" || fail "stackstore: checks without the switch"
  echo "PASS stackstore"
}

# gptr: gccheckmark re-marks the heap stop-the-world after every collection
# and dies on any object the concurrent mark missed (a missing write barrier
# or frame-map root).
case_gptr() {
  local O
  for O in 0 2 default; do
    if [[ $O == default ]]; then
      gogo gptr "$E/gptr"
    else
      gogo gptr "$E/gptr" -O$O "${PLAIN[@]}"
    fi
    verify "$B/gptr/gptr.gocobj"
    run2 "$B/gptr/gptr" '^PASS gptr' env GODEBUG=gccheckmark=1
  done
}

# fault: a nil dereference in C (leaf, leaf with a frame, calling, nested,
# after stack growth, eight goroutines at once) is Go's runtime error panic
# and recovers; unrecovered it exits 2 through the C frames; a wild address
# is fatal, as in Go.
fault_crash() {
  local bin="$1" r=("${@:2}") st=0
  "${r[@]}" "$bin" crash >"$bin.crash.log" 2>&1 || st=$?
  [[ $st == 2 ]] || fail "$bin crash: exit $st, want 2"
  grep -q '^panic: runtime error: invalid memory address or nil pointer dereference' "$bin.crash.log" \
    || fail "$bin crash: no nil dereference panic"
  grep -qE '^main\.f_inner(\.impl)?\(' "$bin.crash.log" || fail "$bin crash: no faulting C frame"
  grep -q 'fault.c:[0-9]' "$bin.crash.log" || fail "$bin crash: no C file:line"
  st=0
  "${r[@]}" "$bin" wild >"$bin.wild.log" 2>&1 || st=$?
  [[ $st == 2 ]] || fail "$bin wild: exit $st, want 2"
  grep -q '^unexpected fault address' "$bin.wild.log" || fail "$bin wild: not Go's fault error"
}

case_fault() {
  local O
  for O in 0 2 3; do
    gogo fault "$E/fault" -O$O "${PLAIN[@]}"
    verify "$B/fault/fault.gocobj"
    run2 "$B/fault/fault" '^PASS fault'
    fault_crash "$B/fault/fault"
  done
}

# crossg: cg_hold's locals live on the shadow stack, so another goroutine
# reads them (66), as C allows.
crossg_crash() {
  local bin="$1" r=("${@:2}")
  "${r[@]}" "$bin" cross >"$bin.cross.log" 2>&1 || fail "$bin cross: exit status $?"
  grep -q '^cross: 66$' "$bin.cross.log" || fail "$bin cross: no 'cross: 66'"
}

case_crossg() {
  local O
  for O in 0 2 3; do
    gogo crossg "$E/crossg" -O$O "${PLAIN[@]}"
    verify "$B/crossg/crossg.gocobj"
    run2 "$B/crossg/crossg" '^PASS crossg'
    crossg_crash "$B/crossg/crossg"
  done
}

# shadowstack: the shadow stack (docs/design/shadow-stack.md). Escaping C
# locals keep their address while the goroutine stack moves and are usable
# from another goroutine; panics through shadow frames do not leak the pool.
# With the pool for VLAs (goc go's default) and with malloc for them.
case_shadowstack() {
  local O
  for O in 0 2 3 default; do
    if [[ $O == default ]]; then
      gogo shadowstack "$E/shadowstack"
    else
      gogo shadowstack "$E/shadowstack" -O$O "${PLAIN[@]}"
    fi
    grep -q 'shadow locals=[1-9]' "$B/shadowstack/build.log" || fail "shadowstack: no shadow locals"
    verify "$B/shadowstack/shadowstack.gocobj"
    run2 "$B/shadowstack/shadowstack" '^PASS shadowstack'
  done
}

# libcall: the stack moves inside __divti3, __floattidf, fmod, floor, which
# the backend calls for an operation (SMLibcalls.cpp).
case_libcall() {
  local O
  for O in 0 2; do
    gogo libcall "$E/libcall" -O$O "${PLAIN[@]}"
    verify "$B/libcall/libcall.gocobj"
    run2 "$B/libcall/libcall" '^PASS libcall'
    gogo libcall "$E/libcall" -O$O
    run2 "$B/libcall/libcall" '^PASS libcall'
  done
}

# outfield: a callee (C or Go) writes a stack pointer into a field of the
# caller's stack struct, then the stack moves.
case_outfield() {
  local O
  for O in 0 2 3; do
    gogo outfield "$E/outfield" -O$O "${PLAIN[@]}"
    verify "$B/outfield/outfield.gocobj"
    run2 "$B/outfield/outfield" '^PASS outfield'
    # with cptr for the pointers nothing is known about, the default
    gogo outfield "$E/outfield" -O$O
    run2 "$B/outfield/outfield" '^PASS outfield'
  done
}

# taint: frame addresses through integer arithmetic across calls that move
# the stack. GOC_TAINT_OPT skips cases that hold only at higher -O levels.
case_taint() {
  local O
  for O in 0 1 2 3; do
    gogo taint "$E/taint" -O$O "${PLAIN[@]}"
    verify "$B/taint/taint.gocobj"
    run2 "$B/taint/taint" '^PASS taint' env GOC_TAINT_OPT=$O
  done
}

# panic: a Go panic under C frames is recovered by an outer Go frame; an
# unrecovered one dies with exit 2 and a traceback through the C function.
panic_crash() {
  local bin="$1" r=("${@:2}") st=0
  "${r[@]}" "$bin" crash >"$bin.crash.log" 2>&1 || st=$?
  [[ $st == 2 ]] || fail "$bin crash: exit $st, want 2"
  grep -q '^panic: boom 3' "$bin.crash.log" || fail "$bin crash: no panic message"
  grep -qE '^main\.through_c(\.impl)?\(' "$bin.crash.log" || fail "$bin crash: no C frame in the traceback"
  grep -q 'panic.c:[0-9]' "$bin.crash.log" || fail "$bin crash: no C file:line in the traceback"
  # Thunk and stub frames are placed in the C file, never in a Go file.
  ! grep -q 'panic during panic\|src/internal/' "$bin.crash.log" || fail "$bin crash: broken traceback"
}

case_panic() {
  local O
  for O in 0 2 default; do
    if [[ $O == default ]]; then
      gogo panic "$E/panic"
    else
      gogo panic "$E/panic" -O$O "${PLAIN[@]}"
    fi
    verify "$B/panic/panic.gocobj"
    run2 "$B/panic/panic" '^PASS panic'
    panic_crash "$B/panic/panic"
  done
}

# callback: Go closures as plain C function pointers through cfunc's run-time
# trampolines, and Go calling C function pointers; -O2 and -O3 also vectorize
# a sum over a local array (vector loads must not assume a 16-aligned stack
# on amd64).
case_callback() {
  local O
  for O in 0 2 3; do
    gogo callback "$E/callback" -O$O "${PLAIN[@]}"
    verify "$B/callback/callback.gocobj"
    run2 "$B/callback/callback" '^PASS callback'
  done
}

# cfunc: the cfunc module's unit tests, built by the Go under test (the module
# is separate, so go test ./... at the root does not reach it).
case_cfunc() {
  (cd "$ROOT/cfunc" && go test -count=1 ./...) || fail "cfunc unit tests"
  echo "PASS cfunc"
}

# gofunc: Go func values (closures, method values, functions) as gofunc(F)
# in C, called like function pointers through goc's context-register stubs.
case_gofunc() {
  local O
  for O in 0 2 3; do
    gogo gofunc "$E/gofunc" -O$O "${PLAIN[@]}"
    verify "$B/gofunc/gofunc.gocobj"
    run2 "$B/gofunc/gofunc" '^PASS gofunc'
  done
}

# extmod: a goc package in another module (a replace target, read-only like
# the module cache, shipping its own assembly markers) and a cgo package
# there whose C goc go must leave alone.
case_extmod() {
  local O dep="$E/extmod/dep"
  # fail exits the script: give the tree back on exit too.
  trap 'chmod -R u+w "$dep"' EXIT
  chmod -R a-w "$dep"
  for O in 0 2; do
    gogo extmod "$E/extmod" -O$O "${PLAIN[@]}"
    grep -q '^goc go: compile .*calc.c (goc.local/extdep/calc)$' "$B/extmod/build.log" \
      || fail "extmod: calc.c not compiled"
    if grep -q 'cgoish\.c' "$B/extmod/build.log"; then fail "extmod: goc go compiled the cgo package's C"; fi
    [[ -z "$(find "$dep" -name 'goc_marker_*')" ]] || fail "extmod: goc go wrote into the dependency module"
    verify "$B/extmod/deps/goc_local_extdep_calc/calc.gocobj"
    run2 "$B/extmod/extmod" '^PASS extmod'
  done
  chmod -R u+w "$dep"
  trap - EXIT
}

# multipkg: C in packages other than main, calling across packages; dup:
# a C symbol two packages define, used by a third, is refused.
case_multipkg() {
  local O
  for O in 0 2; do
    gogo multipkg "$E/multipkg" -O$O "${PLAIN[@]}"
    grep -q '^lib_add3=goc.local/e2e/multipkg/lib$' "$B/multipkg/deps/goc_local_e2e_multipkg_lib2/lib2.resolved" \
      || fail "multipkg: lib2.c's lib_add3 not resolved in lib"
    verify "$B/multipkg/deps/goc_local_e2e_multipkg_lib2/lib2.gocobj"
    run2 "$B/multipkg/multipkg" '^PASS multipkg'
  done
  mkdir -p "$B/multipkg-dup"
  if "$GOC" go "$E/multipkg/dup" -o "$B/multipkg-dup/dup" --objdir "$B/multipkg-dup" >"$B/multipkg-dup/build.log" 2>&1; then
    fail "multipkg dup: goc go accepted two definitions of dup_val"
  fi
  grep -q 'uses C symbol dup_val, which goc.local/e2e/multipkg/dup/a, goc.local/e2e/multipkg/dup/b all define' \
    "$B/multipkg-dup/build.log" || { tail -5 "$B/multipkg-dup/build.log" >&2; fail "multipkg dup: wrong error"; }
  echo "PASS multipkg dup"
}

case_alias() {
  local o="$B/alias-build" lib=goc.local/e2e/alias/lib O f pkg obj objs=()
  for O in 0 2; do
    gogo alias "$E/alias" -O$O
    run2 "$B/alias/alias" '^PASS alias'
  done
  # By hand, with the objects of a library that has to stay as it is.
  rm -rf "$o"
  mkdir -p "$o/in" "$o/out"
  for f in "$E"/alias/*.c "$E"/alias/lib/*.c; do
    pkg=main
    [[ "$f" != */lib/* ]] || pkg="$lib"
    obj="$o/in/$(basename "$f").goobj"
    "$GOC" build "$f" -o "$obj" --pkg "$pkg" >"$obj.log" 2>&1 || { cat "$obj.log" >&2; fail "alias: goc build $f"; }
    objs+=(-pkg "$pkg" "$obj")
  done
  (cd "$o/in" && cksum -- * >../before)
  if (cd "$E/alias" && CGO_ENABLED=0 go build -a -o "$o/alias" -toolexec "$GOC toolexec ${objs[*]} --" .) >"$o/unresolved.log" 2>&1; then
    fail "alias: go build took objects that goc resolve has not seen"
  fi
  grep -q "run goc resolve on the program's objects before go build" "$o/unresolved.log" \
    || { tail "$o/unresolved.log" >&2; fail "alias: wrong error"; }
  printf '%s\n' "${objs[@]}" >"$o/list"
  "$GOC" resolve -objects "$o/list" --out "$o/out" || fail "alias: goc resolve --out"
  (cd "$o/in" && cksum -- *) | cmp - "$o/before" || fail "alias: goc resolve --out changed its input"
  (cd "$E/alias" && CGO_ENABLED=0 go build -a -o "$o/alias" -toolexec "$GOC toolexec -objects $o/out/objects --" .) >"$o/build.log" 2>&1 \
    || { tail "$o/build.log" >&2; fail "alias: go build"; }
  run2 "$o/alias" '^PASS alias'
}

case_stress() {
  gogo stress "$E/stress" -O2 "${PLAIN[@]}"
  verify "$B/stress/stress.gocobj"
  run2 "$B/stress/stress" '^PASS stress'
  echo "PASS stress"
}

case_retptr() {
  local O
  for O in 2 3; do
    gogo retptr "$E/retptr" -O$O --default-ptr-color cptr --no-fast-stack-alloca
    run2 "$B/retptr/retptr" '^PASS retptr'
  done
  echo "PASS retptr (default target)"
}

case_stackptr() {
  local O
  for O in 2 3; do
    gogo stackptr "$E/stackptr" -O$O "${PLAIN[@]}"
    verify "$B/stackptr/stackptr.gocobj"
    run2 "$B/stackptr/stackptr" '^PASS stackptr'
  done
}

# dynpool_check NAME [runner]: the binary has exactly one pool, its
# cursor and its top header, and a.c and b.c bump that one pool.
dynpool_check() {
  local name="$1" bin="$B/$1/$1"
  go tool nm -size "$bin" >"$B/$name/nm.txt"
  [[ "$(grep -c ' goc\.alloca\.tab$' "$B/$name/nm.txt")" == 1 ]] || fail "$name: not one goc.alloca.tab"
  grep -q ' 1048584 [A-Za-z] goc\.alloca\.tab$' "$B/$name/nm.txt" || fail "$name: the pool table is not 16384 64-byte entries and a next-chunk word"
  run2 "$bin" '^PASS dynpool' "${@:2}"
}

case_dynpool() {
  local O
  for O in 2 3; do
    gogo dynpool "$E/dynpool" -O$O --fast-stack-alloca
    verify "$B/dynpool/a.gocobj"
    verify "$B/dynpool/b.gocobj"
    dynpool_check dynpool
  done
}

# poolpanic: panics and Goexit through C frames that made dynamic allocas;
# the pool takes the dead frames' space back, the malloc build frees their
# blocks.
case_poolpanic() {
  local O mode
  for O in 0 2 3; do
    for mode in --fast-stack-alloca --no-fast-stack-alloca; do
      gogo poolpanic "$E/poolpanic" -O$O "$mode"
      verify "$B/poolpanic/poolpanic.gocobj"
      run2 "$B/poolpanic/poolpanic" '^PASS poolpanic'
    done
  done
}

# poolgo: goroutines in C code with dynamic allocas at once, each on its own
# pool or malloc chain; short-lived ones give their entries back; panics
# leave entries behind. The malloc build also holds 17000 goroutines in C at
# once, past the table's first chunk of 16384 entries.
case_poolgo() {
  local O
  for O in 0 2 3; do
    gogo poolgo "$E/poolgo" -O$O --fast-stack-alloca
    verify "$B/poolgo/poolgo.gocobj"
    run2 "$B/poolgo/poolgo" '^PASS poolgo'
    gogo poolgo "$E/poolgo" -O$O --no-fast-stack-alloca
    verify "$B/poolgo/poolgo.gocobj"
    run2 "$B/poolgo/poolgo" '^PASS poolgo' env POOLGO_HOLD=17000
  done
}

# poolseg_run NAME [gogo switches...] -- [runner...]: -O0 and -O2 under
# --fast-stack-alloca; the limit is FATAL at 1 GiB and at --shadow-stack-max.
poolseg_run() {
  local name="$1" O sw=() r=()
  shift
  while [[ $# -gt 0 && "$1" != -- ]]; do sw+=("$1"); shift; done
  [[ $# -gt 0 ]] && shift
  r=("$@")
  for O in 0 2; do
    gogo "$name" "$E/poolseg" -O$O --fast-stack-alloca ${sw[@]+"${sw[@]}"}
    verify "$B/$name/poolseg.gocobj"
    run2 "$B/$name/$name" '^PASS poolseg' ${r[@]+"${r[@]}"}
    if ${r[@]+"${r[@]}"} "$B/$name/$name" exhaust >"$B/$name/exhaust.log" 2>&1; then
      fail "$name -O$O: exhaust exited 0"
    fi
    grep -q '^goc FATAL uptr: alloca pool exhausted (over -goc-shadow-stack-max, 1024 MiB)' "$B/$name/exhaust.log" \
      || { head -5 "$B/$name/exhaust.log" >&2; fail "$name -O$O: no limit FATAL"; }
  done
  gogo "$name" "$E/poolseg" -O2 --fast-stack-alloca --shadow-stack-max 64M ${sw[@]+"${sw[@]}"}
  if ${r[@]+"${r[@]}"} "$B/$name/$name" >"$B/$name/small.log" 2>&1; then
    fail "$name --shadow-stack-max 64M: exited 0"
  fi
  grep -q '^goc FATAL uptr: alloca pool exhausted (over -goc-shadow-stack-max, 64 MiB)' "$B/$name/small.log" \
    || { head -5 "$B/$name/small.log" >&2; fail "$name: no 64 MiB limit FATAL"; }
  echo "PASS $name limits"
}

case_poolseg() { poolseg_run poolseg; }

case_arm64-poolseg() {
  qemu_ok "arm64 poolseg" || return 0
  poolseg_run poolseg-arm64 --arch arm64 -- timeout 600 "$QEMU"
}

# vla_run NAME [runner...]: -O0 and -O2, pool and malloc (VLA_ARCH: goc go switches).
vla_run() {
  local name="$1" O mode pool
  shift
  for O in 0 2; do
    for mode in --fast-stack-alloca --no-fast-stack-alloca; do
      pool=0
      [[ "$mode" == --fast-stack-alloca ]] && pool=1
      gogo "$name" "$E/vla" -O$O "$mode" "${VLA_ARCH[@]}"
      verify "$B/$name/vla.gocobj"
      export VLA_POOL=$pool
      run2 "$B/$name/$name" '^PASS vla' "$@"
      # Exhaustion is FATAL: the message reaches stderr (raw write(2) on
      # every target), then the trap kills the process.
      if "$@" "$B/$name/$name" exhaust >"$B/$name/exhaust.log" 2>&1; then
        fail "$name -O$O $mode: exhaust exited 0"
      fi
      grep -q '^goc FATAL uptr: ' "$B/$name/exhaust.log" \
        || { head -5 "$B/$name/exhaust.log" >&2; fail "$name -O$O $mode: no FATAL message"; }
    done
  done
}

case_vla() {
  VLA_ARCH=()
  vla_run vla
}

case_varargs() {
  local O
  for O in 0 2; do
    gogo varargs "$E/varargs" -O$O
    run2 "$B/varargs/varargs" '^PASS varargs'
  done
}

case_manyfuncs() {
  local o="$B/manyfuncs" n=600 i
  rm -rf "$o"
  mkdir -p "$o/src"
  {
    echo '#include "goc.h"'
    for i in $(seq 0 $((n - 1))); do
      echo "__attribute__((noinline)) long mf_$i(long x) { return x + $i; }"
    done
    echo 'long manyfuncs_sum(long x) {'
    echo '  long s = 0;'
    for i in $(seq 0 $((n - 1))); do echo "  s += mf_$i(x);"; done
    echo '  return s;'
    echo '}'
  } >"$o/src/manyfuncs.c"
  cat >"$o/src/main.go" <<'GO'
package main

import (
	"fmt"
	"os"
)

func manyfuncs_sum(x int64) int64

func main() {
	if got, want := manyfuncs_sum(1), int64(600+599*600/2); got != want {
		fmt.Printf("FAIL manyfuncs: got %d want %d\n", got, want)
		os.Exit(1)
	}
	fmt.Println("PASS manyfuncs")
}
GO
  printf 'module goc.local/manyfuncs\n\ngo 1.18\n' >"$o/src/go.mod"
  gogo manyfuncs "$o/src" -O1 "${PLAIN[@]}"
  "$o/manyfuncs"
}

case_cpuprof() {
  # On arm64 the return address is not on the stack at first, and the table
  # does not follow the prologue.
  [[ "$(go env GOARCH)" == amd64 ]] || { echo "SKIP cpuprof (amd64 only)"; return 0; }
  gogo cpuprof "$E/cpuprof" -O2 "${PLAIN[@]}"
  local d="$B/cpuprof"
  "$d/cpuprof" "$d/cpu.pprof"
  go tool pprof -traces "$d/cpuprof" "$d/cpu.pprof" >"$d/traces" 2>/dev/null
  # Of the stacks with one of the C functions, those that do not reach Go.
  awk '/^-+\+-/ { if (c) { n += w; if (!m) bad += w } c = m = 0; w = 0; next }
       /prof_(leaf|mid|run)/ { c = 1 } /main\.main/ { m = 1 }
       $1 ~ /ms$|s$/ && !w { w = 1 }
       END { printf "%d stacks in C, %d without main.main\n", n, bad; exit !(n > 20 && bad == 0) }' \
    "$d/traces" || { head -40 "$d/traces"; fail "cpuprof: stacks that end in C"; }
}

case_lines() {
  gogo lines "$E/lines" -O2 "${PLAIN[@]}"
  verify "$B/lines/lines.gocobj"
  "$B/lines/lines" | tee "$B/lines/run.log"
  grep -q '^PASS lines' "$B/lines/run.log" || fail "lines"
}

case_arm64() {
  goversion_ok arm64 || return 0
  "$E/arm64/run.sh"
}

case_arm64-stress() {
  qemu_ok "arm64 stress" || return 0
  gogo stress-arm64 "$E/stress" --arch arm64 -O2 "${PLAIN[@]}"
  verify "$B/stress-arm64/stress.gocobj"
  run2 "$B/stress-arm64/stress-arm64" '^PASS stress' timeout 600 "$QEMU"
  echo "PASS arm64 stress"
}

case_arm64-stackargs() {
  qemu_ok "arm64 stackargs" || return 0
  gogo stackargs-arm64 "$E/arm64-stackargs" --arch arm64 -O2 "${PLAIN[@]}"
  local got
  got="$(timeout 60 "$QEMU" "$B/stackargs-arm64/stackargs-arm64" 2>&1)"
  [[ "$got" == "$(printf '801\n536')" ]] || fail "arm64 stackargs: $got"
  echo "PASS arm64 stack arguments"
}

case_arm64-go_extern() {
  qemu_ok "arm64 go_extern" || return 0
  local O
  for O in 0 2; do
    gogo go_extern-arm64 "$E/go_extern" --arch arm64 -O$O "${PLAIN[@]}"
    grep -q 'go_extern: 4 stubs' "$B/go_extern-arm64/build.log" || fail "arm64 go_extern: not 4 stubs"
    verify "$B/go_extern-arm64/go_extern.gocobj"
    run2 "$B/go_extern-arm64/go_extern-arm64" '^PASS go_extern' timeout 60 "$QEMU"
  done
  echo "PASS arm64 go_extern"
}

case_arm64-go_extern_abi() {
  qemu_ok "arm64 go_extern_abi" || return 0
  local O
  for O in 0 2; do
    gogo go_extern_abi-arm64 "$E/go_extern_abi" --arch arm64 -O$O "${PLAIN[@]}"
    grep -q 'go_extern: 17 stubs' "$B/go_extern_abi-arm64/build.log" || fail "arm64 go_extern_abi: not 16 stubs"
    verify "$B/go_extern_abi-arm64/go_extern_abi.gocobj"
    run2 "$B/go_extern_abi-arm64/go_extern_abi-arm64" '^PASS go_extern_abi' timeout 120 "$QEMU"
  done
  echo "PASS arm64 go_extern_abi"
}

case_arm64-sret() {
  qemu_ok "arm64 sret" || return 0
  local O
  for O in 0 2; do
    gogo sret-arm64 "$E/sret" --arch arm64 -O$O "${PLAIN[@]}"
    verify "$B/sret-arm64/sret.gocobj"
    run2 "$B/sret-arm64/sret-arm64" '^PASS sret' timeout 60 "$QEMU"
  done
  echo "PASS arm64 sret"
}

# Compile only: the error needs no emulator.
case_arm64-sptrstore() {
  local O
  for O in 0 2; do
    sptrstore_rejected sptrstore-arm64 --arch arm64 -O$O "${PLAIN[@]}"
  done
  echo "PASS arm64 sptrstore"
}

case_arm64-fault() {
  qemu_ok "arm64 fault" || return 0
  local O
  for O in 0 2; do
    gogo fault-arm64 "$E/fault" --arch arm64 -O$O "${PLAIN[@]}"
    verify "$B/fault-arm64/fault.gocobj"
    run2 "$B/fault-arm64/fault-arm64" '^PASS fault' timeout 300 "$QEMU"
    fault_crash "$B/fault-arm64/fault-arm64" timeout 300 "$QEMU"
  done
  echo "PASS arm64 fault"
}

case_arm64-poolgo() {
  qemu_ok "arm64 poolgo" || return 0
  local O
  for O in 0 2; do
    gogo poolgo-arm64 "$E/poolgo" --arch arm64 -O$O --fast-stack-alloca
    verify "$B/poolgo-arm64/poolgo.gocobj"
    run2 "$B/poolgo-arm64/poolgo-arm64" '^PASS poolgo' timeout 600 "$QEMU"
    gogo poolgo-arm64 "$E/poolgo" --arch arm64 -O$O --no-fast-stack-alloca
    verify "$B/poolgo-arm64/poolgo.gocobj"
    run2 "$B/poolgo-arm64/poolgo-arm64" '^PASS poolgo' env POOLGO_HOLD=17000 timeout 600 "$QEMU"
  done
  echo "PASS arm64 poolgo"
}

case_arm64-poolpanic() {
  qemu_ok "arm64 poolpanic" || return 0
  local O mode
  for O in 0 2; do
    for mode in --fast-stack-alloca --no-fast-stack-alloca; do
      gogo poolpanic-arm64 "$E/poolpanic" --arch arm64 -O$O "$mode"
      verify "$B/poolpanic-arm64/poolpanic.gocobj"
      run2 "$B/poolpanic-arm64/poolpanic-arm64" '^PASS poolpanic' timeout 300 "$QEMU"
    done
  done
  echo "PASS arm64 poolpanic"
}

case_arm64-taint() {
  qemu_ok "arm64 taint" || return 0
  local O
  for O in 0 2 3; do
    gogo taint-arm64 "$E/taint" --arch arm64 -O$O "${PLAIN[@]}"
    verify "$B/taint-arm64/taint.gocobj"
    run2 "$B/taint-arm64/taint-arm64" '^PASS taint' env GOC_TAINT_OPT=$O timeout 300 "$QEMU"
  done
  echo "PASS arm64 taint"
}

case_arm64-crossg() {
  qemu_ok "arm64 crossg" || return 0
  local O
  for O in 0 2; do
    gogo crossg-arm64 "$E/crossg" --arch arm64 -O$O "${PLAIN[@]}"
    verify "$B/crossg-arm64/crossg.gocobj"
    run2 "$B/crossg-arm64/crossg-arm64" '^PASS crossg' timeout 300 "$QEMU"
    crossg_crash "$B/crossg-arm64/crossg-arm64" timeout 300 "$QEMU"
  done
  echo "PASS arm64 crossg"
}

case_arm64-libcall() {
  qemu_ok "arm64 libcall" || return 0
  local O
  for O in 0 2; do
    gogo libcall-arm64 "$E/libcall" --arch arm64 -O$O "${PLAIN[@]}"
    verify "$B/libcall-arm64/libcall.gocobj"
    run2 "$B/libcall-arm64/libcall-arm64" '^PASS libcall' timeout 300 "$QEMU"
  done
  echo "PASS arm64 libcall"
}

case_arm64-outfield() {
  qemu_ok "arm64 outfield" || return 0
  local O
  for O in 0 2; do
    gogo outfield-arm64 "$E/outfield" --arch arm64 -O$O "${PLAIN[@]}"
    verify "$B/outfield-arm64/outfield.gocobj"
    run2 "$B/outfield-arm64/outfield-arm64" '^PASS outfield' timeout 300 "$QEMU"
  done
  echo "PASS arm64 outfield"
}

case_arm64-gptr() {
  qemu_ok "arm64 gptr" || return 0
  local O
  for O in 0 2; do
    gogo gptr-arm64 "$E/gptr" --arch arm64 -O$O "${PLAIN[@]}"
    verify "$B/gptr-arm64/gptr.gocobj"
    run2 "$B/gptr-arm64/gptr-arm64" '^PASS gptr' env GODEBUG=gccheckmark=1 timeout 300 "$QEMU"
  done
  echo "PASS arm64 gptr"
}

case_arm64-panic() {
  qemu_ok "arm64 panic" || return 0
  local O
  for O in 0 2; do
    gogo panic-arm64 "$E/panic" --arch arm64 -O$O "${PLAIN[@]}"
    verify "$B/panic-arm64/panic.gocobj"
    run2 "$B/panic-arm64/panic-arm64" '^PASS panic' timeout 120 "$QEMU"
    panic_crash "$B/panic-arm64/panic-arm64" timeout 120 "$QEMU"
  done
  echo "PASS arm64 panic"
}

case_arm64-go_extern_gc() {
  qemu_ok "arm64 go_extern_gc" || return 0
  local O
  for O in 0 2; do
    gogo go_extern_gc-arm64 "$E/go_extern_gc" --arch arm64 -O$O "${PLAIN[@]}"
    grep -q 'go_extern: 1 stubs' "$B/go_extern_gc-arm64/build.log" || fail "arm64 go_extern_gc: not 1 stub"
    verify "$B/go_extern_gc-arm64/go_extern_gc.gocobj"
    run2 "$B/go_extern_gc-arm64/go_extern_gc-arm64" '^PASS go_extern_gc' timeout 120 "$QEMU"
  done
  echo "PASS arm64 go_extern_gc"
}

case_arm64-callback() {
  qemu_ok "arm64 callback" || return 0
  local O
  for O in 0 2; do
    gogo callback-arm64 "$E/callback" --arch arm64 -O$O "${PLAIN[@]}"
    verify "$B/callback-arm64/callback.gocobj"
    run2 "$B/callback-arm64/callback-arm64" '^PASS callback' timeout 120 "$QEMU"
  done
  echo "PASS arm64 callback"
}

case_arm64-cfunc() {
  qemu_ok "arm64 cfunc" || return 0
  mkdir -p "$B/cfunc-arm64"
  (cd "$ROOT/cfunc" && GOARCH=arm64 go test -c -o "$B/cfunc-arm64/cfunc.test" .) || fail "cfunc: go test -c (arm64)"
  timeout 120 "$QEMU" "$B/cfunc-arm64/cfunc.test" -test.count=1 || fail "arm64 cfunc unit tests"
  echo "PASS arm64 cfunc"
}

case_arm64-gofunc() {
  qemu_ok "arm64 gofunc" || return 0
  local O
  for O in 0 2; do
    gogo gofunc-arm64 "$E/gofunc" --arch arm64 -O$O "${PLAIN[@]}"
    verify "$B/gofunc-arm64/gofunc.gocobj"
    run2 "$B/gofunc-arm64/gofunc-arm64" '^PASS gofunc' timeout 120 "$QEMU"
  done
  echo "PASS arm64 gofunc"
}

case_arm64-extmod() {
  qemu_ok "arm64 extmod" || return 0
  local O dep="$E/extmod/dep"
  trap 'chmod -R u+w "$dep"' EXIT
  chmod -R a-w "$dep"
  for O in 0 2; do
    gogo extmod-arm64 "$E/extmod" --arch arm64 -O$O "${PLAIN[@]}"
    verify "$B/extmod-arm64/deps/goc_local_extdep_calc/calc.gocobj"
    run2 "$B/extmod-arm64/extmod-arm64" '^PASS extmod' timeout 60 "$QEMU"
  done
  chmod -R u+w "$dep"
  trap - EXIT
  echo "PASS arm64 extmod"
}

case_arm64-multipkg() {
  qemu_ok "arm64 multipkg" || return 0
  local O
  for O in 0 2; do
    gogo multipkg-arm64 "$E/multipkg" --arch arm64 -O$O "${PLAIN[@]}"
    verify "$B/multipkg-arm64/deps/goc_local_e2e_multipkg_lib2/lib2.gocobj"
    run2 "$B/multipkg-arm64/multipkg-arm64" '^PASS multipkg' timeout 60 "$QEMU"
  done
  echo "PASS arm64 multipkg"
}

case_arm64-stackptr() {
  qemu_ok "arm64 stackptr" || return 0
  local O
  for O in 2 3; do
    gogo stackptr-arm64 "$E/stackptr" --arch arm64 -O$O "${PLAIN[@]}"
    verify "$B/stackptr-arm64/stackptr.gocobj"
    run2 "$B/stackptr-arm64/stackptr-arm64" '^PASS stackptr' timeout 120 "$QEMU"
  done
  echo "PASS stackptr (arm64)"
}

case_arm64-dynpool() {
  qemu_ok "arm64 dynpool" || return 0
  local O
  for O in 2 3; do
    gogo dynpool-arm64 "$E/dynpool" --arch arm64 -O$O --fast-stack-alloca
    verify "$B/dynpool-arm64/a.gocobj"
    dynpool_check dynpool-arm64 timeout 120 "$QEMU"
  done
  echo "PASS dynpool (arm64)"
}

case_arm64-vla() {
  qemu_ok "arm64 vla" || return 0
  VLA_ARCH=(--arch arm64)
  vla_run vla-arm64 timeout 300 "$QEMU"
  echo "PASS vla (arm64)"
}

case_arm64-retptr() {
  qemu_ok "arm64 retptr" || return 0
  local O
  for O in 2 3; do
    gogo retptr-arm64 "$E/retptr" --arch arm64 -O$O --default-ptr-color cptr --no-fast-stack-alloca
    verify "$B/retptr-arm64/retptr.gocobj"
    run2 "$B/retptr-arm64/retptr-arm64" '^PASS retptr' timeout 600 "$QEMU"
  done
  echo "PASS retptr (arm64)"
}

# shellcheck source=cxx_cases.sh
source "$E/cxx_cases.sh"

ALL=(realbody repro goabi go_extern go_extern_gc go_extern_abi callback cfunc gofunc extmod multipkg alias sret gostruct stalearg godecl memops stackmove sptrstore stackstore crossg shadowstack gptr outfield libcall taint fault panic stress retptr stackptr dynpool poolpanic poolgo poolseg vla varargs manyfuncs lines cpuprof cxx cxxinit cxxguard cxxtls cxxnew cxxodr cxxcoro cxxerr cxxbuild arm64 arm64-stress arm64-stackargs arm64-go_extern arm64-go_extern_gc arm64-go_extern_abi arm64-callback arm64-cfunc arm64-gofunc arm64-extmod arm64-multipkg arm64-sret arm64-gostruct arm64-stalearg arm64-memops arm64-stackmove arm64-sptrstore arm64-crossg arm64-gptr arm64-outfield arm64-libcall arm64-taint arm64-fault arm64-panic arm64-retptr arm64-stackptr arm64-dynpool arm64-poolpanic arm64-poolgo arm64-poolseg arm64-vla arm64-cxx arm64-cxxinit arm64-cxxguard arm64-cxxtls arm64-cxxnew arm64-cxxodr arm64-cxxcoro)
# -j N: N groups at a time. A case and its arm64- variant are one group: they
# build the same source directory. Each group's output is printed when it ends.
jobs=1
if [[ "${1:-}" == -j ]]; then
  jobs="${2:-}"
  [[ "$jobs" =~ ^[1-9][0-9]*$ ]] || fail "-j needs a count"
  shift 2
fi
cases=("$@")
[[ ${#cases[@]} -gt 0 ]] || cases=("${ALL[@]}")
if (( jobs > 1 )); then
  for c in "${cases[@]}"; do
    declare -F "case_$c" >/dev/null || fail "unknown case $c (cases: ${ALL[*]})"
  done
  logs="$B/e2e-jobs"
  mkdir -p "$logs"
  rc=0
  for g in $(printf '%s\n' "${cases[@]#arm64-}" | awk '!seen[$0]++'); do
    line="$g"
    for c in "${cases[@]}"; do
      [[ "${c#arm64-}" == "$g" ]] && line+=" $c"
    done
    echo "$line"
  done | GOC_PREBUILT=1 xargs -P "$jobs" -L 1 bash -c '
    run="$1" log="$2/$3.log"
    shift 3
    "$run" "$@" >"$log" 2>&1 && ok=1 || ok=0
    if (( ok )); then echo "ok   $*"; else cat "$log"; echo "FAILED $* ($log)"; exit 1; fi
  ' _ "$ROOT/test/e2e/run.sh" "$logs" || rc=$?
  (( rc == 0 )) || fail "e2e: a group failed (see FAILED above)"
  echo "=== e2e: ${#cases[@]} cases passed ==="
  exit 0
fi
for c in "${cases[@]}"; do
  declare -F "case_$c" >/dev/null || fail "unknown case $c (cases: ${ALL[*]})"
  echo "=== e2e $c ==="
  "case_$c"
done
echo "=== e2e: ${#cases[@]} cases passed ==="
