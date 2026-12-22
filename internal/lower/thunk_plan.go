package lower

import (
	"fmt"
	"strings"
)

// A Go -> C thunk for a signature with a struct in it. Go and C place a
// struct differently (Go per field, or on the stack; C packed in one or two
// registers, copied to the stack, or through a pointer), so the thunk takes
// it apart by the C type: the goc.abi descriptor clang writes
// (clang/sema/SemaGocColors.cpp). Signatures of scalars only have no
// descriptor and keep the plain register shuffle of goabi_layout.go.
//
// The frame, below the saved frame record:
//
//	[0, C stack arguments)   what C reads as its stack arguments
//	[..., Frame)             struct pieces, struct copies, the result buffer
type structThunk struct {
	Go    goSide
	C     *cSide
	Args  []xType
	Ret   xType
	Frame int

	Tmp    []int   // per parameter: its scratch offset, -1 if none
	Buf    int     // result buffer (sret into Go registers) or staged pieces; -1
	Units  []xUnit // a struct result in C registers
	Slots  []int   // frame offsets that hold a pointer during the call
	GoPtrs []int   // offsets in the Go argument area that do
}

const (
	// A thunk has no stack check: its frame comes out of the 800 bytes the
	// linker allows a chain of nosplit frames.
	maxThunkFrame = 512
	maxGoArea     = 32 << 10
)

// planStructThunk plans the thunk of d. It returns nil and no reason when
// the IR alone is enough (no descriptor) or all there is: a union or a
// bit-field has no layout Go could name, and is passed as the integers
// clang made of it.
func planStructThunk(a abiSet, d llFunc, desc string) (*structThunk, string) {
	if desc == "" {
		return nil, ""
	}
	for _, e := range strings.Split(desc, "|") {
		if e == "?" {
			return nil, ""
		}
	}
	ret, params, err := parseDesc(desc)
	if err != nil {
		return nil, err.Error()
	}
	irParams := make([]string, len(d.Params))
	for i, ty := range d.Params {
		irParams[i] = ty
		if body, ok := a.types[ty]; ok {
			irParams[i] = body
		}
	}
	sret := len(d.Params) > 0 && has(d.ParamABI[0], "sret")
	t := &structThunk{Go: goSideOf(a, params, ret), Args: params, Ret: ret, Buf: -1}
	if t.C, err = cSideOf(a, d, irParams, params, ret, sret, false); err != nil {
		return nil, err.Error()
	}
	if ret.Agg && !sret {
		if t.Units, _, err = retUnits(a, d.Ret, ret); err != nil {
			return nil, err.Error()
		}
	}
	t.Frame = alignUp(t.C.Stack, 8)
	scratch := func(size int) int {
		o := t.Frame
		t.Frame += alignUp(size, 8)
		return o
	}
	pointers := func(ty xType, base int, out *[]int) {
		for _, f := range ty.Fields {
			if f.LL == "ptr" {
				*out = append(*out, base+f.Off)
			}
		}
	}
	for i, ty := range params {
		c, inReg := t.C.Args[i], t.Go.Args[i][0].inReg()
		if !inReg {
			for j, f := range ty.Fields {
				if f.LL == "ptr" {
					t.GoPtrs = append(t.GoPtrs, t.Go.Args[i][j].Stack)
				}
			}
		}
		tmp := -1
		switch c.Kind {
		case cScalar:
			if c.Loc.Reg == "" {
				pointers(ty, c.Loc.Off, &t.Slots)
			}
		case cStack:
			pointers(ty, c.Loc.Off, &t.Slots)
		case cPtr:
			if c.Loc.Reg == "" {
				t.Slots = append(t.Slots, c.Loc.Off)
			}
			if inReg {
				tmp = scratch(ty.Size)
				pointers(ty, tmp, &t.Slots)
			}
		case cRegs:
			// From Go's stack the pieces are loaded as they are, unless
			// they have padding (see before).
			if inReg && !unitsAreFields(c.Units, ty) || padded(ty, c.Size) {
				tmp = scratch(c.Size)
			}
		}
		t.Tmp = append(t.Tmp, tmp)
	}
	if ret.Agg {
		switch {
		case !t.Go.Res[0][0].inReg():
			// C writes the result where Go reads it. The pointers in it are
			// live from the start for the garbage collector and for a stack
			// copy, hence zeroed first.
			if sret {
				pointers(ret, t.Go.ResOff, &t.GoPtrs)
			}
		case sret:
			t.Buf = scratch(ret.Size)
			pointers(ret, t.Buf, &t.Slots)
		case !unitsAreFields(t.Units, ret):
			t.Buf = scratch(8 * len(t.Units))
		}
	}
	t.Frame = alignUp(t.Frame, 16)
	if t.Frame > maxThunkFrame {
		return nil, fmt.Sprintf("the structs it takes or returns need %d bytes of stack in the thunk (at most %d); pass a pointer instead", t.Frame, maxThunkFrame)
	}
	if t.Go.Area > maxGoArea {
		return nil, fmt.Sprintf("its Go arguments and results take %d bytes of stack (at most %d); pass a pointer instead", t.Go.Area, maxGoArea)
	}
	return t, ""
}

