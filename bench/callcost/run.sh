#!/usr/bin/env bash
# Call cost between Go and C: Go → goc, goc → Go, and the same shapes as
# Go → Go, cgo and purego, plus a call that grows the goroutine stack.
# Builds the four implementations into build/callcost, runs them ROUNDS
# times (default 5) interleaved, and prints the median ns per call.
#
#   bench/callcost/run.sh [ROUNDS]
#
# Results: build/callcost/raw.txt (every CALLCOST line) and summary.json;
# bench/callcost/summarize.py prints the table and draws the chart.
set -euo pipefail
# shellcheck source=../../test/lib.sh
source "$(cd "$(dirname "$0")/../.." && pwd)/test/lib.sh"
D="$ROOT/bench/callcost"
OUT="$ROOT/build/callcost"
ROUNDS="${1:-5}"
mkdir -p "$OUT"
cd "$D"

echo "=== build ==="
GOFLAGS= go build -o "$OUT/go" ./gonative
"$GOC" go ./goc -o "$OUT/goc" --objdir "$OUT/goc-obj" >"$OUT/goc-build.log" 2>&1 \
  || { tail -20 "$OUT/goc-build.log" >&2; exit 1; }
CGO_ENABLED=1 GOFLAGS= go build -o "$OUT/cgo" ./cgo
case "$(go env GOOS)" in
  darwin) LIB="$OUT/libcallcost.dylib" ;;
  *) LIB="$OUT/libcallcost.so" ;;
esac
"${CC:-cc}" -O2 -shared -fPIC -o "$LIB" clib/callcost.c
CGO_ENABLED=0 GOFLAGS= go build -o "$OUT/purego" ./purego

echo "=== run: $ROUNDS rounds ($(go env GOOS)/$(go env GOARCH), $(go env GOVERSION)) ==="
: >"$OUT/raw.txt"
for r in $(seq "$ROUNDS"); do
  for impl in go goc cgo purego; do
    CALLCOST_LIB="$LIB" "$OUT/$impl" | grep '^CALLCOST ' | sed "s/^CALLCOST /CALLCOST $r /" >>"$OUT/raw.txt"
  done
  echo "round $r done"
done
python3 "$D/summarize.py" "$OUT/raw.txt" "$OUT/summary.json"
