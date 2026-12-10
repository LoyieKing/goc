package lower

import (
	"fmt"
	"regexp"
	"sort"
	"strconv"
	"strings"
)

var (
	goExternAnnRE = regexp.MustCompile(`goc\.attr\.go_extern:([A-Za-z0-9_./]+)((?:\|[^|]*)*)$`)
	annGlobRE     = regexp.MustCompile(`@llvm\.global\.annotations\s*=\s*appending\s+global\s+\[(\d+)\s+x\s+\{[^}]+\}]\s*\[(.+)\]`)
	annEntryRE    = regexp.MustCompile(`\{\s*ptr\s+@([A-Za-z_][A-Za-z0-9_.$]*)\s*,\s*ptr\s+@([A-Za-z0-9_.$]+)\s*,`)
	strConstRE    = regexp.MustCompile(`@([A-Za-z0-9_.$]+)\s*=\s*(?:private\s+)?(?:unnamed_addr\s+)?constant\s+\[[0-9]+ x i8\]\s+c"([^"]*)"`)
)

// goExtern is one C declare marked __go_extern("pkg.Func").
type goExtern struct {
	CName       string
	GoSym       string // package-qualified, e.g. main.gocGoClockGettime
	Fn          llFunc
	Plan        *xPlan
	Frame       int // bytes below the entry SP (x86-64: below the pushed RBP)
	Saves       int // frame offset of the saved callee-saved registers
	ScratchBase int // frame offset of the plan's scratch area
}

// externAnn is a parsed go_extern annotation: the Go symbol and the
// layout descriptor goc's clang appends ("|ret|p0|...", empty without).
type externAnn struct {
	Sym, Desc string
}

// parseGoExterns reads @llvm.global.annotations for goc.attr.go_extern:…
// and returns cName → the Go symbol and the layout descriptor.
func parseGoExterns(text string) map[string]externAnn {
	strs := map[string]string{}
	for _, m := range strConstRE.FindAllStringSubmatch(text, -1) {
		raw := m[2]
		// LLVM c"..." escapes: \00 etc.
		decoded := decodeLLVMCString(raw)
		strs[m[1]] = decoded
	}
	out := map[string]externAnn{}
	gm := annGlobRE.FindStringSubmatch(text)
	if gm == nil {
		// Fall back: scan every annotation string use near a declare name.
		for cName, goSym := range parseGoExternsLoose(text, strs) {
			out[cName] = goSym
		}
		return out
	}
	for _, em := range annEntryRE.FindAllStringSubmatch(gm[2], -1) {
		cName, strLabel := em[1], em[2]
		s, ok := strs[strLabel]
		if !ok {
			continue
		}
		if m := goExternAnnRE.FindStringSubmatch(s); m != nil {
			out[cName] = externAnn{m[1], m[2]}
		}
	}
	return out
}

func parseGoExternsLoose(text string, strs map[string]string) map[string]externAnn {
	out := map[string]externAnn{}
	for _, s := range strs {
		if m := goExternAnnRE.FindStringSubmatch(s); m != nil {
			// Cannot bind without the annotations array; leave empty.
			_ = m
		}
	}
	// Match annotation entries anywhere (not only in the global aggregate).
	for _, em := range annEntryRE.FindAllStringSubmatch(text, -1) {
		cName, strLabel := em[1], em[2]
		s, ok := strs[strLabel]
		if !ok {
			continue
		}
		if m := goExternAnnRE.FindStringSubmatch(s); m != nil {
			out[cName] = externAnn{m[1], m[2]}
		}
	}
	return out
}

func decodeLLVMCString(s string) string {
	var b strings.Builder
	for i := 0; i < len(s); i++ {
		if s[i] == '\\' && i+2 < len(s) {
			var v byte
			for j := 0; j < 2; j++ {
				c := s[i+1+j]
				v <<= 4
				switch {
				case c >= '0' && c <= '9':
					v |= c - '0'
				case c >= 'a' && c <= 'f':
					v |= c - 'a' + 10
				case c >= 'A' && c <= 'F':
					v |= c - 'A' + 10
				}
			}
			if v != 0 {
				b.WriteByte(v)
			}
			i += 2
			continue
		}
		b.WriteByte(s[i])
	}
	return b.String()
}

