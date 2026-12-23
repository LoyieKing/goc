package lower

import (
	"strconv"
	"strings"
)

// cxxLinkage reports whether a function name is the C++ compiler's: a
// mangled name, or a helper it makes for constructors and thread_local
// variables. Go cannot call such a function, so it gets no thunk.
func cxxLinkage(name string) bool {
	for _, p := range []string{"_Z", "_GLOBAL__", "__cxx_global_", "__tls_init"} {
		if strings.HasPrefix(name, p) {
			return true
		}
	}
	return false
}

// cxxBaseName is the unqualified name in an Itanium-mangled function name:
// add for _Z3addii, _ZN2ns3addEii and _ZN2ns1T3addEi. It is "" for a name
// that is not a plain identifier at the end of its scopes (an operator, a
// constructor, a template instance).
func cxxBaseName(sym string) string {
	s, ok := strings.CutPrefix(sym, "_Z")
	if !ok {
		return ""
	}
	nested := false
	if t, ok := strings.CutPrefix(s, "N"); ok {
		nested, s = true, strings.TrimLeft(t, "rVKRO")
	}
	s = strings.TrimPrefix(s, "L")
	name := ""
	for {
		i := 0
		for i < len(s) && s[i] >= '0' && s[i] <= '9' {
			i++
		}
		n, err := strconv.Atoi(s[:i])
		if err != nil || n <= 0 || n > len(s)-i {
			break
		}
		name, s = s[i:i+n], s[i+n:]
		if !nested {
			return name
		}
	}
	if nested && !strings.HasPrefix(s, "E") {
		return ""
	}
	return name
}
