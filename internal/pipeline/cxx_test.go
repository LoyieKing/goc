package pipeline

import (
	"regexp"
	"testing"
)

func TestTUTag(t *testing.T) {
	for src, want := range map[string]string{
		"init.cc":                      `^init_cc$`,
		"./a/init.cc":                  `^a_init_cc$`,
		"../../src/codegen/x64/asm.cc": `^src_codegen_x64_asm_cc$`,
		"/v8/src/a/init.cc":            `^init_cc_[0-9a-f]{8}$`,
	} {
		if got := TUTag(src); !regexp.MustCompile(want).MatchString(got) {
			t.Errorf("TUTag(%q) = %q, want %s", src, got, want)
		}
	}
	if a, b := TUTag("/v8/src/a/init.cc"), TUTag("/v8/src/b/init.cc"); a == b {
		t.Errorf("two directories have the tag %s", a)
	}
}
