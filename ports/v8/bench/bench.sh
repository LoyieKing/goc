#!/usr/bin/env bash
# bench.sh BASE_D8 OTHER_D8 [ROUNDS]: Octane (higher is better) and the cost of
# crossings between generated code and C++ (ns, lower is better).
#
# Runs the two binaries in turn, so that load and frequency changes hit both,
# and prints medians. Use an idle machine.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
dir="$(cd "${V8_DIR:-$here/../../../third_party/v8}" && pwd)"
octane="$dir/v8/test/benchmarks/data/octane"
rounds="${3:-7}"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
# One fixed CPU where the system lets us choose.
pin=()
command -v taskset >/dev/null && pin=(taskset -c "${CPU_CORE:-4}")
bins=("$(realpath "$1")" "$(realpath "$2")")
for ((r = 0; r < rounds; r++)); do
  for k in 0 1; do
    (cd "$octane" && ${pin[@]+"${pin[@]}"} "${bins[k]}" run.js) >> "$out/octane.$k"
    ${pin[@]+"${pin[@]}"} "${bins[k]}" "$here/crossings.js" >> "$out/crossings.$k"
  done
done
python3 - "$out" <<'P'
import re, statistics, sys

def load(path):
    values = {}
    for line in open(path):
        m = re.match(r"(.*?)[:\s]\s*([0-9.]+)$", line.strip())
        if m:
            values.setdefault(m[1].strip(" :"), []).append(float(m[2]))
    return values

for name in "octane", "crossings":
    base, other = (load(f"{sys.argv[1]}/{name}.{k}") for k in (0, 1))
    print(f"{name:36}{'base':>12}{'other':>12}{'ratio':>8}{'spread':>8}")
    for key in base:
        b, o = statistics.median(base[key]), statistics.median(other[key])
        spread = max((max(v) - min(v)) / statistics.median(v)
                     for v in (base[key], other[key]))
        print(f"{key:36}{b:12.2f}{o:12.2f}{o / b:8.3f}{spread:8.1%}")
P
