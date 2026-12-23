// The least of V8 in a Go program built with CGO_ENABLED=0.
package main

import (
	"fmt"
	"os"
	"time"

	_ "github.com/LoyieKing/goc/ports/v8"
)

func smoke_start() int32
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

func main() {
	t := time.Now()
	if smoke_start() == 0 {
		fmt.Println("FAIL v8 smoke: V8::Initialize")
		os.Exit(1)
	}
	fmt.Println("V8::Initialize", time.Since(t))
	if len(os.Args) > 1 && os.Args[1] == "init" {
		return
	}
	for _, c := range []struct{ source, want string }{
		{"1 + 2", "3"},
		{"[3, 1, 2].sort().join() + `${/a(b+)/.exec('xabbb')[1]}`", "1,2,3bbb"},
		{"let f = n => n < 2 ? n : f(n - 1) + f(n - 2); f(20)", "6765"},
		{"JSON.stringify({a: [1, {b: null}], c: 'é'})", `{"a":[1,{"b":null}],"c":"é"}`},
	} {
		t = time.Now()
		got, ok := run(c.source)
		if !ok || got != c.want {
			fmt.Printf("FAIL v8 smoke: %s = %q, want %q\n", c.source, got, c.want)
			os.Exit(1)
		}
		fmt.Println(c.source, "=", got, time.Since(t))
	}
	fmt.Println("PASS v8 smoke")
}