func collectGoExterns(text string, a abiSet) ([]goExtern, error) {
	m := parseGoExterns(text)
	if len(m) == 0 {
		return nil, nil
	}
	byName := map[string]llFunc{}
	for _, d := range parseFunctions(text, "declare") {
		byName[d.Name] = d
	}
	var names []string
	for n := range m {
		names = append(names, n)
	}
	sort.Strings(names)
	var out []goExtern
	for _, cName := range names {
		ann := m[cName]
		d, ok := byName[cName]
		if !ok {
			return nil, fmt.Errorf("go_extern: %s annotated but not declared", cName)
		}
		plan, err := planExtern(a, d, ann.Desc)
		if err != nil {
			return nil, fmt.Errorf("go_extern %s (%s): %v", cName, ann.Sym, err)
		}
		x := goExtern{CName: cName, GoSym: ann.Sym, Fn: d, Plan: plan}
		if a.arch == "arm64" {
			x.Saves = 8 + plan.Area
			x.ScratchBase = x.Saves + 8*len(a64ExternSaves)
			x.Frame = alignUp(x.ScratchBase+plan.Scratch+16, 16)
		} else {
			x.Saves = plan.Area
			x.ScratchBase = x.Saves + 8*len(x86ExternSaves)
			x.Frame = alignUp(x.ScratchBase+plan.Scratch, 16)
		}
		out = append(out, x)
	}
	return out, nil
}

// x86ExternSaves are the SysV callee-saved registers Go ABIInternal may
// clobber (rbp is the frame pointer, which Go keeps).
var x86ExternSaves = []string{"rbx", "r12", "r13", "r14", "r15"}

// a64ExternSaves are the AAPCS64 callee-saved registers Go ABIInternal may
// clobber (Go keeps none but SP, x28 = g and x29). x28 is g on both sides.
var a64ExternSaves = []string{"x19", "x20", "x21", "x22", "x23", "x24", "x25", "x26", "x27",
	"d8", "d9", "d10", "d11", "d12", "d13", "d14", "d15"}

// a64SaveSlots spells the saves (op "st") or restores (op "ld") of regs at
// base+off0+8*i, pairing neighbours of the same register class into
// stp/ldp. The paired form takes a 7-bit scaled offset (0..504 for a
// 64-bit register), so a save area that starts higher falls back to
// str/ldr. The bytes written are the same either way; none of these slots
// is in the stub's pointer bitmap (the C caller re-adjusts its own
// callee-saved registers after the call, see GocA64FrameAddrFix).
func a64SaveSlots(op string, regs []string, base string, off0 int) []string {
	var out []string
	for i := 0; i < len(regs); {
		off := off0 + 8*i
		if i+1 < len(regs) && regs[i][0] == regs[i+1][0] && off >= 0 && off <= 504 {
			out = append(out, fmt.Sprintf("\t%sp\t%s, %s, %s", op, regs[i], regs[i+1], arm64Mem(base, off)))
			i += 2
			continue
		}
		out = append(out, fmt.Sprintf("\t%sr\t%s, %s", op, regs[i], arm64Mem(base, off)))
		i++
	}
	return out
}

// xISA spells the moves of a stub for one instruction set. Temporaries:
// r12 / xmm15 and r13 (a pointer) on x86-64, all saved or reset before the
// call; x16 / d16 and x17 on arm64, none of them Go argument registers.
type xISA struct{ a64 bool }

func (s xISA) tmp(ll string) string {
	info, _ := unitInfo(ll)
	switch {
	case s.a64 && info.bank == "float":
		return "d16"
	case s.a64:
		return "x16"
	case info.bank == "float":
		return "xmm15"
	}
	return "r12"
}

