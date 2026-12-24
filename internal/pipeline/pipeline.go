// Package pipeline compiles one C or C++ file into a Go object: the patched clang,
// the goc IR passes in opt, the lowering to Go ABI thunks, goc-llc,
// llvm-mc, and the converter. It is the only compile pipeline; `goc build`,
// `goc go` and the tests all run it.
//
//	clang -emit-llvm          a.ll
//	goc-cxx, goc-color-escape a.color.ll
//	goc-uptr-inline           a.gate.ll   -O0: goc-shadow-frames first
//	O1-3 (-O>0 only)          a.opt.ll    default<On> minus argpromotion, globalopt
//	goc-shadow-frames         a.frames.ll the shadow frames, after inlining
//	goc-stackmap              a.sm.ll     after inlining, on the merged frames
//	goc-reanchor              a.reanchor.ll
//	fix-ir, rename-ir         body.ll
//	Go ABI thunks             body.impl.ll, thunks.s, thunks.goc.s
//	goc-stackmap (-O0 only)   body.sm.ll
//	goc-llc                   body.s, body.goc.s
//	llvm-mc                   body.llc.o  (the .gocobj)
//	convert                   OUT, OUT.symabis
//
// Beside OUT (foo.goobj) it leaves foo.gocobj, foo.symabis, foo.convert and
// foo.resolved (the converter's arguments, for Resolve) and foo.ll (the IR goc-llc compiled).
package pipeline

import (
	"bytes"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"sort"
	"strings"

	"github.com/LoyieKing/goc/internal/convert"
	"github.com/LoyieKing/goc/internal/lower"
	"github.com/LoyieKing/goc/internal/target"
	"github.com/LoyieKing/goc/internal/toolchain"
)

// Options of one compile. The zero value is `goc build`'s default: -O0,
// this host's target, package main, no default pointer color.
type Options struct {
	Src, Out        string
	TU              string // names the file in its package (default TUTag(Src))
	OptLevel        int    // 0..3
	DefaultPtrColor string // cptr, sptr, uptr, gptr or "" (inferred)
	FastStackAlloca bool
	// ShadowStackMax caps a goroutine's dynamic-alloca pool in bytes (0:
	// the pass default, 1 GiB).
	ShadowStackMax uint64
	ColorReport    bool
	// CheckStackStores tests at run time that no goroutine stack address
	// is stored outside the stack.
	CheckStackStores bool
	Goos, Arch       string // target (internal/target); "" is this host's
	KeepTmp          string // keep the work files in this directory
	GoABI            string // also write the thunks' goabi.json here
	OptExtra         []string
	LLCExtra         []string
	Pkg              string // Go symbol prefix (default main)
	IRRenames        string // space-separated old:new
	LibcallImpl      string // space-separated libcall names
	ABI0             bool   // C-side platform entries (a libc shim)
	ClangArgs        []string

	Stdout, Stderr io.Writer
}

// Build runs the pipeline with the tools t.
func Build(t *toolchain.Tools, o Options) error {
	tgt, err := target.Resolve(o.Goos, o.Arch)
	if err != nil {
		return err
	}
	o.Goos, o.Arch = tgt.GOOS, tgt.GOARCH
	b := &builder{t: t, o: o, tgt: tgt, env: t.Env(os.Environ())}
	if b.o.Pkg == "" {
		b.o.Pkg = "main"
	}
	if b.o.Stdout == nil {
		b.o.Stdout = os.Stdout
	}
	if b.o.Stderr == nil {
		b.o.Stderr = os.Stderr
	}
	return b.run()
}

type builder struct {
	t   *toolchain.Tools
	o   Options
	tgt target.Target
	env []string
	tmp string
}

var amd64Host = regexp.MustCompile(`movq[[:space:]]+%%fs:-8|"syscall"`)

