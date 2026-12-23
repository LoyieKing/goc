package main

import (
	"fmt"
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"testing"
)

func set(names ...string) map[string]bool {
	m := map[string]bool{}
	for _, n := range names {
		m[n] = true
	}
	return m
}

// Which definition of a C symbol a package gets.
func TestExterns(t *testing.T) {
	a := &cUnit{pkg: "a", symSet: symSet{strong: set("both", "own", "onlyA", "mine", "first", "second"), weak: set("inl", "mine", "third"),
		refs: map[string]bool{"second": true}, alias: map[string]string{"second": "first", "third": "first"}}}
	b := &cUnit{pkg: "b", symSet: symSet{strong: set("own", "twice"), weak: set("inl", "both"),
		refs: map[string]bool{"both": true, "own": true, "onlyA": true, "nowhere": true, "maybe": false, "inlUsed": true, "second": true, "third": true}}}
	c := &cUnit{pkg: "c", symSet: symSet{weak: set("inlUsed", "maybe2"), refs: map[string]bool{"maybe2": false}}}
	units := []*cUnit{a, b, c}
	for _, x := range []struct {
		u    *cUnit
		want map[string]string
	}{
		{a, map[string]string{
			"mine":   "a",       // strong and weak in one package
			"second": "a#first", // aliases, seen by another object of the package
			"third":  "a#first",
		}},
		{b, map[string]string{
			"both":    "a",        // weak here, strong there
			"onlyA":   "a",        // undefined here, strong there
			"inlUsed": "goc.weak", // undefined here, weak there
			"maybe":   "-",        // a weak reference to nothing
			"second":  "a#first",  // an alias there
			"third":   "a#first",  // a weak one
			// own: defined here; nowhere: left to the Go linker's error
		}},
		{c, map[string]string{"maybe2": "goc.weak"}},
	} {
		got, err := x.u.externs(newProgram(units))
		if err != nil || !reflect.DeepEqual(got, x.want) {
			t.Errorf("%s: %v %v, want %v", x.u.pkg, got, err, x.want)
		}
	}
	d := &cUnit{pkg: "d", symSet: symSet{weak: set("own")}}
	if _, err := d.externs(newProgram(append(units, d))); err == nil || err.Error() != "d uses C symbol own, which a, b all define" {
		t.Errorf("two strong definitions: %v", err)
	}
}

// -objects FILE stands for the words in the file: the way around Linux's limit
// of 128 KiB for one argument, which -toolexec is. What follows "--" is the
// command of the Go toolchain and stays as it is.
func TestExpandFiles(t *testing.T) {
	want := []string{"-resolved", "-pkg", "x"}
	for i := 0; i < 5000; i++ {
		want = append(want, fmt.Sprintf("/a/directory/with/quite/a/long/name/%04d.goobj", i))
	}
	list := filepath.Join(t.TempDir(), "objects")
	if err := os.WriteFile(list, []byte(strings.Join(want, "\n")+"\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	got, err := expandFiles([]string{"-objects", list, "last.goobj", "--", "compile", "-objects", "none"})
	if want := append(want, "last.goobj", "--", "compile", "-objects", "none"); err != nil || !reflect.DeepEqual(got, want) {
		t.Errorf("%d words (%v), want %d", len(got), err, len(want))
	}
	for _, bad := range [][]string{{"-objects"}, {"-objects", list + ".missing"}} {
		if _, err := expandFiles(bad); err == nil {
			t.Errorf("%v was accepted", bad)
		}
	}
}

// The Go file that runs a package's global constructors: first in the
// command line, in priority order, by file within one priority.
func TestHooks(t *testing.T) {
	dir := t.TempDir()
	write := func(name, text string) string {
		p := filepath.Join(dir, name)
		if err := os.WriteFile(p, []byte(text), 0o644); err != nil {
			t.Fatal(err)
		}
		return p
	}
	write("a.symabis", "def x.__goc_ctor_65535_a_cc ABIInternal\ndef x.__goc_ctor_65535_a_cc.impl ABI0\ndef x.f ABIInternal\n")
	write("b.symabis", "def x.__goc_ctor_65535_b_cc ABIInternal\ndef x.__goc_ctor_00101_b_cc ABIInternal\n")
	write("rt.symabis", "def x.__goc_tls_reap ABIInternal\n")
	src := write("z.go", "package zed\n")
	objs := []string{filepath.Join(dir, "a.goobj"), filepath.Join(dir, "b.goobj"), filepath.Join(dir, "rt.goobj")}

	args := []string{"-p", "x", "-o", "out.a", src}
	out, err := withHooks(args, "x", objs, dir)
	if err != nil {
		t.Fatal(err)
	}
	hooks := filepath.Join(dir, "goc_cxx_hooks.go")
	if want := []string{"-p", "x", "-o", "out.a", hooks, src}; !reflect.DeepEqual(out, want) {
		t.Fatalf("command %v, want %v", out, want)
	}
	b, err := os.ReadFile(hooks)
	if err != nil {
		t.Fatal(err)
	}
	text := string(b)
	last := -1
	for _, s := range []string{"package zed\n", "func __goc_tls_reap()\n", "func __goc_start_reaper() { go __goc_tls_reap() }",
		"\t__goc_ctor_00101_b_cc()\n", "\t__goc_ctor_65535_a_cc()\n", "\t__goc_ctor_65535_b_cc()\n"} {
		i := strings.Index(text, s)
		if i <= last {
			t.Errorf("%q is missing or out of order in\n%s", s, text)
		}
		last = i
	}

	// Another package, and one with nothing to run, are left alone.
	if out, err := withHooks(args, "y", objs, dir); err != nil || !reflect.DeepEqual(out, args) {
		t.Errorf("package y: %v %v", out, err)
	}
	if _, err := withHooks(append([]string{"-complete"}, args...), "x", objs, dir); err == nil {
		t.Error("a package without assembly was accepted")
	}
}