// abi is the thunk's Go side for goabi.json, one entry per field.
func (t *structThunk) abi() abiSides {
	at := func(g xGo) loc {
		if g.inReg() {
			return regLoc(g.Reg)
		}
		return stkLoc(g.Stack)
	}
	side := abiSide{Params: []abiParam{}, Results: []resJSON{}, StackArgsSize: t.Go.ResOff}
	for i, ty := range t.Args {
		for j, f := range ty.Fields {
			side.Params = append(side.Params, abiParam{Type: f.LL, Location: at(t.Go.Args[i][j])})
		}
	}
	for j, f := range t.Ret.Fields {
		side.Results = append(side.Results, resJSON{Type: f.LL, Location: at(t.Go.Res[0][j])})
	}
	return abiSides{Go: side, SysV: abiSide{Params: []abiParam{}, Results: []resJSON{}, StackArgsSize: t.C.Stack}}
}

// signature is the C function as Go could declare it. An array shows as its
// elements.
func (t *structThunk) signature(name string) string {
	spell := func(ty xType) string {
		if !ty.Agg {
			return goType(ty.Fields[0].LL, nil, false)
		}
		if len(ty.Fields) > 16 {
			return fmt.Sprintf("struct { %d bytes }", ty.Size)
		}
		var fs []string
		for i, f := range ty.Fields {
			fs = append(fs, fmt.Sprintf("F%d %s", i, goType(f.LL, nil, true)))
		}
		return "struct { " + strings.Join(fs, "; ") + " }"
	}
	var ps []string
	for _, ty := range t.Args {
		ps = append(ps, spell(ty))
	}
	sig := fmt.Sprintf("func %s(%s)", name, strings.Join(ps, ", "))
	if !t.Ret.Void {
		sig += " " + spell(t.Ret)
	}
	return sig
}

// thunkASM spells a thunk's memory operands.
type thunkASM struct {
	xISA
	out []string
}

// mem is the operand for size bytes at off from base, which is the frame
// ("sp") or the Go argument area ("go"). An arm64 offset that does not fit
// goes through x17.
func (e *thunkASM) mem(base string, off, size int) string {
	if !e.a64 {
		if base == "go" {
			return fmt.Sprintf("%d(%%rbp)", 16+off)
		}
		return fmt.Sprintf("%d(%%rsp)", off)
	}
	reg, orig := "sp", off
	if base == "go" {
		reg, off = "x29", 32+off
	} else {
		off += a64LRArea
	}
	if off%size != 0 {
		// Go aligns a struct on the stack to its fields; the pieces C takes
		// it in are 8 bytes each.
		e.addr(base, orig, "x17")
		return arm64Mem("x17", 0)
	}
	if off > 4095*size {
		e.out = append(e.out, fmt.Sprintf("\tadd\tx17, %s, #%d, lsl #12", reg, off>>12))
		reg, off = "x17", off&4095
	}
	return arm64Mem(reg, off)
}

func (e *thunkASM) load(ll, base string, off int, reg string) {
	info, _ := unitInfo(ll)
	m := e.mem(base, off, info.size)
	e.out = append(e.out, e.xISA.load(ll, m, reg))
}

func (e *thunkASM) store(ll, reg, base string, off int) {
	info, _ := unitInfo(ll)
	m := e.mem(base, off, info.size)
	e.out = append(e.out, e.xISA.store(ll, reg, m))
}

func (e *thunkASM) zero(base string, off int) {
	m := e.mem(base, off, 8)
	if e.a64 {
		e.out = append(e.out, "\tstr\txzr, "+m)
		return
	}
	e.out = append(e.out, "\tmovq\t$0, "+m)
}