func (b *builder) run() error {
	o := &b.o
	if o.OptLevel < 0 || o.OptLevel > 3 {
		return fmt.Errorf("-O%d: want 0, 1, 2 or 3", o.OptLevel)
	}
	if o.Out == "" {
		o.Out = ObjName(o.Src)
	}
	if o.TU == "" {
		o.TU = TUTag(o.Src)
	}
	// The .goobj and its .gocobj/.symabis/.ll siblings are written last;
	// create their directory now rather than fail after the whole compile.
	if err := os.MkdirAll(filepath.Dir(o.Out), 0o755); err != nil {
		return err
	}
	if o.Arch == "arm64" {
		// A file that still contains the amd64 host sequence is refused
		// rather than compiled into a binary that reads FS or traps in
		// syscall.
		src, err := os.ReadFile(o.Src)
		if err != nil {
			return err
		}
		if amd64Host.Match(src) {
			return fmt.Errorf("%s is a linux/amd64 host (movq %%%%fs:-8 or syscall) and is not ported to arm64", o.Src)
		}
	}
	if o.KeepTmp != "" {
		if err := os.MkdirAll(o.KeepTmp, 0o755); err != nil {
			return err
		}
		b.tmp = o.KeepTmp
		defer fmt.Fprintf(o.Stderr, "goc build: kept %s\n", b.tmp)
	} else {
		d, err := os.MkdirTemp("", "goc-build")
		if err != nil {
			return err
		}
		b.tmp = d
		defer os.RemoveAll(d)
	}
	body, prepared, err := b.frontend()
	if err != nil {
		return err
	}
	if err := b.backend(body, prepared); err != nil {
		return fmt.Errorf("%v\ngoc build: real-body lower failed; no object emitted", err)
	}
	fmt.Fprintf(o.Stdout, "goc build: wrote %s\n", o.Out)
	return nil
}

func (b *builder) path(name string) string { return filepath.Join(b.tmp, name) }

// tool runs one tool with the clang tree's libLLVM on LD_LIBRARY_PATH.
func (b *builder) tool(bin string, args ...string) error {
	cmd := exec.Command(bin, args...)
	cmd.Env = b.env
	cmd.Stdout = b.o.Stderr
	cmd.Stderr = b.o.Stderr
	if err := cmd.Run(); err != nil {
		return fmt.Errorf("%s: %v", filepath.Base(bin), err)
	}
	return nil
}

func (b *builder) opt(passes string, extra []string, in, out string) error {
	args := []string{"-load-pass-plugin=" + b.t.Passes, "-passes=" + passes, longNames}
	args = append(args, extra...)
	return b.tool(b.t.Opt, append(args, "-S", in, "-o", out)...)
}

// colorEscape runs the pointer-color passes on a.ll. A build's a.ll has line
// tables only, so an error could not name the local it is about; on failure
// the frontend runs again (clangArgs plus -g) and the errors printed are the
// ones from that IR.
func (b *builder) colorEscape(passes string, colorArgs, clangArgs []string) error {
	in, out := b.path("a.ll"), b.path("a.color.ll")
	if b.o.ColorReport { // already -g
		return b.opt(passes, colorArgs, in, out)
	}
	stderr := b.o.Stderr
	defer func() { b.o.Stderr = stderr }()
	var first, named bytes.Buffer
	b.o.Stderr = &first
	err := b.opt(passes, colorArgs, in, out)
	if err != nil {
		b.o.Stderr = io.Discard // clang's warnings are out already
		dbg := b.path("a.dbg.ll")
		// The last -g option and the last -o win.
		if b.tool(b.t.Clang, append(clangArgs[:len(clangArgs):len(clangArgs)], "-g", "-o", dbg)...) == nil {
			b.o.Stderr = &named
			if b.opt(passes, colorArgs, dbg, out) != nil {
				first = named
			}
		}
	}
	stderr.Write(first.Bytes())
	return err
}

// frameArgs are the clang switches a frame on a goroutine stack depends on.
// They come after the user's: a build system passes -fstack-protector, whose
// canary is at an address that a Go program uses for something else.
func frameArgs(level int) []string {
	args := []string{"-mno-red-zone", "-fno-stack-protector", "-fno-stack-clash-protection", "-fno-asynchronous-unwind-tables"}
	if level > 0 {
		args = append(args, "-fno-omit-frame-pointer", "-mno-omit-leaf-frame-pointer", "-fno-optimize-sibling-calls")
	}
	return args
}

