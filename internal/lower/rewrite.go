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
		fmt.Println("realbody: override-stack-alignment=8 (no aligned SSE on the C stack)")
	}
	if arch != "arm64" {
		ll = capVectorAlign(ll)
	}
	// Attributes go before the metadata attachments (!dbg !N) that
	// -gline-tables-only puts on the define line.
	defRE := regexp.MustCompile(`(?m)^(define [^\n]*?)((?: ![A-Za-z_.][A-Za-z0-9_.]* ![0-9]+)*) \{$`)
	ll = defRE.ReplaceAllStringFunc(ll, func(s string) string {
		if strings.Contains(s, `"no-realign-stack"`) {
			return s
		}
		m := defRE.FindStringSubmatch(s)
		return m[1] + ` "no-realign-stack"` + m[2] + " {"
	})
	return os.WriteFile(path, []byte(ll), 0o644)
}

var vecAccessRE = regexp.MustCompile(`((?:= load(?: volatile)? <[^>]*>, ptr [^,\n]+|store(?: volatile)? <[^>]*> [^,\n]+, ptr [^,\n]+), align )([0-9]+)`)

// capVectorAlign lowers the alignment of vector loads and stores above 8
// to 8 (amd64). The Go stack is only 8-byte aligned, so a local array the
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

var alignOK = regexp.MustCompile(`^(movs[sd]|mov[lh]p[sd]|movu|movq|movd|cvt|ucomis|comis|cmp[a-z]*s[sd]$|(add|sub|mul|div|sqrt|min|max)s[sd]$|pinsr|pextr)`)

// AlignASM rewrites aligned SSE memory moves to their unaligned forms and
// refuses any other aligned XMM memory operand.
func AlignASM(path string) error {
	b, err := os.ReadFile(path)
	if err != nil {
		return err
	}
	text := string(b)
	for _, pair := range [][2]string{{"movaps", "movups"}, {"movapd", "movupd"}, {"movdqa", "movdqu"}} {
		re := regexp.MustCompile(`(?m)^(\s*)` + pair[0] + `(\s[^\n]*\()`)
		text = re.ReplaceAllString(text, "${1}"+pair[1]+"${2}")
	}
	for _, line := range strings.Split(text, "\n") {
		s := strings.TrimSpace(line)
		if strings.Contains(s, "%xmm") && strings.Contains(s, "(") && !strings.Contains(s, "(%rip)") && !strings.HasPrefix(s, "#") && !strings.HasPrefix(s, ".") {
			op := strings.Fields(s)[0]
			if !alignOK.MatchString(op) {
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
