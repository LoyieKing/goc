package lower

import (
	"encoding/json"
	"errors"
	"fmt"
	"go/ast"
	"go/parser"
	"go/token"
	"go/types"
	"os"
	"sort"
	"strings"
)

// Go calls a C function through a declaration without a body, written by
// hand. Nothing in the toolchain compares it with the C function: a wrong one
// builds and then passes garbage. CheckGoDecls compares where Go's compiler
// puts each argument and result of the declaration (ABIInternal, from the Go
// types) with where the thunk of the C function takes them from
// (goabi.json).

// goPiece is one register or stack word of a Go declaration.
type goPiece struct {
	LL   string
	At   loc
	What string // "parameter 2 (p Point)"
}

// CheckGoDecls checks the bodyless functions of a package's Go files against
// its C functions (the goabi.json of each C file). A declaration that uses a
// type of another package is checked only as far as its size does not depend
// on it, that is, behind a pointer; otherwise it is skipped.
func CheckGoDecls(goFiles, abiFiles []string, arch string) error {
	a, err := abiFor(arch)
	if err != nil {
		return err
	}
	funcs, reasons := map[string]goFuncJSON{}, map[string]string{}
	mangled := map[string]string{} // C++ functions by unqualified and by mangled name
	for _, p := range abiFiles {
		b, err := os.ReadFile(p)
		if err != nil {
			return err
		}
		var f goABIFile
		if err := json.Unmarshal(b, &f); err != nil {
			return fmt.Errorf("%s: %v", p, err)
		}
		for _, fn := range f.Functions {
			funcs[fn.Name] = fn
		}
		for name, why := range f.Reasons {
			reasons[name] = why
		}
		for _, name := range f.Cxx {
			mangled[name] = name
			if base := cxxBaseName(name); base != "" {
				mangled[base] = name
			}
		}
	}
	fset := token.NewFileSet()
	var files []*ast.File
	for _, p := range goFiles {
		f, err := parser.ParseFile(fset, p, nil, parser.ParseComments|parser.SkipObjectResolution)
		if err != nil {
			return nil // go build reports it
		}
		files = append(files, f)
	}
	sizes := types.SizesFor("gc", arch)
	conf := types.Config{
		Importer: unsafeOnly{}, Sizes: sizes, IgnoreFuncBodies: true,
		Error: func(error) {}, // other packages' types are missing; go build reports real errors
	}
	info := &types.Info{Defs: map[*ast.Ident]types.Object{}}
	conf.Check("p", fset, files, info)
	var errs []error
	for _, f := range files {
		linked := linknames(f)
		for _, d := range f.Decls {
			fd, ok := d.(*ast.FuncDecl)
			if !ok || fd.Body != nil || fd.Recv != nil || linked[fd.Name.Name] {
				continue
			}
			name := fd.Name.Name
			complain := func(why string) {
				errs = append(errs, fmt.Errorf("%s: %s", fset.Position(fd.Name.Pos()), why))
			}
			if why, ok := reasons[name]; ok {
				complain(fmt.Sprintf("Go cannot call the C function %s: %s", name, why))
				continue
			}
			c, ok := funcs[name]
			if sym, cxx := mangled[name]; cxx && !ok {
				complain(fmt.Sprintf("Go cannot call the C++ function %s (%s): only functions with C linkage are callable from Go; define it inside extern \"C\"", name, sym))
				continue
			}
			obj, _ := info.Defs[fd.Name].(*types.Func)
			if !ok || obj == nil {
				continue
			}
			if why := declMismatch(a, sizes, obj.Type().(*types.Signature), c.ABI.Go); why != "" {
				complain(fmt.Sprintf("func %s does not match the C function: %s\n\tthe C function is, in Go types: %s", name, why, c.GoSig))
			}
		}
	}
	return errors.Join(errs...)
}

type unsafeOnly struct{}

func (unsafeOnly) Import(path string) (*types.Package, error) {
	if path == "unsafe" {
		return types.Unsafe, nil
	}
	return nil, errors.New("not loaded")
}

// linknames are the functions of f that a //go:linkname names: their body is
// elsewhere.
func linknames(f *ast.File) map[string]bool {
	out := map[string]bool{}
	for _, g := range f.Comments {
		for _, c := range g.List {
			if w := strings.Fields(c.Text); len(w) >= 2 && w[0] == "//go:linkname" {
				out[w[1]] = true
			}
		}
	}
	return out
}

// maxDeclFields bounds the arrays goXType takes apart.
const maxDeclFields = 1 << 16

