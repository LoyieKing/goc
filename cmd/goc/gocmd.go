package main

import (
	"crypto/sha256"
	_ "embed"
	"encoding/hex"
	"fmt"
	"go/parser"
	"go/token"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strconv"
	"strings"

	"github.com/LoyieKing/goc/internal/lower"
	"github.com/LoyieKing/goc/internal/pipeline"
	"github.com/LoyieKing/goc/internal/toolchain"
)

const goUsage = `usage: goc go [dir] [-o binary] [switches] [-- clang-args...]

dir is a Go package (default: .). Every C file (*.c) and C++ file (*.cc,
*.cpp, *.cxx) in that directory, and in each goc package it imports, is
compiled and linked into its package: in the main module every package
with such files, in other modules a package with them and no Go file that
imports "C" (that C is for cgo). C may call C in another of those
packages; a C symbol that two packages define cannot be used from a third.
Of weak definitions (C++ inline functions, templates, vtables) the program
keeps one, or the strong definition if there is one. Go can call functions
with C linkage only (extern "C"). C++ is -std=gnu++20 without exceptions
and RTTI; its global constructors run when Go initialises the package. A goc package in another module must ship
goc_marker_amd64.s / goc_marker_arm64.s unless it has assembly (the
module cache is read-only).

  Builds for --goos/--arch (default: this host; targets linux/amd64,
  linux/arm64, darwin/arm64) with CGO_ENABLED=0 and internal linking. The
  C may not call libc; memcpy, memmove, memset, memcmp and bcmp, and what
  compiled C++ calls (operator new and delete, guards of static variables,
  thread_local) are supplied when the program does not define them. Writes goc_marker_<arch>.s if the package has no
  assembly file, so Go accepts bodyless declarations. You still declare
  each C function in Go; a declaration that does not match the C function
  is an error.
  Defaults: -O3 --default-ptr-color cptr --fast-stack-alloca

Package main produces a binary (default: <dir>/<dirname>). Any other package
is type-checked and packed into the build cache; -o is refused.
--objdir DIR keeps the objects (foo.goobj, foo.gocobj, foo.symabis, foo.ll
for each foo.c, foo.cc.goobj and so on for foo.cc) in DIR instead of build/goc-go/ under the goc tree; those
of the imported packages go in DIR/deps/.
`

func cmdGo(args []string) error {
	s := newSettings()
	dir, out, objdir := ".", "", ""
	var extra []string
	for i := 0; i < len(args); {
		n, err := s.consume(args, i)
		if err != nil {
			return err
		}
		if n > 0 {
			i += n
			continue
		}
		switch a := args[i]; {
		case a == "-h" || a == "--help":
			fmt.Print(goUsage)
			fmt.Println()
			fmt.Print(flagsHelp)
			os.Exit(0)
		case a == "-o":
			if i+1 >= len(args) {
				return fmt.Errorf("-o needs a path")
			}
			out = args[i+1]
			i += 2
			continue
		case a == "--objdir" || strings.HasPrefix(a, "--objdir="):
			if v, ok := strings.CutPrefix(a, "--objdir="); ok {
				objdir = v
				i++
				continue
			}
			if i+1 >= len(args) {
				return fmt.Errorf("--objdir needs a directory")
			}
			objdir = args[i+1]
			i += 2
			continue
		case a == "--":
			extra = args[i+1:]
			i = len(args)
			continue
		case strings.HasPrefix(a, "-"):
			return fmt.Errorf("unknown flag: %s (clang arguments go after --)", a)
		default:
			dir = a
		}
		i++
	}
	s.productDefaults()
	s.o.ClangArgs = extra
	return goBuild(s, dir, out, objdir)
}

