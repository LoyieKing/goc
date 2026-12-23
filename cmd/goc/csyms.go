package main

import (
	"debug/elf"
	"fmt"
	"maps"
	"os"
	"path/filepath"
	"runtime"
	"sort"
	"strings"
	"sync"

	"github.com/LoyieKing/goc/internal/convert"
	"github.com/LoyieKing/goc/internal/gocobj"
	"github.com/LoyieKing/goc/internal/pipeline"
)

// symSet is what one object, or all objects of a package, have to do with
// each C symbol. Names are C names (a Go-callable body's ".impl" dropped); Go
// and runtime symbols (with a dot) are left out.
type symSet struct {
	strong map[string]bool
	weak   map[string]bool   // weak definitions (inline functions, templates, ...)
	refs   map[string]bool   // used by an object that does not define them; true: by an ordinary (not weak) reference
	alias  map[string]string // second names of strong symbols defined here (convert.Aliases)
	impl   map[string]bool   // functions defined here that have a Go ABI thunk
	bare   map[string]bool   // refs without ".impl": data, variadic functions, and what code generation calls
}

// cUnit is the C and C++ of one Go package: its objects and the C symbols
// in them.
type cUnit struct {
	pkg  string // Go symbol prefix
	objs []string
	symSet
	each []*symSet // of each object
}

// load reads the symbols from the ELF side files (foo.gocobj) of u's objects.
func (u *cUnit) load() error {
	u.each = make([]*symSet, len(u.objs))
	if err := parallel(len(u.objs), func(i int) error {
		var err error
		u.each[i], err = readSyms(pipeline.Side(u.objs[i]) + ".gocobj")
		return err
	}); err != nil {
		return err
	}
	u.symSet = newSymSet()
	for _, s := range u.each {
		for n := range s.strong {
			u.strong[n] = true
		}
		for n := range s.weak {
			u.weak[n] = true
		}
		for n, ordinary := range s.refs {
			u.refs[n] = u.refs[n] || ordinary
		}
		for n := range s.impl {
			u.impl[n] = true
		}
		for n := range s.bare {
			u.bare[n] = true
		}
	}
	for _, s := range u.each {
		for n, first := range s.alias {
			if s.strong[n] || !u.strong[n] { // else another object replaces the weak alias
				u.alias[n] = first
			}
		}
	}
	return nil
}

// parallel runs f(0) to f(n-1), as many at once as there are CPUs, and
// returns the error of the lowest one that failed.
func parallel(n int, f func(int) error) error {
	errs := make([]error, n)
	next := make(chan int)
	var wg sync.WaitGroup
	for w := min(n, runtime.GOMAXPROCS(0)); w > 0; w-- {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := range next {
				errs[i] = f(i)
			}
		}()
	}
	for i := 0; i < n; i++ {
		next <- i
	}
	close(next)
	wg.Wait()
	for _, err := range errs {
		if err != nil {
			return err
		}
	}
	return nil
}

func newSymSet() symSet {
	return symSet{strong: map[string]bool{}, weak: map[string]bool{}, refs: map[string]bool{}, alias: map[string]string{},
		impl: map[string]bool{}, bare: map[string]bool{}}
}

