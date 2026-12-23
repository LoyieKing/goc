#!/usr/bin/env bash
# fetch.sh [TARBALL]: the pinned RE2 in third_party/re2. A tarball already at
# hand is checked and used instead of a download.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
third="$(cd "$here/../../third_party" && pwd)"
# shellcheck source=VERSION
source "$here/VERSION"
tree="$third/re2"
if [[ -f "$tree/.goc-fetched" && "$(cat "$tree/.goc-fetched")" == "$sha256" ]]; then
  echo "fetch: $tree is ready"
  exit 0
fi
tmp="$(mktemp -d "$third/re2.tmp.XXXXXX")"
trap 'rm -rf "$tmp"' EXIT
if [[ $# -gt 0 ]]; then cp "$1" "$tmp/re2.tar.gz"; else curl -fsSL -o "$tmp/re2.tar.gz" "$url"; fi
echo "$sha256  $tmp/re2.tar.gz" | sha256sum -c - >/dev/null
mkdir "$tmp/x"
tar xzf "$tmp/re2.tar.gz" -C "$tmp/x" --no-same-owner --strip-components=1
echo "$sha256" >"$tmp/x/.goc-fetched"
rm -rf "$tree"
mv "$tmp/x" "$tree"
echo "fetch: $tree is ready"
