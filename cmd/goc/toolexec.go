package main

import (
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"

	"github.com/LoyieKing/goc/internal/pipeline"
)

// cmdToolexec is the go build -toolexec hook:
//
//	go build -a -toolexec "goc toolexec [-pkg P] a.goobj b.goobj [-pkg Q c.goobj...] --" ...
//
// goc already wrote the Go objects; this makes Go's asm and compile steps
// take them for the package they belong to (each -pkg starts a group;
// objects before the first -pkg belong to main; -objects FILE stands for the words
// in FILE; -resolved says that goc resolve or goc go has seen all of them):
//
//  1. after asm -gensymabis: append the def lines of their TEXT symbols
//     (foo.goobj -> foo.symabis), since asm only scanned .s files;
//
//  2. before compile: add a Go file for the package's C++, which runs its
//     global constructors (hooks.go);
//
//  3. after compile: pack each object into the package archive. The Go
//     linker loads an archive member only when its name ends in .o or
//     .syso, so foo.goobj is packed as foo.o.
//
//  4. link: GODEBUG=invalidptr=0 becomes the program's default (see
//     linkArgs).
//
// Any other tool, and any other package, runs unchanged.
func cmdToolexec(args []string) int {
	groups := map[string][]string{}
	args, err := expandFiles(args)
	if err != nil {
		fmt.Fprintf(os.Stderr, "goc toolexec: %v\n", err)
		return 1
	}
	pkg, resolved := "main", false
	i := 0
	for ; i < len(args) && args[i] != "--"; i++ {
		if args[i] == "-pkg" && i+1 < len(args) {
			pkg = args[i+1]
			if _, ok := groups[pkg]; !ok {
				groups[pkg] = nil
			}
			i++
			continue
		}
		if args[i] == "-resolved" {
			resolved = true
			continue
		}
		groups[pkg] = append(groups[pkg], args[i])
	}
	if i+1 >= len(args) {
		fmt.Fprintln(os.Stderr, "usage: goc toolexec [-pkg P] OBJ... [-pkg Q OBJ...] [-objects FILE] -- TOOL ARGS")
		return 2
	}
	tool, targs := args[i+1], args[i+2:]
	base := strings.TrimSuffix(filepath.Base(tool), ".exe")
	if base == "link" {
		targs = linkArgs(targs)
	}
	objs, ours := groups[pkgOf(targs)]
	if (base != "asm" && base != "compile") || !ours {
		if err := syscall.Exec(tool, append([]string{tool}, targs...), os.Environ()); err != nil {
			fmt.Fprintf(os.Stderr, "goc toolexec: %v\n", err)
		}
		return 1
	}
	run := targs
	if base == "compile" {
		dir, err := os.MkdirTemp("", "goc-hooks")
		if err == nil {
			defer os.RemoveAll(dir)
			run, err = withHooks(targs, pkgOf(targs), objs, dir)
		}
		if err == nil && !resolved {
			err = checkResolved(pkgOf(targs), groups)
		}
		if err != nil {
			fmt.Fprintf(os.Stderr, "goc toolexec: %v\n", err)
			return 1
		}
	}
	cmd := exec.Command(tool, run...)
	cmd.Stdin, cmd.Stdout, cmd.Stderr = os.Stdin, os.Stdout, os.Stderr
	if err := cmd.Run(); err != nil {
		if ee, ok := err.(*exec.ExitError); ok {
			return ee.ExitCode()
		}
		fmt.Fprintf(os.Stderr, "goc toolexec: %v\n", err)
		return 1
	}
	switch {
	case base == "asm" && hasArg(targs, "-gensymabis"):
		err = appendSymabis(argAfter(targs, "-o"), objs)
	case base == "compile":
		err = packObjects(tool, argAfter(targs, "-o"), objs)
	}
	if err != nil {
		fmt.Fprintf(os.Stderr, "goc toolexec: %v\n", err)
		return 1
	}
	return 0
}

