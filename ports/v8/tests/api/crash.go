package main

import (
	"bytes"
	"compress/gzip"
	"context"
	"flag"
	"fmt"
	"io"
	"os"
	"os/exec"
	"regexp"
	"runtime"
	"runtime/pprof"
	"strings"
	"syscall"
	"time"

	"github.com/LoyieKing/goc/ports/v8"
)

var crashMode = flag.String("crash", "", "(the test crashes runs the program again with this)")

// signals: Go walks the stack of a goroutine that runs JavaScript, whose
// program counter is in generated code and whose stack pointer is on the JS
// stack, for a traceback and for a CPU profile.
func signals(t *T) {
	crashes(t)
	profile(t)
}

// crashes: the program ends as Go programs do while a goroutine runs
// JavaScript: a panic, a crash, SIGQUIT to that very thread.
func crashes(t *T) {
	for _, x := range []struct {
		mode, traceback string
		signal          syscall.Signal // that ends the program, or 0 for exit status 2
		want            []string
	}{
		// A panic stops the other goroutines first, the one in JavaScript at
		// its next stack check, so Go walks its stack from C++.
		{"panic", "all", 0, []string{"panic: boom"}},
		{"panic", "crash", syscall.SIGABRT, []string{"panic: boom", fromEval}},
		{"quit", "all", 0, []string{"SIGQUIT: quit", inJS}},
		{"quit", "crash", syscall.SIGABRT, []string{"SIGQUIT: quit", inJS}},
	} {
		name := x.mode + " GOTRACEBACK=" + x.traceback
		var text string
		var err error
		var timedOut bool
		// SIGQUIT may come while the thread is out of JavaScript for an
		// interrupt: rarely, but half of the time on a runtime that moves
		// stacks all the time (test/stackmove.sh).
		for try := 0; try < 10; try++ {
			ctx, cancel := context.WithTimeout(context.Background(), 60*time.Second)
			cmd := exec.CommandContext(ctx, os.Args[0], "-crash", x.mode, "-flags", *v8flags)
			cmd.Env = append(os.Environ(), "GOTRACEBACK="+x.traceback)
			var out []byte
			out, err = cmd.CombinedOutput()
			timedOut = ctx.Err() != nil
			cancel()
			text = string(out)
			if *verbose {
				fmt.Printf("---- %s: %v\n%s", name, err, text)
			}
			if x.mode != "quit" || regexp.MustCompile(inJS).MatchString(text) {
				break
			}
		}
		var got syscall.Signal
		status := 0
		if e, ok := err.(*exec.ExitError); ok {
			if ws, ok := e.Sys().(syscall.WaitStatus); ok {
				status = ws.ExitStatus()
				if ws.Signaled() {
					got = ws.Signal()
				}
			}
		}
		switch {
		case timedOut:
			t.errorf("%s: still running after a minute", name)
		case x.signal != 0 && got != x.signal:
			t.errorf("%s: %v, want the signal %v", name, err, x.signal)
		case x.signal == 0 && status != 2:
			t.errorf("%s: %v, want exit status 2", name, err)
		}
		for _, w := range append(x.want, "goroutine running JavaScript", main1) {
			if !regexp.MustCompile(w).MatchString(text) {
				t.errorf("%s: no %q in the output", name, w)
			}
		}
		for _, bad := range []string{"unexpected signal during runtime execution", "unknown pc", "fatal error:"} {
			if strings.Contains(text, bad) {
				t.errorf("%s: %q in the output", name, bad)
			}
		}
	}
}

// The traceback of the main goroutine, and of the goroutine that ran
// JavaScript, whose stack Go walks from DualStackEnter (preempt_amd64.go).
const (
	main1    = `goroutine 1 (gp=\S+ m=\S+ (mp=\S+ )?)?\[[^\n]*\]:\n(.*\n)*?main\.crashChild\(`
	fromEval = `ports/v8\.\(\*Context\)\.Eval\((.*\n)*?main\.crashChild\.func1\(\)`
	inJS     = `ports/v8\.runningJavaScript\(\)\n(.*\n)*?.*ports/v8\.\(\*Context\)\.Eval\((.*\n)*?main\.crashChild\.func1\(\)`
)

// crashChild is the program that crashes.
func crashChild(mode string) {
	if mode == "close" {
		closeChild()
	}
	// No core file for the signal of GOTRACEBACK=crash.
	syscall.Setrlimit(syscall.RLIMIT_CORE, &syscall.Rlimit{})
	tid := make(chan int)
	go func() {
		runtime.LockOSThread()
		i := v8.NewIsolate(v8.Options{})
		c := i.NewContext()
		c.Global().Set("ready", c.NewFunction("ready", func(*v8.Call) (v8.Value, error) {
			tid <- syscall.Gettid()
			return v8.Value{}, nil
		}))
		c.Eval("ready(); for (;;) {}", "")
	}()
	thread := <-tid
	fmt.Println("goroutine running JavaScript")
	time.Sleep(300 * time.Millisecond)
	switch mode {
	case "panic":
		panic("boom")
	case "quit":
		syscall.Tgkill(os.Getpid(), thread, syscall.SIGQUIT)
		time.Sleep(time.Minute)
	}
	fmt.Println("crash: unknown mode", mode)
	os.Exit(1)
}

// profile: the samples taken while JavaScript runs are of the goroutine that
// runs it, not of runtime._ExternalCode.
func profile(t *T) {
	i, c := open(v8.Options{})
	defer i.Close()
	var buf bytes.Buffer
	t.ok(pprof.StartCPUProfile(&buf))
	_, err := c.Eval(`const end = Date.now() + 500; let x = 0;
		while (Date.now() < end) for (let k = 0; k < 100000; k++) x = (x + k) | 0;`, "")
	pprof.StopCPUProfile()
	t.ok(err)
	z, err := gzip.NewReader(&buf)
	t.ok(err)
	data, err := io.ReadAll(z)
	t.ok(err)
	for _, name := range []string{"ports/v8.runningJavaScript", "main.profile"} {
		if !bytes.Contains(data, []byte(name)) {
			t.errorf("profile: no %s", name)
		}
	}
}
