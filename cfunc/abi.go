//go:build (linux && amd64) || (linux && arm64) || (darwin && arm64)

package cfunc

// Where one leaf of a C argument or result is (the C calling convention of
// the target; goc compiles C for a linux triple on every target, so darwin
// follows the same rules).
type cKind uint8

const (
	cInt      cKind = iota // an integer register (argument or result)
	cFloat                 // a float register
	cStack                 // the C caller's stack arguments, at off
	cIndInt                // memory the pointer in integer register reg points to, at off
	cIndStack              // memory the pointer at stack offset ptrOff points to, at off
	cMem                   // the caller's result buffer (sret), at off
)

type cloc struct {
	kind   cKind
	reg    uint8
	shift  uint8 // byte offset of the leaf in its register
	off    uintptr
	ptrOff uintptr
}

// cPlan is the C side of a signature.
type cPlan struct {
	args [][]cloc // per parameter, per leaf
	ret  []cloc   // per result leaf
	sret bool     // the result is returned through the caller's buffer
	// Where the first variadic argument is, for a VaList parameter.
	vaInt, vaFloat int
	vaStack        uintptr
}

// cStackSlot places a value of size bytes in the C caller's stack
// arguments: 8-byte slots, as SysV and AAPCS64 do for everything here.
func cStackSlot(stack *uintptr, l *layout) []cloc {
	*stack = alignUp(*stack, 8)
	locs := make([]cloc, len(l.leaves))
	for i, f := range l.leaves {
		locs[i] = cloc{kind: cStack, off: *stack + f.off}
	}
	*stack += alignUp(l.size, 8)
	return locs
}

// Go ABIInternal locations.
type gKind uint8

const (
	gInt   gKind = iota // integer register idx
	gFloat              // float register idx
	gStack              // the Go argument area, at byte offset idx
)

type gloc struct {
	kind gKind
	idx  uintptr
}

// goAssign places values the way Go ABIInternal does: each value wholly in
// registers if all of its leaves fit (and it holds no array of two or more
// elements), else on the stack at its alignment from *off.
func goAssign(vals []*layout, off *uintptr) [][]gloc {
	ni, nf := 0, 0
	out := make([][]gloc, len(vals))
	for i, v := range vals {
		ki, kf := v.banks()
		if !v.stackOnly && ni+ki <= goIntRegs && nf+kf <= goFloatRegs {
			for _, f := range v.leaves {
				if f.float {
					out[i] = append(out[i], gloc{kind: gFloat, idx: uintptr(nf)})
					nf++
				} else {
					out[i] = append(out[i], gloc{kind: gInt, idx: uintptr(ni)})
					ni++
				}
			}
			continue
		}
		*off = alignUp(*off, v.align)
		for _, f := range v.leaves {
			out[i] = append(out[i], gloc{kind: gStack, idx: *off + f.off})
		}
		*off += v.size
	}
	return out
}

// goFrame assigns the arguments and the results of a Go call and returns
// the size of its argument area: stack arguments, then stack results, then
// spill space the callee may use for register arguments.
func goFrame(args, results []*layout) (a, r [][]gloc, area uintptr) {
	a = goAssign(args, &area)
	area = alignUp(area, 8)
	r = goAssign(results, &area)
	area = alignUp(area, 8)
	for i, v := range args {
		if len(a[i]) > 0 && a[i][0].kind != gStack {
			area = alignUp(area, v.align) + v.size
		}
	}
	return a, r, alignUp(area, 8)
}
