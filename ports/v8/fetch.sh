#!/usr/bin/env bash
# fetch.sh [DIR]: get V8 at the pinned version, with everything it is built
# with (about 6 GB), and apply patches/. DIR defaults to third_party/v8.
#
#   DIR/v8      the pristine tree, for the baseline
#   DIR/v8-goc  the same with our patches
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
dir="${1:-$here/../../third_party/v8}"
version="$(cat "$here/VERSION")"
mkdir -p "$dir"
dir="$(cd "$dir" && pwd)"
# Spotlight indexes every object file otherwise.
[[ "$(uname)" == Darwin ]] && touch "$dir/.metadata_never_index"

cd "$dir"
export DEPOT_TOOLS_METRICS=0
[[ -d depot_tools ]] || git clone -q --depth 1 \
  https://chromium.googlesource.com/chromium/tools/depot_tools.git
export PATH="$dir/depot_tools:$PATH"

if [[ ! -d v8/third_party/llvm-build ]]; then
  cat > .gclient <<E2
solutions = [{
  "name": "v8",
  "url": "https://chromium.googlesource.com/v8/v8.git@$version",
  "deps_file": "DEPS",
  "managed": False,
  "custom_deps": {
    "v8/third_party/android_platform": None,
    "v8/third_party/android_toolchain/ndk": None,
    "v8/third_party/catapult": None,
    "v8/third_party/instrumented_libs": None,
  },
  "custom_vars": {"checkout_instrumented_libraries": False},
}]
target_cpu = ["x64", "arm64"]
E2
  gclient sync --no-history --shallow -j 12
fi

if [[ ! -d v8-goc ]]; then
  # Without build output. Copy-on-write where the file system can.
  mkdir v8-goc.tmp
  clone=(cp -a --reflink=auto)
  [[ "$(uname)" == Darwin ]] && clone=(cp -Rcp)
  find v8 -mindepth 1 -maxdepth 1 ! -name out -exec "${clone[@]}" {} v8-goc.tmp/ \;
  git -C v8-goc.tmp checkout -q -b goc
  for patch in "$here"/patches/*.patch; do
    git -C v8-goc.tmp apply --index "$patch"
  done
  git -C v8-goc.tmp -c user.name=goc -c user.email=goc@localhost \
    commit -q --no-verify -m "goc patches"
  mv v8-goc.tmp v8-goc
fi
echo "fetch: $dir is ready"
