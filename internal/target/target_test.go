package target

import (
	"slices"
	"testing"
)

// clang and llc must keep the same registers out of allocation: a register
// clang treats as free but llc reserves (or the reverse) corrupts g or, on
// darwin, x18, which the kernel may clobber at any time.
func TestReservedRegistersAgree(t *testing.T) {
	for _, tc := range []struct {
		target   string
		reserved []string
	}{
		{"linux/amd64", nil},
		{"linux/arm64", []string{"x28"}},
		{"darwin/arm64", []string{"x28", "x18"}},
	} {
		var tgt Target
		for _, c := range All() {
			if c.String() == tc.target {
				tgt = c
			}
		}
		if tgt.GOOS == "" {
			t.Fatalf("%s is not in the table", tc.target)
		}
		args := tgt.ClangArgs()
		attrs := tgt.LLCAttrs()
		if tgt.GOARCH == "arm64" && !slices.Contains(args, "-mno-outline-atomics") {
			t.Errorf("%s: clang may call libgcc's outline atomics: %v", tc.target, args)
		}
		for _, r := range tc.reserved {
			if !slices.Contains(args, "-ffixed-"+r) {
				t.Errorf("%s: clang does not reserve %s: %v", tc.target, r, args)
			}
		}
		want := ""
		for i, r := range tc.reserved {
			if i > 0 {
				want += ","
			}
			want += "+reserve-" + r
		}
		if attrs != want {
			t.Errorf("%s: llc -mattr %q, want %q", tc.target, attrs, want)
		}
	}
}

func TestResolve(t *testing.T) {
	if got, err := Resolve("linux", "arm64"); err != nil || got.Triple != "aarch64-unknown-linux-gnu" {
		t.Errorf("linux/arm64: %v %v", got, err)
	}
	// amd64 code reads g from the linux TLS slot; darwin/amd64 keeps it elsewhere.
	if _, err := Resolve("darwin", "amd64"); err == nil {
		t.Error("darwin/amd64 resolved")
	}
	if _, err := Resolve("windows", "amd64"); err == nil {
		t.Error("windows/amd64 resolved")
	}
}
