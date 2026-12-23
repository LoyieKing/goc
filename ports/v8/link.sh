#!/usr/bin/env bash
# link.sh [KIND]: d8 as a Go program (d8/), from the objects of compile.py, put
# where test.sh KIND looks for it. KIND is goc (default), or gocmove with a go
# in PATH whose goroutine stacks move all the time (test/stackmove.sh DIR).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
dir="$(cd "${V8_DIR:-$here/../../third_party/v8}" && pwd)"
kind="${1:-goc}"
case "$(uname -m)" in
  arm64 | aarch64) cpu=arm64 ;;
  *) cpu=x64 ;;
esac
out="$dir/v8-goc/out/$cpu"
mkdir -p "$out.$kind"
# The test runner reads V8's configuration there.
cp "$out.dual/v8_build_config.json" "$out.dual/args.gn" "$out.$kind/"
"$here/../tools/prog.py" "$here/d8" -o "$out.$kind/d8" --lib libc --lib libcxx --lib v8