// addr puts the address of off from base in reg.
func (e *thunkASM) addr(base string, off int, reg string) {
	if !e.a64 {
		e.out = append(e.out, fmt.Sprintf("\tleaq\t%s, %%%s", e.mem(base, off, 1), reg))
		return
	}
	from := "sp"
	if base == "go" {
		from, off = "x29", 32+off
	} else {
		off += a64LRArea
	}
	if off > 4095 {
		e.out = append(e.out, fmt.Sprintf("\tadd\t%s, %s, #%d, lsl #12", reg, from, off>>12))
		from, off = reg, off&4095
	}
	e.out = append(e.out, fmt.Sprintf("\tadd\t%s, %s, #%d", reg, from, off))
}

// moves shuffles registers: scalars and struct pieces that are one field.
type regMoves struct {
	gi [][2]string
	gx []xmmMove
	ai []a64gpr
	af []a64fpr
}

func (e *thunkASM) move(m *regMoves, ll, src, dst string) {
	info, _ := scalar(ll)
	switch {
	case e.a64 && info.bank == "float":
		m.af = append(m.af, a64fpr{src, dst, ll})
	case e.a64:
		m.ai = append(m.ai, a64gpr{src, dst, 8})
	case info.bank == "float":
		m.gx = append(m.gx, xmmMove{src, dst, ll})
	default:
		m.gi = append(m.gi, [2]string{src, dst})
	}
}

func (e *thunkASM) flush(m regMoves) {
	if e.a64 {
		e.out = append(append(e.out, parallelArm64GPR(m.ai)...), parallelArm64FPR(m.af)...)
		return
	}
	e.out = append(append(e.out, parallelGPR(m.gi)...), parallelXMM(m.gx)...)
}

// before moves the Go arguments to C: everything after the frame is set up
// and before the call.
func (t *structThunk) before(a64 bool) []string {
	e := &thunkASM{xISA: xISA{a64: a64}}
	// What goes to memory first, while the Go registers still hold their
	// arguments.
	for i, ty := range t.Args {
		c, g := t.C.Args[i], t.Go.Args[i]
		base := t.Tmp[i]
		if c.Kind == cRegs && base >= 0 && padded(ty, c.Size) {
			// What the padding holds may be half of an old stack address.
			// With a small field below it the word could look like one, and
			// C's prologue would correct it when it moves the stack
			// (GocAArch64StackCheck, rebaseSaved).
			for o := 0; o < c.Size; o += 8 {
				e.zero("sp", base+o)
			}
		}
		if c.Kind == cStack || c.Kind == cScalar && c.Loc.Reg == "" {
			base = c.Loc.Off
		}
		if g[0].inReg() {
			if base >= 0 {
				for j, f := range ty.Fields {
					r := g[j].Reg
					if c.Kind == cScalar && e.needsExt(f.LL) {
						e.out = append(e.out, x86Extend(f.LL, c.Ext, "%"+gprView(r, sizeOf(f.LL)), "r12"))
						e.store("i64", "r12", "sp", base)
						continue
					}
					e.store(f.LL, r, "sp", base+f.Off)
				}
			}
			continue
		}
		switch {
		case c.Kind == cScalar && c.Loc.Reg == "":
			ll := ty.Fields[0].LL
			tmp := e.tmp(ll)
			if e.needsExt(ll) {
				e.out = append(e.out, x86Extend(ll, c.Ext, e.mem("go", g[0].Stack, 1), tmp))
				e.store("i64", tmp, "sp", base)
				break
			}
			e.load(ll, "go", g[0].Stack, tmp)
			e.store(ll, tmp, "sp", base)
		case c.Kind == cRegs && base >= 0:
			for j, f := range ty.Fields {
				tmp := e.tmp(f.LL)
				e.load(f.LL, "go", g[j].Stack, tmp)
				e.store(f.LL, tmp, "sp", base+f.Off)
			}
		case c.Kind == cStack:
			// The same layout on both sides, and both rounded up to words.
			from := g[0].Stack - ty.Fields[0].Off
			for o := 0; o < ty.Size; o += 8 {
				tmp := e.tmp("i64")
				e.load("i64", "go", from+o, tmp)
				e.store("i64", tmp, "sp", base+o)
			}
		}
	}
	for i := range t.Args {
		if c := t.C.Args[i]; c.Kind == cPtr && c.Loc.Reg == "" {
			b, o := t.copyOf(i)
			e.addr(b, o, "x16")
			e.store("ptr", "x16", "sp", c.Loc.Off)
		}
	}
	if t.C.Sret != "" {
		b, o := t.result()
		for _, f := range t.Ret.Fields {
			if f.LL == "ptr" {
				e.zero(b, o+f.Off)
			}
		}
	}
	// Then register to register.
	var m regMoves
	for i, ty := range t.Args {
		c, g := t.C.Args[i], t.Go.Args[i]
		if !g[0].inReg() || t.Tmp[i] >= 0 {
			continue
		}
		switch {
		case c.Kind == cScalar && c.Loc.Reg != "":
			e.move(&m, ty.Fields[0].LL, g[0].Reg, c.Loc.Reg)
		case c.Kind == cRegs:
			for j, u := range c.Units {
				e.move(&m, ty.Fields[j].LL, g[j].Reg, u.Reg)
			}
		}
	}
	e.flush(m)
	// Then memory to register.
	for i, ty := range t.Args {
		c, g := t.C.Args[i], t.Go.Args[i]
		switch {
		case c.Kind == cScalar && c.Loc.Reg != "":
			ll := ty.Fields[0].LL
			if !g[0].inReg() {
				e.load(ll, "go", g[0].Stack, c.Loc.Reg)
			}
			if e.needsExt(ll) && c.Ext != "" {
				e.out = append(e.out, x86Extend(ll, c.Ext, "%"+gprView(c.Loc.Reg, sizeOf(ll)), c.Loc.Reg))
			}
		case c.Kind == cPtr && c.Loc.Reg != "":
			b, o := t.copyOf(i)
			e.addr(b, o, c.Loc.Reg)
		case c.Kind == cRegs && t.Tmp[i] >= 0:
			for _, u := range c.Units {
				e.load(u.LL, "sp", t.Tmp[i]+u.Off, u.Reg)
			}
		case c.Kind == cRegs && !g[0].inReg():
			for _, u := range c.Units {
				e.load(u.LL, "go", g[0].Stack-ty.Fields[0].Off+u.Off, u.Reg)
			}
		}
	}
	if t.C.Sret != "" {
		b, o := t.result()
		e.addr(b, o, t.C.Sret)
	}
	return e.out
}

