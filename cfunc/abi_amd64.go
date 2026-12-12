//go:build linux

package cfunc

// Go ABIInternal on amd64: RAX, RBX, RCX, RDI, RSI, R8-R11; X0-X14.
const (
	goIntRegs   = 9
	goFloatRegs = 15
	cIntRegs    = 6 // rdi, rsi, rdx, rcx, r8, r9
	cFloatRegs  = 8 // xmm0-7
)

// eightbytes classifies a value of at most 16 bytes the SysV way: each
// eightbyte is SSE if it holds only floats, else INTEGER.
func eightbytes(l *layout) []bool {
	sse := make([]bool, (l.size+7)/8)
	for e := range sse {
		any, all := false, true
		for _, f := range l.leaves {
			if f.off/8 == uintptr(e) {
				any = true
				all = all && f.float
			}
		}
		sse[e] = any && all
	}
	return sse
}

// classifyC lays out a call the System V AMD64 way.
func classifyC(params []*layout, res *layout) *cPlan {
	p := &cPlan{args: make([][]cloc, len(params))}
	ni, nf := 0, 0
	var stack uintptr
	if res != nil {
		if res.size > 16 {
			// MEMORY: the caller passes the buffer in rdi and expects it
			// back in rax.
			p.sret = true
			ni = 1
			for _, f := range res.leaves {
				p.ret = append(p.ret, cloc{kind: cMem, off: f.off})
			}
		} else {
			regs := regsFor(eightbytes(res), new(int), new(int))
			for _, f := range res.leaves {
				r := regs[f.off/8]
				r.shift = uint8(f.off % 8)
				p.ret = append(p.ret, r)
			}
		}
	}
	for i, l := range params {
		switch {
		case l.vaList:
			p.vaInt, p.vaFloat, p.vaStack = ni, nf, stack
		case !l.agg && l.leaves[0].float && nf < cFloatRegs:
			p.args[i] = []cloc{{kind: cFloat, reg: uint8(nf)}}
			nf++
		case !l.agg && !l.leaves[0].float && ni < cIntRegs:
			p.args[i] = []cloc{{kind: cInt, reg: uint8(ni)}}
			ni++
		case !l.agg || l.size > 16:
			p.args[i] = cStackSlot(&stack, l)
		default:
			classes := eightbytes(l)
			ki, kf := 0, 0
			for _, s := range classes {
				if s {
					kf++
				} else {
					ki++
				}
			}
			if ni+ki > cIntRegs || nf+kf > cFloatRegs {
				// Not enough registers for all of it: all of it goes
				// on the stack, and the registers stay free.
				p.args[i] = cStackSlot(&stack, l)
				continue
			}
			regs := regsFor(classes, &ni, &nf)
			for _, f := range l.leaves {
				r := regs[f.off/8]
				r.shift = uint8(f.off % 8)
				p.args[i] = append(p.args[i], r)
			}
		}
	}
	return p
}

// regsFor gives each eightbyte the next integer or SSE register.
func regsFor(sse []bool, ni, nf *int) []cloc {
	regs := make([]cloc, len(sse))
	for e, s := range sse {
		if s {
			regs[e] = cloc{kind: cFloat, reg: uint8(*nf)}
			*nf++
		} else {
			regs[e] = cloc{kind: cInt, reg: uint8(*ni)}
			*ni++
		}
	}
	return regs
}