// frontend: clang, then the IR passes up to the stack maps. It returns the
// IR to lower and whether goc-stackmap already ran on it.
func (b *builder) frontend() (string, bool, error) {
	o := &b.o
	// IR value names do not matter: the passes and goc-llc mark the stack
	// slots they track with metadata (llvm/include/Goc/SlotMD.h).
	args := []string{"-D__GOC__=1", "-I", b.t.Include, "-emit-llvm", "-S", fmt.Sprintf("-O%d", o.OptLevel)}
	if o.ColorReport {
		// Names and declaration lines for bare T* live in debug info.
		args = append(args, "-g")
	} else {
		// File and line rows of the .goc tables (and the inline tree) come
		// from line-table debug locations; they do not change the code.
		args = append(args, "-gline-tables-only")
	}
	if o.OptLevel == 0 {
		args = append(args, "-Xclang", "-disable-O0-optnone")
	} else {
		// Color/escape analysis must see the original pointer stores before
		// SROA and inlining. -disable-llvm-passes keeps this IR uninlined
		// without stamping noinline (which would block the inliner below).
		args = append(args, "-fwrapv", "-fno-strict-aliasing", "-Xclang", "-disable-llvm-passes")
	}
	fmt.Fprintf(o.Stderr, "goc build: clang=%s\n", b.t.Clang)
	// The target's triple, reserved registers (llc reserves the same ones)
	// and code model; see internal/target.
	args = append(args, b.tgt.ClangArgs()...)
	if o.Arch == "arm64" {
		if st, err := os.Stat("/usr/aarch64-linux-gnu/include"); err == nil && st.IsDir() {
			args = append(args, "-isystem", "/usr/aarch64-linux-gnu/include")
		}
	}
	var last []string
	if o.cxx() {
		var first []string
		var err error
		if first, last, err = cxxArgs(o.ClangArgs); err != nil {
			return "", false, err
		}
		args = append(args, first...)
	}
	args = append(append(args, o.ClangArgs...), last...)
	args = append(args, frameArgs(o.OptLevel)...)
	args = append(args, "-o", b.path("a.ll"), o.Src)
	if err := b.tool(b.t.Clang, args...); err != nil {
		return "", false, fmt.Errorf("Clang Sema/frontend failed for %s", o.Src)
	}

	passes := "goc-cxx,goc-color-escape"
	if o.ColorReport {
		passes = "goc-cxx,print<goc-color>,goc-color-escape"
	}
	if o.cxx() {
		// Split coroutines first: goc's passes have to see what goes into the
		// coroutine frame, in ordinary functions.
		passes = "coro-early,cgscc(coro-split),coro-cleanup," + passes
	}
	colorArgs := []string{"-goc-tu=" + o.TU}
	if o.DefaultPtrColor != "" {
		colorArgs = append(colorArgs, "-default-ptr-color="+o.DefaultPtrColor)
	}
	// The shadow frame (docs/design/shadow-stack.md) shares the
	// dynamic-alloca scope when both use the pool.
	if o.FastStackAlloca {
		colorArgs = append(colorArgs, "-goc-fast-stack-alloca")
	}
	if o.CheckStackStores {
		colorArgs = append(colorArgs, "-goc-check-stack-stores")
	}
	if err := b.colorEscape(passes, colorArgs, args); err != nil {
		return "", false, fmt.Errorf("pointer-color/escape analysis failed for %s", o.Src)
	}
	body := b.path("a.color.ll")
	if o.ColorReport {
		// print<goc-color> already ran. Drop debug info only (no-realign-stack
		// would land after a !dbg attachment, which llc rejects).
		if err := b.tool(b.t.Opt, longNames, "--strip-debug", "-S", body, "-o", b.path("a.color.nodbg.ll")); err != nil {
			return "", false, fmt.Errorf("failed to strip debug info after color report for %s", o.Src)
		}
		body = b.path("a.color.nodbg.ll")
	}
	// Every goc_uptr_* / goc_stack_* / goc_dynalloc call gets an internal
	// alwaysinline body (there is no runtime library), at every -O.
	uptrArgs := []string{"-goc-goos=" + o.Goos}
	if o.FastStackAlloca {
		uptrArgs = append(uptrArgs, "-goc-fast-stack-alloca")
	}
	if o.ShadowStackMax != 0 {
		uptrArgs = append(uptrArgs, fmt.Sprintf("-goc-shadow-stack-max=%d", o.ShadowStackMax))
	}
	// The locals whose address escapes move to the shadow stack
	// (docs/design/shadow-stack.md §5) once On has inlined: those whose
	// address no longer escapes are then registers, and the callees inlined
	// into a function share its frame.
	gate := "function(goc-uptr-inline)"
	if o.OptLevel == 0 {
		gate = "goc-shadow-frames," + gate
	}
	if err := b.opt(gate, uptrArgs, body, b.path("a.gate.ll")); err != nil {
		return "", false, err
	}
	body = b.path("a.gate.ll")
	if o.OptLevel == 0 {
		return body, false, nil
	}
	// Maps are recorded after On on the merged frames. Stack maps model
	// SysV outgoing areas; argpromotion and globalopt rewrite internal calls
	// (fastcc, fewer args) and would make those offsets lie. The textual
	// pipeline does not carry default<O3>'s inliner threshold (250; a
	// textual "inline" uses 225), see docs/research/perf-gap.md.
	cmd := exec.Command(b.t.Opt, longNames, fmt.Sprintf("-passes=default<O%d>", o.OptLevel),
		"-print-pipeline-passes", "-disable-output", "/dev/null")
	cmd.Env = b.env
	cmd.Stderr = o.Stderr
	out, err := cmd.Output()
	if err != nil {
		return "", false, fmt.Errorf("opt -print-pipeline-passes: %v", err)
	}
	pipe := strings.TrimRight(string(out), "\n")
	pipe = strings.ReplaceAll(pipe, ",argpromotion", "")
	pipe = strings.ReplaceAll(pipe, ",globalopt", "")
	// goc-name-blocks: LLVM 19's .ll reader can merge a numbered and a named
	// blockaddress target; name them before printing.
	pipe += ",function(goc-name-blocks)"
	if err := b.opt(pipe, o.OptExtra, body, b.path("a.opt.ll")); err != nil {
		return "", false, err
	}
	fmt.Fprintf(o.Stderr, "goc build: O%d inlined before stack maps\n", o.OptLevel)
	// The pool's bodies for the frames are inlined in turn and tidied.
	frames := "goc-shadow-frames,function(goc-uptr-inline),always-inline," +
		"function(early-cse,instcombine<no-verify-fixpoint>,simplifycfg),globaldce,function(goc-name-blocks)"
	if err := b.opt(frames, uptrArgs, b.path("a.opt.ll"), b.path("a.frames.ll")); err != nil {
		return "", false, err
	}
	// Inlining is done. Record maps on the surviving functions, then spill
	// frame addresses On left in SSA across calls. Nothing after this may
	// inline: a caller cannot retarget a callee's frame-word offsets.
	if err := b.opt("goc-stackmap", nil, b.path("a.frames.ll"), b.path("a.sm.ll")); err != nil {
		return "", false, err
	}
	if err := b.opt("goc-reanchor", nil, b.path("a.sm.ll"), b.path("a.reanchor.ll")); err != nil {
		return "", false, err
	}
	return b.path("a.reanchor.ll"), true, nil
}

