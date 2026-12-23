package convert

import (
	"debug/elf"
	"encoding/binary"
	"fmt"
	"path"
	"regexp"
	"sort"
	"strings"

	"github.com/LoyieKing/goc/internal/gocobj"
	"github.com/LoyieKing/goc/internal/goobj"
)

// rela is one ELF RELA entry.
type rela struct {
	Off  uint64
	Type uint32
	Sym  uint32
	Add  int64
}

// fn is one function of the object: its table record, where its bytes are
// in the ELF and its Go symbol.
type fn struct {
	tab  *gocobj.Func
	sec  int    // ELF section index
	off  uint64 // offset in the section
	name string // ELF name
	sym  *goobj.Sym
	abi  goobj.ABI
	weak bool // DUPOK (weak.go)
	stub bool // of a __go_extern declaration: DUPOK in its package
	drop bool // a weak definition a strong one replaces: sym is that one
}

type converter struct {
	path, pkg, tu string
	arm64         bool
	// pairedADRP: every ADRP must sit right before its low-12 instruction
	// (darwin/arm64: cgo links externally, and Go resolves split halves
	// against its own layout, which the external linker then changes).
	pairedADRP  bool
	libcallImpl map[string]bool // libcalls whose definition is <name>.impl
	// externPkg: undefined C names another package of the program defines
	// (goc go), resolved in that package instead of this one; also WeakPkg,
	// NoPkg and weak names with a strong definition (weak.go).
	externPkg  map[string]string
	f          *gocobj.File
	ef         *elf.File
	syms       []elf.Symbol
	relaOf     map[int]*elf.Section // the relocations of a section
	ctxt       *goobj.Link
	fns        []*fn
	byName     map[string]*fn
	bySec      map[int][]*fn // sorted by offset
	abiByGoSym map[string]goobj.ABI
	goName     map[string]string  // ELF name -> Go name
	dataSym    map[int]*goobj.Sym // ELF symbol index -> per-name data symbol
	secSym     map[int]*goobj.Sym // ELF section index -> section copy
	gotSyms    map[string]*goobj.Sym
	alias      map[string]string // second names in this object (alias.go)
	shared     map[int]spans     // static data with a global name, by section
}

var (
	tuCharRE   = regexp.MustCompile(`[^A-Za-z0-9_]`)
	tuSuffixRE = regexp.MustCompile(`\.(c|goc|ll|bc)$`)
)

// tuTag is the translation-unit tag that qualifies internal C names and the
// section copies: the source basename with every character outside
// [A-Za-z0-9_] replaced by '_'.
func tuTag(f *gocobj.File) string {
	if len(f.Files) == 0 || f.Files[0] == "" {
		return "tu"
	}
	return tuSuffixRE.ReplaceAllString(tuCharRE.ReplaceAllString(path.Base(f.Files[0]), "_"), "")
}

// LibcallImpl: LLVM may synthesize a libcall after the IR-level Go ABI
// rename, so that reference is bare even if the defining TU emitted
// <name>.impl. The QJS build supplies the eligible names (space separated)
// from its shim object; without that explicit contract keep the core
// integer libcalls.
func libcallSet(names string) map[string]bool {
	if names != "" {
		out := map[string]bool{}
		for _, name := range strings.Fields(names) {
			out[name] = true
		}
		return out
	}
	return map[string]bool{
		"memcpy": true, "memmove": true, "memset": true, "memcmp": true,
		"bcmp": true, "strlen": true, "strcpy": true, "strcmp": true,
		"vsnprintf": true,
	}
}