// goXType is a Go type as Go's ABI sees it. It fails for a type it cannot
// size (from another package).
func goXType(sizes types.Sizes, t types.Type) (x xType, ok bool) {
	var walk func(t types.Type, off int) bool
	add := func(off int, lls ...string) bool {
		for i, ll := range lls {
			x.Fields = append(x.Fields, xField{LL: ll, Off: off + 8*i})
		}
		return len(x.Fields) <= maxDeclFields
	}
	walk = func(t types.Type, off int) bool {
		switch u := t.Underlying().(type) {
		case *types.Basic:
			switch u.Kind() {
			case types.Bool:
				return add(off, "i1")
			case types.Int8, types.Uint8:
				return add(off, "i8")
			case types.Int16, types.Uint16:
				return add(off, "i16")
			case types.Int32, types.Uint32:
				return add(off, "i32")
			case types.Int, types.Uint, types.Int64, types.Uint64, types.Uintptr:
				return add(off, "i64")
			case types.UnsafePointer:
				return add(off, "ptr")
			case types.Float32:
				return add(off, "float")
			case types.Float64:
				return add(off, "double")
			case types.Complex64:
				return add(off, "float") && add(off+4, "float")
			case types.Complex128:
				return add(off, "double", "double")
			case types.String:
				return add(off, "ptr", "i64")
			}
			return false
		case *types.Pointer, *types.Map, *types.Chan, *types.Signature:
			return add(off, "ptr")
		case *types.Slice:
			return add(off, "ptr", "i64", "i64")
		case *types.Interface:
			if _, param := t.(*types.TypeParam); param {
				return false
			}
			return add(off, "ptr", "ptr")
		case *types.Array:
			if u.Len() > 1 {
				x.StackOnly = true
			}
			if u.Len() < 0 || u.Len() > maxDeclFields {
				return false
			}
			for i := 0; i < int(u.Len()); i++ {
				if !walk(u.Elem(), off+i*int(sizes.Sizeof(u.Elem()))) {
					return false
				}
			}
			return true
		case *types.Struct:
			fs := make([]*types.Var, u.NumFields())
			for i := range fs {
				fs[i] = u.Field(i)
			}
			offs := sizes.Offsetsof(fs)
			for i, f := range fs {
				if !walk(f.Type(), off+int(offs[i])) {
					return false
				}
			}
			return true
		}
		return false
	}
	if !walk(t, 0) {
		return x, false
	}
	x.Size, x.Align = int(sizes.Sizeof(t)), int(sizes.Alignof(t))
	return x, true
}

// declMismatch says how a Go signature differs from the thunk's Go side, ""
// if it does not. The two are compared by place: Go may spell a type its own
// way (a named type, a uintptr for a pointer), pass a wider integer than C
// reads, and leave a result out.
func declMismatch(a abiSet, sizes types.Sizes, sig *types.Signature, c abiSide) string {
	pieces := func(tup *types.Tuple, kind string, off int) (out []goPiece, end int, ok bool) {
		var ts []xType
		for i := 0; i < tup.Len(); i++ {
			t, ok := goXType(sizes, tup.At(i).Type())
			if !ok {
				return nil, 0, false
			}
			ts = append(ts, t)
		}
		locs, end := goAssignX(a, ts, off)
		for i, t := range ts {
			v := tup.At(i)
			what := kind
			if tup.Len() > 1 || kind != "the result" {
				what = fmt.Sprintf("%s %d", strings.TrimPrefix(kind, "the "), i+1)
			}
			spell := types.TypeString(v.Type(), func(*types.Package) string { return "" })
			if v.Name() != "" && v.Name() != "_" {
				spell = v.Name() + " " + spell
			}
			for j, f := range t.Fields {
				l := stkLoc(locs[i][j].Stack)
				if r := locs[i][j].Reg; r != "" {
					l = regLoc(r)
				}
				out = append(out, goPiece{LL: f.LL, At: l, What: fmt.Sprintf("%s (%s)", what, spell)})
			}
		}
		return out, end, true
	}
	params, end, ok := pieces(sig.Params(), "parameter", 0)
	if !ok {
		return ""
	}
	results, _, ok := pieces(sig.Results(), "the result", alignUp(end, 8))
	if !ok {
		return ""
	}
	var want, have []goPiece
	for i, p := range c.Params {
		want = append(want, goPiece{LL: p.Type, At: p.Location, What: fmt.Sprintf("argument word %d", i+1)})
	}
	for _, r := range c.Results {
		have = append(have, goPiece{LL: r.Type, At: r.Location})
	}
	// Arguments: C reads, Go writes.
	if why := covered(want, params, "C takes", "Go does not pass it"); why != "" {
		return why
	}
	if extra := unused(params, want); extra != nil {
		return "Go passes " + extra.What + ", which C does not take"
	}
	if alignUp(end, 8) != c.StackArgsSize {
		return fmt.Sprintf("Go passes %d bytes of arguments on the stack, C takes %d", alignUp(end, 8), c.StackArgsSize)
	}
	// Results: Go reads, C writes. A register result may be ignored, one on
	// the stack needs its space.
	if len(results) == 0 {
		for _, h := range have {
			if h.At.Kind == "stack" {
				return "C returns a struct on the stack, and Go declares no result"
			}
		}
		return ""
	}
	if len(have) == 0 {
		return "C returns nothing"
	}
	if why := covered(results, have, "Go reads", "C does not return it"); why != "" {
		return why
	}
	if extra := unused(have, results); extra != nil {
		return "C returns more than " + results[len(results)-1].What
	}
	return ""
}

