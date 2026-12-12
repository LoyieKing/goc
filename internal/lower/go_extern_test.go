package lower

import (
	"fmt"
	"strings"
	"testing"
)

func TestParseGoExterns(t *testing.T) {
	ir := `
@.str = private unnamed_addr constant [28 x i8] c"goc.attr.go_extern:main.Add\00", section "llvm.metadata"
@.str.1 = private unnamed_addr constant [9 x i8] c"ann_test\00", section "llvm.metadata"
@llvm.global.annotations = appending global [1 x { ptr, ptr, ptr, i32, ptr }] [{ ptr, ptr, ptr, i32, ptr } { ptr @Add, ptr @.str, ptr @.str.1, i32 1, ptr null }], section "llvm.metadata"
declare i64 @Add(i64 noundef, i64 noundef) #0
`
	m := parseGoExterns(ir)
	if m["Add"] != (externAnn{Sym: "main.Add"}) {
		t.Fatalf("got %#v", m)
	}
}

func TestGoExternStubEmission(t *testing.T) {
	ir := `
@.str = private unnamed_addr constant [28 x i8] c"goc.attr.go_extern:main.Add\00", section "llvm.metadata"
@.str.1 = private unnamed_addr constant [5 x i8] c"test\00", section "llvm.metadata"
@llvm.global.annotations = appending global [1 x { ptr, ptr, ptr, i32, ptr }] [{ ptr, ptr, ptr, i32, ptr } { ptr @Add, ptr @.str, ptr @.str.1, i32 1, ptr null }], section "llvm.metadata"

define i32 @c_only(i32 %a) {
  ret i32 %a
}

declare i64 @Add(i64 noundef, i64 noundef)
`
	ll, asm, _, logText, err := RunGoABI(ir, "amd64")
	if err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(logText, "go_extern: 1 stubs") {
		t.Fatalf("log: %s", logText)
	}
	if !strings.Contains(asm, "call\tmain.Add.goabi") {
		t.Fatalf("asm missing call:\n%s", asm)
	}
	if !strings.Contains(asm, "movq\t%fs:-8, %r14") {
		t.Fatalf("asm missing g load:\n%s", asm)
	}
	if !strings.Contains(asm, "pxor\t%xmm15, %xmm15") {
		t.Fatalf("asm missing xmm15 clear:\n%s", asm)
	}
	// Add must not be renamed to .impl (go_extern declare)
	if strings.Contains(ll, "@Add.impl") {
		t.Fatalf("Add should not be renamed to .impl:\n%s", ll)
	}
	// c_only should still get a Go→C thunk
	if !strings.Contains(asm, "call\tc_only.impl") {
		t.Fatalf("c_only thunk missing:\n%s", asm)
	}
}

func TestGoExternPairResultMove(t *testing.T) {
	ir := `
@.str = private unnamed_addr constant [30 x i8] c"goc.attr.go_extern:main.Clock\00", section "llvm.metadata"
@.str.1 = private unnamed_addr constant [5 x i8] c"test\00", section "llvm.metadata"
@llvm.global.annotations = appending global [1 x { ptr, ptr, ptr, i32, ptr }] [{ ptr, ptr, ptr, i32, ptr } { ptr @Clock, ptr @.str, ptr @.str.1, i32 1, ptr null }], section "llvm.metadata"
declare { i64, i64 } @Clock(i64 noundef)
`
	_, asm, _, _, err := RunGoABI(ir, "amd64")
	if err != nil {
		t.Fatal(err)
	}
	// Go returns (AX, BX); SysV struct uses (AX, DX) → move BX→DX
	if !strings.Contains(asm, "movq\t%rbx, %rdx") {
		t.Fatalf("expected rbx→rdx after Go call:\n%s", asm)
	}
}