func (s xISA) ptrReg() string {
	if s.a64 {
		return "x17"
	}
	return "r13"
}

func a64Float(reg string, size int) string {
	if size == 4 {
		return "s" + reg[1:]
	}
	return "d" + reg[1:]
}

func (s xISA) load(ll, mem, reg string) string {
	info, _ := unitInfo(ll)
	if s.a64 {
		if info.bank == "float" {
			return fmt.Sprintf("\tldr\t%s, %s", a64Float(reg, info.size), mem)
		}
		op := map[int]string{1: "ldrb", 2: "ldrh"}[info.size]
		if op == "" {
			op = "ldr"
		}
		return fmt.Sprintf("\t%s\t%s, %s", op, arm64IntName(reg, info.size), mem)
	}
	if info.bank == "float" {
		op := "movsd"
		if info.size == 4 {
			op = "movss"
		}
		return fmt.Sprintf("\t%s\t%s, %%%s", op, mem, reg)
	}
	switch info.size {
	case 1:
		return fmt.Sprintf("\tmovzbl\t%s, %%%s", mem, gprView(reg, 4))
	case 2:
		return fmt.Sprintf("\tmovzwl\t%s, %%%s", mem, gprView(reg, 4))
	case 4:
		return fmt.Sprintf("\tmovl\t%s, %%%s", mem, gprView(reg, 4))
	}
	return fmt.Sprintf("\tmovq\t%s, %%%s", mem, reg)
}

func (s xISA) store(ll, reg, mem string) string {
	info, _ := unitInfo(ll)
	if s.a64 {
		if info.bank == "float" {
			return fmt.Sprintf("\tstr\t%s, %s", a64Float(reg, info.size), mem)
		}
		op := map[int]string{1: "strb", 2: "strh"}[info.size]
		if op == "" {
			op = "str"
		}
		return fmt.Sprintf("\t%s\t%s, %s", op, arm64IntName(reg, info.size), mem)
	}
	if info.bank == "float" {
		op := "movsd"
		if info.size == 4 {
			op = "movss"
		}
		return fmt.Sprintf("\t%s\t%%%s, %s", op, reg, mem)
	}
	return fmt.Sprintf("\t%s\t%%%s, %s", moveMnemonic(info.size), gprView(reg, info.size), mem)
}

// frameOp is off(SP) of the stub frame; goOp is an offset in the Go
// argument area (x86-64 at 0(SP), arm64 above the LR word at 0(SP)).
func (s xISA) frameOp(off int) string {
	if s.a64 {
		return arm64Mem("sp", off)
	}
	return fmt.Sprintf("%d(%%rsp)", off)
}

func (s xISA) goOp(off int) string {
	if s.a64 {
		return arm64Mem("sp", 8+off)
	}
	return fmt.Sprintf("%d(%%rsp)", off)
}

// memOp returns the setup and the operand of a C-side memory location.
// Incoming C stack arguments: 16(%rbp) on x86-64; on arm64 a64LRArea
// above the entry SP, i.e. 32 above X29.
func (s xISA) memOp(x goExtern, m *xMem) ([]string, string) {
	switch m.Kind {
	case "scratch":
		return nil, s.frameOp(x.ScratchBase + m.Off)
	case "caller":
		if s.a64 {
			return nil, arm64Mem("x29", 32+m.Off)
		}
		return nil, fmt.Sprintf("%d(%%rbp)", 16+m.Off)
	}
	setup, ptr := s.memOp(x, m.Ptr.Mem)
	setup = append(setup, s.load("ptr", ptr, s.ptrReg()))
	if s.a64 {
		return setup, arm64Mem("x17", m.Off)
	}
	return setup, fmt.Sprintf("%d(%%r13)", m.Off)
}

