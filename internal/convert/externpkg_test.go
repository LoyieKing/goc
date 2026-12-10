package convert

import (
	"testing"

	"github.com/LoyieKing/goc/internal/goobj"
)

func TestExternPkgSet(t *testing.T) {
	m, err := externPkgSet(" lib_add3=example.com/m/lib  lib_counter=example.com/m/lib ")
	if err != nil {
		t.Fatal(err)
	}
	if len(m) != 2 || m["lib_add3"] != "example.com/m/lib" || m["lib_counter"] != "example.com/m/lib" {
		t.Fatalf("got %v", m)
	}
	for _, bad := range []string{"noeq", "=pkg", "name="} {
		if _, err := externPkgSet(bad); err == nil {
			t.Errorf("%q: no error", bad)
		}
	}
}

// An undefined C name another package defines resolves in that package:
// a goabi body (".impl", ABI0) and a plain symbol (data) alike. Other
// names stay in this package.
func TestResolveCNameExternPkg(t *testing.T) {
	meta, _, err := resolve("", "")
	if err != nil {
		t.Skip(err)
	}
	ctxt, err := goobj.NewLink(meta, "arm64", "example.com/m/lib2")
	if err != nil {
		t.Fatal(err)
	}
	c := &converter{pkg: "example.com/m/lib2", ctxt: ctxt, libcallImpl: map[string]bool{},
		goName: map[string]string{}, abiByGoSym: map[string]goobj.ABI{},
		externPkg: map[string]string{"lib_add3": "example.com/m/lib", "lib_counter": "example.com/m/lib"}}
	for _, tc := range []struct{ in, want string }{
		{"lib_add3.impl", "example.com/m/lib.lib_add3.impl"},
		{"lib_counter", "example.com/m/lib.lib_counter"},
		{"local_fn.impl", "example.com/m/lib2.local_fn.impl"},
		{"runtime.morestack_noctxt", "runtime.morestack_noctxt"},
	} {
		if got := c.resolveCName(tc.in).Name; got != tc.want {
			t.Errorf("%s: got %s, want %s", tc.in, got, tc.want)
		}
	}
}