// A Go function outside package main carries its import path in the
// symbol; the call in the stub must quote it for llvm-mc.
func TestGoExternImportPathSymbol(t *testing.T) {
	ir := `
@.str = private unnamed_addr constant [41 x i8] c"goc.attr.go_extern:example.com/x/pkg.Add\00", section "llvm.metadata"
@.str.1 = private unnamed_addr constant [5 x i8] c"test\00", section "llvm.metadata"
@llvm.global.annotations = appending global [1 x { ptr, ptr, ptr, i32, ptr }] [{ ptr, ptr, ptr, i32, ptr } { ptr @Add, ptr @.str, ptr @.str.1, i32 1, ptr null }], section "llvm.metadata"
declare i64 @Add(i64 noundef, i64 noundef)
`
	for arch, call := range map[string]string{"amd64": "call", "arm64": "bl"} {
		_, asm, _, _, err := RunGoABI(ir, arch)
		if err != nil {
			t.Fatal(err)
		}
		if want := call + "\t\"example.com/x/pkg.Add.goabi\""; !strings.Contains(asm, want) {
			t.Fatalf("%s: no %q:\n%s", arch, want, asm)
		}
	}
	if got := asmSym("main.Add.goabi"); got != "main.Add.goabi" {
		t.Fatalf("plain symbol quoted: %s", got)
	}
}

// externIR is a module with one __go_extern declaration: annotation is the
// part after "goc.attr.go_extern:", decl the declare line.
func externIR(annotation, decl string) string {
	ann := "goc.attr.go_extern:" + annotation
	return fmt.Sprintf(`
@.str = private unnamed_addr constant [%d x i8] c"%s\00", section "llvm.metadata"
@.str.1 = private unnamed_addr constant [5 x i8] c"test\00", section "llvm.metadata"
@llvm.global.annotations = appending global [1 x { ptr, ptr, ptr, i32, ptr }] [{ ptr, ptr, ptr, i32, ptr } { ptr @F, ptr @.str, ptr @.str.1, i32 1, ptr null }], section "llvm.metadata"
%s
`, len(ann)+1, ann, decl)
}

func TestParseXType(t *testing.T) {
	x, why := parseXType("{40,8,!:i32@0,i32@4,f64@8,f64@16,f64@24,i1@32}")
	if why != "" || !x.Agg || !x.StackOnly || x.Size != 40 || len(x.Fields) != 6 || x.Fields[5] != (xField{"i1", 32}) {
		t.Fatalf("%+v %s", x, why)
	}
	if _, why := parseXType("?"); why == "" {
		t.Fatal("? accepted")
	}
	if _, why := parseXType("{8,4:i32@2}"); why == "" {
		t.Fatal("misaligned field accepted")
	}
}

// Go assigns registers per argument, all or none: with three slices in
// the nine amd64 integer registers the fourth goes to the stack whole, and
// so does the string after it, though one register would be free for k.
func TestGoAssignAllOrNothing(t *testing.T) {
	a, _ := abiFor("amd64")
	sl, _ := parseXType("{24,8:p@0,i64@8,i64@16}")
	str, _ := parseXType("{16,8:p@0,i64@8}")
	locs, end := goAssignX(a, []xType{sl, sl, sl, sl, str, scalarXType("i64")}, 0)
	if locs[2][2].Reg != "r11" || locs[3][0].inReg() || locs[3][0].Stack != 0 || locs[4][0].Stack != 24 || locs[5][0].Stack != 40 || end != 48 {
		t.Fatalf("%+v end %d", locs, end)
	}
	a64, _ := abiFor("arm64")
	locs, _ = goAssignX(a64, []xType{sl, sl, sl, sl, sl, str, scalarXType("i64")}, 0)
	if locs[4][2].Reg != "x14" || locs[5][0].inReg() || locs[6][0].Reg != "x15" {
		t.Fatalf("arm64: %+v", locs)
	}
}

// amd64: a slice result returns through sret, a 40-byte struct arrives
// byval; the stub saves the sret pointer, reads the struct from the C
// caller's stack, decodes a uptr pointer argument and returns the sret
// address. The saved sret pointer is a stack-address slot in the tables.
func TestGoExternByvalSretAmd64(t *testing.T) {
	ir := externIR("main.G|{24,8:p@0,i64@8,i64@16}|{40,8,!:i32@0,i32@4,f64@8,f64@16,f64@24,i1@32}|p",
		"declare void @F(ptr dead_on_unwind writable sret(%struct.s) align 8, ptr noundef byval(%struct.b) align 8, ptr noundef)")
	a, _ := abiFor("amd64")
	xs, err := collectGoExterns(ir, a)
	if err != nil {
		t.Fatal(err)
	}
	asm := emitGoExternStubs(a, xs, false)
	for _, want := range []string{
		"movq\t%rdi, ",          // the sret pointer saved first
		"movl\t16(%rbp), %r12d", // the struct's first field from the C stack
		"movsd\t24(%rbp), %xmm15",
		"movzbl\t48(%rbp), %r12d",
		"movq\t%rsi, %rax", // the pointer: Go's first register (the struct is on the Go stack)
		"testq\t%rax, %rax",
		"addq\t8(%r14), %rax",
		"movq\t%r13, %rax",
	} {
		if !strings.Contains(asm, want) {
			t.Fatalf("no %q in\n%s", want, asm)
		}
	}
	tables, err := emitGoExternTables(a, xs)
	if err != nil {
		t.Fatal(err)
	}
	slot := xs[0].Frame - (xs[0].ScratchBase + xs[0].Plan.Sret)
	if !strings.Contains(tables, fmt.Sprintf("\t.uleb128 1\n\t.uleb128 %d\n", slot)) {
		t.Fatalf("sret slot %d not in the sptr slots:\n%s", slot, tables)
	}
}