func readSyms(path string) (*symSet, error) {
	u := newSymSet()
	f, err := elf.Open(path)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	syms, err := gocobj.ELFSymbols(f)
	if err == elf.ErrNoSymbols {
		return &u, nil
	}
	if err != nil {
		return nil, err
	}
	// A Go-callable function has two symbols: NAME.impl, the C function with
	// its linkage, and NAME, the Go ABI thunk.
	thunk := u.impl
	for _, s := range syms {
		if name, ok := strings.CutSuffix(s.Name, ".impl"); ok && s.Section != elf.SHN_UNDEF {
			thunk[name] = true
		}
	}
	for _, s := range syms {
		bind := elf.ST_BIND(s.Info)
		if bind != elf.STB_GLOBAL && bind != elf.STB_WEAK || thunk[s.Name] {
			continue
		}
		name := strings.TrimSuffix(strings.TrimSuffix(s.Name, "@plt"), ".impl")
		if name == "" || strings.Contains(name, ".") {
			continue
		}
		switch {
		case s.Section == elf.SHN_UNDEF:
			u.refs[name] = u.refs[name] || bind == elf.STB_GLOBAL
			if !strings.HasSuffix(s.Name, ".impl") {
				u.bare[name] = true
			}
		case bind == elf.STB_WEAK:
			u.weak[name] = true
		default:
			u.strong[name] = true
		}
	}
	for n, first := range convert.Aliases(syms) {
		// Two weak names of a static object are not names of each other: a
		// strong definition elsewhere replaces one and not the other.
		if u.strong[first] {
			u.alias[n] = first
		}
	}
	return &u, nil
}

// program is where each C symbol of a program is defined.
type program struct{ strong, weak map[string][]*cUnit }

func newProgram(units []*cUnit) *program {
	p := &program{map[string][]*cUnit{}, map[string][]*cUnit{}}
	for _, u := range units {
		for n := range u.strong {
			p.strong[n] = append(p.strong[n], u)
		}
		for n := range u.weak {
			p.weak[n] = append(p.weak[n], u)
		}
	}
	return p
}

// externs says where each C symbol is that u's objects cannot find on their
// own, as goc tool convert's -extern-pkg takes it. C has one global
// namespace, but each package's symbols carry its import path; and a weak
// definition gives way to a strong one anywhere in the program. Two strong
// definitions of a used symbol are an error, as when linking C. A second
// name (alias) of a strong symbol leads to that symbol.
func (u *cUnit) externs(p *program) (map[string]string, error) {
	out := map[string]string{}
	var errs []string
	// at is the target for a name v defines, "" if the name alone finds it.
	var place func(v *cUnit, name string) string
	at := func(v *cUnit, name string) string {
		t := place(v, name)
		if _, ref := u.refs[name]; ref && u.bare[name] && v.impl[name] {
			if t == "" {
				t = v.pkg
			}
			return convert.ImplTarget(t, name)
		}
		return t
	}
	place = func(v *cUnit, name string) string {
		if first := v.alias[name]; first != "" && v.strong[first] {
			return convert.AliasTarget(v.pkg, first)
		}
		if v == u && !u.weak[name] {
			return ""
		}
		return v.pkg
	}
	settle := func(name string) {
		if u.strong[name] {
			if t := at(u, name); t != "" {
				out[name] = t
			}
			return
		}
		from := p.strong[name]
		weak := p.weak[name]
		_, ref := u.refs[name]
		switch {
		case len(from) > 1:
			pkgs := make([]string, len(from))
			for i, v := range from {
				pkgs[i] = v.pkg
			}
			errs = append(errs, fmt.Sprintf("%s uses C symbol %s, which %s all define", u.pkg, name, strings.Join(pkgs, ", ")))
		case len(from) == 1:
			out[name] = at(from[0], name)
		case len(weak) > 0:
			for _, v := range weak {
				if first := v.alias[name]; first != "" && v.strong[first] {
					out[name] = at(v, name)
					return
				}
			}
			if ref {
				out[name] = convert.WeakPkg
				if u.bare[name] && weak[0].impl[name] {
					out[name] = convert.ImplTarget(convert.WeakPkg, name)
				}
			}
		case ref && !u.refs[name]:
			out[name] = convert.NoPkg
		}
	}
	for n := range u.refs {
		settle(n)
	}
	for n := range u.weak {
		if _, ref := u.refs[n]; !ref {
			settle(n)
		}
	}
	if len(errs) > 0 {
		sort.Strings(errs)
		return nil, fmt.Errorf("%s", strings.Join(errs, "\n"))
	}
	return out, nil
}

