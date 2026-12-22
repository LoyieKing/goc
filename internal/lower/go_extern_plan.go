package lower

import (
	"fmt"
	"regexp"
	"strconv"
	"strings"
)

// A __go_extern stub moves each Go-facing scalar ("field") from where the
// C caller left it to where Go ABIInternal wants it. Go assigns registers
// per argument from the Go type, all of an argument or none of it; the C
// side is whatever clang's lowering of the declaration made of it. The C
// type comes from the descriptor goc's clang appends to the annotation
// (clang/sema/SemaGocColors.cpp), the C calling convention from the IR.

// xField is one scalar of a value: its LLVM scalar type and byte offset.
type xField struct {
	LL  string
	Off int
}

// xType is the C type of one argument or result.
type xType struct {
	Void      bool
	Agg       bool // a struct; otherwise Fields is one scalar at 0
	Size      int
	Align     int
	StackOnly bool // holds an array of 2+ elements: never in Go registers
	Fields    []xField
}

var xKindLL = map[string]string{
	"p": "ptr", "i1": "i1", "i8": "i8", "i16": "i16", "i32": "i32", "i64": "i64",
	"f32": "float", "f64": "double",
}

func scalarXType(ll string) xType {
	info, _ := scalar(ll)
	return xType{Size: info.size, Align: info.align, Fields: []xField{{LL: ll}}}
}

var xAggRE = regexp.MustCompile(`^\{([0-9]+),([0-9]+)(,!)?:(.+)\}$`)

// parseXType reads one descriptor entry (v, p, i32, {24,8:p@0,i64@8,...}).
func parseXType(s string) (xType, string) {
	if s == "v" {
		return xType{Void: true}, ""
	}
	if ll, ok := xKindLL[s]; ok {
		return scalarXType(ll), ""
	}
	m := xAggRE.FindStringSubmatch(s)
	if m == nil {
		return xType{}, "has no Go counterpart (a union, bit-field, long double, vector or incomplete type)"
	}
	t := xType{Agg: true, Size: atoi(m[1]), Align: atoi(m[2]), StackOnly: m[3] != ""}
	for _, f := range strings.Split(m[4], ",") {
		k, off, ok := strings.Cut(f, "@")
		ll, known := xKindLL[k]
		o, err := strconv.Atoi(off)
		if !ok || !known || err != nil {
			return xType{}, "has a malformed layout descriptor " + s
		}
		info, _ := scalar(ll)
		if o%info.align != 0 {
			return xType{}, "has a misaligned field (a packed struct has no Go counterpart)"
		}
		t.Fields = append(t.Fields, xField{LL: ll, Off: o})
	}
	return t, ""
}

// xTypeFromIR is the C type when the annotation has no descriptor (IR from
// another clang): only what the IR type itself shows.
func xTypeFromIR(ty string) (xType, string) {
	if ty == "void" {
		return xType{Void: true}, ""
	}
	if _, ok := scalar(ty); ok {
		return scalarXType(ty), ""
	}
	if canon, why := a64ArrayAggregate(ty); why == "" {
		ty = canon
	}
	agg, why := aggregateLayout(ty, "value", false)
	if agg == nil {
		if why == "" {
			why = "type " + ty + " is outside the supported subset"
		}
		return xType{}, why
	}
	t := xType{Agg: true, Size: agg.Size, Align: agg.Alignment}
	for _, f := range agg.Fields {
		t.Fields = append(t.Fields, xField{LL: f.Type, Off: f.Offset})
	}
	return t, ""
}

func (t xType) banks() (ints, floats int) {
	for _, f := range t.Fields {
		if info, _ := scalar(f.LL); info.bank == "float" {
			floats++
		} else {
			ints++
		}
	}
	return
}

// xGo is the Go-side home of one field: a register, or an offset in the
// Go argument area (stack arguments, then stack results).
type xGo struct {
	Reg   string
	Stack int
}

func (g xGo) inReg() bool { return g.Reg != "" }

// goAssignX assigns Go ABIInternal locations to values in order: each value
// wholly in registers if all of its fields fit, else on the stack from off
// at its alignment. It returns the locations and the end of the stack part.
func goAssignX(a abiSet, ts []xType, off int) ([][]xGo, int) {
	gi, fi := 0, 0
	out := make([][]xGo, len(ts))
	for i, t := range ts {
		ni, nf := t.banks()
		if !t.StackOnly && gi+ni <= len(a.goInt) && fi+nf <= len(a.goFloat) {
			for _, f := range t.Fields {
				if info, _ := scalar(f.LL); info.bank == "float" {
					out[i] = append(out[i], xGo{Reg: a.goFloat[fi]})
					fi++
				} else {
					out[i] = append(out[i], xGo{Reg: a.goInt[gi]})
					gi++
				}
			}
			continue
		}
		off = alignUp(off, t.Align)
		for _, f := range t.Fields {
			out[i] = append(out[i], xGo{Stack: off + f.Off})
		}
		off += t.Size
	}
	return out, off
}

