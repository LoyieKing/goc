package convert

import (
	"crypto/sha256"
	"debug/elf"
	"encoding/hex"
	"strings"

	"github.com/LoyieKing/goc/internal/goobj"
)

// Weak definitions: __attribute__((weak)), and what C++ emits in every file
// that uses it (inline functions, template instances, vtables, inline
// variables, function-local statics of inline functions and their guards).
//
// One copy per program is kept, by the Go linker's DUPOK: a weak symbol
// NAME becomes WeakPkg.NAME, without the package, in every object. The Go
// linker cannot also let a strong definition win: it keeps a DUPOK symbol it
// has already loaded when a strong one of the same name follows. So the
// strong one has its usual name, package.NAME, and whoever knows all objects
// of the program (goc go) says with -extern-pkg NAME=package that it exists;
// the weak definitions of NAME are then left out and every reference goes
// to the strong one.
const (
	// WeakPkg is the "package" of the weak symbols that have no strong
	// definition: -extern-pkg NAME=goc.weak resolves an undefined NAME there.
	WeakPkg = "goc.weak"
	// NoPkg marks an undefined weak reference no package defines: its
	// address is 0.
	NoPkg = "-"
)

// cName is the C name of an ELF symbol: without the suffix of a Go-callable
// function's C body.
func cName(name string) string { return strings.TrimSuffix(name, ".impl") }

// strongPkg is the package with a strong definition of the weak symbol name,
// or "".
func (c *converter) strongPkg(name string) string {
	if p, _, _ := c.extern(cName(name)); p != WeakPkg && p != NoPkg {
		return p
	}
	return ""
}

// nameWeak gives the weak function x (or the Go ABI thunk of one) its Go
// name, or leaves it out.
func (c *converter) nameWeak(x *fn, thunk bool) string {
	strong := c.strongPkg(x.name)
	if thunk {
		// Go calls C through a symbol of its own package. Every object of the
		// package with the weak function has the same thunk; a strong
		// definition in the package brings its own.
		x.drop = strong == c.pkg
		return c.pkg + "." + x.name
	}
	if strong != "" {
		x.drop = true
		return strong + "." + x.name
	}
	return WeakPkg + "." + x.name
}

// weakThunks are the Go ABI thunks of weak functions.
func (c *converter) weakThunks(elfFn map[string]elf.Symbol) map[string]bool {
	m := map[string]bool{}
	for _, w := range c.f.Wrappers {
		if t, ok := elfFn[w.Target]; ok && elf.ST_BIND(t.Info) == elf.STB_WEAK {
			m[w.Sym] = true
		}
	}
	return m
}

// dataName is the Go name and flags of a global data symbol; define is false
// for a weak one that a strong definition replaces.
func (c *converter) dataName(es elf.Symbol) (name string, flags int, define bool) {
	if first := c.alias[es.Name]; first != "" && c.strongHere(first) {
		if p := c.strongPkg(es.Name); p != "" && elf.ST_BIND(es.Info) == elf.STB_WEAK {
			_, sym, _ := c.extern(es.Name)
			return p + "." + sym, 0, false
		}
		return c.pkg + "." + first, 0, false
	}
	if elf.ST_BIND(es.Info) != elf.STB_WEAK {
		return c.pkg + "." + es.Name, goobj.NOPTR, true
	}
	if strings.HasPrefix(es.Name, "goc.") {
		// goc's own (the --fast-stack-alloca pool and its cursor): one per
		// program, under the name the passes use.
		return es.Name, goobj.NOPTR | goobj.DUPOK, true
	}
	if p := c.strongPkg(es.Name); p != "" {
		_, sym, _ := c.extern(es.Name)
		return p + "." + sym, 0, false
	}
	return WeakPkg + "." + es.Name, goobj.NOPTR | goobj.DUPOK, true
}

// strongHere reports whether this object has a strong definition of name.
func (c *converter) strongHere(name string) bool {
	for _, s := range c.syms {
		if s.Name == name && s.Section != elf.SHN_UNDEF {
			return elf.ST_BIND(s.Info) == elf.STB_GLOBAL
		}
	}
	return false
}

// mapName names a stack map. Those of a weak function are named by their
// content: the copies of the function in two objects may differ (the
// optimizer saw different callees), and the linker chooses each DUPOK symbol
// on its own, so a map named after the function could be the other copy's.
func (c *converter) mapName(x *fn, kind string, blob []byte) string {
	if !x.weak {
		return "gclocals.goc." + x.sym.Name + "." + kind
	}
	sum := sha256.Sum256(blob)
	return "gclocals.goc.sha256." + hex.EncodeToString(sum[:16])
}

// nullSym stands for an undefined weak reference that nothing defines.
var nullSym = &goobj.Sym{Name: "goc.null"}

// nullSlot is a GOT slot that holds 0.
func (c *converter) nullSlot() *goobj.Sym {
	ls := c.ctxt.Lookup("goc.nullslot")
	if ls.Size == 0 {
		ls.Kind = "SDATA"
		if err := c.ctxt.Globl(ls, 8, goobj.NOPTR|goobj.DUPOK); err != nil {
			fatalf("%v", err)
		}
		ls.WriteInt(0, 8, 0)
	}
	return ls
}
