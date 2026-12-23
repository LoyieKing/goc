#!/usr/bin/env bash
# test.sh KIND SUITE...: run V8's own tests on a build of build.sh and store
# the results in $V8_DIR/results/<cpu>.<kind>.<suite>.json for compare.py.
#
#   mjsunit   JavaScript tests, in every variant (JITs on, off, stressed)
#   check     mjsunit, aborting if generated code holds a C++ stack address or
#             changed x28 (dual and instr only)
#   gc        mjsunit with frequent garbage collections
#   test262   the language conformance tests
#   cctest, unittests   the C++ tests; build those targets first
#
# KIND is one of build.sh, or goc or gocmove: d8 as a Go program (link.sh).
# JOBS is the number of parallel tests, VARIANTS replaces the list below.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
dir="$(cd "${V8_DIR:-$here/../../third_party/v8}" && pwd)"
kind="${1:?usage: test.sh base|dual|instr|goc|gocmove suite...}"
shift
case "$(uname -m)" in
  arm64 | aarch64) cpu="${CPU:-arm64}" ;;
  *) cpu="${CPU:-x64}" ;;
esac
tree=v8-goc
[[ "$kind" == base ]] && tree=v8
mkdir -p "$dir/results"
cd "$dir/$tree"

all=default,stress,stress_maglev_no_turbofan,stress_maglev,jitless
all+=,interpreted_regexp,stress_regexp_jit,experimental_regexp,sparkplug
all+=,always_sparkplug,stress_incremental_marking,stress_concurrent_inlining
all+=,turbolev
few=default,stress_maglev,jitless,interpreted_regexp,stress_regexp_jit

for suite in "$@"; do
  case "$suite" in
    mjsunit) args=(--variants="${VARIANTS:-$all}" mjsunit) ;;
    check) args=(--variants="${VARIANTS:-$few}"
                 --extra-flags=--check-dual-stack mjsunit) ;;
    gc) args=(--variants="${VARIANTS:-default}" --gc-stress mjsunit) ;;
    test262 | cctest | unittests)
      args=(--variants="${VARIANTS:-default}" "$suite") ;;
    *) echo "test.sh: unknown suite $suite" >&2; exit 2 ;;
  esac
  name="$cpu.$kind.$suite"
  # Failures are for compare.py to judge: some tests fail in the base, too.
  python3 tools/run-tests.py --outdir="out/$cpu.$kind" ${JOBS:+-j "$JOBS"} \
    --progress=dots --exit-after-n-failures=0 \
    --json-test-results="$dir/results/$name.json" "${args[@]}" \
    > "$dir/results/$name.log" 2>&1 || true
  [[ -s "$dir/results/$name.json" ]] ||
    { echo "test.sh: $name did not finish" >&2; exit 1; }
  echo "$name: $(grep -E '^(=== .*(failed|succeeded)|>>> .* tests ran)' \
    "$dir/results/$name.log" | tail -2 | paste -sd' ' -)"
done
