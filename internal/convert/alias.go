package convert

import (
	"debug/elf"
	"sort"
	"strings"

	"github.com/LoyieKing/goc/internal/goobj"
)

// Second names: C's __attribute__((alias)), for data and for variadic
// functions (goc-cxx turns other function aliases into functions). In ELF two
// symbols then have one address. A Go symbol owns its bytes, so there is no
// second name for them: every reference to the second name, in any object of
// the program, has to go to the first. In the object that defines the alias
// the converter does that itself; for the others goc go (or goc resolve) says
// -extern-pkg NAME=package#FIRST.

// AliasSep separates the package from the symbol in an -extern-pkg value
// whose symbol has another name.
const AliasSep = "#"

// AliasTarget is the -extern-pkg value for a name that is a second name of
// the symbol first in pkg.
func AliasTarget(pkg, first string) string { return pkg + AliasSep + first }

// ImplTarget is the -extern-pkg value for a function that code generation
// calls by its plain name (fmod for frem) and that has a Go ABI thunk under
// that name: C code has to reach the body.
func ImplTarget(target, name string) string {
	if strings.Contains(target, AliasSep) {
		return target + ".impl"
	}
	return AliasTarget(target, name+".impl")
}

// place is where a symbol starts.
type place struct {
	sec   elf.SectionIndex
	value uint64
}

// noSection: gocobj.ELFSymbols moves SHN_ABS and the like above it.
const noSection = elf.SectionIndex(1 << 30)

func atPlace(s elf.Symbol) (place, bool) {
	if s.Section == elf.SHN_UNDEF || s.Section >= noSection || s.Size == 0 || s.Name == "" {
		return place{}, false
	}
	switch elf.ST_TYPE(s.Info) {
	case elf.STT_OBJECT, elf.STT_NOTYPE, elf.STT_FUNC:
		return place{s.Section, s.Value}, true
	}
	return place{}, false
}

// Aliases maps the second names in an object's symbol table to the first.
// First is a strong symbol if there is one at the address, and the larger
// one of two.
func Aliases(syms []elf.Symbol) map[string]string {
	better := func(a, b elf.Symbol) bool {
		if x, y := elf.ST_BIND(a.Info) == elf.STB_GLOBAL, elf.ST_BIND(b.Info) == elf.STB_GLOBAL; x != y {
			return x
		}
		if a.Size != b.Size {
			return a.Size > b.Size
		}
		return a.Name < b.Name
	}
	first := map[place]elf.Symbol{}
	shared := false
	each := func(f func(place, elf.Symbol)) {
		for _, s := range syms {
			if b := elf.ST_BIND(s.Info); b != elf.STB_GLOBAL && b != elf.STB_WEAK {
				continue
			}
			if p, ok := atPlace(s); ok {
				f(p, s)
			}
		}
	}
	each(func(p place, s elf.Symbol) {
		old, ok := first[p]
		shared = shared || ok
		if !ok || better(s, old) {
			first[p] = s
		}
	})
	if !shared {
		return nil
	}
	out := map[string]string{}
	each(func(p place, s elf.Symbol) {
		if f := first[p]; f.Name != s.Name {
			out[s.Name] = f.Name
		}
	})
	return out
}

// extern is where -extern-pkg says a C name is defined: the package, and the
// name of the symbol there.
func (c *converter) extern(name string) (pkg, sym string, ok bool) {
	v, ok := c.externPkg[name]
	if !ok {
		return "", "", false
	}
	if pkg, sym, ok := strings.Cut(v, AliasSep); ok {
		return pkg, sym, true
	}
	return v, name, true
}

// span is a stretch of a section that belongs to a symbol; sym is nil when
// the symbol is defined elsewhere.
type span struct {
	start, end uint64
	sym        *goobj.Sym
}

type spans []span

func (s spans) sort() {
	sort.SliceStable(s, func(i, j int) bool { return s[i].start < s[j].start })
}

// at finds the span around off.
func (s spans) at(off uint64) (span, bool) {
	i := sort.Search(len(s), func(i int) bool { return s[i].start > off })
	// Symbols of one section do not overlap (aliases are left out), but an
	// alias may start inside another symbol: look a little further back.
	for j := i - 1; j >= 0 && j >= i-4; j-- {
		if off < s[j].end {
			return s[j], true
		}
	}
	return span{}, false
}