func goBuild(s *settings, dir, out, objdir string) error {
	st, err := os.Stat(dir)
	if err != nil || !st.IsDir() {
		return fmt.Errorf("not a directory: %s", dir)
	}
	if dir, err = filepath.Abs(dir); err != nil {
		return err
	}
	tgt, err := s.target()
	if err != nil {
		return err
	}
	arch := tgt.GOARCH
	goEnv := append(os.Environ(), "CGO_ENABLED=0", "GOFLAGS=", "GOTOOLCHAIN=local",
		"GOPROXY=off", "GOSUMDB=off", "GOOS="+tgt.GOOS, "GOARCH="+arch)
	t, err := tools()
	if err != nil {
		return err
	}
	pkgs, err := gocPackages(dir, goEnv)
	if err != nil {
		return err
	}
	top := pkgs[len(pkgs)-1] // go list -deps puts the named package last
	if !s.seen["pkg"] {
		s.o.Pkg = top.ImportPath
		if top.Name == "main" {
			s.o.Pkg = "main"
		}
	}
	fmt.Fprintf(os.Stderr, "goc go: %s\n", s)

	// Pass 1: compile every package's C and C++ under its own import path.
	var units []*cUnit
	cache := map[*cUnit]string{} // where a unit's objects go
	for _, p := range pkgs {
		srcs := cSources(p.Dir)
		if len(srcs) == 0 {
			continue
		}
		// Go accepts a bodyless declaration only in a package with assembly
		// for the target arch.
		if p.NumSFiles == 0 {
			marker := filepath.Join(p.Dir, "goc_marker_"+arch+".s")
			if err := os.WriteFile(marker, []byte(markerAsm), 0o644); err != nil {
				if !p.Main {
					// The module cache is read-only: a goc package
					// published as a module ships its markers.
					return fmt.Errorf("%s has no assembly file for %s and its directory is not writable; ship %s in the module (goc writes one in a writable package: %v)",
						p.ImportPath, arch, filepath.Base(marker), err)
				}
				return err
			}
			fmt.Fprintf(os.Stderr, "goc go: wrote %s\n", marker)
		}
		// Objects: --objdir (or build/goc-go/<hash of the directory>) for
		// the named package, <that>/deps/<import path> for the others
		// with --objdir.
		dir := objdir
		switch {
		case p != top && objdir != "":
			dir = filepath.Join(objdir, "deps", strings.NewReplacer("/", "_", ".", "_").Replace(p.ImportPath))
		case p != top || objdir == "":
			sum := sha256.Sum256([]byte(p.Dir))
			dir = filepath.Join(t.Root, "build", "goc-go", hex.EncodeToString(sum[:])[:16])
		}
		// go build runs in dir: the toolexec hook needs absolute object paths.
		if dir, err = filepath.Abs(dir); err != nil {
			return err
		}
		if err := os.MkdirAll(dir, 0o755); err != nil {
			return err
		}
		u := &cUnit{pkg: s.o.Pkg}
		if p != top {
			u.pkg = p.ImportPath
		}
		cache[u] = dir
		var abis []string
		for _, src := range srcs {
			fmt.Fprintf(os.Stderr, "goc go: compile %s (%s)\n", src, u.pkg)
			o := s.o
			o.Src, o.Pkg, o.Out = src, u.pkg, filepath.Join(dir, pipeline.ObjName(filepath.Base(src)))
			o.TU = pipeline.TUTag(filepath.Base(src))
			o.GoABI = pipeline.Side(o.Out) + ".goabi.json"
			o.ClangArgs = pipeline.MixedArgs(o.ClangArgs, src)
			if err := pipeline.Build(t, o); err != nil {
				return err
			}
			u.objs = append(u.objs, o.Out)
			abis = append(abis, o.GoABI)
		}
		if err := u.load(); err != nil {
			return err
		}
		if err := lower.CheckGoDecls(p.GoFiles, abis, arch); err != nil {
			return fmt.Errorf("Go declarations of C functions:\n%v", err)
		}
		units = append(units, u)
	}
	// Pass 2: what clang calls on its own (the C++ runtime, memcpy and the
	// like), then the names one object cannot place by itself.
	if err := addCxxRuntime(t, s.o, units, func(u *cUnit) string { return cache[u] }); err != nil {
		return err
	}
	prog := newProgram(units)
	for _, u := range units {
		extern, err := u.externs(prog)
		if err != nil {
			return err
		}
		o := s.o
		o.Pkg, o.Out = u.pkg, cache[u]
		obj, err := buildMemops(t, o, func(name string) bool {
			_, ref := u.refs[name]
			return ref && !u.strong[name] && extern[name] == ""
		})
		if err != nil {
			return err
		}
		if obj != "" {
			u.objs = append(u.objs, obj)
			if err := u.load(); err != nil {
				return err
			}
		}
	}
	if err := resolveUnits(units, ""); err != nil {
		return err
	}
	groups := map[string][]string{}
	var order []string
	for _, u := range units {
		order = append(order, u.pkg)
		groups[u.pkg] = u.objs
	}
	if len(order) == 0 {
		return fmt.Errorf("no C or C++ files in %s or the goc packages it imports", dir)
	}
	if top.Name == "main" {
		if out == "" {
			out = filepath.Join(dir, filepath.Base(dir))
		} else if out, err = filepath.Abs(out); err != nil {
			return err
		}
		if err := os.MkdirAll(filepath.Dir(out), 0o755); err != nil {
			return err
		}
	} else if out != "" {
		return fmt.Errorf("-o is for package main; %s is package %s", top.ImportPath, top.Name)
	}
	hook, err := ToolexecFlag(order, groups)
	if err != nil {
		return err
	}
	bargs := []string{"build", "-a", "-toolexec", hook}
	if out != "" {
		bargs = append(bargs, "-o", out)
	}
	if err := run(dir, goEnv, "go", append(bargs, ".")...); err != nil {
		return fmt.Errorf("go build: %v", err)
	}
	if top.Name == "main" {
		fmt.Printf("goc go: %s\n", out)
	} else {
		fmt.Printf("goc go: packed %s\n", top.ImportPath)
	}
	return nil
}

