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
	FuncVal     bool   // GoSym is goFuncVal: call the Go func value passed first
	Fn          llFunc
	Plan        *xPlan
	Frame       int // bytes below the entry SP (x86-64: below the pushed RBP)
	Saves       int // frame offset of the saved callee-saved registers
	ScratchBase int // frame offset of the plan's scratch area
}

// goFuncVal is the Go symbol of the stubs goc-color-escape declares for
// calls through a Go func value (a gptr function pointer, CEGoFunc.cpp).
// Such a stub takes the func value first, puts it in the closure context
// register (amd64 DX, arm64 R26) and calls its code word.
const goFuncVal = "goc.funcval"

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

var gocABIAnnRE = regexp.MustCompile(`^goc\.abi((?:\|[^|]*)+)$`)

// parseABIDescs returns the layout descriptors of the C functions whose
// signature has a struct in it ("|ret|p0|...", clang's goc.abi annotation).
func parseABIDescs(text string) map[string]string {
	strs := map[string]string{}
	for _, m := range strConstRE.FindAllStringSubmatch(text, -1) {
		if s := gocABIAnnRE.FindStringSubmatch(decodeLLVMCString(m[2])); s != nil {
			strs[m[1]] = s[1]
		}
	}
	out := map[string]string{}
	if len(strs) == 0 {
		return out
	}
	if gm := annGlobRE.FindStringSubmatch(text); gm != nil {
		for _, em := range annEntryRE.FindAllStringSubmatch(gm[2], -1) {
			if d, ok := strs[em[2]]; ok {
				out[em[1]] = d
			}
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
		fv := ann.Sym == goFuncVal
		plan, err := planExtern(a, d, ann.Desc, fv)
		if err != nil {
			return nil, fmt.Errorf("go_extern %s (%s): %v", cName, ann.Sym, err)
		}
		x := goExtern{CName: cName, GoSym: ann.Sym, FuncVal: fv, Fn: d, Plan: plan}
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
		if x.FuncVal {
			// r15: saved above, neither a C argument nor a Go one.
			lines = append(lines, "\tmovq\t%"+x.Plan.Ctx.Reg+", %r15")
		}
		lines = append(lines, externMoves(s, x)...)
		lines = append(lines, "\tpxor\t%xmm15, %xmm15")
		if x.FuncVal {
			lines = append(lines, "\tmovq\t%r15, %rdx")
		}
		mark("c", ti)
		if x.FuncVal {
			lines = append(lines, "\tcall\t*(%rdx)")
		} else {
			lines = append(lines, "\tcall\t"+asmSym(x.GoSym+".goabi"))
		}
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
		if x.FuncVal {
			// x26, Go's closure context: saved above, not an argument.
			lines = append(lines, "\tmov\tx26, "+x.Plan.Ctx.Reg)
		}
		lines = append(lines, externMoves(s, x)...)
		if x.FuncVal {
			lines = append(lines, "\tldr\tx17, [x26]")
		}
		mark("c", ti)
		if x.FuncVal {
			lines = append(lines, "\tblr\tx17")
		} else {
			lines = append(lines, "\tbl\t"+asmSym(x.GoSym+".goabi"))
		}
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
