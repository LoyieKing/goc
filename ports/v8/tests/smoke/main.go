// The least of V8 in a Go program built with CGO_ENABLED=0.
package main

import (
	"flag"
	"fmt"
	"os"
	"runtime"
	"sync"
	"time"

	_ "github.com/LoyieKing/goc/ports/v8"
)

func smoke_start(flags *byte) int32
func smoke_run(source *byte, out *byte, size int64) int64

func run(source string) (string, bool) {
	src := append([]byte(source), 0)
	out := make([]byte, 4096)
	n := smoke_run(&src[0], &out[0], int64(len(out)))
	end := 0
	for out[end] != 0 {
		end++
	}
	return string(out[:end]), n >= 0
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

func main() {
	flags := flag.String("flags", "--jitless --single-threaded", "for V8")
	goroutines := flag.Int("g", 8, "goroutines, each with its own isolates")
	rounds := flag.Int("n", 2, "runs of all scripts on each")
	only := flag.Int("only", -1, "run one script")
	flag.Parse()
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
		if got, _ := run(c.source); got != c.want {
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
				if got, _ := run(c.source); got != c.want {
					fail("goroutine %d: %s = %q, want %q", g, c.source, got, c.want)
				}
				if n%5 == 0 {
					runtime.GC()
				}
			}
		}(g)
	}
	wg.Wait()
	fmt.Println("PASS v8 smoke", time.Since(t))
}
