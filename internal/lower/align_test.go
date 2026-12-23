package lower

import (
	"os"
	"path/filepath"
	"testing"
)

func TestAlignASM(t *testing.T) {
	path := filepath.Join(t.TempDir(), "a.s")
	run := func(line string) (string, error) {
		if err := os.WriteFile(path, []byte("f:\n\t"+line+"\n"), 0o644); err != nil {
			t.Fatal(err)
		}
		err := AlignASM(path)
		b, _ := os.ReadFile(path)
		return string(b)[len("f:\n\t") : len(b)-1], err
	}
	for in, want := range map[string]string{
		"movaps\t(%rax), %xmm0":                  "movups\t(%rax), %xmm0",
		"movapd\t%xmm0, 8(%rsp)":                 "movupd\t%xmm0, 8(%rsp)",
		"movdqa\t(%rax,%rcx), %xmm1":             "movdqu\t(%rax,%rcx), %xmm1",
		"movdqa\t%xmm0, %xmm1":                   "movdqa\t%xmm0, %xmm1",
		"vmovaps\t%ymm0, (%rax)":                 "vmovups\t%ymm0, (%rax)",
		"vmovdqa\t(%rax), %xmm3":                 "vmovdqu\t(%rax), %xmm3",
		"vmovdqa64\t(%rax), %zmm3 {%k1} {z}":     "vmovdqu64\t(%rax), %zmm3 {%k1} {z}",
		"lddqu\t(%rax), %xmm1":                   "lddqu\t(%rax), %xmm1",
		"vpaddb\t(%rax), %xmm1, %xmm2":           "vpaddb\t(%rax), %xmm1, %xmm2",
		"vpternlogd\t$202, (%rax), %zmm1, %zmm2": "vpternlogd\t$202, (%rax), %zmm1, %zmm2",
	} {
		if got, err := run(in); err != nil || got != want {
			t.Errorf("%s: got %s, %v; want %s", in, got, err, want)
		}
	}
	for _, in := range []string{"paddb\t(%rax), %xmm1", "vmovntdq\t%ymm0, (%rax)", "movntps\t%xmm0, (%rax)"} {
		if got, err := run(in); err == nil {
			t.Errorf("%s: accepted as %s", in, got)
		}
	}
}
