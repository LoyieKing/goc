package lower

import "testing"

// The attribute goes right after the parameters, whatever follows them.
func TestNoRealign(t *testing.T) {
	const a = ` "no-realign-stack"`
	for _, l := range [][2]string{
		{`define void @f() {`, `define void @f()` + a + ` {`},
		{`define i32 @f(i32 noundef %0) #0 !dbg !5 {`, `define i32 @f(i32 noundef %0)` + a + ` #0 !dbg !5 {`},
		{`define linkonce_odr void @_Z1fIiEvv() unnamed_addr #1 comdat align 2 {`,
			`define linkonce_odr void @_Z1fIiEvv() unnamed_addr` + a + ` #1 comdat align 2 {`},
		{`define internal void @g() local_unnamed_addr addrspace(0) #1 section ".text.startup" gc "x" personality ptr @p {`,
			`define internal void @g() local_unnamed_addr addrspace(0)` + a + ` #1 section ".text.startup" gc "x" personality ptr @p {`},
		{`define void @"a(b)"(ptr sret(%"class.T<(1)>") align 8 %0, ptr byval({ i8, i8 }) %1) comdat($"a(b)") prologue i32 1 {`,
			`define void @"a(b)"(ptr sret(%"class.T<(1)>") align 8 %0, ptr byval({ i8, i8 }) %1)` + a + ` comdat($"a(b)") prologue i32 1 {`},
		{`declare void @h() #2`, `declare void @h() #2`},
	} {
		if got := noRealign(l[0]); got != l[1] {
			t.Errorf("noRealign:\n got %s\nwant %s", got, l[1])
		}
	}
}

func TestCxxBaseName(t *testing.T) {
	for sym, want := range map[string]string{
		"_Z3addii":        "add",
		"_ZL3addii":       "add",
		"_ZN2ns3addEii":   "add",
		"_ZNK2ns1T3addEi": "add",
		"_ZN2ns1TC1Ev":    "",
		"_Z3maxIiET_S0_":  "max",
		"_ZplR1AS0_":      "",
		"add":             "",
		"_Z99add":         "",
	} {
		if got := cxxBaseName(sym); got != want {
			t.Errorf("cxxBaseName(%s) = %q, want %q", sym, got, want)
		}
	}
	for name, want := range map[string]bool{"_Z3addii": true, "_GLOBAL__sub_I_a.cc": true,
		"__cxx_global_var_init.1": true, "__tls_init": true, "__cxa_atexit": false, "main": false} {
		if cxxLinkage(name) != want {
			t.Errorf("cxxLinkage(%s) = %v", name, !want)
		}
	}
}
