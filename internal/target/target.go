// Package target is the table of goc targets: the GOOS/GOARCH pairs goc
// writes Go objects for, and what each one changes in code generation.
//
// Code is always generated for a linux ELF triple. ELF is only the
// transport between llvm-mc and the converter (internal/convert); the Go
// linker writes the final ELF or Mach-O for the target GOOS. What differs
// per target is the calling convention (GOARCH) and the registers the
// platform or Go reserve.
package target

import (
	"fmt"
	"runtime"
	"strings"
)

// Target is one GOOS/GOARCH pair goc supports.
type Target struct {
	GOOS, GOARCH string
	// Triple is the codegen triple (clang -target, llc -mtriple, llvm-mc).
	Triple string
	// Reserved are the registers C code must not allocate: Go's g register
	// on arm64 (x28), and the platform register on darwin/arm64 (x18).
	// amd64 reads g from TLS and reserves none.
	Reserved []string
}

var all = []Target{
	{GOOS: "linux", GOARCH: "amd64", Triple: "x86_64-unknown-linux-gnu"},
	{GOOS: "linux", GOARCH: "arm64", Triple: "aarch64-unknown-linux-gnu", Reserved: []string{"x28"}},
	{GOOS: "darwin", GOARCH: "arm64", Triple: "aarch64-unknown-linux-gnu", Reserved: []string{"x28", "x18"}},
}

// All returns every supported target.
func All() []Target { return append([]Target(nil), all...) }

// String is GOOS/GOARCH.
func (t Target) String() string { return t.GOOS + "/" + t.GOARCH }

// Names lists the supported targets, space-separated.
func Names() string {
	n := make([]string, len(all))
	for i, t := range all {
		n[i] = t.String()
	}
	return strings.Join(n, " ")
}

// KnownGOOS reports whether some target has this GOOS.
func KnownGOOS(goos string) bool {
	for _, t := range all {
		if t.GOOS == goos {
			return true
		}
	}
	return false
}

// KnownGOARCH reports whether some target has this GOARCH.
func KnownGOARCH(goarch string) bool {
	for _, t := range all {
		if t.GOARCH == goarch {
			return true
		}
	}
	return false
}

// Resolve returns the target for goos and goarch; empty means this host's,
// as for go build. darwin/amd64 is not a target: goc's amd64 code reads g
// from %fs:-8, the linux/amd64 TLS slot.
func Resolve(goos, goarch string) (Target, error) {
	if goos == "" {
		goos = runtime.GOOS
	}
	if goarch == "" {
		goarch = runtime.GOARCH
	}
	for _, t := range all {
		if t.GOOS == goos && t.GOARCH == goarch {
			return t, nil
		}
	}
	return Target{}, fmt.Errorf("%s/%s is not a goc target (targets: %s)", goos, goarch, Names())
}

// ClangArgs are the target switches of the clang frontend.
func (t Target) ClangArgs() []string {
	args := []string{"-target", t.Triple}
	for _, r := range t.Reserved {
		args = append(args, "-ffixed-"+r)
	}
	if t.GOARCH == "arm64" {
		// Declarations are dso_local, so llc reaches them with ADRP pairs,
		// not GOT loads.
		args = append(args, "-fno-pic")
		// Atomics in line (LSE or LL/SC). clang turns outline atomics on
		// for a Linux triple when it finds a new enough libgcc on the build
		// host, which makes the code depend on the host: __aarch64_cas4_acq_rel
		// and friends live in libgcc, which a goc program does not link.
		args = append(args, "-mno-outline-atomics")
	}
	return args
}

// LLCAttrs is the llc -mattr value: the reserved registers ("" if none).
func (t Target) LLCAttrs() string {
	attrs := make([]string, len(t.Reserved))
	for i, r := range t.Reserved {
		attrs[i] = "+reserve-" + r
	}
	return strings.Join(attrs, ",")
}
