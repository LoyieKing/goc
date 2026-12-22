// Golden: the memory functions goc go supplies (cmd/goc/memops) against Go's.
package main

import (
	"bytes"
	"fmt"
	"math/rand"
	"os"
	"unsafe"
)

type big struct{ v [200]int64 }

func mo_cpy(d, s unsafe.Pointer, n int)
func mo_move(d, s unsafe.Pointer, n int)
func mo_set(d unsafe.Pointer, c int32, n int)
func mo_cmp(d, s unsafe.Pointer, n int) int32
func mo_bcmp(d, s unsafe.Pointer, n int) int32
func mo_big(p *big, i int) big

func sign(x int32) int {
	switch {
	case x < 0:
		return -1
	case x > 0:
		return 1
	}
	return 0
}

func check(ok bool, what string, args ...int) {
	if !ok {
		fmt.Println("FAIL memops:", what, args)
		os.Exit(1)
	}
}

func main() {
	r := rand.New(rand.NewSource(1))
	at := func(b []byte, i int) unsafe.Pointer { return unsafe.Pointer(&b[i]) }
	a := make([]byte, 700)
	for i := 0; i < 100000; i++ {
		for k := range a {
			a[k] = byte(r.Int63() >> 20)
		}
		n, x, y := r.Intn(300), r.Intn(350), r.Intn(350)
		if i%2 == 0 {
			n = r.Intn(40)
		}
		b := append([]byte{}, a...)
		mo_move(at(a, x), at(a, y), n)
		copy(b[x:x+n], b[y:y+n])
		check(bytes.Equal(a, b), "memmove", x, y, n)
		c := make([]byte, 700)
		mo_cpy(at(c, x), at(a, y), n)
		d := make([]byte, 700)
		copy(d[x:x+n], a[y:y+n])
		check(bytes.Equal(c, d), "memcpy", x, y, n)
		v := r.Intn(1 << 20)
		mo_set(at(a, x), int32(v), n)
		for k := x; k < x+n; k++ {
			b[k] = byte(v)
		}
		check(bytes.Equal(a, b), "memset", x, n)
		if n > 0 && i%3 != 0 {
			d[x+r.Intn(n)] ^= byte(1 + r.Intn(255))
		}
		want := bytes.Compare(c[x:x+n], d[x:x+n])
		check(sign(mo_cmp(at(c, x), at(d, x), n)) == want, "memcmp", x, n)
		check((mo_bcmp(at(c, x), at(d, x), n) != 0) == (want != 0), "bcmp", x, n)
	}
	var p big
	for i := range p.v {
		p.v[i] = int64(i) * 3
	}
	check(mo_big(&p, -1) == big{}, "zeroed struct")
	got := mo_big(&p, 7)
	p.v[7] = -1
	check(got == p, "copied struct")
	fmt.Println("PASS memops")
}