// copyOf is the copy of struct parameter i that C gets a pointer to: Go's
// own argument when that is on the stack (the callee owns it in both ABIs).
func (t *structThunk) copyOf(i int) (string, int) {
	if t.Tmp[i] >= 0 {
		return "sp", t.Tmp[i]
	}
	return "go", t.Go.Args[i][0].Stack - t.Args[i].Fields[0].Off
}

// result is the buffer C writes an sret result to.
func (t *structThunk) result() (string, int) {
	if t.Buf >= 0 {
		return "sp", t.Buf
	}
	return "go", t.Go.ResOff
}

// after moves the C result to Go.
func (t *structThunk) after(a64 bool) []string {
	e := &thunkASM{xISA: xISA{a64: a64}}
	if t.Ret.Void {
		return nil
	}
	g := t.Go.Res[0]
	var m regMoves
	switch {
	case !t.Ret.Agg: // the first register of its class on both sides
	case !g[0].inReg() && t.C.Sret != "": // already in place
	case !g[0].inReg():
		for _, u := range t.Units {
			e.store(u.LL, u.Reg, "go", t.Go.ResOff+u.Off)
		}
	case t.Buf < 0:
		for j, u := range t.Units {
			e.move(&m, t.Ret.Fields[j].LL, u.Reg, g[j].Reg)
		}
		e.flush(m)
	default:
		for _, u := range t.Units {
			e.store(u.LL, u.Reg, "sp", t.Buf+u.Off)
		}
		for j, f := range t.Ret.Fields {
			e.load(f.LL, "sp", t.Buf+f.Off, g[j].Reg)
		}
	}
	return e.out
}

// padded: the fields leave some of size bytes unset.
func padded(t xType, size int) bool {
	for _, f := range t.Fields {
		size -= sizeOf(f.LL)
	}
	return size > 0
}

func sizeOf(ll string) int {
	info, _ := scalar(ll)
	return info.size
}

// needsExt: Go leaves the upper bits of a small integer undefined; an
// x86-64 C callee takes them as extended to 32 bits. An AAPCS64 one extends
// them itself.
func (s xISA) needsExt(ll string) bool {
	info, _ := scalar(ll)
	return !s.a64 && info.bank == "int" && info.size < 4
}

// x86Extend widens a small integer operand into reg.
func x86Extend(ll, ext, src, reg string) string {
	op := map[int]string{1: "movzbl", 2: "movzwl"}
	if ext == "signext" {
		op = map[int]string{1: "movsbl", 2: "movswl"}
	}
	return fmt.Sprintf("\t%s\t%s, %%%s", op[sizeOf(ll)], src, gprView(reg, 4))
}