// arm64: a struct over 16 bytes arrives as a pointer to the caller's copy
// (x0), the sret pointer in x8; {i32, i32} packed in one register goes
// through scratch memory into two Go registers.
func TestGoExternIndirectArm64(t *testing.T) {
	ir := externIR("main.G|{24,8:p@0,i64@8,i64@16}|{24,8:p@0,i64@8,i64@16}|{8,4:i32@0,i32@4}",
		"declare void @F(ptr dead_on_unwind writable sret(%struct.s) align 8, ptr noundef, i64)")
	a, _ := abiFor("arm64")
	xs, err := collectGoExterns(ir, a)
	if err != nil {
		t.Fatal(err)
	}
	asm := emitGoExternStubs(a, xs, false)
	for _, want := range []string{
		"str\tx8, ",          // sret
		"str\tx0, ",          // the indirect pointer
		"ldr\tx0, [x17, #0]", // fields through it
		"ldr\tx2, [x17, #16]",
		"str\tx1, ", // {i32, i32} spilled whole
		"ldr\tw3, ", // then one field per Go register
		"ldr\tw4, ",
		"tbz\tx0, #63, 1f",
		"str\tx0, [x17, #0]", // the Go results into the sret buffer
	} {
		if !strings.Contains(asm, want) {
			t.Fatalf("no %q in\n%s", want, asm)
		}
	}
}

// A descriptor that does not match the IR is an error, not a stub.
func TestGoExternMismatch(t *testing.T) {
	ir := externIR("main.G|i64|{16,8:p@0,i64@8}", "declare i64 @F(ptr, i64, i64)")
	a, _ := abiFor("amd64")
	if _, err := collectGoExterns(ir, a); err == nil || !strings.Contains(err.Error(), "more than the C one") {
		t.Fatalf("err %v", err)
	}
	ir = externIR("main.G|v|?", "declare void @F(i32)")
	if _, err := collectGoExterns(ir, a); err == nil || !strings.Contains(err.Error(), "no Go counterpart") {
		t.Fatalf("err %v", err)
	}
}

// An arm64 stub saves the AAPCS64 callee-saved registers in stp/ldp pairs,
// and falls back to str/ldr past the paired form's 504-byte reach.
func TestGoExternSavePairsArm64(t *testing.T) {
	a, _ := abiFor("arm64")
	small := externIR("main.G|i64|i64", "declare i64 @F(i64)")
	xs, err := collectGoExterns(small, a)
	if err != nil {
		t.Fatal(err)
	}
	asm := emitGoExternStubs(a, xs, false)
	for _, want := range []string{
		"stp\tx19, x20, [sp, #16]", // the save area starts above 8 + the 8-byte argument area
		"stp\tx21, x22, [sp, #32]",
		"stp\tx25, x26, [sp, #64]",
		"str\tx27, [sp, #80]", // the odd one out, and the class changes
		"stp\td8, d9, [sp, #88]",
		"stp\td14, d15, [sp, #136]",
		"ldp\tx19, x20, [sp, #16]",
		"ldr\tx27, [sp, #80]",
		"ldp\td14, d15, [sp, #136]",
	} {
		if !strings.Contains(asm, want) {
			t.Fatalf("no %q in\n%s", want, asm)
		}
	}
	if n := strings.Count(asm, "\tstp\t") + strings.Count(asm, "\tldp\t"); n != 18 {
		t.Fatalf("%d paired saves, want 18 (9 each way)", n)
	}

	// 60 i64 parameters: Go takes 9 in registers, so the argument area
	// pushes most of the save area out of the paired form's reach.
	var params []string
	desc := "main.G|i64"
	for i := 0; i < 60; i++ {
		params = append(params, "i64")
		desc += "|i64"
	}
	big := externIR(desc, "declare i64 @F("+strings.Join(params, ", ")+")")
	xs, err = collectGoExterns(big, a)
	if err != nil {
		t.Fatal(err)
	}
	asm = emitGoExternStubs(a, xs, false)
	for _, want := range []string{
		"stp\tx19, x20, [sp, #488]",
		"stp\tx21, x22, [sp, #504]",
		"str\tx23, [sp, #520]", // past the reach of stp
		"ldr\td15, [sp, #616]",
	} {
		if !strings.Contains(asm, want) {
			t.Fatalf("no %q in\n%s", want, asm)
		}
	}
}

