#!/usr/bin/env bash
# fetch.sh [TARBALL]: the pinned musl in third_party/musl, with patches/
# applied. A tarball already at hand is checked and used instead of a
# download.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
third="$(cd "$here/../../third_party" && pwd)"
# shellcheck source=VERSION
source "$here/VERSION"
tree="$third/musl"
want="$sha256 $(cat "$here"/patches/*.patch | sha256sum | cut -d' ' -f1)"
if [[ -f "$tree/.goc-fetched" && "$(cat "$tree/.goc-fetched")" == "$want" ]]; then
  echo "fetch: $tree is ready"
  exit 0
fi
tmp="$(mktemp -d "$third/musl.tmp.XXXXXX")"
trap 'rm -rf "$tmp"' EXIT
if [[ $# -gt 0 ]]; then cp "$1" "$tmp/musl.tar.gz"; else curl -fsSL --retry 4 --retry-all-errors --connect-timeout 30 -o "$tmp/musl.tar.gz" "$url"; fi
echo "$sha256  $tmp/musl.tar.gz" | sha256sum -c - >/dev/null
mkdir "$tmp/x"
tar xzf "$tmp/musl.tar.gz" -C "$tmp/x" --no-same-owner --strip-components=1
for p in "$here"/patches/*.patch; do
  patch -s -d "$tmp/x" -p1 <"$p"
done
echo "$want" >"$tmp/x/.goc-fetched"
rm -rf "$tree"
mv "$tmp/x" "$tree"
echo "fetch: $tree is ready"