// xMem is a memory operand on the C side of a stub.
type xMem struct {
	Kind string // "scratch" (stub frame), "caller" (C stack arguments), "ind" (through a pointer)
	Off  int
	Ptr  *xSrc // ind: where the pointer is (a scratch or caller slot)
}

// xSrc is where a C value is: a register, a caller stack slot, or memory.
type xSrc struct {
	Reg string
	Mem *xMem
}

// xArg moves one field.
type xArg struct {
	LL  string
	Src xSrc
	Go  xGo
}

// xPre stores one incoming C register into the scratch area before any
// argument moves (struct pieces, the indirect and sret pointers).
type xPre struct {
	LL      string
	Reg     string
	Scratch int
}

// xRet moves one result field from Go to C.
type xRet struct {
	LL  string
	Go  xGo
	C   string // C result register (direct), else "" (stored at Off)
	Off int    // offset in the staging area or the sret buffer
}

type xUnit struct {
	LL  string
	Reg string
	Off int
}

type xPlan struct {
	Args     []xArg
	Pre      []xPre
	Rets     []xRet
	RetMode  string // void, direct, staged, sret
	RetUnits []xUnit
	RetExt   string // signext / zeroext of a small scalar result
	RetLL    string
	Stage    int // scratch offset of the result staging area
	Sret     int // scratch offset of the saved sret pointer, -1 if none
	Scratch  int // bytes of scratch
	Area     int // Go argument area: stack args, stack results, spills
	Spills   []argSpill
	Ctx      xSrc // funcval stubs: where the C caller passed the Go func value
}

// unitInfo is scalar() plus the other register-sized pieces of a coerced
// struct: <2 x float>, the x86-64 SSE eightbyte of two floats, and the i24,
// i40, ... of a struct of 3, 5, ... bytes (a whole register).
func unitInfo(ll string) (scalarInfo, bool) {
	if ll == "<2 x float>" {
		return scalarInfo{"float", 8, 8}, true
	}
	if m := intTypeRE.FindStringSubmatch(ll); m != nil && atoi(m[1]) < 64 && !intWidths[atoi(m[1])] {
		return scalarInfo{"int", 8, 8}, true
	}
	return scalar(ll)
}

// irUnits splits one IR argument or result type into register-sized units
// and the spacing between them in memory.
func irUnits(a abiSet, ty string) ([]string, int, string) {
	if body, ok := a.types[ty]; ok {
		ty = body
	}
	if info, ok := unitInfo(ty); ok {
		return []string{ty}, info.size, ""
	}
	if m := regexp.MustCompile(`^\[([0-9]+) x (i[0-9]+|ptr|float|double)\]$`).FindStringSubmatch(ty); m != nil {
		n := atoi(m[1])
		info, _ := scalar(m[2])
		units := make([]string, n)
		for i := range units {
			units[i] = m[2]
		}
		return units, info.size, ""
	}
	if strings.HasPrefix(ty, "{") && strings.HasSuffix(ty, "}") {
		parts := splitTopLevel(strings.TrimSpace(ty[1 : len(ty)-1]))
		spacing := 0
		for _, p := range parts {
			info, ok := unitInfo(p)
			if !ok {
				return nil, 0, "IR type " + ty + " is unsupported"
			}
			if spacing == 0 {
				spacing = info.size
			}
			if info.size != spacing {
				spacing = 8
			}
		}
		return parts, spacing, ""
	}
	return nil, 0, "IR type " + ty + " is unsupported"
}

func sameShape(unit, field string) bool {
	u, ok1 := unitInfo(unit)
	f, ok2 := scalar(field)
	return ok1 && ok2 && u.bank == f.bank && u.size == f.size
}

func has(ss []string, s string) bool {
	for _, x := range ss {
		if x == s {
			return true
		}
	}
	return false
}

