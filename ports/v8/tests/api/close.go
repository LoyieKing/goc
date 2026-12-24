package main

import (
	"context"
	"fmt"
	"os"
	"os/exec"
	"strings"
	"time"

	"github.com/LoyieKing/goc/ports/v8"
)

// Many functions get hot at the end: with a delay in the compiler's thread
// their TurboFan jobs are still queued when the script returns.
const hotFunctions = `
var fs = [];
for (var k = 0; k < 300; k++)
  fs.push(new Function("x", "var s = 0; for (var i = 0; i < 50; i++) s += (x * " + k + " + i) | 0; return s;"));
for (var r = 0; r < 3000; r++) for (var k = 0; k < fs.length; k++) fs[k](r);
`

// closing: a context is closed while TurboFan jobs for its functions wait in
// the queue. V8 drops them then, which needs the isolate entered. The flag
// for the delay is the process's, so the test runs the program again.
func closing(t *T) {
	ctx, cancel := context.WithTimeout(context.Background(), 60*time.Second)
	defer cancel()
	flags := strings.TrimSpace(*v8flags + " --concurrent-recompilation-delay=200")
	out, err := exec.CommandContext(ctx, os.Args[0], "-crash", "close", "-flags", flags).CombinedOutput()
	if err != nil || !strings.Contains(string(out), "closed") {
		t.errorf("close with queued jobs: %v\n%s", err, out)
	}
}

func closeChild() {
	i := v8.NewIsolate(v8.Options{})
	c := i.NewContext()
	if _, err := c.Eval(hotFunctions, "hot.js"); err != nil {
		fmt.Println(err)
		os.Exit(1)
	}
	c.Close()
	i.Close()
	fmt.Println("closed")
	os.Exit(0)
}
