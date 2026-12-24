// Package harness is what the embedding comparison of ports/v8/bench runs on
// every engine: a script runner with print, and microbenchmarks of what a Go
// program does with an engine. An engine is a small adapter over its Go API
// (../goc for ports/v8, ../v8go for github.com/tommie/v8go).
package harness

import (
	"flag"
	"fmt"
	"os"
	"runtime"
	"sort"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

// Engine makes runtimes: an isolate with one context.
type Engine interface {
	SetFlags(flags string)
	New() Runtime
}

// Runtime is used by one goroutine at a time.
type Runtime interface {
	// Eval runs a script and returns its result as a number (NaN if it is
	// not one).
	Eval(src, name string) (float64, error)
	// SetFunc makes a global function that calls f with its first argument.
	SetFunc(name string, f func(float64) float64)
	// SetPrint makes a global print that writes its arguments to stdout.
	SetPrint()
	// Func is the global function of that name.
	Func(name string) Fn
	// Object is the global object of that name.
	Object(name string) Obj
	// Context makes a second context in the isolate and closes it.
	Context()
	Close()
}

// Fn calls a JavaScript function from Go.
type Fn interface {
	Number(x float64) float64   // f(x), a number
	StringArg(s string) float64 // f(s), a number
	StringResult() string       // f(), a string
}

// Obj reads a property from Go.
type Obj interface {
	Number(key string) float64
}

// Main runs what the command line asks for: -script FILE, or the
// microbenchmarks.
func Main(e Engine) {
	script := flag.String("script", "", "run this file (print is defined)")
	flags := flag.String("flags", "", "for V8")
	only := flag.String("only", "", "run the microbenchmarks whose names contain this")
	par := flag.String("par", "1,2,4,8,12", "goroutines of the parallel benchmark")
	flag.Parse()
	if *flags != "" {
		e.SetFlags(*flags)
	}
	if *script != "" {
		src, err := os.ReadFile(*script)
		if err != nil {
			fail("%v", err)
		}
		r := e.New()
		r.SetPrint()
		// V8's own console does nothing without an inspector (d8 has one).
		if _, err := r.Eval("globalThis.console = { log: print };", "console.js"); err != nil {
			fail("console: %v", err)
		}
		if _, err := r.Eval(string(src), *script); err != nil {
			fail("%s: %v", *script, err)
		}
		r.Close()
		return
	}
	micro(e, *only)
	if *only == "" || strings.Contains("parallel", *only) {
		parallel(e, *par)
	}
}

func fail(format string, args ...interface{}) {
	fmt.Fprintf(os.Stderr, "harness: "+format+"\n", args...)
	os.Exit(1)
}

const setup = `
function inc(x) { return x + 1; }
function len(s) { return s.length; }
var text = "x".repeat(1024);
function str() { return text; }
function loop(n) { var s = 0; for (var i = 0; i < n; i++) s += g(i); return s; }
var obj = { x: 42 };
`

// measure prints the time of one op: the best of 5 batches of n ops, with n
// set so that a batch takes 200 ms or more.
func measure(name string, op func(n int)) {
	n := 1
	for {
		t := time.Now()
		op(n)
		if d := time.Since(t); d >= 200*time.Millisecond {
			break
		} else if d < 20*time.Millisecond {
			n *= 10
		} else {
			n = int(float64(n)*float64(200*time.Millisecond)/float64(d)) + 1
		}
	}
	var times []float64
	for k := 0; k < 5; k++ {
		t := time.Now()
		op(n)
		times = append(times, float64(time.Since(t).Nanoseconds())/float64(n))
	}
	sort.Float64s(times)
	fmt.Printf("EMBED %-14s %12.1f ns/op  (median %.1f, n %d)\n", name, times[0], times[2], n)
}

func micro(e Engine, only string) {
	run := func(name string, op func(n int)) {
		if only == "" || strings.Contains(name, only) {
			measure(name, op)
		}
	}
	run("isolate", func(n int) {
		for k := 0; k < n; k++ {
			e.New().Close()
		}
	})
	r := e.New()
	defer r.Close()
	r.SetFunc("g", func(x float64) float64 { return x })
	if _, err := r.Eval(setup, "setup.js"); err != nil {
		fail("setup: %v", err)
	}
	run("context", func(n int) {
		for k := 0; k < n; k++ {
			r.Context()
		}
	})
	run("eval", func(n int) {
		for k := 0; k < n; k++ {
			if v, err := r.Eval("1 + 1", "e.js"); err != nil || v != 2 {
				fail("eval: %v %v", v, err)
			}
		}
	})
	inc, length, str := r.Func("inc"), r.Func("len"), r.Func("str")
	run("call", func(n int) {
		for k := 0; k < n; k++ {
			if inc.Number(float64(k)) != float64(k+1) {
				fail("call")
			}
		}
	})
	run("callback", func(n int) {
		want := float64(n) * float64(n-1) / 2
		if v, err := r.Eval(fmt.Sprintf("loop(%d)", n), "l.js"); err != nil || v != want {
			fail("callback: %v %v", v, err)
		}
	})
	text := strings.Repeat("x", 1024)
	run("string-in", func(n int) {
		for k := 0; k < n; k++ {
			if length.StringArg(text) != 1024 {
				fail("string-in")
			}
		}
	})
	run("string-out", func(n int) {
		for k := 0; k < n; k++ {
			if len(str.StringResult()) != 1024 {
				fail("string-out")
			}
		}
	})
	obj := r.Object("obj")
	run("property", func(n int) {
		for k := 0; k < n; k++ {
			if obj.Number("x") != 42 {
				fail("property")
			}
		}
	})
}

// The work of one step of the parallel benchmark, a few milliseconds of int32
// arithmetic: no call into C++ (a % of doubles would be one).
const work = `(function () { var s = 0; for (var i = 0; i < 3000000; i++) s = (s * 31 + i) | 0; return s; })()`

// parallel runs the same JavaScript on G goroutines, each with its own
// runtime, for 2 s, and prints the steps per second of all of them.
func parallel(e Engine, list string) {
	var one float64
	for _, f := range strings.Split(list, ",") {
		var g int
		fmt.Sscan(f, &g)
		if g <= 0 {
			continue
		}
		var steps int64
		var stop atomic.Bool
		var ready, done sync.WaitGroup
		start := make(chan struct{})
		ready.Add(g)
		done.Add(g)
		for k := 0; k < g; k++ {
			go func() {
				defer done.Done()
				r := e.New()
				defer r.Close()
				if _, err := r.Eval(work, "w.js"); err != nil { // compiled and warm
					fail("parallel: %v", err)
				}
				ready.Done()
				<-start
				for !stop.Load() {
					if _, err := r.Eval(work, "w.js"); err != nil {
						fail("parallel: %v", err)
					}
					atomic.AddInt64(&steps, 1)
				}
			}()
		}
		ready.Wait()
		t := time.Now()
		close(start)
		time.Sleep(2 * time.Second)
		stop.Store(true)
		done.Wait()
		rate := float64(steps) / time.Since(t).Seconds()
		if one == 0 {
			one = rate
		}
		fmt.Printf("PARALLEL %3d goroutines %9.1f steps/s  x%.2f  (GOMAXPROCS %d)\n", g, rate, rate/one, runtime.GOMAXPROCS(0))
	}
}
