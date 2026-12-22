#!/usr/bin/env bash
# stackmove.sh DIR: write DIR/go, a go command whose `go build` links a Go
# runtime that moves goroutine stacks all the time. Put DIR first in PATH
# (test/e2e/run.sh does, with GOC_STACK_MOVE=1).
#
# A stack normally moves only when it grows or when a GC shrinks it, so a
# word that a stack map misses is wrong once in thousands of runs. Here a
# runtime goroutine keeps setting stackguard0 of every running goroutine to
# stackForceMove (a value the runtime itself defines for this): the next
# function prologue, in Go or in C, copies the stack to a new place. The
# old stack is filled with 0xfc bytes (stackPoisonCopy).
#
# Stacks of 32 KiB and more are placed at a varying page of a span twice their
# size, so a stack that moves twice within one call often overlaps its first
# place in part: an address corrected already then looks like one that is not.
#
# Only `go build -overlay` is used; GOROOT is not changed.
set -euo pipefail
dir="$1"
mkdir -p "$dir"
dir="$(cd "$dir" && pwd)"
go="${GOC_HOST_GO:-$(command -v go)}"
root="$("$go" env GOROOT)"
rt="$root/src/runtime"

guard=stackGuard
grep -q '_StackGuard' "$rt/stack.go" && guard=_StackGuard
atomic=internal/runtime/atomic
[[ -d "$root/src/internal/runtime/atomic" ]] || atomic=runtime/internal/atomic

sed -E -e 's/^([[:space:]]*(var )?stackPoisonCopy[[:space:]]*=[[:space:]]*)0/\11/' \
  -e 's/^([[:space:]]*npage := )(uintptr\(n\) >> .*)$/\12 * (\2)/' \
  -e 's/^([[:space:]]*v = unsafe\.Pointer\(s\.base\(\))\)$/\1 + gocStackShift(s.npages))/' \
  "$rt/stack.go" >"$dir/stack.go.txt"
grep -Eq 'stackPoisonCopy[[:space:]]*= 1' "$dir/stack.go.txt" || { echo "stackmove: no stackPoisonCopy in $rt/stack.go" >&2; exit 1; }

[[ "$(grep -cE 'npage := 2 \*|gocStackShift' "$dir/stack.go.txt")" == 2 ]] || { echo "stackmove: stackalloc of $rt/stack.go is not as expected" >&2; exit 1; }

cat >"$dir/zz_goc_stackmove.go.txt" <<GO
package runtime

import "$atomic"

func init() { go gocStackMover() }

var gocStackSeq uint32

// gocStackShift is where in its span of npages a large stack goes: in the
// first half, on a page.
func gocStackShift(npages uintptr) uintptr {
	return uintptr(atomic.Xadd(&gocStackSeq, 3)) % (npages / 2) * _PageSize
}

func gocStackMover() {
	self := getg()
	for {
		if gomaxprocs == 1 {
			return // nothing else runs while this does
		}
		ptr, n := atomicAllG()
		for i := uintptr(0); i < n; i++ {
			gp := atomicAllGIndex(ptr, i)
			// Only the plain guard is replaced: other values are requests
			// (preemption, fork) that must not be lost.
			if gp != self && readgstatus(gp) == _Grunning && !gp.throwsplit &&
				atomic.Loaduintptr(&gp.stackguard0) == gp.stack.lo+$guard {
				atomic.Storeuintptr(&gp.stackguard0, stackForceMove)
			}
		}
		procyield(20)
		// Runtime code has no asynchronous safe points.
		if self.preempt {
			Gosched()
		}
	}
}
GO

cat >"$dir/overlay.json" <<JSON
{"Replace": {
  "$rt/stack.go": "$dir/stack.go.txt",
  "$rt/zz_goc_stackmove.go": "$dir/zz_goc_stackmove.go.txt"
}}
JSON

cat >"$dir/go" <<SH
#!/usr/bin/env bash
if [[ "\${1:-}" == build ]]; then
  shift
  exec "$go" build -overlay="$dir/overlay.json" "\$@"
fi
exec "$go" "\$@"
SH
chmod +x "$dir/go"
