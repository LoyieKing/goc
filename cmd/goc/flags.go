package main

import (
	"fmt"
	"os"
	"strconv"
	"strings"

	"github.com/LoyieKing/goc/internal/pipeline"
	"github.com/LoyieKing/goc/internal/target"
)

// settings are the compile switches every compiling command takes. Only
// the command line sets them; goc reads no GOC_* environment variable.
type settings struct {
	o    pipeline.Options
	seen map[string]bool
}

func newSettings() *settings {
	s := &settings{seen: map[string]bool{}}
	s.o.ShadowStack = true
	return s
}

// consume parses args[i] (and args[i+1] for a separate value) if it is a
// compile switch. It returns how many arguments it used; 0 means args[i]
// is not one.
func (s *settings) consume(args []string, i int) (int, error) {
	a := args[i]
	next := func() (string, error) {
		if i+1 >= len(args) || args[i+1] == "" {
			return "", fmt.Errorf("%s needs a value", a)
		}
		return args[i+1], nil
	}
	// value handles --name VALUE and --name=VALUE.
	value := func(name string) (string, int, bool, error) {
		if a == name {
			v, err := next()
			return v, 2, true, err
		}
		if v, ok := strings.CutPrefix(a, name+"="); ok {
			return v, 1, true, nil
		}
		return "", 0, false, nil
	}
	switch a {
	case "-O0", "-O1", "-O2", "-O3":
		s.o.OptLevel = int(a[2] - '0')
		s.seen["opt"] = true
		return 1, nil
	case "--no-default-ptr-color":
		s.o.DefaultPtrColor = ""
		s.seen["default-ptr-color"] = true
		return 1, nil
	case "--fast-stack-alloca", "--no-fast-stack-alloca":
		s.o.FastStackAlloca = a == "--fast-stack-alloca"
		s.seen["fast-stack-alloca"] = true
		return 1, nil
	case "--shadow-stack", "--no-shadow-stack":
		s.o.ShadowStack = a == "--shadow-stack"
		return 1, nil
	case "--color-report", "--no-color-report":
		s.o.ColorReport = a == "--color-report"
		return 1, nil
	case "--abi0":
		s.o.ABI0 = true
		return 1, nil
	case "--keep-tmp":
		d, err := os.MkdirTemp("", "goc-keep")
		if err != nil {
			return 0, err
		}
		s.o.KeepTmp = d
		fmt.Fprintf(os.Stderr, "goc: keeping temps in %s\n", d)
		return 1, nil
	}
	for _, name := range []string{"--default-ptr-color", "--arch", "--goos", "--keep-tmp", "--opt-extra",
		"--llc-extra", "--pkg", "--ir-renames", "--libcall-impl", "--shadow-stack-max"} {
		v, n, ok, err := value(name)
		if !ok {
			continue
		}
		if err != nil {
			return 0, err
		}
		switch name {
		case "--default-ptr-color":
			if v == "" {
				return 0, fmt.Errorf("--default-ptr-color needs a value")
			}
			s.o.DefaultPtrColor = v
			s.seen["default-ptr-color"] = true
		case "--goos":
			if !target.KnownGOOS(v) {
				return 0, fmt.Errorf("--goos %s: targets are %s", v, target.Names())
			}
			s.o.Goos = v
		case "--arch":
			if !target.KnownGOARCH(v) {
				return 0, fmt.Errorf("--arch %s: targets are %s", v, target.Names())
			}
			s.o.Arch = v
		case "--keep-tmp":
			if v == "" {
				return 0, fmt.Errorf("--keep-tmp needs a directory")
			}
			s.o.KeepTmp = v
		case "--opt-extra":
			s.o.OptExtra = strings.Fields(v)
		case "--llc-extra":
			s.o.LLCExtra = strings.Fields(v)
		case "--pkg":
			if v == "" {
				return 0, fmt.Errorf("--pkg needs a package path")
			}
			s.o.Pkg = v
			s.seen["pkg"] = true
		case "--ir-renames":
			s.o.IRRenames = v
		case "--libcall-impl":
			s.o.LibcallImpl = v
		case "--shadow-stack-max":
			b, err := parseSize(v)
			if err != nil {
				return 0, fmt.Errorf("--shadow-stack-max %s: %v", v, err)
			}
			s.o.ShadowStackMax = b
		}
		return n, nil
	}
	return 0, nil
}

// productDefaults fills what the user did not pass with the QuickJS-
// validated set `goc go` and `goc check` start from.
func (s *settings) productDefaults() {
	if !s.seen["opt"] {
		s.o.OptLevel = 3
	}
	if !s.seen["default-ptr-color"] {
		s.o.DefaultPtrColor = "cptr"
	}
	if !s.seen["fast-stack-alloca"] {
		s.o.FastStackAlloca = true
	}
}

// target is the resolved --goos/--arch pair.
func (s *settings) target() (target.Target, error) { return target.Resolve(s.o.Goos, s.o.Arch) }