// longNames lets the LLVM tools read back what they wrote: a label is named
// after the function inlined there, names of C++ templates run to thousands
// of characters, and LLVM cuts them at 1024 but adds a number to a duplicate.
const longNames = "-non-global-value-max-name-size=1048576"

// backend lowers the IR into the Go object: Go ABI thunks, goc-llc,
// llvm-mc, convert.
func (b *builder) backend(in string, prepared bool) error {
	o := &b.o
	ll := b.path("body.ll")
	if err := copyFile(in, ll); err != nil {
		return err
	}
	// Go's ABI only guarantees 8-byte stack alignment at a call on amd64;
	// fix-ir tells the backend (override-stack-alignment) and gives every
	// defined function "no-realign-stack", so the frame geometry stays fixed
	// and pcsp stays exact (docs/design/codegen.md).
	if err := lower.FixIR(ll, o.Arch); err != nil {
		return err
	}
	src, err := os.ReadFile(ll)
	if err != nil {
		return err
	}
	// The sentinel is one 32-bit immediate only on amd64 (arm64 splits it
	// into MOVZ/MOVK halves).
	magic := o.Arch == "amd64" && regexp.MustCompile(`28C0DE42|0x28c0de42|683728450`).Match(src)
	// IR-level redirects for compiler-emitted libc calls that -D macros
	// cannot reach (e.g. @memcpy from struct copies).
	if o.IRRenames != "" {
		if err := lower.RenameIR(ll, o.IRRenames); err != nil {
			return err
		}
	}
	goabi := b.path("goabi.json")
	if err := lower.WriteGoABI(ll, b.path("body.impl.ll"), b.path("thunks.s"), goabi, b.path("thunks.goc.s"), o.Arch); err != nil {
		return err
	}
	if o.GoABI != "" {
		if err := copyFile(goabi, o.GoABI); err != nil {
			return err
		}
	}
	if err := copyFile(b.path("body.impl.ll"), ll); err != nil {
		return err
	}
	if !prepared {
		// -O0: record the stack-map roots on the IR goc-llc compiles.
		if err := b.opt("goc-stackmap", []string{"-goc-arg-slots"}, ll, b.path("body.sm.ll")); err != nil {
			return err
		}
		if st, err := os.Stat(b.path("body.sm.ll")); err != nil || st.Size() == 0 {
			return fmt.Errorf("empty stackmap IR")
		}
		ll = b.path("body.sm.ll")
	}
	// The converter names the ABI profile of the Go in PATH (from that
	// release's facts, internal/gometa/data); goc-llc records it.
	profile, err := convert.Profile(o.Arch)
	if err != nil {
		return err
	}
	args := llcArgs(o.OptLevel, b.tgt)
	args = append(args, o.LLCExtra...)
	// The C functions are ABI0 symbols: where a Go ABI thunk wraps one, the
	// thunk owns the ABIInternal name.
	// One section per function: every reference between functions then
	// carries an ELF relocation, so the converter never patches code.
	args = append(args, "-function-sections", "-goc-sym-abi=0", "-goc-profile="+profile)
	args = append(args, "-goc-tables", b.path("body.goc.s"), "-filetype=asm", "-o", b.path("body.s"), ll)
	if err := b.tool(b.t.LLC, args...); err != nil {
		return err
	}
	if o.Arch == "amd64" {
		// Without realignment an amd64 frame is only 8-byte aligned, so
		// aligned SSE memory moves would #GP.
		if err := lower.AlignASM(b.path("body.s")); err != nil {
			return err
		}
	}
	// The Go thunks and both table files go into the same assembly, so one
	// relocatable object holds every .text contribution (no linker).
	var asm []byte
	for _, f := range []string{"body.s", "thunks.s", "body.goc.s", "thunks.goc.s"} {
		c, err := os.ReadFile(b.path(f))
		if err != nil {
			return err
		}
		asm = append(asm, c...)
	}
	if err := os.WriteFile(b.path("body.thunks.s"), asm, 0o644); err != nil {
		return err
	}
	elf := b.path("body.llc.o")
	if err := b.tool(b.t.MC, "-filetype=obj", "-triple="+b.tgt.Triple, "-o", elf, b.path("body.thunks.s")); err != nil {
		return err
	}
	side := Side(o.Out)
	cargs := []string{"-p", o.Pkg, "-goarch", o.Arch, "-goos", o.Goos, "-tu", o.TU}
	if o.LibcallImpl != "" {
		cargs = append(cargs, "-libcall-impl", o.LibcallImpl)
	}
	if err := copyFile(elf, side+".gocobj"); err != nil {
		return err
	}
	if err := os.WriteFile(side+".convert", []byte(strings.Join(cargs, "\n")), 0o644); err != nil {
		return err
	}
	if err := Resolve(o.Out, nil); err != nil {
		return err
	}
	if magic {
		if err := lower.ObjectHasMagic(o.Out); err != nil {
			return err
		}
	}
	if err := copyFile(ll, side+".ll"); err != nil {
		return err
	}
	return nil
}