// linkArgs adds invalidptr=0 to the GODEBUG defaults go build passes to the
// linker. With invalidptr=1 (Go's own default) a stack copy throws "invalid
// pointer found on stack" when a pointer word holds a small integer. C code
// may keep such values in pointers ((void *)2 as a callback's opaque), and C
// frames have pointer maps like Go frames. A //go:debug line or the GODEBUG
// variable still wins. Before go1.21 the runtime has no such variable and the
// linker ignores the -X.
func linkArgs(args []string) []string {
	const x = "-X=runtime.godebugDefault="
	if len(args) == 0 || !hasArg(args, "-o") {
		return args // link -V=full
	}
	out := append([]string(nil), args...)
	for i, a := range out {
		if v, ok := strings.CutPrefix(a, x); ok {
			if !strings.Contains(v, "invalidptr=") {
				out[i] = a + ",invalidptr=0"
			}
			return out
		}
	}
	return append([]string{x + "invalidptr=0"}, out...)
}

// pkgOf is the package an asm or compile command works on.
func pkgOf(args []string) string { return argAfter(args, "-p") }

func argAfter(args []string, flag string) string {
	for i := 0; i+1 < len(args); i++ {
		if args[i] == flag {
			return args[i+1]
		}
	}
	return ""
}

func hasArg(args []string, a string) bool {
	for _, x := range args {
		if x == a {
			return true
		}
	}
	return false
}

func appendSymabis(out string, objs []string) error {
	if out == "" {
		return nil
	}
	if _, err := os.Stat(out); err != nil {
		return nil
	}
	f, err := os.OpenFile(out, os.O_APPEND|os.O_WRONLY, 0)
	if err != nil {
		return err
	}
	defer f.Close()
	for _, obj := range objs {
		sa := pipeline.Side(obj) + ".symabis"
		b, err := os.ReadFile(sa)
		if err != nil {
			continue
		}
		if _, err := f.Write(b); err != nil {
			return err
		}
	}
	fmt.Fprintf(os.Stderr, "toolexec: appended the symabis of %d objects\n", len(objs))
	return nil
}

func packObjects(tool, archive string, objs []string) error {
	if len(objs) == 0 || !strings.HasSuffix(archive, ".a") {
		return nil
	}
	if _, err := os.Stat(archive); err != nil {
		return nil
	}
	// go1.25+ distributions no longer ship pack prebuilt; `go tool pack`
	// builds it on first use.
	pack := []string{filepath.Join(filepath.Dir(tool), "pack")}
	env := os.Environ()
	if st, err := os.Stat(pack[0]); err != nil || st.Mode()&0o111 == 0 {
		pack = []string{"go", "tool", "pack"}
		env = append(env, "GOFLAGS=", "GOTOOLCHAIN=local")
	}
	stage, err := os.MkdirTemp("", "goc-pack")
	if err != nil {
		return err
	}
	defer os.RemoveAll(stage)
	// One pack command for all: each one reads the whole archive first.
	args := append(append([]string(nil), pack[1:]...), "r", archive)
	seen := map[string]bool{}
	for i, obj := range objs {
		name := filepath.Base(obj)
		if s, ok := strings.CutSuffix(name, ".goobj"); ok {
			name = s + ".o"
		}
		if seen[name] { // from another directory
			name = fmt.Sprintf("%d_%s", i, name)
		}
		seen[name] = true
		// A missing object is an error: skipping it links a package
		// whose C functions are undefined.
		abs, err := filepath.Abs(obj)
		if err != nil {
			return err
		}
		if _, err := os.Stat(abs); err != nil {
			return err
		}
		if err := os.Symlink(abs, filepath.Join(stage, name)); err != nil {
			return err
		}
		args = append(args, filepath.Join(stage, name))
	}
	cmd := exec.Command(pack[0], args...)
	cmd.Env = env
	cmd.Stdout, cmd.Stderr = os.Stderr, os.Stderr
	if err := cmd.Run(); err != nil {
		return fmt.Errorf("pack %s: %v", archive, err)
	}
	fmt.Fprintf(os.Stderr, "toolexec: packed %d objects into %s\n", len(objs), archive)
	return nil
}