func newConverter(p string, f *gocobj.File, pkg, goos, goarch, libcalls, tu string, externPkg map[string]string) (*converter, error) {
	want := map[string]elf.Machine{"amd64": elf.EM_X86_64, "arm64": elf.EM_AARCH64}[goarch]
	if want == 0 {
		return nil, fmt.Errorf("GOARCH=%s: only amd64 and arm64 objects are converted", goarch)
	}
	ef, err := elf.Open(p)
	if err != nil {
		return nil, err
	}
	if ef.Machine != want {
		return nil, fmt.Errorf("%s: ELF machine %v, want %v for GOARCH=%s", p, ef.Machine, want, goarch)
	}
	syms, err := gocobj.ELFSymbols(ef)
	if err != nil {
		return nil, err
	}
	c := &converter{path: p, libcallImpl: libcallSet(libcalls), externPkg: externPkg, arm64: goarch == "arm64",
		pairedADRP: goos == "darwin" && goarch == "arm64", pkg: pkg, tu: tuTag(f), f: f, ef: ef, syms: syms,
		byName: map[string]*fn{}, bySec: map[int][]*fn{}, abiByGoSym: map[string]goobj.ABI{},
		goName: map[string]string{}, dataSym: map[int]*goobj.Sym{}, secSym: map[int]*goobj.Sym{},
		gotSyms: map[string]*goobj.Sym{}, relaOf: gocobj.ELFRelas(ef), alias: Aliases(syms), shared: map[int]spans{}}
	if tu != "" {
		c.tu = tu
	}
	elfFn := map[string]elf.Symbol{}
	for _, s := range syms {
		if elf.ST_TYPE(s.Info) == elf.STT_FUNC && s.Section != elf.SHN_UNDEF && int(s.Section) < len(ef.Sections) {
			elfFn[s.Name] = s
		}
	}
	weakThunk := c.weakThunks(elfFn)
	// Every file that declares a Go function has its stub, the same in all.
	stubs := map[string]bool{}
	for _, w := range f.Wrappers {
		if strings.HasSuffix(w.Target, ".goabi") {
			stubs[w.Sym] = true
		}
	}
	for i := range f.Funcs {
		t := &f.Funcs[i]
		s, ok := elfFn[t.Name]
		if !ok {
			return nil, fmt.Errorf("%s: no ELF function symbol", t.Name)
		}
		if t.TextSize > s.Size {
			return nil, fmt.Errorf("%s: table size %d exceeds ELF size %d", t.Name, t.TextSize, s.Size)
		}
		x := &fn{tab: t, sec: int(s.Section), off: s.Value, name: t.Name, abi: goobj.ABIInternal, stub: stubs[t.Name]}
		gn := pkg + "." + t.Name
		if t.Kind == 0 {
			if t.Flags&gocobj.FuncInternal != 0 {
				gn = pkg + "." + c.tu + "." + t.Name
			}
			if t.ABI == 0 {
				x.abi = goobj.ABI0
			}
		}
		if thunk := weakThunk[t.Name]; thunk || t.Kind == 0 && elf.ST_BIND(s.Info) == elf.STB_WEAK {
			x.weak = true
			gn = c.nameWeak(x, thunk)
		}
		c.goName[t.Name] = gn
		c.abiByGoSym[gn] = x.abi
		c.fns = append(c.fns, x)
		c.byName[t.Name] = x
		c.bySec[x.sec] = append(c.bySec[x.sec], x)
	}
	for _, l := range c.bySec {
		sort.Slice(l, func(i, j int) bool { return l[i].off < l[j].off })
	}
	return c, nil
}

func (c *converter) symabis() string {
	var b strings.Builder
	for _, x := range c.fns {
		if x.drop {
			continue
		}
		a := "ABIInternal"
		if x.abi == goobj.ABI0 {
			a = "ABI0"
		}
		fmt.Fprintf(&b, "def %s %s\n", c.goName[x.name], a)
	}
	return b.String()
}

func (c *converter) relas(sec int) ([]rela, error) {
	rs := c.relaOf[sec]
	if rs == nil {
		return nil, nil
	}
	d, err := rs.Data()
	if err != nil {
		return nil, err
	}
	out := make([]rela, 0, len(d)/24)
	for i := 0; i+24 <= len(d); i += 24 {
		info := binary.LittleEndian.Uint64(d[i+8:])
		out = append(out, rela{Off: binary.LittleEndian.Uint64(d[i:]), Type: uint32(info), Sym: uint32(info >> 32),
			Add: int64(binary.LittleEndian.Uint64(d[i+16:]))})
	}
	return out, nil
}

