#!/usr/bin/env bash
# test.sh: the port's own tests. Builds the library at -O2 and -O0 and runs
# the programs with one and with many processors, and on a Go runtime that
# moves goroutine stacks all the time (test/stackmove.sh).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
out="$root/build/ports/test"
jobs="${GOC_JOBS:-12}"
mkdir -p "$out"
rm -rf "$out/stackmove"
"$root/test/stackmove.sh" "$out/stackmove"
"$here/../build.py" -j "$jobs"
"$here/../build.py" -j "$jobs" -O 0 --out objects-O0

run() { # NAME COMMAND...
  local name="$1" r=0
  shift
  timeout 300 "$@" >"$out/$name.log" 2>&1 || r=$?
  if [[ $r != 0 ]] || ! grep -q '^PASS' "$out/$name.log"; then
    tail -40 "$out/$name.log" >&2
    echo "FAIL $name (exit $r)" >&2
    exit 1
  fi
  echo "PASS $name"
}

for t in smoke threads; do
  for O in 2 0; do
    objects=objects
    [[ $O == 0 ]] && objects=objects-O0
    build() { "$root/ports/tools/prog.py" "$here/$t" -j "$jobs" -O $O --objects $objects -o "$1"; }
    build "$out/$t-O$O"
    PATH="$out/stackmove:$PATH" build "$out/$t-O$O-move"
    run "$t-O$O" "$out/$t-O$O"
    run "$t-O$O-procs1" env GOMAXPROCS=1 "$out/$t-O$O"
    run "$t-O$O-move" "$out/$t-O$O-move"
  done
done
for i in 1 2 3; do
  run "threads-200-$i" "$out/threads-O2" 200
  run "threads-200-move-$i" "$out/threads-O2-move" 200
done