// externMoves is the body of a stub between saving the callee-saved
// registers and the call: C arguments to Go ABIInternal.
func externMoves(s xISA, x goExtern) []string {
	p := x.Plan
	var out []string
	for _, pr := range p.Pre {
		out = append(out, s.store(pr.LL, pr.Reg, s.frameOp(x.ScratchBase+pr.Scratch)))
	}
	// Go stack arguments read the C registers before the moves below
	// overwrite them.
	for _, a := range p.Args {
		if a.Go.inReg() {
			continue
		}
		dst := s.goOp(a.Go.Stack)
		if a.Src.Reg != "" {
			out = append(out, s.store(a.LL, a.Src.Reg, dst))
			continue
		}
		setup, src := s.memOp(x, a.Src.Mem)
		tmp := s.tmp(a.LL)
		out = append(out, setup...)
		out = append(out, s.load(a.LL, src, tmp), s.store(a.LL, tmp, dst))
	}
	var gi [][2]string
	var gx []xmmMove
	var ai []a64gpr
	var af []a64fpr
	for _, a := range p.Args {
		if !a.Go.inReg() || a.Src.Reg == "" {
			continue
		}
		info, _ := scalar(a.LL)
		switch {
		case s.a64 && info.bank == "float":
			af = append(af, a64fpr{a.Src.Reg, a.Go.Reg, a.LL})
		case s.a64:
			ai = append(ai, a64gpr{a.Src.Reg, a.Go.Reg, max(4, info.size)})
		case info.bank == "float":
			gx = append(gx, xmmMove{a.Src.Reg, a.Go.Reg, a.LL})
		default:
			gi = append(gi, [2]string{a.Src.Reg, a.Go.Reg})
		}
	}
	if s.a64 {
		out = append(out, parallelArm64GPR(ai)...)
		out = append(out, parallelArm64FPR(af)...)
	} else {
		out = append(out, parallelGPR(gi)...)
		out = append(out, parallelXMM(gx)...)
	}
	for _, a := range p.Args {
		if !a.Go.inReg() || a.Src.Mem == nil {
			continue
		}
		setup, src := s.memOp(x, a.Src.Mem)
		out = append(out, setup...)
		out = append(out, s.load(a.LL, src, a.Go.Reg))
	}
	// Go never sees a uptr: a C pointer with the MSB set is a stack offset
	// from this goroutine's stack.hi (g+8), e.g. a slice header that went
	// through a struct return. Decode it to the address: the offset is the
	// low 32 bits, sign-extended; bits 32-62 tag the owning goroutine
	// (docs/design/runtime.md §4). The words reach here straight from C on
	// this goroutine, so the tag is not checked. g is in x28 on arm64 and
	// was loaded into r14 above on x86-64.
	for _, a := range p.Args {
		if a.LL != "ptr" {
			continue
		}
		switch {
		case s.a64 && a.Go.inReg():
			r := a.Go.Reg
			out = append(out, fmt.Sprintf("	tbz	%s, #63, 1f", r), "	ldr	x16, [x28, #8]",
				fmt.Sprintf("	add	%s, x16, w%s, sxtw", r, r[1:]), "1:")
		case s.a64:
			m := s.goOp(a.Go.Stack)
			out = append(out, "	ldr	x16, "+m, "	tbz	x16, #63, 1f", "	ldr	x17, [x28, #8]",
				"	add	x16, x17, w16, sxtw", "	str	x16, "+m, "1:")
		case a.Go.inReg():
			r := a.Go.Reg
			out = append(out, fmt.Sprintf("	testq	%%%s, %%%s", r, r), "	jns	1f",
				fmt.Sprintf("	movslq	%%%s, %%%s", gprViews[r][4], r),
				fmt.Sprintf("	addq	8(%%r14), %%%s", r), "1:")
		default:
			m := s.goOp(a.Go.Stack)
			out = append(out, "	movq	"+m+", %r12", "	testq	%r12, %r12", "	jns	1f",
				"	movslq	%r12d, %r12", "	addq	8(%r14), %r12", "	movq	%r12, "+m, "1:")
		}
	}
	return out
}