func (c *converter) isText(sec int) bool {
	return sec > 0 && sec < len(c.ef.Sections) && c.ef.Sections[sec].Flags&elf.SHF_EXECINSTR != 0
}

// resolveText maps an address in a text section to the enclosing function
// and the offset in it. An address outside every function is the address of
// one plus a constant, which code that rounds the address or compares it with
// a constant has (f - 1 > 78): of the next function, with a negative offset,
// or of the last one.
func (c *converter) resolveText(sec int, at int64) (*goobj.Sym, int64) {
	l := c.bySec[sec]
	if at < 0 && len(l) > 0 {
		return l[0].sym, at - int64(l[0].off)
	}
	addr := uint64(at)
	for _, x := range l {
		if addr >= x.off && addr < x.off+x.tab.TextSize {
			if addr == x.off && strings.HasPrefix(x.sym.Name, c.pkg+".") {
				base := strings.TrimPrefix(x.sym.Name, c.pkg+".")
				if c.libcallImpl[base] && !x.weak {
					impl := c.pkg + "." + base + ".impl"
					if ab, ok := c.abiByGoSym[impl]; ok && ab == goobj.ABI0 {
						// A same-TU ELF call or function pointer resolves by
						// address to the Go thunk. C uses the SysV body.
						return c.ctxt.LookupABI(impl, goobj.ABI0), 0
					}
				}
			}
			return x.sym, int64(addr - x.off)
		}
	}
	for _, x := range l {
		if x.off > addr {
			return x.sym, -int64(x.off - addr)
		}
	}
	if n := len(l); n > 0 {
		return l[n-1].sym, int64(addr - l[n-1].off)
	}
	return nil, 0
}

// resolveCName maps a C symbol name (an undefined ELF symbol) to the Go
// symbol that defines it. The goabi rename appends ".impl" to C-side
// declarations: a C function with an ABI0 body resolves to
// "<pkg>.<base>.impl", anything else to the package-qualified name.
func (c *converter) resolveCName(name string) *goobj.Sym {
	ctxt := c.ctxt
	name = strings.TrimSuffix(name, "@plt")
	if strings.HasSuffix(name, ".goabi") {
		// Inline C wrappers may call a Go function explicitly after restoring
		// g in R14. The suffix names the relocation ABI, not the Go symbol.
		return ctxt.LookupABI(strings.TrimSuffix(name, ".goabi"), goobj.ABIInternal)
	}
	if c.externPkg[cName(name)] == NoPkg {
		return nullSym
	}
	if _, sym, ok := c.extern(name); ok && strings.HasSuffix(sym, ".impl") {
		pkg, _, _ := c.extern(name)
		return ctxt.LookupABI(pkg+"."+sym, goobj.ABI0)
	}
	if c.libcallImpl[name] {
		pkg := c.pkg
		if p, _, ok := c.extern(name); ok {
			pkg = p
		}
		return ctxt.LookupABI(pkg+"."+name+".impl", goobj.ABI0)
	}
	if g, ok := c.goName[name]; ok {
		name = g
	}
	if ab, ok := c.abiByGoSym[name]; ok {
		return ctxt.LookupABI(name, ab)
	}
	if name == "llvm.trap" || name == "llvm.trap.impl" {
		return ctxt.Lookup("runtime.abort")
	}
	if name == "" || strings.HasPrefix(name, c.pkg+".") {
		return ctxt.Lookup(name)
	}
	base, suffix := name, ""
	if strings.HasSuffix(base, ".impl") {
		base, suffix = strings.TrimSuffix(base, ".impl"), ".impl"
	}
	if strings.Contains(base, ".") {
		return ctxt.Lookup(name) // Go/runtime symbol: verbatim
	}
	pkg := c.pkg
	if p, sym, ok := c.extern(base); ok {
		pkg, base = p, strings.TrimSuffix(sym, ".impl")
	}
	if suffix == ".impl" || c.libcallImpl[base] {
		return ctxt.LookupABI(pkg+"."+base+".impl", goobj.ABI0)
	}
	return ctxt.Lookup(pkg + "." + base + suffix)
}