//go:embed memops/memops.c
var memopsC []byte

// buildMemops compiles the functions of memops.c that a package needs, and
// returns the object ("" if there are none).
func buildMemops(t *toolchain.Tools, o pipeline.Options, needs func(name string) bool) (string, error) {
	var need []string
	for _, name := range []string{"memcpy", "memmove", "memset", "memcmp", "bcmp"} {
		if needs(name) {
			need = append(need, "-DGOC_"+name)
		}
	}
	if len(need) == 0 {
		return "", nil
	}
	// In a directory of its own: a package may have a memops.c.
	dir := filepath.Join(o.Out, "goc-memops")
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return "", err
	}
	o.Src, o.Out, o.TU = filepath.Join(dir, "memops.c"), filepath.Join(dir, "memops.goobj"), "goc_memops_c"
	if err := os.WriteFile(o.Src, memopsC, 0o644); err != nil {
		return "", err
	}
	o.OptLevel, o.ColorReport, o.CheckStackStores, o.KeepTmp = max(o.OptLevel, 1), false, false, ""
	o.OptExtra, o.LLCExtra = nil, nil
	o.ClangArgs = append(need, "-fno-builtin")
	return o.Out, pipeline.Build(t, o)
}

// goPackage is what goc go needs from go list about one package.
type goPackage struct {
	ImportPath, Name, Dir string
	NumSFiles             int
	Main                  bool // in the main module
	GoFiles               []string
}

// gocPackages lists the package in dir and every goc package it imports,
// dependencies first (go list -deps order). Their *.c are compiled with
// the package's import path. In the main module every package with *.c is
// a goc package. In other modules a package is one when it has *.c and no
// Go file that imports "C": a .c file next to cgo is meant for cgo (which
// goc go builds without), and plain go build refuses .c files without
// cgo, so such a package can only be built by goc. The standard library
// is left out.
func gocPackages(dir string, env []string) ([]*goPackage, error) {
	cmd := exec.Command("go", "list", "-deps", "-f",
		"{{if and (not .Standard) .Module}}{{.ImportPath}}\t{{.Name}}\t{{.Dir}}\t{{len .SFiles}}\t{{.Module.Main}}{{range .GoFiles}}\t{{.}}{{end}}{{end}}", ".")
	cmd.Dir, cmd.Env, cmd.Stderr = dir, env, os.Stderr
	b, err := cmd.Output()
	if err != nil {
		return nil, fmt.Errorf("go list: %v", err)
	}
	var pkgs []*goPackage
	for _, line := range strings.Split(strings.TrimSpace(string(b)), "\n") {
		f := strings.Split(line, "\t")
		if len(f) < 5 {
			continue
		}
		n, err := strconv.Atoi(f[3])
		if err != nil {
			return nil, fmt.Errorf("go list: %q", line)
		}
		p := &goPackage{ImportPath: f[0], Name: f[1], Dir: f[2], NumSFiles: n, Main: f[4] == "true"}
		for _, g := range f[5:] {
			p.GoFiles = append(p.GoFiles, filepath.Join(p.Dir, g))
		}
		if !p.Main {
			goc, err := gocPackageDir(p.Dir)
			if err != nil {
				return nil, err
			}
			if !goc {
				continue
			}
		}
		pkgs = append(pkgs, p)
	}
	same := func(a, b string) bool {
		ra, err1 := filepath.EvalSymlinks(a)
		rb, err2 := filepath.EvalSymlinks(b)
		return err1 == nil && err2 == nil && ra == rb
	}
	if len(pkgs) == 0 || !pkgs[len(pkgs)-1].Main || !same(pkgs[len(pkgs)-1].Dir, dir) {
		return nil, fmt.Errorf("%s: not a package of the main module", dir)
	}
	return pkgs, nil
}

