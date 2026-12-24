// The least of V8 in a Go program built with CGO_ENABLED=0.
package main

import (
	"bytes"
	"flag"
	"fmt"
	"os"
	"runtime"
	"runtime/pprof"
	"strconv"
	"sync"
	"time"

	_ "github.com/LoyieKing/goc/ports/v8"
)

func smoke_start(flags *byte) int32
func smoke_open() uintptr
func smoke_close(session uintptr)
func smoke_eval(session uintptr, source *byte, out *byte, size int64)
func smoke_terminate(session uintptr)

func eval(session uintptr, source string) string {
	src := append([]byte(source), 0)
	out := make([]byte, 4096)
	smoke_eval(session, &src[0], &out[0], int64(len(out)))
	return string(out[:bytes.IndexByte(out, 0)])
}

func run(source string) string {
	s := smoke_open()
	defer smoke_close(s)
	return eval(s, source)
}

var scripts = []struct{ source, want string }{
	{"1 + 2", "3"},
	{"[3, 1, 2].sort().join() + `${/a(b+)/.exec('xabbb')[1]}`", "1,2,3bbb"},
	{"let f = n => n < 2 ? n : f(n - 1) + f(n - 2); f(20)", "6765"},
	{"JSON.stringify({a: [1, {b: null}], c: 'é'})", `{"a":[1,{"b":null}],"c":"é"}`},
	{"throw new TypeError('no')", "TypeError: no"},
	{"(() => { try { (function r() { r() })() } catch (e) { return e.name } })()", "RangeError"},
	// JavaScript and C++ on top of each other, many times.
	{"let d = 0; function n(k) { return k ? [k].map(x => n(x - 1) + 1)[0] : 0 } n(500)", "500"},
	{"'x'.repeat(300).replace(/x/g, (m, i) => i % 10).length", "300"},
	{"let o = []; for (let i = 0; i < 200000; i++) o[i % 1000] = {i, s: 'a' + i}; o.reduce((a, b) => a + b.i, 0)", "199499500"},
	{"let m = new Map; for (let i = 0; i < 20000; i++) m.set('k' + i, i); [...m.values()].sort((a, b) => b - a)[0]", "19999"},
	{"function* g() { for (let i = 0; i < 1000; i++) yield i } let t = 0; for (let x of g()) t += x; t", "499500"},
	{"eval('(' + '['.repeat(500) + ']'.repeat(500) + ')').length", "1"},
	{"10n ** 200n % 1000007n", "364467"},
	{"new Date(0).toISOString() + (0.1 + 0.2) + Math.sin(1)", "1970-01-01T00:00:00.000Z0.300000000000000040.8414709848078965"},
}

func fail(format string, args ...interface{}) {
	fmt.Printf("FAIL v8 smoke: "+format+"\n", args...)
	os.Exit(1)
}

// JavaScript that never calls anything must not keep Go from stopping the world.
func spin(source string) {
	s := smoke_open()
	defer smoke_close(s)
	done := make(chan string)
	go func() { done <- eval(s, source) }()
	time.Sleep(100 * time.Millisecond)
	var longest time.Duration
	for i := 0; i < 50; i++ {
		var m runtime.MemStats
		t := time.Now()
		runtime.ReadMemStats(&m) // stops the world
		if d := time.Since(t); d > longest {
			longest = d
		}
		time.Sleep(time.Millisecond)
	}
	fmt.Printf("stopping the world during %s took up to %v\n", source, longest)
	if longest > time.Second {
		fail("stopping the world took %v", longest)
	}
	select {
	case got := <-done:
		fail("%s ended: %q", source, got)
	default:
	}
	smoke_terminate(s)
	if got := <-done; got != "terminated" {
		fail("%s = %q, want terminated", source, got)
	}
	if got := eval(s, "6 * 7"); got != "42" {
		fail("after termination: %q", got)
	}
}

// Isolates that go from goroutine to goroutine, each used by one at a time.
func passAround(isolates, goroutines, rounds int) {
	pool := make(chan uintptr, isolates)
	for i := 0; i < isolates; i++ {
		s := smoke_open()
		if got := eval(s, "var n = 0; var add = (() => { let kept = {}; return i => { kept[i] = [i]; return ++n } })()"); got != "undefined" {
			fail("pass around: %q", got)
		}
		pool <- s
	}
	var wg sync.WaitGroup
	for g := 0; g < goroutines; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			for r := 0; r < rounds; r++ {
				s := <-pool
				eval(s, fmt.Sprintf("add(%d)", g*rounds+r))
				pool <- s
			}
		}(g)
	}
	wg.Wait()
	total := 0
	for i := 0; i < isolates; i++ {
		s := <-pool
		n, err := strconv.Atoi(eval(s, "n"))
		if err != nil {
			fail("pass around: %v", err)
		}
		total += n
		smoke_close(s)
	}
	if total != goroutines*rounds {
		fail("pass around: %d calls arrived, want %d", total, goroutines*rounds)
	}
}

func main() {
	flags := flag.String("flags", "--jitless", "for V8 (--single-threaded is always on)")
	goroutines := flag.Int("g", 8, "goroutines, each with its own isolates")
	rounds := flag.Int("n", 2, "runs of all scripts on each")
	only := flag.Int("only", -1, "run one script")
	cpuprofile := flag.String("cpuprofile", "", "file for the CPU profile")
	flag.Parse()
	// The profiler's signal, too, arrives in JavaScript.
	var profile bytes.Buffer
	if err := pprof.StartCPUProfile(&profile); err != nil {
		fail("%v", err)
	}
	t := time.Now()
	if smoke_start(&append([]byte(*flags), 0)[0]) == 0 {
		fail("V8::Initialize")
	}
	fmt.Println("V8::Initialize", time.Since(t))
	for i, c := range scripts {
		if *only >= 0 && i != *only {
			continue
		}
		t = time.Now()
		if got := run(c.source); got != c.want {
			fail("%s = %q, want %q", c.source, got, c.want)
		}
		fmt.Printf("%2d %v\n", i, time.Since(t))
	}
	var wg sync.WaitGroup
	for g := 0; g < *goroutines; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			for n := 0; n < *rounds*len(scripts); n++ {
				c := scripts[(g+n)%len(scripts)]
				if got := run(c.source); got != c.want {
					fail("goroutine %d: %s = %q, want %q", g, c.source, got, c.want)
				}
				if n%5 == 0 {
					runtime.GC()
				}
			}
		}(g)
	}
	wg.Wait()
	passAround(4, 200, 10)
	spin("for (;;) {}")
	// Optimized before it is called with an end it does not reach.
	spin("function f(n) { let x = 0; for (let i = 0; i !== n; i++) x = (x * 7 + i) | 0; return x } for (let j = 0; j < 3000; j++) f(1000); f(-1)")
	spin("/(a*)*(a*)*(a*)*b/.test('a'.repeat(60))")
	pprof.StopCPUProfile()
	if *cpuprofile != "" {
		if err := os.WriteFile(*cpuprofile, profile.Bytes(), 0o666); err != nil {
			fail("%v", err)
		}
	}
	fmt.Println("PASS v8 smoke", time.Since(t))
}
