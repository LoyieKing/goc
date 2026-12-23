package main

import (
	"fmt"
	"os"
)

type big struct {
	a int64
	p *int64
	b [8]int64
	q *int64
}
type one struct{ p *int64 }
type two struct {
	a int64
	p *int64
}
type fan struct {
	p [4]*int64
	n int64
	q [4]*int64
	r *int64
}

//go:noescape
func sa_big(big) int64

//go:noescape
func sa_big2(big) int64

//go:noescape
func sa_one(one) int64

//go:noescape
func sa_two(two) int64

//go:noescape
func sa_ptr(*int64) int64

//go:noescape
func sa_late(a, b, c, d, e, f, g int64, v two, z *int64) int64

//go:noescape
func sa_pass(one, two) int64

//go:noescape
func sa_fan(big) fan

var bad int

// run calls f on a new goroutine (small stack), so grow in C moves it.
func run(name string, f func() bool) {
	ch := make(chan bool)
	go func() { ch <- f() }()
	if !<-ch {
		fmt.Println("FAIL", name)
		bad++
	}
}

func main() {
	for i := 0; i < 20; i++ {
		run("big", func() bool { x, y := int64(1), int64(1); h := sa_big(big{p: &x, q: &y}); return h == 2 && x == 2 && y == 2 })
		run("big2", func() bool { x, y := int64(1), int64(1); a := sa_big2(big{a: 5, p: &x, q: &y}); return a == 5 && x == 2 && y == 2 })
		run("one", func() bool { x := int64(1); h := sa_one(one{&x}); return h == 1 && x == 2 })
		run("two", func() bool { x := int64(1); h := sa_two(two{1, &x}); return h == 1 && x == 2 })
		run("ptr", func() bool { x := int64(1); h := sa_ptr(&x); return h == 1 && x == 2 })
		run("late", func() bool {
			x, y := int64(1), int64(1)
			h := sa_late(1, 2, 3, 4, 5, 6, 7, two{1, &x}, &y)
			return h == 30 && x == 2 && y == 2
		})
		run("pass", func() bool {
			x, y := int64(1), int64(1)
			return sa_pass(one{&x}, two{5, &y}) == 1 && x == 7 && y == 7
		})
		run("fan", func() bool {
			x, y := int64(3), int64(4)
			r := sa_fan(big{p: &x, q: &y})
			ok := r.n == 3 && r.r == &y
			for j := 0; j < 4; j++ {
				ok = ok && r.p[j] == &x && r.q[j] == &x
			}
			return ok
		})
	}
	if bad != 0 {
		os.Exit(1)
	}
	fmt.Println("PASS stalearg")
}
