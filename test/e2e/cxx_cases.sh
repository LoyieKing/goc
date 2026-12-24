# shellcheck shell=bash
# The C++ cases of run.sh, which sources this file.
#
# Each case runs at -O0, -O1 and -O3 on the host. If a program that runs
# linux binaries of another machine is known (ELFUSE, or elfuse in PATH), the
# linux/amd64 and linux/arm64 builds run too, at -O0 and -O3. amd64 gets one
# CPU there: elfuse runs it through Rosetta without the x86 memory order, so
# with several CPUs a plain store that releases a lock comes too early.
# With one CPU the stack-moving runtime moves nothing (test/stackmove.sh), so
# GOC_STACK_MOVE=1 needs a real x86-64 host.

CXX_CASES=(cxx cxxinit cxxguard cxxtls cxxnew cxxodr cxxcoro)
ELFUSE="${ELFUSE:-$(command -v elfuse || true)}"

# cxx_dirs CASE: the programs of a case.
cxx_dirs() {
  echo "$1"
  [[ "$1" != cxxnew ]] || echo cxxnew/override
}

cxx_host() {
  local d n O
  for d in $(cxx_dirs "$1"); do
    n="${d//\//_}"
    for O in 0 1 3; do
      gogo "$n" "$E/$d" -O$O
      for o in "$B/$n"/*.gocobj; do verify "$o" >/dev/null; done
      run2 "$B/$n/$n" "^PASS $1"
    done
  done
}

# cxx_cross CASE GOOS ARCH LEVELS RUNNER...
cxx_cross() {
  local c="$1" os="$2" arch="$3" levels="$4" d n O
  shift 4
  for d in $(cxx_dirs "$c"); do
    n="${d//\//_}-$os-$arch"
    for O in $levels; do
      gogo "$n" "$E/$d" --goos "$os" --arch "$arch" -O"$O"
      run2 "$B/$n/$n" "^PASS $c" "$@"
    done
  done
}

cxx_case() {
  cxx_host "$1"
  if [[ -z "$ELFUSE" ]]; then
    echo "SKIP $1 on linux/amd64 and linux/arm64: no elfuse"
    return 0
  fi
  cxx_cross "$1" linux amd64 "0 3" "$ELFUSE" --cpus 1
  cxx_cross "$1" linux arm64 "0 3" "$ELFUSE"
}

cxx_arm64() {
  if [[ "$(go env GOHOSTARCH)" == arm64 ]]; then
    echo "SKIP arm64 $1: the host is arm64, case $1 is the same"
    return 0
  fi
  qemu_ok "arm64 $1" || return 0
  local env=(GOC_RUNNER="$QEMU")
  # qemu-user takes 15 s to minutes for this one when several threads grow
  # their stacks at once, and 0.1 s with one. A real arm64 CPU takes about 1 s.
  [[ "$1" == cxxcoro ]] && env+=(GOMAXPROCS=1)
  cxx_cross "$1" linux arm64 "0 3" timeout 300 env "${env[@]}" "$QEMU"
}

for c in "${CXX_CASES[@]}"; do
  eval "case_$c() { cxx_case $c; }; case_arm64-$c() { cxx_arm64 $c; }"
done

# refused WHAT PATTERN COMMAND...: the command fails, and says why.
refused() {
  local what="$1" pat="$2" log="$B/cxxerr/log"
  shift 2
  if "$@" >"$log" 2>&1; then fail "cxxerr $what: accepted"; fi
  grep -q -- "$pat" "$log" || { tail -20 "$log" >&2; fail "cxxerr $what: no '$pat'"; }
  if grep -qi 'stack dump\|assertion\|panic:' "$log"; then fail "cxxerr $what: a crash"; fi
}

case_cxxerr() {
  local e="$E/cxxerr" o="$B/cxxerr"
  mkdir -p "$o"
  refused throw "throw.cc:3:.*cannot use 'throw' with exceptions disabled" "$GOC" build "$e/throw.cc" -o "$o/t.goobj"
  refused try "try.cc:3:.*cannot use 'try' with exceptions disabled" "$GOC" build "$e/try.cc" -o "$o/t.goobj"
  refused typeid "typeid.cc:5:.*use of typeid requires -frtti" "$GOC" build "$e/typeid.cc" -o "$o/t.goobj"
  refused dynamic_cast "cast.cc:3:.*use of dynamic_cast requires -frtti" "$GOC" build "$e/cast.cc" -o "$o/t.goobj"
  refused -fexceptions 'goc does not support C++ exceptions' "$GOC" build "$e/plain.cc" -o "$o/t.goobj" -- -fexceptions
  refused -frtti 'goc does not support C++ RTTI' "$GOC" build "$e/plain.cc" -o "$o/t.goobj" -- -frtti
  refused "Go calls C++" 'main.go:5:6: Go cannot call the C++ function add (_Z3addii)' \
    "$GOC" go "$e/godecl" -o "$o/godecl" --objdir "$o/godecl.o"
  refused "two strong definitions" 'main uses C symbol _Z5twicei, which .*dup/a, .*dup/b all define' \
    "$GOC" go "$e/dup" -o "$o/dup" --objdir "$o/dup.o"
  echo "PASS cxxerr"
}

# cxxbuild: what goc go does, by hand: goc build for each file, goc resolve,
# go build -toolexec. Before goc resolve the build is refused.
case_cxxbuild() {
  local o="$B/cxxbuild" lib=goc.local/e2e/cxxodr/lib f pkg p obj
  local objs=() cmd=()
  rm -rf "$o"
  mkdir -p "$o"
  "$GOC" go "$E/cxxodr" -o "$o/markers" --objdir "$o/m" >"$o/markers.log" 2>&1 # writes goc_marker_*.s
  for f in "$E"/cxxodr/*.c* "$E"/cxxodr/lib/*.c*; do
    pkg=main
    [[ "$f" != */lib/* ]] || pkg="$lib"
    obj="$o/$(basename "$f").goobj"
    "$GOC" build "$f" -o "$obj" --pkg "$pkg" >"$obj.log" 2>&1 || { cat "$obj.log" >&2; fail "cxxbuild: goc build $f"; }
    objs+=(-pkg "$pkg" "$obj")
  done
  cmd=(env CGO_ENABLED=0 go build -a -o "$o/cxxodr")
  if (cd "$E/cxxodr" && "${cmd[@]}" -toolexec "$GOC toolexec ${objs[*]} --" .) >"$o/unresolved.log" 2>&1; then
    fail "cxxbuild: go build took objects that goc resolve has not seen"
  fi
  grep -q 'is defined weakly in one object and .* in another; run goc resolve' "$o/unresolved.log" \
    || { tail "$o/unresolved.log" >&2; fail "cxxbuild: wrong error"; }
  "$GOC" resolve "${objs[@]}" --cxx-runtime "$o/rt" >"$o/runtime" 2>"$o/resolve.log" \
    || { cat "$o/resolve.log" >&2; fail "cxxbuild: goc resolve"; }
  while read -r p obj; do objs+=(-pkg "$p" "$obj"); done <"$o/runtime"
  (cd "$E/cxxodr" && "${cmd[@]}" -toolexec "$GOC toolexec ${objs[*]} --" .) >"$o/build.log" 2>&1 \
    || { tail "$o/build.log" >&2; fail "cxxbuild: go build"; }
  run2 "$o/cxxodr" '^PASS cxxodr'
}