// uses are the entries of extern that an object of pkg needs: not those for
// its own aliases, which the converter sees.
func (s *symSet) uses(pkg string, extern map[string]string) map[string]string {
	mine := map[string]string{}
	for _, names := range []map[string]bool{s.refs, s.weak} {
		for name := range names {
			where, ok := extern[name]
			if first := s.alias[name]; first != "" && where == convert.AliasTarget(pkg, first) {
				continue
			}
			if ok {
				mine[name] = where
			}
		}
	}
	return mine
}

// resolveUnits converts the objects again whose C symbols are not all where
// their last conversion looked for them. With a directory, what changes is
// written there and u.objs is updated: the objects may belong to a library
// that other programs use too.
func resolveUnits(units []*cUnit, dir string) error {
	p := newProgram(units)
	type job struct {
		u    *cUnit
		i    int
		mine map[string]string
	}
	var jobs []job
	for _, u := range units {
		extern, err := u.externs(p)
		if err != nil {
			return err
		}
		for i, obj := range u.objs {
			mine := u.each[i].uses(u.pkg, extern)
			done, err := pipeline.Resolved(obj)
			if err != nil {
				return err
			}
			if !maps.Equal(mine, done) {
				jobs = append(jobs, job{u, i, mine})
			}
		}
	}
	return parallel(len(jobs), func(n int) error {
		j := jobs[n]
		obj := j.u.objs[j.i]
		if dir == "" {
			return pipeline.Resolve(obj, j.mine)
		}
		out := filepath.Join(dir, fmt.Sprintf("%04d-%s", n, filepath.Base(obj)))
		if err := pipeline.ResolveTo(obj, out, j.mine); err != nil {
			return err
		}
		j.u.objs[j.i] = out
		return nil
	})
}

// checkResolved is toolexec's check of objects that goc build made one by
// one: a weak definition that has to give way, or an undefined name that is
// defined weakly in another object, needs goc resolve.
func checkResolved(pkg string, groups map[string][]string) error {
	var units []*cUnit
	var u *cUnit
	for p, objs := range groups {
		v := &cUnit{pkg: p}
		for _, obj := range objs {
			// An object without its side files says nothing to check.
			if _, err := os.Stat(pipeline.Side(obj) + ".resolved"); err == nil {
				v.objs = append(v.objs, obj)
			}
		}
		if err := v.load(); err != nil {
			return err
		}
		if units = append(units, v); p == pkg {
			u = v
		}
	}
	if u == nil {
		return nil
	}
	extern, err := u.externs(newProgram(units))
	if err != nil {
		return err
	}
	for i, obj := range u.objs {
		o := u.each[i]
		done, err := pipeline.Resolved(obj)
		if err != nil {
			return err
		}
		for name, where := range o.uses(pkg, extern) {
			_, ref := o.refs[name]
			if done[name] == where || strings.HasSuffix(where, ".impl") {
				continue // the latter: the converter knows memcpy and the like by itself
			}
			if o.weak[name] && where != convert.WeakPkg || ref && where == convert.WeakPkg {
				return fmt.Errorf("%s: %s is defined weakly in one object and used or defined in another; run goc resolve on the program's objects before go build", obj, name)
			}
			if ref && strings.Contains(where, convert.AliasSep) {
				return fmt.Errorf("%s: %s is an alias in the object that defines it; run goc resolve on the program's objects before go build", obj, name)
			}
		}
	}
	return nil
}

const resolveUsage = `usage: goc resolve [-pkg P] OBJ... [-pkg Q OBJ...] [--out DIR] [--cxx-runtime DIR] [switches]

For programs built from goc build objects and go build -toolexec (goc go does
this itself). Give it every object of the program, grouped as for goc
toolexec; -objects FILE stands for the words in FILE. It converts the
objects again so that a strong definition of a C symbol replaces the weak
ones, and so that undefined names find the package, the weak definition or
the aliased symbol they mean. With --cxx-runtime, if the objects use operator
new, thread_local, guards of static variables and the like without defining
them, it also compiles goc's C++ runtime into DIR and prints "PACKAGE OBJECT":
add that object to that package.

Without --out the objects are rewritten in place. With --out they stay as they
are, for other programs to use: changed ones (and the C++ runtime) go to DIR,
and DIR/objects lists all objects of the program: go build -toolexec
"goc toolexec -objects DIR/objects --".
`

