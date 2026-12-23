package main

import (
	"debug/elf"
	"fmt"
	"os"
	"runtime"
	"sort"
	"strings"
	"sync"
	"sync/atomic"

	"github.com/LoyieKing/goc/internal/convert"
	"github.com/LoyieKing/goc/internal/pipeline"
)

// cUnit is the C and C++ of one Go package: its objects and the C symbols
// in them. Names are C names (a Go-callable body's ".impl" dropped); Go and
// runtime symbols (with a dot) are left out.
type cUnit struct {
	pkg    string // Go symbol prefix
	objs   []string
	strong map[string]bool
	weak   map[string]bool // weak definitions (inline functions, templates, ...)
	refs   map[string]bool // used by an object that does not define them; true: by an ordinary (not weak) reference
}

// load reads the symbols from the ELF side files (foo.gocobj) of u's objects.
func (u *cUnit) load() error {
	u.strong, u.weak, u.refs = map[string]bool{}, map[string]bool{}, map[string]bool{}
	for _, obj := range u.objs {
		if err := u.add(pipeline.Side(obj) + ".gocobj"); err != nil {
			return err
		}
	}
	return nil
}

func (u *cUnit) add(path string) error {
	f, err := elf.Open(path)
	if err != nil {
		return err
	}
	defer f.Close()
	syms, err := f.Symbols()
	if err == elf.ErrNoSymbols {
		return nil
	}
	if err != nil {
		return err
	}
	// A Go-callable function has two symbols: NAME.impl, the C function with
	// its linkage, and NAME, the Go ABI thunk.
	thunk := map[string]bool{}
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
		case bind == elf.STB_WEAK:
			u.weak[name] = true
		default:
			u.strong[name] = true
		}
	}
	return nil
}

// externs says where each C symbol is that u's objects cannot find on their
// own, as goc tool convert's -extern-pkg takes it. C has one global
// namespace, but each package's symbols carry its import path; and a weak
// definition gives way to a strong one anywhere in the program. Two strong
// definitions of a used symbol are an error, as when linking C.
func (u *cUnit) externs(units []*cUnit) (map[string]string, error) {
	names := map[string]bool{}
	for n := range u.refs {
		names[n] = true
	}
	for n := range u.weak {
		names[n] = true
	}
	out := map[string]string{}
	var errs []string
	for name := range names {
		if u.strong[name] {
			if u.weak[name] {
				out[name] = u.pkg
			}
			continue
		}
		var from []string
		weak := false
		for _, v := range units {
			weak = weak || v.weak[name]
			if v.strong[name] {
				from = append(from, v.pkg)
			}
		}
		_, ref := u.refs[name]
		switch {
		case len(from) > 1:
			errs = append(errs, fmt.Sprintf("%s uses C symbol %s, which %s all define", u.pkg, name, strings.Join(from, ", ")))
		case len(from) == 1:
			out[name] = from[0]
		case weak && ref:
			out[name] = convert.WeakPkg
		case ref && !u.refs[name] && !weak:
			out[name] = convert.NoPkg
		}
	}
	if len(errs) > 0 {
		sort.Strings(errs)
		return nil, fmt.Errorf("%s", strings.Join(errs, "\n"))
	}
	return out, nil
}

// resolveUnits converts the objects again whose C symbols are not all where
// one object alone would look for them.
func resolveUnits(units []*cUnit) error {
	for _, u := range units {
		extern, err := u.externs(units)
		if err != nil {
			return err
		}
		if len(extern) == 0 {
			continue
		}
		if err := eachObj(u.objs, func(obj string) error {
			o := &cUnit{pkg: u.pkg, objs: []string{obj}}
			if err := o.load(); err != nil {
				return err
			}
			mine := map[string]string{}
			for name, pkg := range extern {
				if _, ref := o.refs[name]; ref || o.weak[name] {
					mine[name] = pkg
				}
			}
			if len(mine) == 0 {
				return nil
			}
			return pipeline.Resolve(obj, mine)
		}); err != nil {
			return err
		}
	}
	return nil
}

// eachObj calls f for every object, on several goroutines, and returns the
// error of the first object in order that has one.
func eachObj(objs []string, f func(obj string) error) error {
	errs := make([]error, len(objs))
	var next atomic.Int64
	var wg sync.WaitGroup
	for range min(runtime.NumCPU(), len(objs), 16) {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := int(next.Add(1)) - 1; i < len(objs); i = int(next.Add(1)) - 1 {
				errs[i] = f(objs[i])
			}
		}()
	}
	wg.Wait()
	for _, err := range errs {
		if err != nil {
			return err
		}
	}
	return nil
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
	extern, err := u.externs(units)
	if err != nil {
		return err
	}
	for _, obj := range u.objs {
		o := &cUnit{pkg: pkg, objs: []string{obj}}
		if err := o.load(); err != nil {
			return err
		}
		done, err := pipeline.Resolved(obj)
		if err != nil {
			return err
		}
		for name, where := range extern {
			_, ref := o.refs[name]
			if o.weak[name] && where != convert.WeakPkg || ref && where == convert.WeakPkg {
				if done[name] != where {
					return fmt.Errorf("%s: %s is defined weakly in one object and used or defined in another; run goc resolve on the program's objects before go build", obj, name)
				}
			}
		}
	}
	return nil
}

const resolveUsage = `usage: goc resolve [-pkg P] OBJ... [-pkg Q OBJ...] [--cxx-runtime DIR] [switches]

For programs built from goc build objects and go build -toolexec (goc go does
this itself). Give it every object of the program, grouped as for goc
toolexec. It rewrites the objects in place so that a strong definition of a
C symbol replaces the weak ones, and so that undefined names find the package
or the weak definition they mean. With --cxx-runtime, if the objects use
operator new, thread_local, guards of static variables and the like without
defining them, it also compiles goc's C++ runtime into DIR and prints
"PACKAGE OBJECT": add that object to that package.
`

func cmdResolve(args []string) error {
	s := newSettings()
	groups := map[string]*cUnit{}
	var units []*cUnit
	pkg, dir := "main", ""
	for i := 0; i < len(args); {
		if a := args[i]; a == "-pkg" || a == "--cxx-runtime" {
			if i+1 >= len(args) {
				return fmt.Errorf("%s needs a value", a)
			}
			if a == "-pkg" {
				pkg = args[i+1]
			} else {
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
	return resolveUnits(units)
}
