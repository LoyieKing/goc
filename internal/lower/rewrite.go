package lower

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"os"
	"regexp"
	"strconv"
	"strings"
)

// FixIR stamps the amd64 Go stack alignment onto LLVM IR and marks every
// defined function no-realign-stack. arm64 Go already keeps a 16-byte SP,
// so only the attribute is added there.
func FixIR(path, arch string) error {
	b, err := os.ReadFile(path)
	if err != nil {
		return err
	}
	ll := string(b)
	if arch == "" {
		arch = "amd64"
	}
	if arch != "arm64" && !strings.Contains(ll, "override-stack-alignment") {
		// A metadata id above every one in use (debug info has thousands).
		id := 9000
		for _, m := range regexp.MustCompile(`(?m)^!([0-9]+) = `).FindAllStringSubmatch(ll, -1) {
			if n, _ := strconv.Atoi(m[1]); n >= id {
				id = n + 1
			}
		}
		md := "!" + strconv.Itoa(id)
		if strings.Contains(ll, "!llvm.module.flags = !{") {
			ll = strings.Replace(ll, "!llvm.module.flags = !{", "!llvm.module.flags = !{"+md+", ", 1)
		} else {
			ll += "\n!llvm.module.flags = !{" + md + "}\n"
		}
		ll += "\n" + md + " = !{i32 1, !\"override-stack-alignment\", i32 8}\n"
		fmt.Fprintln(os.Stderr, "realbody: override-stack-alignment=8 (no aligned SSE on the C stack)")
	}
	if arch != "arm64" {
		ll = capVectorAlign(ll)
	}
	return os.WriteFile(path, []byte(noRealign(ll)), 0o644)
}

var (
	defineRE = regexp.MustCompile(`(?m)^define [^\n]*$`)
	// What the grammar puts between the parameters and the attributes.
	afterParamsRE = regexp.MustCompile(`^(?: (?:local_)?unnamed_addr)?(?: addrspace\([^)]*\))?`)
)

// noRealign marks every defined function no-realign-stack. The attribute goes
// in front of the others: section, comdat, align, gc, prefix, prologue,
// personality and the metadata attachments come after all attributes.
func noRealign(ll string) string {
	return defineRE.ReplaceAllStringFunc(ll, func(s string) string {
		if strings.Contains(s, `"no-realign-stack"`) {
			return s
		}
		at := paramsEnd(s)
		if at < 0 {
			return s
		}
		at += len(afterParamsRE.FindString(s[at:]))
		return s[:at] + ` "no-realign-stack"` + s[at:]
	})
}

// paramsEnd is the offset after the parameter list of a define line, or -1.
// Both the name and a type in the list may be quoted, with parentheses.
func paramsEnd(s string) int {
	name := strings.IndexByte(s, '@')
	if name < 0 {
		return -1
	}
	depth, quoted := 0, false
	for i := name; i < len(s); i++ {
		switch c := s[i]; {
		case c == '"':
			quoted = !quoted
		case quoted:
		case c == '(':
			depth++
		case c == ')':
			if depth--; depth == 0 {
				return i + 1
			}
		}
	}
	return -1
}

var vecAccessRE = regexp.MustCompile(`((?:= load(?: volatile)? (?:<[^>]*>|i128|fp128), ptr [^,\n]+|store(?: volatile)? (?:<[^>]*>|i128|fp128) [^,\n]+, ptr [^,\n]+), align )([0-9]+)`)

// capVectorAlign lowers the alignment of vector loads and stores (and those
// of i128, which may become one) above 8 to 8 (amd64). The Go stack is only 8-byte aligned, so a local array the
// vectorizer reads as align 16 may not be 16-aligned; with that alignment
// the backend folds the load into an SSE arithmetic operand (paddq m128),
// which traps on an unaligned address. At align 8 it emits movdqu.
func capVectorAlign(ll string) string {
	return vecAccessRE.ReplaceAllStringFunc(ll, func(s string) string {
		m := vecAccessRE.FindStringSubmatch(s)
		if n, _ := strconv.Atoi(m[2]); n <= 8 {
			return s
		}
		return m[1] + "8"
	})
}