// externResults moves the Go results to the C result registers or the
// sret buffer.
func externResults(s xISA, x goExtern) []string {
	p := x.Plan
	var out []string
	// goVal is a result field in a register: its Go register, or a
	// temporary loaded from the Go stack result area.
	goVal := func(r xRet) string {
		if r.Go.inReg() {
			return r.Go.Reg
		}
		t := s.tmp(r.LL)
		out = append(out, s.load(r.LL, s.goOp(r.Go.Stack), t))
		return t
	}
	switch p.RetMode {
	case "direct":
		var gi [][2]string
		var gx []xmmMove
		var ai []a64gpr
		var af []a64fpr
		for _, r := range p.Rets {
			info, _ := scalar(r.LL)
			switch {
			case s.a64 && info.bank == "float":
				af = append(af, a64fpr{r.Go.Reg, r.C, r.LL})
			case s.a64:
				ai = append(ai, a64gpr{r.Go.Reg, r.C, 8})
			case info.bank == "float":
				gx = append(gx, xmmMove{r.Go.Reg, r.C, r.LL})
			default:
				gi = append(gi, [2]string{r.Go.Reg, r.C})
			}
		}
		if s.a64 {
			out = append(out, parallelArm64GPR(ai)...)
			out = append(out, parallelArm64FPR(af)...)
		} else {
			out = append(out, parallelGPR(gi)...)
			out = append(out, parallelXMM(gx)...)
		}
		// A small integer result is extended by the callee in C.
		if p.RetExt != "" {
			info, _ := scalar(p.RetLL)
			sign := p.RetExt == "signext"
			if s.a64 {
				op := map[bool]map[int]string{true: {1: "sxtb", 2: "sxth"}, false: {1: "uxtb", 2: "uxth"}}[sign][info.size]
				out = append(out, fmt.Sprintf("\t%s\tw0, w0", op))
			} else {
				op := map[bool]map[int]string{true: {1: "movsbl", 2: "movswl"}, false: {1: "movzbl", 2: "movzwl"}}[sign][info.size]
				out = append(out, fmt.Sprintf("\t%s\t%%%s, %%eax", op, gprView("rax", info.size)))
			}
		}
	case "staged":
		for _, r := range p.Rets {
			v := goVal(r)
			out = append(out, s.store(r.LL, v, s.frameOp(x.ScratchBase+p.Stage+r.Off)))
		}
		for _, u := range p.RetUnits {
			out = append(out, s.load(u.LL, s.frameOp(x.ScratchBase+p.Stage+u.Off), u.Reg))
		}
	case "sret":
		base := s.ptrReg()
		out = append(out, s.load("ptr", s.frameOp(x.ScratchBase+p.Sret), base))
		for _, r := range p.Rets {
			v := goVal(r)
			if s.a64 {
				out = append(out, s.store(r.LL, v, arm64Mem(base, r.Off)))
			} else {
				out = append(out, s.store(r.LL, v, fmt.Sprintf("%d(%%%s)", r.Off, base)))
			}
		}
		if !s.a64 {
			out = append(out, "\tmovq\t%r13, %rax") // SysV returns the sret address
		}
	}
	return out
}

