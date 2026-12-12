//go:build linux || darwin

package cfunc

// Go ABIInternal on arm64: R0-R15; F0-F15.
const (
	goIntRegs   = 16
	goFloatRegs = 16
	cIntRegs    = 8 // x0-x7
	cFloatRegs  = 8 // v0-v7
)

// hfa reports whether l is a homogeneous floating-point aggregate: a struct
// of one to four floats of the same type. Each member takes its own
// register.
func hfa(l *layout) bool {
	if !l.agg || len(l.leaves) == 0 || len(l.leaves) > 4 {
		return false
	}
	for _, f := range l.leaves {
		if !f.float || f.size != l.leaves[0].size {
			return false
		}
	}
	return l.size == uintptr(len(l.leaves))*l.leaves[0].size
}

// classifyC lays out a call the AAPCS64 way (goc's C on darwin/arm64 too:
// it is compiled for the linux triple, so stack arguments take 8-byte
// slots there as well).
func classifyC(params []*layout, res *layout) *cPlan {
	p := &cPlan{args: make([][]cloc, len(params))}
	ngrn, nsrn := 0, 0
	var stack uintptr
	if res != nil {
		switch {
		case hfa(res):
			for i := range res.leaves {
				p.ret = append(p.ret, cloc{kind: cFloat, reg: uint8(i)})
			}
		case !res.agg && res.leaves[0].float:
			p.ret = []cloc{{kind: cFloat}}
		case res.size <= 16:
			for _, f := range res.leaves {
				p.ret = append(p.ret, cloc{kind: cInt, reg: uint8(f.off / 8), shift: uint8(f.off % 8)})
			}
		default: // the caller's buffer, in x8
			p.sret = true
			for _, f := range res.leaves {
				p.ret = append(p.ret, cloc{kind: cMem, off: f.off})
			}
		}
	}
	for i, l := range params {
		switch {
		case l.vaList:
			p.vaInt, p.vaFloat, p.vaStack = ngrn, nsrn, stack
		case !l.agg && l.leaves[0].float:
			if nsrn < cFloatRegs {
				p.args[i] = []cloc{{kind: cFloat, reg: uint8(nsrn)}}
				nsrn++
			} else {
				p.args[i] = cStackSlot(&stack, l)
			}
		case !l.agg:
			if ngrn < cIntRegs {
				p.args[i] = []cloc{{kind: cInt, reg: uint8(ngrn)}}
				ngrn++
			} else {
				p.args[i] = cStackSlot(&stack, l)
			}
		case hfa(l):
			if nsrn+len(l.leaves) <= cFloatRegs {
				for range l.leaves {
					p.args[i] = append(p.args[i], cloc{kind: cFloat, reg: uint8(nsrn)})
					nsrn++
				}
			} else {
				nsrn = cFloatRegs
				p.args[i] = cStackSlot(&stack, l)
			}
		case l.size > 16:
			// The caller copies it to memory and passes a pointer.
			if ngrn < cIntRegs {
				for _, f := range l.leaves {
					p.args[i] = append(p.args[i], cloc{kind: cIndInt, reg: uint8(ngrn), off: f.off})
				}
				ngrn++
			} else {
				stack = alignUp(stack, 8)
				for _, f := range l.leaves {
					p.args[i] = append(p.args[i], cloc{kind: cIndStack, ptrOff: stack, off: f.off})
				}
				stack += 8
			}
		default:
			n := int((l.size + 7) / 8)
			if ngrn+n <= cIntRegs {
				for _, f := range l.leaves {
					p.args[i] = append(p.args[i], cloc{kind: cInt, reg: uint8(ngrn) + uint8(f.off/8), shift: uint8(f.off % 8)})
				}
				ngrn += n
			} else {
				ngrn = cIntRegs
				p.args[i] = cStackSlot(&stack, l)
			}
		}
	}
	return p
}