// RenameIR rewrites @old to @new for each "old:new" pair in spec.
func RenameIR(path, spec string) error {
	b, err := os.ReadFile(path)
	if err != nil {
		return err
	}
	text := string(b)
	for _, pair := range strings.Fields(spec) {
		old, neu, ok := strings.Cut(pair, ":")
		if !ok {
			return fmt.Errorf("realbody: IR rename %q is not old:new", pair)
		}
		text = replaceAtName(text, old, neu)
	}
	return os.WriteFile(path, []byte(text), 0o644)
}

// alignOK matches the legacy SSE instructions whose memory operand may have
// any address: the unaligned moves and those that read less than 16 bytes.
var alignOK = regexp.MustCompile(`^(movs[sd]|mov[lh]p[sd]|movu|movq|movd|lddqu|cvtt?s[sdi]2|cvt(ps|dq|pi)2pd|cvtpi2ps|u?comis[sd]|` +
	`cmp[a-z]*s[sd]$|(add|sub|mul|div|sqrt|min|max|round|rsqrt|rcp)s[sd]$|insertps|pinsr|pextr|extractps|pmov[sz]x|pcmp[ei]str)`)

var vectorReg = regexp.MustCompile(`%[xyz]mm`)

// alignFree reports whether a vector instruction with a memory operand takes
// any address. The VEX and EVEX forms do, but for the non-temporal moves.
func alignFree(op string) bool {
	return alignOK.MatchString(op) || op[0] == 'v' && !strings.HasPrefix(op, "vmovnt")
}

// alignedMove matches the moves that exist in an aligned and an unaligned
// form, with a memory operand: movaps, vmovdqa, vmovdqa64, ...
var alignedMove = regexp.MustCompile(`(?m)^(\s*v?mov)(ap|dqa)([sd]|32|64)?(\s[^\n]*\()`)

// AlignASM rewrites aligned vector memory moves to their unaligned forms and
// refuses any other memory operand that has to be aligned.
func AlignASM(path string) error {
	b, err := os.ReadFile(path)
	if err != nil {
		return err
	}
	text := string(b)
	text = alignedMove.ReplaceAllStringFunc(text, func(m string) string {
		p := alignedMove.FindStringSubmatch(m)
		return p[1] + map[string]string{"ap": "up", "dqa": "dqu"}[p[2]] + p[3] + p[4]
	})
	for _, line := range strings.Split(text, "\n") {
		s := strings.TrimSpace(line)
		if vectorReg.MatchString(s) && strings.Contains(s, "(") && !strings.Contains(s, "(%rip)") && !strings.HasPrefix(s, "#") && !strings.HasPrefix(s, ".") {
			op := strings.Fields(s)[0]
			if !alignFree(op) {
				return fmt.Errorf("realbody: FATAL alignment-requiring SSE memory operand on an 8-byte-aligned Go stack: %s", s)
			}
		}
	}
	return os.WriteFile(path, []byte(text), 0o644)
}

var fnNameRE = regexp.MustCompile(`define [^@]*@([A-Za-z_][A-Za-z0-9_]*)`)

// FirstFnName is the first LLVM define name, using the same pattern internal/pipeline
// used to ask ripgrep for.
func FirstFnName(path string) (string, error) {
	b, err := os.ReadFile(path)
	if err != nil {
		return "", err
	}
	m := fnNameRE.FindSubmatch(b)
	if m == nil {
		return "", nil
	}
	return string(m[1]), nil
}

// ObjectHasMagic requires the sentinel as a little-endian u32 in the goobj.
func ObjectHasMagic(path string) error {
	b, err := os.ReadFile(path)
	if err != nil {
		return err
	}
	pat := make([]byte, 4)
	binary.LittleEndian.PutUint32(pat, 0x28C0DE42)
	if !bytes.Contains(b, pat) {
		return fmt.Errorf("FAIL: magic 0x28C0DE42 not in goobj TEXT — body not from source")
	}
	fmt.Println("realbody: magic 0x28C0DE42 present in goobj (compiled body)")
	return nil
}
