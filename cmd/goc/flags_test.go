package main

import (
	"strings"
	"testing"
)

func TestParseSize(t *testing.T) {
	for _, c := range []struct {
		in   string
		want uint64
	}{
		{"1000", 1000},
		{"64K", 64 << 10},
		{"64M", 64 << 20},
		{"2G", 2 << 30},
	} {
		got, err := parseSize(c.in)
		if err != nil || got != c.want {
			t.Errorf("parseSize(%q) = %d, %v; want %d", c.in, got, err, c.want)
		}
		if back := formatSize(got); back != c.in {
			t.Errorf("formatSize(%d) = %q, want %q", got, back, c.in)
		}
	}
	for _, bad := range []string{"", "0", "M", "-1G", "1T", "1.5G", "300000G"} {
		if _, err := parseSize(bad); err == nil {
			t.Errorf("parseSize(%q) succeeded", bad)
		}
	}
}

func TestShadowStackMaxSwitch(t *testing.T) {
	s := newSettings()
	args := []string{"--shadow-stack-max", "64M", "--shadow-stack-max=1G"}
	for i := 0; i < len(args); {
		n, err := s.consume(args, i)
		if err != nil || n == 0 {
			t.Fatalf("consume(%q) = %d, %v", args[i], n, err)
		}
		i += n
	}
	if s.o.ShadowStackMax != 1<<30 {
		t.Fatalf("ShadowStackMax = %d", s.o.ShadowStackMax)
	}
	if !strings.Contains(s.String(), "--shadow-stack-max 1G") {
		t.Fatalf("String() = %q", s.String())
	}
	if _, err := s.consume([]string{"--shadow-stack-max", "lots"}, 0); err == nil {
		t.Fatal("--shadow-stack-max lots accepted")
	}
}

func TestShadowStackDefault(t *testing.T) {
	s := newSettings()
	if !s.o.ShadowStack || strings.Contains(s.String(), "shadow-stack ") {
		t.Fatalf("default: ShadowStack=%v, %q", s.o.ShadowStack, s.String())
	}
	if _, err := s.consume([]string{"--no-shadow-stack"}, 0); err != nil {
		t.Fatal(err)
	}
	if s.o.ShadowStack || !strings.Contains(s.String(), "--no-shadow-stack") {
		t.Fatalf("--no-shadow-stack: ShadowStack=%v, %q", s.o.ShadowStack, s.String())
	}
}
