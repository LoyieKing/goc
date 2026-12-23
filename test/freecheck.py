#!/usr/bin/env python3
"""freecheck.py DIR: write DIR/go, a go command whose `go build` links a Go
runtime that stops as soon as its collector marks a freed object, and says
where it found the pointer. Put DIR first in PATH.

The stock runtime finds such a pointer only when it sweeps the span (and only
with GODEBUG=clobberfree=1 for some sizes), long after the word was read, and
GODEBUG=gccheckmark=1 says only in which block. This one checks every object
it marks. When the pointer was in a stack object (a local whose address is
taken), which is scanned only because a pointer to it was found on the stack,
it also prints the stack slots that pointed into that object, so with
GOTRACEBACK=crash the frame that held the wrong word can be named: its sp and
fp are in the traceback of the goroutine whose stack is printed.

  freecheck.py /tmp/fc && PATH=/tmp/fc:$PATH go build ...
  GOTRACEBACK=crash ./prog    # "goc-debug: ..." lines, then the throw

Only `go build -overlay` is used; GOROOT is not changed.
"""
import json
import os
import shutil
import subprocess
import sys


def sub(text, old, new, path):
    if text.count(old) != 1:
        sys.exit("freecheck: %s is not as expected (%r)" % (path, old[:50]))
    return text.replace(old, new)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    out = os.path.abspath(sys.argv[1])
    os.makedirs(out, exist_ok=True)
    go = os.environ.get("GOC_HOST_GO") or shutil.which("go")
    root = subprocess.check_output([go, "env", "GOROOT"], text=True).strip()
    rt = os.path.join(root, "src", "runtime")

    path = os.path.join(rt, "mgcstack.go")
    s = open(path).read()
    s = sub(s, "\tconservative bool\n",
            "\tconservative bool\n\n\t// freecheck.py\n\tdbg             *[4096][2]uintptr\n"
            "\tdbgN            int\n\tdbgObj, dbgFrom uintptr\n\tdbgCons         bool\n", path)
    s += '''
// freecheck.py: stack slots that pointed into the stack, per P.
var gocDbgSrc [64][4096][2]uintptr
var gocDbgState [64]uintptr // *stackScanState of the scan on the P

func (s *stackScanState) dbgNote(p, src uintptr) {
	if s.dbg != nil && s.dbgN < len(s.dbg) {
		s.dbg[s.dbgN] = [2]uintptr{p, src}
		s.dbgN++
	}
}

func gocDbgReport(obj, base, off uintptr) {
	print("goc-debug: free object ", hex(obj), " found at *(", hex(base), "+", hex(off), ")\\n")
	pp := getg().m.p.ptr()
	if pp == nil || gocDbgState[pp.id%64] == 0 {
		return
	}
	s := (*stackScanState)(unsafe.Pointer(gocDbgState[pp.id%64]))
	if base < s.stack.lo || base >= s.stack.hi {
		return
	}
	print("goc-debug: in stack [", hex(s.stack.lo), ",", hex(s.stack.hi), ")")
	if s.dbgObj == 0 {
		print(", in a frame\\n")
		return
	}
	print(", in stack object ", hex(s.dbgObj), " reached by ", hex(s.dbgFrom), " conservative ", s.dbgCons, "\\n")
	for k := 0; k < s.dbgN; k++ {
		if e := s.dbg[k]; e[0] >= base && e[0] <= base+off {
			print("goc-debug:   ", hex(e[0]), " was at ", hex(e[1]&^1), " conservative ", e[1]&1 != 0, "\\n")
		}
	}
}
'''
    open(os.path.join(out, "mgcstack.go.txt"), "w").write(s)
    overlay = {path: os.path.join(out, "mgcstack.go.txt")}

    path = os.path.join(rt, "mgcmark.go")
    m = open(path).read()
    m = sub(m, "\tvar state stackScanState\n\tstate.stack = gp.stack\n",
            "\tvar state stackScanState\n\tstate.stack = gp.stack\n"
            "\tif pp := getg().m.p.ptr(); pp != nil {\n"
            "\t\tstate.dbg = &gocDbgSrc[pp.id%64]\n"
            "\t\tgocDbgState[pp.id%64] = uintptr(unsafe.Pointer(&state))\n"
            "\t\tdefer func() { gocDbgState[pp.id%64] = 0 }()\n\t}\n", path)
    m = sub(m, "\t\t\t\t\t\tstk.putPtr(p, false)\n",
            "\t\t\t\t\t\tstk.dbgNote(p, b+i)\n\t\t\t\t\t\tstk.putPtr(p, false)\n", path)
    m = sub(m, "\t\t\tstate.putPtr(val, true)\n\t\t\tcontinue\n",
            "\t\t\tstate.dbgNote(val, (b+i)|1)\n\t\t\tstate.putPtr(val, true)\n\t\t\tcontinue\n", path)
    m = sub(m, "\t\tb := state.stack.lo + uintptr(obj.off)\n",
            "\t\tb := state.stack.lo + uintptr(obj.off)\n"
            "\t\tstate.dbgObj, state.dbgFrom, state.dbgCons = b, p, conservative\n", path)
    m = sub(m, "\t\tif debug.gccheckmark > 0 && span.isFree(objIndex) {\n\t\t\tprint(",
            "\t\tif span.isFree(objIndex) {\n\t\t\tgocDbgReport(obj, base, off)\n\t\t\tprint(", path)
    open(os.path.join(out, "mgcmark.go.txt"), "w").write(m)
    overlay[path] = os.path.join(out, "mgcmark.go.txt")

    json.dump({"Replace": overlay}, open(os.path.join(out, "overlay.json"), "w"))
    wrapper = os.path.join(out, "go")
    with open(wrapper, "w") as f:
        f.write('#!/usr/bin/env bash\nif [[ "${1:-}" == build ]]; then\n  shift\n'
                '  exec "%s" build -overlay="%s" "$@"\nfi\nexec "%s" "$@"\n'
                % (go, os.path.join(out, "overlay.json"), go))
    os.chmod(wrapper, 0o755)


if __name__ == "__main__":
    main()
