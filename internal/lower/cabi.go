package lower

import (
	"fmt"
	"strings"
)

// The C calling convention of one function (SysV x86-64 or AAPCS64), read
// from clang's lowering of its signature together with the C types. The
// C -> Go stubs (go_extern_plan.go) and the Go -> C thunks (thunk_plan.go)
// share it.

// cLoc is a C argument register, or an offset in the C stack arguments.
type cLoc struct {
	Reg string
	Off int
}

type cKind int

const (
	cScalar cKind = iota // one scalar at Loc
	cRegs                // a struct in registers, in Units
	cStack               // a struct in the stack arguments from Loc.Off
	cPtr                 // a struct by pointer (AAPCS64 B.4); the pointer is at Loc
)

type cArg struct {
	Kind  cKind
	LL    string // cScalar: its IR type
	Ext   string // cScalar: signext / zeroext, which the caller has to do
	Loc   cLoc
	Units []xUnit
	Size  int // cRegs: bytes the units cover
}

type cSide struct {
	Args  []cArg
	Sret  string // the register of the result buffer's address, or ""
	Ctx   cLoc   // funcval stubs: the Go func value
	Stack int    // bytes of stack arguments
}

// parseDesc reads the layout descriptor of a signature, "|ret|p0|p1...".
func parseDesc(desc string) (ret xType, params []xType, err error) {
	entries := strings.Split(strings.TrimPrefix(desc, "|"), "|")
	ret, why := parseXType(entries[0])
	if why != "" {
		return ret, nil, fmt.Errorf("the result %s", why)
	}
	for i, e := range entries[1:] {
		t, why := parseXType(e)
		if why != "" {
			return ret, nil, fmt.Errorf("parameter %d %s", i+1, why)
		}
		if t.Void {
			return ret, nil, fmt.Errorf("parameter %d is void", i+1)
		}
		params = append(params, t)
	}
	return ret, params, nil
}

// goSide is a signature in Go ABIInternal.
type goSide struct {
	Args   [][]xGo // per parameter, per field
	Res    [][]xGo // at most one result
	ResOff int     // where the stack results start
	Spills []argSpill
	Area   int // stack arguments, stack results, spill space
}

func goSideOf(a abiSet, params []xType, ret xType) goSide {
	// Arguments from offset 0, results after them.
	args, stackEnd := goAssignX(a, params, 0)
	g := goSide{Args: args, ResOff: alignUp(stackEnd, 8), Spills: []argSpill{}}
	end := g.ResOff
	if !ret.Void {
		g.Res, end = goAssignX(a, []xType{ret}, g.ResOff)
	}
	// Spill space: each register argument laid out by its type.
	off := alignUp(end, 8)
	for i, t := range params {
		if !args[i][0].inReg() {
			continue
		}
		off = alignUp(off, t.Align)
		for j, f := range t.Fields {
			info, _ := scalar(f.LL)
			g.Spills = append(g.Spills, argSpill{Reg: args[i][j].Reg, Off: 8 + off + f.Off, Size: info.size, Ptr: f.LL == "ptr"})
		}
		off += t.Size
	}
	g.Area = alignUp(off, 8)
	return g
}

// unitsAreFields: each register holds exactly one field, so nothing has to
// be taken apart.
func unitsAreFields(units []xUnit, t xType) bool {
	if len(units) != len(t.Fields) {
		return false
	}
	for k, u := range units {
		if t.Fields[k].Off != u.Off || !sameShape(u.LL, t.Fields[k].LL) {
			return false
		}
	}
	return true
}

