#!/usr/bin/env bash
# test.sh: the port's own test: the library at -O2 and -O0, with one and with
# many processors, and on a Go runtime that moves goroutine stacks all the
# time (test/stackmove.sh).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
out="$root/build/ports/test-libcxx"
jobs="${GOC_JOBS:-12}"
mkdir -p "$out"
rm -rf "$out/stackmove"
"$root/test/stackmove.sh" "$out/stackmove"
"$here/../build.py" -j "$jobs"
"$here/../build.py" -j "$jobs" -O 0 --out objects-O0

run() { # NAME COMMAND...
  local name="$1" r=0
  shift
  timeout 600 "$@" >"$out/$name.log" 2>&1 || r=$?
  if [[ $r != 0 ]] || ! grep -q '^PASS' "$out/$name.log"; then
    tail -40 "$out/$name.log" >&2
    echo "FAIL $name (exit $r)" >&2
    exit 1
  fi
  echo "PASS $name"
}

for O in 2 0; do
  objects=objects
  [[ $O == 0 ]] && objects=objects-O0
  build() { "$root/ports/tools/prog.py" "$here/smoke" -j "$jobs" -O $O --lib libc --lib libcxx --objects $objects -o "$1"; }
  build "$out/smoke-O$O"
  PATH="$out/stackmove:$PATH" build "$out/smoke-O$O-move"
  run "smoke-O$O" "$out/smoke-O$O"
  run "smoke-O$O-procs1" env GOMAXPROCS=1 "$out/smoke-O$O"
  run "smoke-O$O-move" "$out/smoke-O$O-move"
done