// externPkgSet parses "name=pkg name=pkg#symbol ..." (-extern-pkg).
func externPkgSet(s string) (map[string]string, error) {
	m := map[string]string{}
	for _, w := range strings.Fields(s) {
		name, pkg, ok := strings.Cut(w, "=")
		if !ok || name == "" || pkg == "" {
			return nil, fmt.Errorf("-extern-pkg: %q is not name=package", w)
		}
		m[name] = pkg
	}
	return m, nil
}

func pcRelELF(t uint32) bool {
	switch elf.R_X86_64(t) {
	case elf.R_X86_64_PC32, elf.R_X86_64_PLT32, elf.R_X86_64_GOTPCREL, elf.R_X86_64_GOTPCRELX, elf.R_X86_64_REX_GOTPCRELX:
		return true
	}
	return false
}

// resolveTarget maps an ELF relocation to a Go symbol and the offset of the
// referenced address from that symbol's start (PC-relative forms lose their
// -4: Go's R_PCREL/R_CALL subtract the field width themselves).
func (c *converter) resolveTarget(r rela) (*goobj.Sym, int64, string) {
	abs := r.Add
	if !c.arm64 && pcRelELF(r.Type) {
		abs += 4
	}
	if r.Sym == 0 || int(r.Sym-1) >= len(c.syms) {
		return nil, 0, ""
	}
	es := c.syms[r.Sym-1]
	sec := int(es.Section)
	switch {
	case es.Section == elf.SHN_UNDEF:
		return c.resolveCName(es.Name), abs, es.Name
	case c.isText(sec):
		// Section symbol (value 0) or a named label: fold into the function.
		ts, delta := c.resolveText(sec, int64(es.Value)+abs)
		return ts, delta, es.Name
	default:
		if ls, ok := c.dataSym[int(r.Sym-1)]; ok {
			return ls, abs, es.Name
		}
		if ls, ok := c.secSym[sec]; ok {
			if at := int64(es.Value) + abs; at >= 0 {
				if r, ok := c.shared[sec].at(uint64(at)); ok {
					return r.sym, at - int64(r.start), es.Name
				}
			}
			return ls, int64(es.Value) + abs, es.Name
		}
		return nil, 0, es.Name
	}
}

// gotSlot materializes a Go data word holding the target address for a
// GOTPCREL reference, which is then made PC-relative to that word.
func (c *converter) gotSlot(target *goobj.Sym, add int64) *goobj.Sym {
	key := fmt.Sprintf("%s+%d", target.Name, add)
	if ls, ok := c.gotSyms[key]; ok {
		return ls
	}
	if target == nullSym {
		return c.nullSlot()
	}
	ls := c.ctxt.Lookup("goc.got." + c.pkg + "." + c.tu + "." + sanitize(target.Name))
	ls.Kind = "SDATA"
	if err := c.ctxt.Globl(ls, 8, goobj.NOPTR); err != nil {
		fatalf("%v", err)
	}
	ls.WriteInt(0, 8, 0) // the reloc needs bytes to land in
	ls.AddRel(goobj.Reloc{Off: 0, Siz: 8, Type: "R_ADDR", Add: add, Sym: target})
	c.gotSyms[key] = ls
	return ls
}

func sanitize(name string) string {
	out := []byte(name)
	for i, ch := range out {
		if !(ch == '_' || ch == '.' || ch == '$' || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) {
			out[i] = '_'
		}
	}
	return string(out)
}

// textSecs returns the text section indices in ascending order. Go map
// iteration is random, and the order in which this converter creates
// symbols (GOT slots, section copies) decides their index in the object:
// every walk that can create a symbol must be in a fixed order.
func (c *converter) textSecs() []int { return sortedKeys(c.bySec) }

func sortedKeys[V any](m map[int]V) []int {
	ks := make([]int, 0, len(m))
	for k := range m {
		ks = append(ks, k)
	}
	sort.Ints(ks)
	return ks
}

func splitFields(s string) []string { return strings.Fields(s) }
func splitComma(s string) []string  { return strings.Split(s, ",") }
