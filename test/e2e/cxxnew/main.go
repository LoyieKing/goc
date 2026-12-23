// operator new and delete as goc supplies them, and the ends of a program
// that calls a pure virtual function or runs out of memory.
package main

import (
	"fmt"
	"os"
	"os/exec"
	"strings"
	"sync"

	"goc.local/e2e/cxxnew/lib"
)

func new_forms() int64
func new_churn(seed int64) int64
func new_too_big() int64
func new_pure()

func fail(format string, args ...any) {
	fmt.Printf("FAIL cxxnew: "+format+"\n", args...)
	os.Exit(1)
}

func main() {
	if len(os.Args) > 1 {
		switch os.Args[1] {
		case "pure":
			new_pure()
		case "big":
			new_too_big()
		}
		return
	}
	for i := 0; i < 3; i++ {
		if line := new_forms(); line != 0 {
			fail("new.cc:%d", line)
		}
	}
	var wg sync.WaitGroup
	for g := int64(1); g <= 16; g++ {
		g := g
		wg.Add(1)
		go func() {
			defer wg.Done()
			if line := new_churn(g); line != 0 {
				fail("goroutine %d: new.cc:%d", g, line)
			}
		}()
	}
	wg.Wait()
	p, q := lib.New(), lib.NewNothrow()
	if *p != 5 || *q != 6 || p == q {
		fail("package lib: %d %d", *p, *q)
	}
	lib.Delete(p)
	lib.Delete(q)
	for arg, want := range map[string]string{
		"pure": "fatal error: goc: pure virtual function called",
		"big":  "fatal error: goc: operator new: out of memory",
	} {
		out, err := again(arg).CombinedOutput()
		if err == nil || !strings.Contains(string(out), want) {
			fail("%s: %v\n%s", arg, err, out)
		}
	}
	fmt.Println("PASS cxxnew")
}

// again is this program run with another argument, by GOC_RUNNER (qemu) if set.
func again(arg string) *exec.Cmd {
	if r := os.Getenv("GOC_RUNNER"); r != "" {
		return exec.Command(r, os.Args[0], arg)
	}
	return exec.Command(os.Args[0], arg)
}
