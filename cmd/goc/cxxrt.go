package main

import (
	_ "embed"
	"fmt"
	"os"
	"path/filepath"
	"strings"

	"github.com/LoyieKing/goc/internal/convert"
	"github.com/LoyieKing/goc/internal/pipeline"
	"github.com/LoyieKing/goc/internal/target"
	"github.com/LoyieKing/goc/internal/toolchain"
)

//go:embed cxxrt/goc_cxxrt.cc
var cxxrtSrc []byte

// inCxxRuntime reports whether goc_cxxrt.cc defines the C symbol name.
func inCxxRuntime(name string) bool {
	switch name {
	case "__cxa_guard_acquire", "__cxa_guard_release", "__cxa_guard_abort", "__cxa_pure_virtual",
		"__cxa_deleted_virtual", "__cxa_atexit", "__cxa_thread_atexit", "__dso_handle",
		"__goc_tls_get", "__goc_tls_exit", "goc_tls_finish", "goc_tls_reap", "_ZSt7nothrow":
		return true
	}
	for _, p := range []string{"_Znw", "_Zna", "_Zdl", "_Zda"} { // operator new, new[], delete, delete[]
		if strings.HasPrefix(name, p) {
			return true
		}
	}
	return false
}

// addCxxRuntime compiles goc_cxxrt.cc into the first package that uses a part
// of it no package defines. dir is where that package's objects go.
func addCxxRuntime(t *toolchain.Tools, o pipeline.Options, units []*cUnit, dir func(*cUnit) string) error {
	defined := func(name string) bool {
		for _, u := range units {
			if u.strong[name] || u.weak[name] {
				return true
			}
		}
		return false
	}
	for _, u := range units {
		need := false
		for name := range u.refs {
			need = need || inCxxRuntime(name) && !defined(name)
		}
		if !need {
			continue
		}
		obj, err := buildCxxRuntime(t, o, u.pkg, filepath.Join(dir(u), "goc-cxxrt"), defined)
		if err != nil {
			return err
		}
		u.objs = append(u.objs, obj)
		return u.load()
	}
	return nil
}

func buildCxxRuntime(t *toolchain.Tools, o pipeline.Options, pkg, dir string, defined func(string) bool) (string, error) {
	off, err := convert.GOffsets()
	if err != nil {
		return "", err
	}
	goid, ok1 := off["goid"]
	status, ok2 := off["atomicstatus"]
	if !ok1 || !ok2 {
		return "", fmt.Errorf("this Go's facts lack the goid offset (goc-gometa)")
	}
	tgt, err := target.Resolve(o.Goos, o.Arch)
	if err != nil {
		return "", err
	}
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return "", err
	}
	o.Src, o.Out, o.TU = filepath.Join(dir, "goc_cxxrt.cc"), filepath.Join(dir, "goc_cxxrt.goobj"), "goc_cxxrt_cc"
	if err := os.WriteFile(o.Src, cxxrtSrc, 0o644); err != nil {
		return "", err
	}
	o.Pkg, o.OptLevel, o.DefaultPtrColor = pkg, max(o.OptLevel, 1), "cptr"
	o.ColorReport, o.CheckStackStores, o.KeepTmp, o.GoABI = false, false, "", ""
	o.OptExtra, o.LLCExtra, o.IRRenames = nil, nil, ""
	// Its loops must not become calls of memcpy or memset: a program's own
	// may use a thread_local.
	o.ClangArgs = []string{"-fno-builtin", fmt.Sprintf("-DGOC_G_GOID=%d", goid), fmt.Sprintf("-DGOC_G_STATUS=%d", status),
		fmt.Sprintf("-DGOC_START_REAPER=%q", pkg+"."+startReaper)}
	if tgt.GOOS == "darwin" {
		o.ClangArgs = append(o.ClangArgs, "-DGOC_DARWIN")
	}
	if defined("_Znwm") {
		o.ClangArgs = append(o.ClangArgs, "-DGOC_USER_NEW")
	}
	if defined("malloc") && defined("free") && defined("posix_memalign") {
		o.ClangArgs = append(o.ClangArgs, "-DGOC_LIBC")
	}
	if defined("_ZSt15get_new_handlerv") {
		o.ClangArgs = append(o.ClangArgs, "-DGOC_NEW_HANDLER")
	}
	return o.Out, pipeline.Build(t, o)
}