// emitGoExternStubs emits C → Go ABIInternal stubs for __go_extern declares.
func emitGoExternStubs(a abiSet, xs []goExtern, labels bool) string {
	if a.arch == "arm64" {
		return emitGoExternStubsA64(xs, labels)
	}
	s := xISA{}
	lines := []string{"# C → Go ABIInternal stubs (__go_extern) — generated", "\t.text"}
	mark := func(l string, ti int) {
		if labels {
			lines = append(lines, fmt.Sprintf(".Lgocx_%s%d:", l, ti))
		}
	}
	for ti, x := range xs {
		d := x.Fn
		if labels {
			lines = append(lines, fmt.Sprintf("\t.section\t.text.%s,\"ax\",@progbits", d.Name))
		}
		// After pushq %rbp SP ≡ 0 (mod 16); the frame is a multiple of
		// 16, so the Go callee is entered with SP ≡ 8.
		lines = append(lines,
			fmt.Sprintf("\t.globl\t%s", d.Name),
			fmt.Sprintf("\t.type\t%s,@function", d.Name),
			d.Name+":",
			"\tpushq\t%rbp",
		)
		mark("p", ti)
		lines = append(lines, "\tmovq\t%rsp, %rbp", fmt.Sprintf("\tsubq\t$%d, %%rsp", x.Frame))
		mark("a", ti)
		for i, reg := range x86ExternSaves {
			lines = append(lines, fmt.Sprintf("\tmovq\t%%%s, %d(%%rsp)", reg, x.Saves+8*i))
		}
		lines = append(lines, "\tmovq\t%fs:-8, %r14")
		lines = append(lines, externMoves(s, x)...)
		lines = append(lines, "\tpxor\t%xmm15, %xmm15")
		mark("c", ti)
		lines = append(lines, "\tcall\t"+asmSym(x.GoSym+".goabi"))
		mark("r", ti)
		// Results first: rbx may hold one, and it is restored below.
		lines = append(lines, externResults(s, x)...)
		for i, reg := range x86ExternSaves {
			lines = append(lines, fmt.Sprintf("\tmovq\t%d(%%rsp), %%%s", x.Saves+8*i, reg))
		}
		lines = append(lines, "\tmovq\t%rbp, %rsp")
		mark("m", ti)
		lines = append(lines, "\tpopq\t%rbp")
		mark("o", ti)
		lines = append(lines, "\tret")
		mark("e", ti)
		lines = append(lines, fmt.Sprintf("\t.size\t%s, .-%s", d.Name, d.Name))
	}
	lines = append(lines, "")
	return strings.Join(lines, "\n")
}

// emitGoExternStubsA64 emits AAPCS64 → Go ABIInternal stubs. g is already
// in x28 (C is compiled with x28 reserved), so only the arguments move.
// The frame below the entry SP: 0(RSP) the LR copy Go unwinds through,
// 8(RSP) the Go argument area, the saved callee-saved registers, the
// scratch area, and the X29/X30 record at the top (X29 = entry SP - 16,
// the same varp-8 slot as the Go → C thunks).
func emitGoExternStubsA64(xs []goExtern, labels bool) string {
	s := xISA{a64: true}
	lines := []string{"// C → Go ABIInternal stubs (__go_extern) arm64 — generated", "\t.text"}
	mark := func(l string, ti int) {
		if labels {
			lines = append(lines, fmt.Sprintf(".Lgocx_%s%d:", l, ti))
		}
	}
	for ti, x := range xs {
		d := x.Fn
		if labels {
			lines = append(lines, fmt.Sprintf("\t.section\t.text.%s,\"ax\",%%progbits", d.Name))
		}
		lines = append(lines,
			fmt.Sprintf("\t.globl\t%s", d.Name),
			fmt.Sprintf("\t.type\t%s, %%function", d.Name),
			"\t.balign\t4",
			d.Name+":",
			"\tstp\tx29, x30, [sp, #-16]!",
		)
		mark("p", ti)
		lines = append(lines, "\tmov\tx29, sp", fmt.Sprintf("\tsub\tsp, sp, #%d", x.Frame-16))
		mark("a", ti)
		lines = append(lines, "\tstr\tx30, [sp]")
		lines = append(lines, a64SaveSlots("st", a64ExternSaves, "sp", x.Saves)...)
		lines = append(lines, externMoves(s, x)...)
		mark("c", ti)
		lines = append(lines, "\tbl\t"+asmSym(x.GoSym+".goabi"))
		mark("r", ti)
		lines = append(lines, externResults(s, x)...)
		lines = append(lines, a64SaveSlots("ld", a64ExternSaves, "sp", x.Saves)...)
		lines = append(lines, "\tmov\tsp, x29")
		mark("m", ti)
		lines = append(lines, "\tldp\tx29, x30, [sp], #16")
		mark("o", ti)
		lines = append(lines, "\tret")
		mark("e", ti)
		lines = append(lines, fmt.Sprintf("\t.size\t%s, .-%s", d.Name, d.Name))
	}
	lines = append(lines, "")
	return strings.Join(lines, "\n")
}