// String is the resolved switches, as `goc go` prints them.
func (s *settings) String() string {
	o := s.o
	f := []string{fmt.Sprintf("-O%d", o.OptLevel)}
	if o.DefaultPtrColor != "" {
		f = append(f, "--default-ptr-color", o.DefaultPtrColor)
	} else if s.seen["default-ptr-color"] {
		f = append(f, "--no-default-ptr-color")
	}
	if o.FastStackAlloca {
		f = append(f, "--fast-stack-alloca")
	} else {
		f = append(f, "--no-fast-stack-alloca")
	}
	if !o.ShadowStack {
		f = append(f, "--no-shadow-stack")
	}
	if o.ShadowStackMax != 0 {
		f = append(f, "--shadow-stack-max", formatSize(o.ShadowStackMax))
	}
	if o.ColorReport {
		f = append(f, "--color-report")
	}
	if t, err := s.target(); err == nil {
		f = append(f, "--goos", t.GOOS, "--arch", t.GOARCH)
	} else {
		f = append(f, "--goos", o.Goos, "--arch", o.Arch)
	}
	if len(o.OptExtra) > 0 {
		f = append(f, "--opt-extra", strings.Join(o.OptExtra, " "))
	}
	if len(o.LLCExtra) > 0 {
		f = append(f, "--llc-extra", strings.Join(o.LLCExtra, " "))
	}
	if o.IRRenames != "" {
		f = append(f, "--ir-renames", o.IRRenames)
	}
	if o.LibcallImpl != "" {
		f = append(f, "--libcall-impl", o.LibcallImpl)
	}
	if o.KeepTmp != "" {
		f = append(f, "--keep-tmp="+o.KeepTmp)
	}
	if o.Pkg != "" {
		f = append(f, "--pkg", o.Pkg)
	}
	return strings.Join(f, " ")
}

const flagsHelp = `Compile switches (goc reads no GOC_* environment variable):
  -O0|-O1|-O2|-O3        LLVM IR optimization level
  --default-ptr-color COLOR
                         Color of an unannotated T* (cptr, sptr, uptr, gptr)
  --no-default-ptr-color Leave that color unset; each pointer is inferred
  --fast-stack-alloca    alloca bumps a pool per goroutine, inline (it grows
                         in segments from 16 MiB of address space).
                         Much faster. Any number of goroutines can be in C
                         code with dynamic allocas at once.
  --no-fast-stack-alloca alloca is one malloc/free per call
  --shadow-stack         Put C locals whose address escapes on a per-goroutine
                         shadow stack that does not move (the default;
                         docs/design/shadow-stack.md)
  --no-shadow-stack      Keep them on the goroutine stack, stored as uptr
                         (removed in the next phase)
  --shadow-stack-max SIZE
                         Most a goroutine's pool (alloca, VLAs, shadow
                         frames) may hold; more is FATAL (default 1G;
                         suffixes K, M, G)
  --color-report         Print the pointer-color table; does not change colors
  --no-color-report
  --goos GOOS --arch GOARCH
                         Target (default: this host, as for go build); the
                         targets are linux/amd64, linux/arm64, darwin/arm64
  --keep-tmp             Keep the work directory
  --keep-tmp=DIR
  --opt-extra STRING     Extra flags for opt
  --llc-extra STRING     Extra flags for goc-llc
  --pkg PATH             Go symbol prefix (default: main, or the import path)
  --ir-renames SPEC      Space-separated old:new IR renames
  --libcall-impl SPEC    Libcalls whose definition is <name>.impl
  --abi0                 Mark the object ABI0 (C-side platform entries, e.g. a libc shim)

The tools are the ones of this tree: bin/clang, bin/opt, bin/llvm-mc and
passes/ in a release; third_party/llvm-19.1.7-clang-build and build/llvm in
a checkout (goc env prints them).
Clang arguments go after --.
`

// parseSize reads a byte count with an optional K, M or G suffix (binary).
func parseSize(v string) (uint64, error) {
	shift := 0
	switch {
	case strings.HasSuffix(v, "K"):
		shift = 10
	case strings.HasSuffix(v, "M"):
		shift = 20
	case strings.HasSuffix(v, "G"):
		shift = 30
	}
	if shift != 0 {
		v = v[:len(v)-1]
	}
	n, err := strconv.ParseUint(v, 10, 64)
	if err != nil || n == 0 || n > (1<<48)>>shift {
		return 0, fmt.Errorf("want a size such as 64M or 2G")
	}
	return n << shift, nil
}

func formatSize(n uint64) string {
	for _, u := range []struct {
		s     string
		shift uint
	}{{"G", 30}, {"M", 20}, {"K", 10}} {
		if n%(1<<u.shift) == 0 {
			return strconv.FormatUint(n>>u.shift, 10) + u.s
		}
	}
	return strconv.FormatUint(n, 10)
}