// llcArgs: per-call Direct locations are the roots, so RBP stays valid at
// every call. Spill slots share (root allocas are not spill slots).
// Call-frame opt would turn a reserved outgoing area into PUSH/POP, so SP
// would not be the constant pcsp claims. Tail merging would hoist a CALL
// shared by two blocks into a common tail and give it another path's
// roots. Tail duplication stays on (QuickJS dispatch blocks are shared
// tails).
func llcArgs(optLevel int, t target.Target) []string {
	args := []string{fmt.Sprintf("-O%d", optLevel), "-mtriple=" + t.Triple,
		longNames, "-frame-pointer=all", "-enable-shrink-wrap=false", "-disable-tail-calls",
		"-enable-tail-merge=false", "-tail-dup-pred-size=1000", "-tail-dup-succ-size=1000"}
	if attrs := t.LLCAttrs(); attrs != "" {
		args = append(args, "-mattr="+attrs) // the registers clang keeps free
	}
	switch t.GOARCH {
	case "amd64":
		args = append(args, "-relocation-model=pic", "-no-x86-call-frame-opt")
	case "arm64":
		// Static model: extern data is reached with ADRP+ADD/LDR, not a GOT
		// pair llc may split. Jump tables stay 4-byte: goc-llc inserts code
		// after the compression pass sized them. Branch relaxation also runs
		// before goc-llc inserts its code, so a TBZ/CBZ/B.cond it left short
		// can end up out of range (Bellard's JS_CallInternal): relax as if
		// the ranges were a quarter of the real ones.
		args = append(args, "-relocation-model=static",
			"-aarch64-enable-compress-jump-tables=false",
			"-aarch64-tbz-offset-bits=12", "-aarch64-cbz-offset-bits=17",
			"-aarch64-bcc-offset-bits=17")
	}
	return args
}

