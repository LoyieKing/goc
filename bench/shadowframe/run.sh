#!/usr/bin/env bash
# What a shadow frame adds to one call: the same function with and without an
# escaping local, best of 5 runs. ns everywhere; on macOS also instructions
# and cycles (hardware counters, /usr/bin/time -l).
#
#   bench/shadowframe/run.sh
set -euo pipefail
# shellcheck source=../../test/lib.sh
source "$(cd "$(dirname "$0")/../.." && pwd)/test/lib.sh"
OUT="$ROOT/build/shadowframe"
N=50000000
mkdir -p "$OUT"
cd "$ROOT/bench/shadowframe"
"$GOC" go . -o "$OUT/bench" --objdir "$OUT/obj" >"$OUT/build.log" 2>&1 \
  || { tail -20 "$OUT/build.log" >&2; exit 1; }

# CASE -> "ns instructions cycles" per call, each the least of 5 runs.
measure() {
  for _ in 1 2 3 4 5; do
    if [[ "$(uname -s)" == Darwin ]]; then
      /usr/bin/time -l "$OUT/bench" "$1" "$N" 2>&1
    else
      "$OUT/bench" "$1" "$N"
    fi | awk -v n=$N 'NR==1{ns=$1} /instructions retired/{i=$1/n} /cycles elapsed/{c=$1/n} END{print ns, i+0, c+0}'
  done | awk 'NR==1{a=$1;b=$2;c=$3} {if($1<a)a=$1; if($2<b)b=$2; if($3<c)c=$3} END{print a,b,c}'
}
plain="$(measure plain)"
for c in nested outermost; do
  echo "$c $(measure $c) $plain" | awk '{
    printf "%-10s +%.2f ns", $1, $2-$5
    if ($3) printf "  +%.0f instructions  +%.1f cycles", $3-$6, $4-$7
    print ""}'
done