// cSideOf assigns the C locations of params (without the func value of a
// funcval stub). irParams are the IR's parameter types.
func cSideOf(a abiSet, d llFunc, irParams []string, params []xType, ret xType, sret, funcval bool) (*cSide, error) {
	a64 := a.arch == "arm64"
	c := &cSide{}
	nInt, nFloat := 0, 0
	nextReg := func(bank string) string {
		if bank == "float" {
			if nFloat < len(a.sysvFloat) {
				nFloat++
				return a.sysvFloat[nFloat-1]
			}
			return ""
		}
		if nInt < len(a.sysvInt) {
			nInt++
			return a.sysvInt[nInt-1]
		}
		return ""
	}
	stackSlot := func(size, align int) int {
		c.Stack = alignUp(c.Stack, max(8, align))
		o := c.Stack
		c.Stack += alignUp(size, 8)
		return o
	}
	scalarLoc := func(ll string) cLoc {
		info, _ := unitInfo(ll)
		if r := nextReg(info.bank); r != "" {
			return cLoc{Reg: r}
		}
		return cLoc{Off: stackSlot(8, 8)}
	}
	ir := 0
	if sret {
		if !ret.Agg {
			return nil, fmt.Errorf("an sret result needs a struct result type")
		}
		c.Sret = "x8"
		if !a64 {
			c.Sret = nextReg("int")
		}
		ir = 1
	}
	if funcval {
		if ir >= len(irParams) || irParams[ir] != "ptr" || len(d.ParamABI[ir]) > 0 {
			return nil, fmt.Errorf("a Go func value call needs the func value (a pointer) first")
		}
		c.Ctx = scalarLoc("ptr")
		ir++
	}
	for i, t := range params {
		if ir >= len(irParams) {
			return nil, fmt.Errorf("the IR declaration has fewer parameters than the C one (parameter %d)", i+1)
		}
		ty, abi := irParams[ir], d.ParamABI[ir]
		if !t.Agg {
			if !sameShape(ty, t.Fields[0].LL) {
				return nil, fmt.Errorf("parameter %d: IR type %s does not match the C type", i+1, ty)
			}
			c.Args = append(c.Args, cArg{Kind: cScalar, LL: ty, Ext: extOf(d.ParamAttrs[ir]), Loc: scalarLoc(ty)})
			ir++
			continue
		}
		if has(abi, "byval") {
			c.Args = append(c.Args, cArg{Kind: cStack, Loc: cLoc{Off: stackSlot(t.Size, t.Align)}})
			ir++
			continue
		}
		if len(abi) > 0 {
			return nil, fmt.Errorf("parameter %d: IR attributes %s are unsupported", i+1, strings.Join(abi, " "))
		}
		if a64 && ty == "ptr" && t.Size > 16 {
			// AAPCS64 B.4: a large composite is passed as a pointer to a
			// copy the caller made.
			c.Args = append(c.Args, cArg{Kind: cPtr, Loc: scalarLoc("ptr")})
			ir++
			continue
		}
		// Coerced pieces: x86-64 one IR argument per eightbyte, AAPCS64
		// one IR argument ([N x T], {...} or a scalar).
		var units []string
		spacing := 8
		if _, scalarPiece := unitInfo(ty); a64 || !scalarPiece {
			var why string
			if units, spacing, why = irUnits(a, ty); why != "" {
				return nil, fmt.Errorf("parameter %d: %s", i+1, why)
			}
			ir++
		} else {
			n := (t.Size + 7) / 8
			if ir+n > len(irParams) {
				return nil, fmt.Errorf("parameter %d: the IR has fewer pieces than the C struct", i+1)
			}
			for k := 0; k < n; k++ {
				if len(d.ParamABI[ir+k]) > 0 {
					return nil, fmt.Errorf("parameter %d: IR attributes %s are unsupported", i+1, strings.Join(d.ParamABI[ir+k], " "))
				}
				units = append(units, irParams[ir+k])
			}
			ir += n
		}
		for _, u := range units {
			if _, ok := unitInfo(u); !ok {
				return nil, fmt.Errorf("parameter %d: IR piece %s is unsupported", i+1, u)
			}
		}
		// Registers or (AAPCS64, when they run out) the stack, all of it.
		if a64 {
			ni, nf := 0, 0
			for _, u := range units {
				if info, _ := unitInfo(u); info.bank == "float" {
					nf++
				} else {
					ni++
				}
			}
			if nInt+ni > len(a.sysvInt) || nFloat+nf > len(a.sysvFloat) {
				// C.11/C.3: the struct closes its register bank.
				if ni > 0 {
					nInt = len(a.sysvInt)
				}
				if nf > 0 {
					nFloat = len(a.sysvFloat)
				}
				c.Args = append(c.Args, cArg{Kind: cStack, Loc: cLoc{Off: stackSlot(len(units)*spacing, 8)}})
				continue
			}
		}
		if info, _ := unitInfo(units[0]); !a64 && len(units) == 1 && info.bank != "float" && nInt == len(a.sysvInt) {
			// With no integer register left, clang passes a struct of one
			// eightbyte as an integer instead of byval: a stack slot.
			c.Args = append(c.Args, cArg{Kind: cStack, Loc: cLoc{Off: stackSlot(t.Size, t.Align)}})
			continue
		}
		arg := cArg{Kind: cRegs, Size: len(units) * spacing}
		for k, u := range units {
			info, _ := unitInfo(u)
			r := nextReg(info.bank)
			if r == "" {
				return nil, fmt.Errorf("parameter %d: no C register left for a struct piece", i+1)
			}
			arg.Units = append(arg.Units, xUnit{LL: u, Reg: r, Off: k * spacing})
		}
		c.Args = append(c.Args, arg)
	}
	if ir != len(irParams) {
		return nil, fmt.Errorf("the IR declaration has %d parameters, more than the C one accounts for", len(irParams))
	}
	return c, nil
}

