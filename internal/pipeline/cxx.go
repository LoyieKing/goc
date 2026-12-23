package pipeline

import (
	"fmt"
	"hash/fnv"
	"path"
	"path/filepath"
	"regexp"
	"strings"
)

// CxxExts are the file name extensions of C++ sources.
var CxxExts = []string{".cc", ".cpp", ".cxx"}

// IsCxx reports whether a source file is C++ by its name.
func IsCxx(src string) bool {
	for _, e := range CxxExts {
		if strings.HasSuffix(src, e) {
			return true
		}
	}
	return false
}

// cxx reports whether this compile is C++: by the file name, or by an
// explicit -x among the clang arguments.
func (o *Options) cxx() bool {
	is := IsCxx(o.Src)
	for i, a := range o.ClangArgs {
		lang, ok := strings.CutPrefix(a, "-x")
		if !ok {
			continue
		}
		if lang == "" && i+1 < len(o.ClangArgs) {
			lang = o.ClangArgs[i+1]
		}
		is = strings.HasPrefix(lang, "c++")
	}
	return is
}

// cxxArgs are the clang switches of a C++ compile. first goes before the
// user's arguments, last after them.
func cxxArgs(user []string) (first, last []string, err error) {
	for _, a := range user {
		switch a {
		case "-fexceptions", "-fcxx-exceptions":
			return nil, nil, fmt.Errorf("%s: goc does not support C++ exceptions", a)
		case "-frtti":
			return nil, nil, fmt.Errorf("%s: goc does not support C++ RTTI (dynamic_cast, typeid)", a)
		}
	}
	return []string{"-std=gnu++20"}, []string{"-fno-exceptions", "-fno-rtti"}, nil
}

// stdArgs drops the -std= switches of the other language, for a package that
// mixes C and C++ under one set of clang arguments.
func stdArgs(args []string, cxx bool) []string {
	var out []string
	for _, a := range args {
		if v, ok := strings.CutPrefix(a, "-std="); ok && strings.Contains(v, "++") != cxx {
			continue
		}
		out = append(out, a)
	}
	return out
}

// MixedArgs are the clang arguments of src in a build that applies args to
// C and C++ files alike.
func MixedArgs(args []string, src string) []string { return stdArgs(args, IsCxx(src)) }

// ObjName is the object file name of a source: foo.goobj for foo.c (and
// foo.goc), foo.cc.goobj for foo.cc, so that the two can sit side by side.
func ObjName(src string) string {
	for _, e := range []string{".c", ".goc"} {
		if s, ok := strings.CutSuffix(src, e); ok {
			return s + ".goobj"
		}
	}
	return src + ".goobj"
}

var notIdent = regexp.MustCompile(`[^A-Za-z0-9_]`)

// TUTag names a source file among the files of its package: in the Go names
// of its static functions, its data and its constructor function. A build
// system compiles a/init.cc and b/init.cc into one package, so a directory
// counts: it goes in front of the name if the path is relative (without the
// ../ it starts with), and a hash of it behind the name if it is absolute.
func TUTag(src string) string {
	abs := filepath.IsAbs(src)
	src = filepath.ToSlash(filepath.Clean(src))
	if dir, base := path.Split(src); abs {
		h := fnv.New32a()
		h.Write([]byte(dir))
		src = fmt.Sprintf("%s_%08x", base, h.Sum32())
	}
	for strings.HasPrefix(src, "../") {
		src = src[len("../"):]
	}
	return notIdent.ReplaceAllString(src, "_")
}