// planExtern plans the stub of one __go_extern declaration. desc is the
// descriptor part of the annotation ("|ret|p0|..."), empty without one.
func planExtern(a abiSet, d llFunc, desc string, funcval bool) (*xPlan, error) {
	if d.Varargs {
		return nil, fmt.Errorf("variadic functions are unsupported")
	}
	if d.NonC {
		return nil, fmt.Errorf("non-C LLVM calling conventions are unsupported")
	}
	irParams := make([]string, len(d.Params))
	for i, ty := range d.Params {
		irParams[i] = ty
		if body, ok := a.types[ty]; ok {
			irParams[i] = body
		}
	}
	irRet := d.Ret
	if body, ok := a.types[irRet]; ok {
		irRet = body
	}
	sretIR := len(d.Params) > 0 && has(d.ParamABI[0], "sret")

	// The C types: from the descriptor, else from the IR.
	var ret xType
	var params []xType
	if desc != "" {
		var err error
		if ret, params, err = parseDesc(desc); err != nil {
			return nil, err
		}
	} else {
		for i, ty := range irParams {
			if len(d.ParamABI[i]) > 0 {
				return nil, fmt.Errorf("parameter %d is passed in memory (%s); its C type needs goc's clang", i+1, strings.Join(d.ParamABI[i], " "))
			}
			t, why := xTypeFromIR(ty)
			if why != "" {
				return nil, fmt.Errorf("parameter %d: %s", i+1, why)
			}
			params = append(params, t)
		}
		var why string
		if ret, why = xTypeFromIR(irRet); why != "" {
			return nil, fmt.Errorf("the result: %s", why)
		}
	}

	// A funcval stub's first C parameter is the Go func value: it goes to
	// the closure context register, not to a Go argument.
	if funcval {
		if len(params) == 0 || params[0].Agg || params[0].Fields[0].LL != "ptr" {
			return nil, fmt.Errorf("a Go func value call needs the func value (a pointer) first")
		}
		params = params[1:]
	}

	p := &xPlan{Sret: -1}
	scratch := func(size int) int {
		o := alignUp(p.Scratch, 8)
		p.Scratch = o + alignUp(size, 8)
		return o
	}

	g := goSideOf(a, params, ret)
	goArgs, goRes := g.Args, g.Res
	p.Spills, p.Area = g.Spills, g.Area

	c, err := cSideOf(a, d, irParams, params, ret, sretIR, funcval)
	if err != nil {
		return nil, err
	}
	if sretIR {
		p.Sret = scratch(8)
		p.Pre = append(p.Pre, xPre{LL: "ptr", Reg: c.Sret, Scratch: p.Sret})
	}
	caller := func(off int) xSrc { return xSrc{Mem: &xMem{Kind: "caller", Off: off}} }
	at := func(l cLoc) xSrc {
		if l.Reg != "" {
			return xSrc{Reg: l.Reg}
		}
		return caller(l.Off)
	}
	p.Ctx = at(c.Ctx)
	for i, t := range params {
		addFields := func(m func(f xField) xSrc) {
			for j, f := range t.Fields {
				p.Args = append(p.Args, xArg{LL: f.LL, Src: m(f), Go: goArgs[i][j]})
			}
		}
		switch ca := c.Args[i]; ca.Kind {
		case cScalar:
			addFields(func(xField) xSrc { return at(ca.Loc) })
		case cStack:
			addFields(func(f xField) xSrc { return caller(ca.Loc.Off + f.Off) })
		case cPtr:
			ptr := at(ca.Loc)
			if ptr.Reg != "" {
				o := scratch(8)
				p.Pre = append(p.Pre, xPre{LL: "ptr", Reg: ptr.Reg, Scratch: o})
				ptr = xSrc{Mem: &xMem{Kind: "scratch", Off: o}}
			}
			addFields(func(f xField) xSrc { return xSrc{Mem: &xMem{Kind: "ind", Off: f.Off, Ptr: &ptr}} })
		case cRegs:
			if unitsAreFields(ca.Units, t) {
				for j, f := range t.Fields {
					p.Args = append(p.Args, xArg{LL: f.LL, Src: xSrc{Reg: ca.Units[j].Reg}, Go: goArgs[i][j]})
				}
				continue
			}
			base := scratch(ca.Size)
			for _, u := range ca.Units {
				p.Pre = append(p.Pre, xPre{LL: u.LL, Reg: u.Reg, Scratch: base + u.Off})
			}
			addFields(func(f xField) xSrc { return xSrc{Mem: &xMem{Kind: "scratch", Off: base + f.Off}} })
		}
	}

	// Results.
	switch {
	case ret.Void:
		p.RetMode = "void"
		if irRet != "void" {
			return nil, fmt.Errorf("the IR result %s does not match the void C result", irRet)
		}
	case sretIR:
		p.RetMode = "sret"
		for j, f := range ret.Fields {
			p.Rets = append(p.Rets, xRet{LL: f.LL, Go: goRes[0][j], Off: f.Off})
		}
	case !ret.Agg:
		if !sameShape(irRet, ret.Fields[0].LL) {
			return nil, fmt.Errorf("the IR result %s does not match the C result", irRet)
		}
		info, _ := scalar(irRet)
		creg := a.sysvIntResult[0]
		if info.bank == "float" {
			creg = a.sysvFloatResult[0]
		}
		p.RetMode = "direct"
		p.RetLL = irRet
		p.Rets = []xRet{{LL: irRet, Go: goRes[0][0], C: creg}}
		if info.size < 4 {
			for _, at := range d.RetAttrs {
				p.RetExt = at
			}
		}
	default:
		units, size, err := retUnits(a, irRet, ret)
		if err != nil {
			return nil, err
		}
		p.RetUnits = units
		direct := unitsAreFields(units, ret) && goRes[0][0].inReg()
		if direct {
			p.RetMode = "direct"
			for k, f := range ret.Fields {
				p.Rets = append(p.Rets, xRet{LL: f.LL, Go: goRes[0][k], C: p.RetUnits[k].Reg})
			}
			p.RetUnits = nil
			break
		}
		p.RetMode = "staged"
		p.Stage = scratch(max(ret.Size, size))
		for j, f := range ret.Fields {
			p.Rets = append(p.Rets, xRet{LL: f.LL, Go: goRes[0][j], Off: f.Off})
		}
	}
	return p, nil
}