func extOf(attrs []string) string {
	for _, at := range attrs {
		if at == "signext" || at == "zeroext" {
			return at
		}
	}
	return ""
}

// retUnits is a struct result that comes back in registers, and the bytes
// its pieces cover.
func retUnits(a abiSet, irRet string, ret xType) ([]xUnit, int, error) {
	units, spacing, why := irUnits(a, irRet)
	if why != "" && a.arch == "arm64" {
		// A homogeneous floating-point struct keeps its identified type,
		// whatever is nested in it.
		if units, spacing = hfaUnits(ret); units != nil {
			why = ""
		}
	}
	if why != "" {
		return nil, 0, fmt.Errorf("the result: %s", why)
	}
	var out []xUnit
	ri, rf := 0, 0
	for k, u := range units {
		info, _ := unitInfo(u)
		reg := ""
		if info.bank == "float" {
			if rf < len(a.sysvFloatResult) {
				reg = a.sysvFloatResult[rf]
			} else if a.arch == "arm64" && rf < 4 {
				reg = fmt.Sprintf("d%d", rf) // an HFA returns in up to four
			}
			rf++
		} else if ri < len(a.sysvIntResult) {
			reg = a.sysvIntResult[ri]
			ri++
		}
		if reg == "" {
			return nil, 0, fmt.Errorf("the result has more pieces than C result registers")
		}
		out = append(out, xUnit{LL: u, Reg: reg, Off: k * spacing})
	}
	return out, len(units) * spacing, nil
}

// hfaUnits: the fields of an AAPCS64 homogeneous floating-point aggregate
// (one to four floats, or doubles, and nothing else), or nil.
func hfaUnits(t xType) ([]string, int) {
	if len(t.Fields) > 4 {
		return nil, 0
	}
	var units []string
	size := 0
	for k, f := range t.Fields {
		info, _ := scalar(f.LL)
		if info.bank != "float" || f.LL != t.Fields[0].LL || f.Off != k*info.size {
			return nil, 0
		}
		size = info.size
		units = append(units, f.LL)
	}
	if size*len(units) != t.Size {
		return nil, 0
	}
	return units, size
}