// covered checks that each word read is written, in the same place and at
// least as wide.
func covered(read, written []goPiece, reads, missing string) string {
	regs := map[string]goPiece{}
	var stack []goPiece
	for _, w := range written {
		if w.At.Kind == "register" {
			regs[w.At.Reg] = w
		} else {
			stack = append(stack, w)
		}
	}
	sort.SliceStable(stack, func(i, j int) bool { return stack[i].At.Off < stack[j].At.Off })
	desc := func(r goPiece) string { return fmt.Sprintf("%s %s as a %s", reads, r.What, spellWord(r.LL)) }
	for _, r := range read {
		if r.At.Kind == "register" {
			w, ok := regs[r.At.Reg]
			if !ok {
				return desc(r) + "; " + missing
			}
			if why := narrower(r, w); why != "" {
				return desc(r) + ", " + why
			}
			continue
		}
		// A stack word: the pieces written there may be smaller than the
		// integers clang made of a union.
		at, end := r.At.Off, r.At.Off+sizeOf(r.LL)
		var first *goPiece
		for i, w := range stack {
			if w.At.Off < end && w.At.Off+sizeOf(w.LL) > at {
				if first == nil {
					first = &stack[i]
				}
			}
		}
		if first == nil {
			return desc(r) + "; " + missing
		}
		if first.At.Off != at {
			return desc(r) + ", which is in the middle of " + orC(first.What)
		}
		if sizeOf(first.LL) < sizeOf(r.LL) && bankOf(r.LL) == "int" {
			next := at + sizeOf(first.LL)
			for _, w := range stack {
				if w.At.Off >= next && w.At.Off < end {
					next = w.At.Off + sizeOf(w.LL)
				}
			}
			if next >= end {
				continue
			}
		}
		if why := narrower(r, *first); why != "" {
			return desc(r) + ", " + why
		}
	}
	return ""
}

func orC(what string) string {
	if what == "" {
		return "another field"
	}
	return what
}

func spellWord(ll string) string {
	switch ll {
	case "ptr":
		return "pointer"
	case "float", "double":
		return goType(ll, nil, true)
	}
	return fmt.Sprintf("%d-bit integer", 8*sizeOf(ll))
}

func bankOf(ll string) string {
	info, _ := scalar(ll)
	return info.bank
}

// narrower: w does not fill what r reads.
func narrower(r, w goPiece) string {
	if bankOf(r.LL) == bankOf(w.LL) {
		if sizeOf(w.LL) == sizeOf(r.LL) || bankOf(r.LL) == "int" && sizeOf(w.LL) > sizeOf(r.LL) {
			return ""
		}
	}
	other := "C returns a " + spellWord(w.LL)
	if w.What != "" {
		other = "Go passes " + w.What
	}
	return other
}

// unused is the first piece written that nothing reads.
func unused(written, read []goPiece) *goPiece {
	for i, w := range written {
		hit := false
		for _, r := range read {
			if w.At.Kind != r.At.Kind {
				continue
			}
			hit = hit || w.At.Kind == "register" && w.At.Reg == r.At.Reg ||
				w.At.Kind == "stack" && w.At.Off < r.At.Off+sizeOf(r.LL) && r.At.Off < w.At.Off+sizeOf(w.LL)
		}
		if !hit {
			return &written[i]
		}
	}
	return nil
}