// Resolve makes the Go object out again from its .gocobj, now that the other
// objects of the program are known: extern says where C names are defined
// that this object leaves undefined, or defines weakly (goc tool convert's
// -extern-pkg).
func Resolve(out string, extern map[string]string) error { return ResolveTo(out, out, extern) }

// ResolveTo is Resolve with the result in another place: out, with its side
// files, from obj, which stays as it is. The ELF file is a link to obj's.
func ResolveTo(obj, out string, extern map[string]string) error {
	from, side := Side(obj), Side(out)
	b, err := os.ReadFile(from + ".convert")
	if err != nil {
		return err
	}
	args := append([]string{"-in", from + ".gocobj", "-o", out, "-symabis", side + ".symabis"},
		strings.Split(string(b), "\n")...)
	w := make([]string, 0, len(extern))
	for name, pkg := range extern {
		w = append(w, name+"="+pkg)
	}
	sort.Strings(w)
	if err := os.WriteFile(side+".resolved", []byte(strings.Join(w, "\n")), 0o644); err != nil {
		return err
	}
	if side != from {
		elf, err := filepath.Abs(from + ".gocobj")
		if err != nil {
			return err
		}
		if err := os.WriteFile(side+".convert", b, 0o644); err != nil {
			return err
		}
		if err := os.Remove(side + ".gocobj"); err != nil && !os.IsNotExist(err) {
			return err
		}
		if err := os.Symlink(elf, side+".gocobj"); err != nil {
			return err
		}
	}
	args = append(args, "-extern-pkg", strings.Join(w, " "))
	if rc := convert.Main(args); rc != 0 {
		return fmt.Errorf("convert %s.gocobj failed", from)
	}
	return nil
}

// Resolved is what the last Resolve of an object was told.
func Resolved(out string) (map[string]string, error) {
	b, err := os.ReadFile(Side(out) + ".resolved")
	if err != nil {
		return nil, err
	}
	m := map[string]string{}
	for _, l := range strings.Split(string(b), "\n") {
		if name, pkg, ok := strings.Cut(l, "="); ok {
			m[name] = pkg
		}
	}
	return m, nil
}

// Side is the stem of an object path: foo.goobj (or foo.o) -> foo. The
// .gocobj, .symabis and .ll of foo.goobj are foo.gocobj, foo.symabis, foo.ll.
func Side(out string) string {
	switch {
	case strings.HasSuffix(out, ".goobj"):
		return strings.TrimSuffix(out, ".goobj")
	case strings.HasSuffix(out, ".o"):
		return strings.TrimSuffix(out, ".o")
	}
	return out
}

func copyFile(src, dst string) error {
	b, err := os.ReadFile(src)
	if err != nil {
		return err
	}
	return os.WriteFile(dst, b, 0o644)
}