// A call through a Go func value (CEGoFunc.cpp): the first C argument is the
// funcval. It goes to the closure context register, the others shift down
// to Go's first registers, and the call is indirect through the funcval's
// code word, with no relocation or wrapper record.
func TestGoFuncValStubs(t *testing.T) {
	for _, tc := range []struct {
		arch string
		want []string
	}{
		{"amd64", []string{"movq\t%rdi, %r15", "movq\t%rsi, %rax", "movq\t%rdx, %rbx",
			"movq\t%r15, %rdx", "call\t*(%rdx)", "movzbl\t%al, %eax"}},
		{"arm64", []string{"mov\tx26, x0", "ldr\tx17, [x26]", "blr\tx17", "uxtb\tw0, w0"}},
	} {
		ir := externIR("goc.funcval|i8|p|i64|p|f64",
			"declare zeroext i8 @F(ptr, i64 noundef, ptr noundef, double noundef)")
		a, _ := abiFor(tc.arch)
		xs, err := collectGoExterns(ir, a)
		if err != nil {
			t.Fatal(err)
		}
		if !xs[0].FuncVal {
			t.Fatalf("%s: not a funcval stub", tc.arch)
		}
		asm := emitGoExternStubs(a, xs, false)
		for _, w := range tc.want {
			if !strings.Contains(asm, w) {
				t.Fatalf("%s: no %q in\n%s", tc.arch, w, asm)
			}
		}
		if strings.Contains(asm, "goc.funcval") {
			t.Fatalf("%s: a direct call to the marker symbol:\n%s", tc.arch, asm)
		}
		tables, err := emitGoExternTables(a, xs)
		if err != nil {
			t.Fatal(err)
		}
		if strings.Contains(tables, "goc.funcval") {
			t.Fatalf("%s: tables name the marker symbol:\n%s", tc.arch, tables)
		}
	}
	// The func value must come first, as a pointer.
	a, _ := abiFor("amd64")
	if _, err := collectGoExterns(externIR("goc.funcval|i64|i64|p", "declare i64 @F(i64, ptr)"), a); err == nil {
		t.Fatal("a funcval stub without the value first was accepted")
	}
}

// A funcval stub with an sret result: the C ABI passes the sret pointer
// first (amd64 rdi, arm64 x8), the func value next.
func TestGoFuncValSret(t *testing.T) {
	for _, tc := range []struct{ arch, ctx string }{{"amd64", "movq\t%rsi, %r15"}, {"arm64", "mov\tx26, x0"}} {
		ir := externIR("goc.funcval|{24,8:i64@0,i64@8,i64@16}|p|i64",
			"%struct.big = type { i64, i64, i64 }\ndeclare void @F(ptr dead_on_unwind writable sret(%struct.big) align 8, ptr, i64 noundef)")
		a, _ := abiFor(tc.arch)
		if tc.arch == "arm64" {
			a.types = namedStructTypes(ir)
		}
		xs, err := collectGoExterns(ir, a)
		if err != nil {
			t.Fatalf("%s: %v", tc.arch, err)
		}
		if xs[0].Plan.RetMode != "sret" {
			t.Fatalf("%s: result mode %s", tc.arch, xs[0].Plan.RetMode)
		}
		if asm := emitGoExternStubs(a, xs, false); !strings.Contains(asm, tc.ctx) {
			t.Fatalf("%s: no %q in\n%s", tc.arch, tc.ctx, asm)
		}
	}
}