func cmdResolve(args []string) error {
	s := newSettings()
	args, err := expandFiles(args)
	if err != nil {
		return err
	}
	groups := map[string]*cUnit{}
	var units []*cUnit
	pkg, dir, out := "main", "", ""
	for i := 0; i < len(args); {
		if a := args[i]; a == "-pkg" || a == "--cxx-runtime" || a == "--out" {
			if i+1 >= len(args) {
				return fmt.Errorf("%s needs a value", a)
			}
			switch a {
			case "-pkg":
				pkg = args[i+1]
			case "--out":
				if out, err = filepath.Abs(args[i+1]); err != nil {
					return err
				}
			default:
				dir = args[i+1]
			}
			i += 2
			continue
		}
		n, err := s.consume(args, i)
		if err != nil {
			return err
		}
		if n > 0 {
			i += n
			continue
		}
		if args[i] == "-h" || args[i] == "--help" {
			fmt.Print(resolveUsage)
			return nil
		}
		if strings.HasPrefix(args[i], "-") {
			return fmt.Errorf("unknown flag: %s", args[i])
		}
		u := groups[pkg]
		if u == nil {
			u = &cUnit{pkg: pkg}
			groups[pkg] = u
			units = append(units, u)
		}
		u.objs = append(u.objs, args[i])
		i++
	}
	if len(units) == 0 {
		fmt.Fprint(os.Stderr, resolveUsage)
		os.Exit(2)
	}
	if out != "" {
		if err := os.MkdirAll(out, 0o755); err != nil {
			return err
		}
		if dir == "" {
			dir = out
		}
	}
	for _, u := range units {
		if err := u.load(); err != nil {
			return err
		}
	}
	if dir != "" {
		s.productDefaults()
		t, err := tools()
		if err != nil {
			return err
		}
		before := make([]int, len(units))
		for i, u := range units {
			before[i] = len(u.objs)
		}
		stdout := os.Stdout
		s.o.Stdout = os.Stderr
		if err := addCxxRuntime(t, s.o, units, func(*cUnit) string { return dir }); err != nil {
			return err
		}
		for i, u := range units {
			for _, obj := range u.objs[before[i]:] {
				fmt.Fprintf(stdout, "%s %s\n", u.pkg, obj)
			}
		}
	}
	if err := resolveUnits(units, out); err != nil || out == "" {
		return err
	}
	var b strings.Builder
	b.WriteString("-resolved\n")
	for _, u := range units {
		fmt.Fprintf(&b, "-pkg %s\n", u.pkg)
		for _, obj := range u.objs {
			abs, err := filepath.Abs(obj)
			if err != nil {
				return err
			}
			b.WriteString(abs + "\n")
		}
	}
	return os.WriteFile(filepath.Join(out, "objects"), []byte(b.String()), 0o644)
}

// expandFiles replaces each "-objects FILE" before "--" by the words in FILE:
// a list of a thousand objects is longer than Linux takes for one argument,
// and -toolexec is one. (Go refuses a command with an argument @FILE.)
func expandFiles(args []string) ([]string, error) {
	var out []string
	for i := 0; i < len(args); i++ {
		if args[i] == "--" {
			return append(out, args[i:]...), nil
		}
		if args[i] != "-objects" {
			out = append(out, args[i])
			continue
		}
		if i++; i == len(args) {
			return nil, fmt.Errorf("-objects needs a file")
		}
		b, err := os.ReadFile(args[i])
		if err != nil {
			return nil, err
		}
		out = append(out, strings.Fields(string(b))...)
	}
	return out, nil
}