// cSources lists the C and C++ files of a package directory, sorted.
func cSources(dir string) []string {
	var srcs []string
	for _, ext := range append([]string{".c"}, pipeline.CxxExts...) {
		m, _ := filepath.Glob(filepath.Join(dir, "*"+ext))
		srcs = append(srcs, m...)
	}
	sort.Strings(srcs)
	return srcs
}

// gocPackageDir reports whether the package in dir (outside the main
// module) is a goc package: it has C or C++ files and none of its Go files, whatever
// their build constraints, imports "C".
func gocPackageDir(dir string) (bool, error) {
	if len(cSources(dir)) == 0 {
		return false, nil
	}
	gos, _ := filepath.Glob(filepath.Join(dir, "*.go"))
	fset := token.NewFileSet()
	for _, g := range gos {
		f, err := parser.ParseFile(fset, g, nil, parser.ImportsOnly)
		if err != nil {
			return false, err
		}
		for _, imp := range f.Imports {
			if imp.Path.Value == `"C"` {
				return false, nil
			}
		}
	}
	return true, nil
}

// ToolexecFlag is the go build -toolexec value that packs each package's
// objects into it (order: the packages, groups: their objects).
func ToolexecFlag(order []string, groups map[string][]string) (string, error) {
	exe, err := os.Executable()
	if err != nil {
		return "", err
	}
	words := []string{exe, "toolexec"}
	for _, pkg := range order {
		words = append(append(words, "-pkg", pkg), groups[pkg]...)
	}
	for _, w := range words {
		if strings.ContainsAny(w, " \t\n'\"") {
			return "", fmt.Errorf("path %q has a space or quote; go build -toolexec cannot pass it", w)
		}
	}
	return strings.Join(append(words, "--"), " "), nil
}

const markerAsm = `// Code generated by goc go. Do not edit.
// Present so Go accepts bodyless declarations of the C functions.
// The function bodies are the packed goc goobj, not this TEXT.
#include "textflag.h"

TEXT ·gocMarker(SB), NOSPLIT|NOFRAME, $0-0
	RET
`

func cmdCheck(args []string) error {
	s := newSettings()
	for i := 0; i < len(args); {
		n, err := s.consume(args, i)
		if err != nil {
			return err
		}
		if n == 0 {
			if args[i] == "-h" || args[i] == "--help" {
				fmt.Println("usage: goc check [switches]\nBuilds a copy of examples/hello and requires stdout \"hello 42\".")
				fmt.Println()
				fmt.Print(flagsHelp)
				os.Exit(0)
			}
			return fmt.Errorf("takes switches only (got %s)", args[i])
		}
		i += n
	}
	root, err := toolchain.Root()
	if err != nil {
		return err
	}
	tmp, err := os.MkdirTemp("", "goc-check")
	if err != nil {
		return err
	}
	defer os.RemoveAll(tmp)
	for _, f := range []string{"go.mod", "main.go", "add.c"} {
		b, err := os.ReadFile(filepath.Join(root, "examples", "hello", f))
		if err != nil {
			return err
		}
		if err := os.WriteFile(filepath.Join(tmp, f), b, 0o644); err != nil {
			return err
		}
	}
	s.productDefaults()
	bin := filepath.Join(tmp, "hello")
	if err := goBuild(s, tmp, bin, ""); err != nil {
		return err
	}
	got, err := exec.Command(bin).Output()
	if err != nil {
		return fmt.Errorf("examples/hello: %v", err)
	}
	if strings.TrimRight(string(got), "\n") != "hello 42" {
		return fmt.Errorf("examples/hello printed %q, want \"hello 42\"", got)
	}
	fmt.Println("PASS goc check")
	return nil
}
