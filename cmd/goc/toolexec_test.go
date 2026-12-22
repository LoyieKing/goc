package main

import (
	"strings"
	"testing"
)

func TestLinkArgs(t *testing.T) {
	const x = "-X=runtime.godebugDefault="
	for _, c := range []struct{ in, want string }{
		{"-V=full", "-V=full"},
		{"-o a.out main.a", x + "invalidptr=0 -o a.out main.a"},
		{"-o a.out " + x + "panicnil=1 main.a", "-o a.out " + x + "panicnil=1,invalidptr=0 main.a"},
		{"-o a.out " + x + "invalidptr=1 main.a", "-o a.out " + x + "invalidptr=1 main.a"},
	} {
		if got := strings.Join(linkArgs(strings.Fields(c.in)), " "); got != c.want {
			t.Errorf("linkArgs(%s) = %s, want %s", c.in, got, c.want)
		}
	}
}
