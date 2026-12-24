#!/usr/bin/env bash
# compare.sh OUT: V8 compiled by goc against a native d8, v8go and QuickJS
# compiled by goc, on Octane, Kraken and SunSpider, and the cost of what a Go
# program does with an engine (ports/v8/bench/harness). summarize.py OUT makes
# the tables. Use an idle machine.
#
# Engines, all given in the environment:
#   NATIVE   d8 built by build.sh base (out/x64.base/d8)
#   GOCD8    d8 of link.sh goc (out/x64.goc/d8)
#   GOCGO    ports/v8 from Go: ports/tools/prog.py ports/v8/bench/goc -o BIN
#            --lib libc --lib libcxx --lib v8
#   V8GO     github.com/tommie/v8go: go build -o BIN in ports/v8/bench/v8go,
#            with CC and CXX a clang that reads the libc++ of its V8 (V8's own)
#   QJS      ports/quickjs/build.sh's qjscli
#   SUITES   suites.py's output
# ROUNDS (3) rounds of the suites; in each the engines run in turn, starting
# with another one each round. Timed runs are on core CPU (4); the parallel
# benchmark is not pinned. SKIP: any of octane kraken sunspider embed.
set -uo pipefail
out="${1:?compare.sh OUT}"
mkdir -p "$out"
: "${NATIVE:?}" "${GOCD8:?}" "${GOCGO:?}" "${V8GO:?}" "${QJS:?}" "${SUITES:?}"
rounds="${ROUNDS:-3}" cpu="${CPU:-4}" skip="${SKIP:-}"
engines=(native goc-d8 goc-go v8go goc-qjs)

cmd() {
  case "$1" in
    native) echo "$NATIVE" ;;
    goc-d8) echo "$GOCD8" ;;
    goc-go) echo "$GOCGO -script" ;;
    v8go) echo "$V8GO -script" ;;
    goc-qjs) echo "$QJS --stack-size 16384 --script" ;;
  esac
}

# run ENGINE FILE OUTFILE: pinned, with the peak RSS (KiB) appended.
run() {
  # shellcheck disable=SC2046
  /usr/bin/time -f "RSS %M" taskset -c "$cpu" timeout 1800 $(cmd "$1") "$2" >> "$3" 2>&1
  echo "EXIT $?" >> "$3"
}

{
  date; uname -a; nproc
  for e in "${engines[@]}"; do echo "$e: $(cmd "$e")"; done
} > "$out/env.txt"

for ((r = 0; r < rounds; r++)); do
  for ((k = 0; k < ${#engines[@]}; k++)); do
    e="${engines[(k + r) % ${#engines[@]}]}"
    echo "round $r: $e"
    [[ " $skip " == *" octane "* ]] || run "$e" "$SUITES/octane.js" "$out/octane-$e-r$r.txt"
    for s in kraken sunspider; do
      [[ " $skip " == *" $s "* ]] && continue
      for f in "$SUITES/$s"/*.js; do run "$e" "$f" "$out/$s-$e-r$r.txt"; done
    done
  done
done

if [[ " $skip " != *" embed "* ]]; then
  for e in goc-go v8go; do
    b="$GOCGO"; [[ $e == v8go ]] && b="$V8GO"
    taskset -c "$cpu" "$b" -par "" > "$out/embed-$e.txt" 2>&1
    "$b" -only parallel -par 1,2,4,8,12 > "$out/parallel-$e.txt" 2>&1
  done
fi
date >> "$out/env.txt"