// emitGoExternTables writes the .goc.* records of the C → Go stubs: pcsp
// so a morestack in the Go callee can unwind and copy the stub's frame.
// A stub has no Go-visible arguments (its caller is C; the Go callee's own
// maps cover the argument area). Its locals hold raw stack addresses a
// copy must adjust: the saved X29 on arm64 (varp-8, as in the Go → C
// thunks) and the saved sret pointer, which may point into the C caller's
// frame.
func emitGoExternTables(a abiSet, xs []goExtern) (string, error) {
	if len(xs) == 0 {
		return "", nil
	}
	a64 := a.arch == "arm64"
	var b strings.Builder
	strs := map[string]int{}
	var list []string
	ref := func(s string) string {
		i, ok := strs[s]
		if !ok {
			i = len(list)
			strs[s] = i
			list = append(list, s)
		}
		return fmt.Sprintf(".Lgocx_s%d-.Lgoc_strtab", i)
	}
	rec := 0
	begin := func() string {
		l := fmt.Sprintf(".Lgocx_q%d", rec)
		rec++
		fmt.Fprintf(&b, "%s:\n\t.uleb128 %se-%sb\n%sb:\n", l, l, l, l)
		return l
	}
	end := func(l string) { fmt.Fprintf(&b, "%se:\n", l) }
	uleb := func(v any) { fmt.Fprintf(&b, "\t.uleb128 %v\n", v) }
	u8 := func(v int) { fmt.Fprintf(&b, "\t.byte %d\n", v) }

	// The frame below varp (x86-64: BP = entry SP - 8; arm64: entry SP - 8)
	// and the stack-address slots in it, as bytes below varp.
	type frameInfo struct {
		size, nlocals int
		slots         []int
	}
	fs := make([]frameInfo, len(xs))
	for i, x := range xs {
		f := frameInfo{size: 8 + x.Frame, nlocals: x.Frame / 8}
		top := x.Frame // varp is the frame top on x86-64 (after pushq)
		if a64 {
			f.size = x.Frame
			f.nlocals = (x.Frame - 8) / 8
			top = x.Frame - 8
			f.slots = append(f.slots, 8) // the saved X29
		}
		if x.Plan.Sret >= 0 {
			f.slots = append(f.slots, top-(x.ScratchBase+x.Plan.Sret))
		}
		sort.Ints(f.slots)
		fs[i] = f
	}

	if a64 {
		b.WriteString("// .goc.* records of the arm64 C → Go stubs (lower go_extern)\n")
	} else {
		b.WriteString("# .goc.* records of the C → Go stubs (lower go_extern)\n")
	}
	pcv := make([]string, len(xs))
	b.WriteString("\t.section .goc.pcvalue,\"\",%progbits\n")
	for i, x := range xs {
		l := begin()
		pcv[i] = l
		at := func(lbl string, v int) {
			fmt.Fprintf(&b, "\t.uleb128 .Lgocx_%s%d-%s\n\t.sleb128 %d\n", lbl, i, x.CName, v)
		}
		uleb(1)
		u8(1) // SP_DELTA
		uleb(5)
		uleb(0)
		fmt.Fprintf(&b, "\t.sleb128 0\n")
		if a64 {
			at("p", 16) // after the X29/X30 push
			at("a", x.Frame)
			at("m", 16)
		} else {
			at("p", 8) // after pushq %rbp
			at("a", 8+x.Frame)
			at("m", 8)
		}
		at("o", 0)
		end(l)
	}

	gc := make([]string, len(xs))
	b.WriteString("\t.section .goc.gcmaps,\"\",%progbits\n")
	for i, x := range xs {
		f := fs[i]
		locals := make([]byte, (f.nlocals+7)/8)
		for _, o := range f.slots {
			if o < 8 || o%8 != 0 || o/8 > f.nlocals {
				return "", fmt.Errorf("go_extern: %s: stack slot varp-%d outside the frame", x.CName, o)
			}
			bit := f.nlocals - o/8
			locals[bit/8] |= 1 << (bit % 8)
		}
		l := begin()
		gc[i] = l
		uleb(0) // nargs
		uleb(f.nlocals)
		uleb(1)
		uleb(fmt.Sprintf(".Lgocx_r%d-%s", i, x.CName))
		for _, v := range locals {
			u8(int(v))
		}
		uleb(0) // ncolor
		end(l)
	}

	b.WriteString("\t.section .goc.funcs,\"\",%progbits\n")
	for i, x := range xs {
		f := fs[i]
		l := begin()
		uleb(ref(x.CName))
		uleb(fmt.Sprintf(".Lgocx_e%d-%s", i, x.CName))
		uleb(f.size) // frame
		uleb(0)      // arg_size: C callers only
		u8(0)        // ABI0: callable from C
		u8(1)        // kind: ABI wrapper
		uleb(4 | 8)  // nosplit | has_frame_pointer
		u8(0)
		uleb(0)
		uleb(0)
		uleb(pcv[i] + "-.Lgoc_pcvbase+1")
		uleb(gc[i] + "-.Lgoc_gcbase+1")
		uleb(0)
		uleb(0) // sysv_ptr_regs
		uleb(len(f.slots))
		for _, o := range f.slots {
			uleb(o)
		}
		end(l)
	}

	b.WriteString("\t.section .goc.wrappers,\"\",%progbits\n")
	for _, x := range xs {
		l := begin()
		uleb(ref(x.CName))
		uleb(ref(x.GoSym + ".goabi"))
		u8(2) // from the C ABI
		u8(1) // to ABIInternal
		uleb(len(x.Plan.Spills))
		for _, sp := range x.Plan.Spills {
			uleb(ref(sp.Reg))
			uleb(sp.Off)
			uleb(sp.Size)
			if sp.Ptr {
				u8(1)
			} else {
				u8(0)
			}
		}
		uleb(0)
		end(l)
	}

	b.WriteString("\t.section .goc.relocs,\"\",%progbits\n")
	for i, x := range xs {
		l := begin()
		uleb(ref(x.CName))
		if a64 {
			uleb(fmt.Sprintf(".Lgocx_c%d-%s", i, x.CName))
			u8(4)
			u8(11) // ARM64_CALL26: on the BL itself
			uleb(ref(x.GoSym + ".goabi"))
			fmt.Fprintf(&b, "\t.sleb128 0\n")
		} else {
			uleb(fmt.Sprintf(".Lgocx_r%d-4-%s", i, x.CName))
			u8(4)
			u8(1) // CALL
			uleb(ref(x.GoSym + ".goabi"))
			fmt.Fprintf(&b, "\t.sleb128 -4\n")
		}
		u8(0)
		end(l)
	}

	b.WriteString("\t.section .goc.strtab,\"\",%progbits\n")
	for i, s := range list {
		fmt.Fprintf(&b, ".Lgocx_s%d:\n\t.asciz %q\n", i, s)
	}
	return b.String(), nil
}

// asmSym quotes a symbol for the assembler when it is not a plain
// identifier: a Go symbol of a package outside main carries its import
// path (goc.local/x/pkg.F), and llvm-mc reads the slash as an operator.
func asmSym(s string) string {
	for _, c := range s {
		if !(c == '_' || c == '.' || c == '$' || c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9') {
			return strconv.Quote(s)
		}
	}
	return s
}
