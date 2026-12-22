// Golden: pointers in argument registers and in slice headers across stack
// moves (stackmove.c), with a GC running all the time.
package main

import (
	"fmt"
	"os"
	"runtime"
	"sync"
	"time"
)

//go:noescape
func sm_probe(p *int64, rounds int64) int64

//go:noescape
func sm_go(p *int64, rounds int64) int64

//go:noescape
func sm_probe_bare(p *int64, rounds int64) int64

//go:noescape
func sm_go_bare(p *int64, rounds int64) int64

//go:noescape
func sm_worklist() int64

// worklist checks sm_worklist against the same loop in Go.
func worklist() int64 {
	type item struct{ lo, n, depth int64 }
	var s [7]int64
	st := []item{{0, 100, 0}}
	for len(st) > 0 {
		it := st[len(st)-1]
		st = st[:len(st)-1]
		for it.n > 1 {
			half := it.n >> 1
			for i, v := range []int64{it.lo, it.lo + half, it.n, half, it.lo} {
				s[i+1] = (s[i+1] ^ v&1) + int64(i+1)
			}
			s[6] += s[1] ^ s[2]
			it.depth++
			st = append(st, item{it.lo + half, it.n - half, it.depth})
			it.n = half
		}
		s[6] += it.lo + it.depth
	}
	want := s[1] + s[2] + s[3] + s[4] + s[5] + s[6]
	if got := sm_worklist(); got != want {
		return got - want
	}
	return 0
}

//go:noescape
func sm_keep(rounds int64) int64

type trip struct{ A, B, C int64 }

//go:noinline
func xSum(b []int64) (s int64) {
	for _, v := range b {
		s += v
	}
	return
}

//go:noinline
func xMany(a, b, c, d, e []int64, s string, k int64) int64 {
	return xSum(a) + xSum(b) + xSum(c) + xSum(d) + xSum(e) + int64(s[0]) + k
}

//go:noinline
func grow(n int64) int64 {
	var buf [256]byte
	buf[n&255] = 1
	if n == 0 {
		return int64(buf[0])
	}
	return grow(n-1) + int64(buf[n&255]) - 1
}

//go:noinline
func xGrowBig(b []int64, depth int64) trip {
	g := grow(depth)
	return trip{depth, xSum(b), -g}
}

// deep runs f with more than n*256 bytes of stack below it.
//
//go:noinline
func deep(n int, f func(int)) byte {
	var buf [256]byte
	buf[n&255] = byte(n)
	if n == 0 {
		f(1)
	} else {
		buf[0] += deep(n-1, f)
	}
	return buf[n&255]
}

func main() {
	stop := make(chan struct{})
	// Holes of a few pages in the page heap.
	go func() {
		var keep [128][]byte
		for i := 0; ; i++ {
			select {
			case <-stop:
				return
			default:
				keep[i*31%len(keep)] = make([]byte, 8192*(1+i*7%11))
				if i%64 == 0 {
					time.Sleep(50 * time.Microsecond)
				}
			}
		}
	}()
	go func() {
		for {
			select {
			case <-stop:
				return
			default:
				runtime.GC()
				time.Sleep(time.Millisecond)
			}
		}
	}()
	var wg sync.WaitGroup
	fail := make(chan string, 16)
	for i := 0; i < 8; i++ {
		wg.Add(1)
		probes := func(n int) {
			for k := 0; k < n; k++ {
				a := [3]int64{10, 20, 30}
				for i, l := range []int64{
					sm_probe(&a[0], 300), sm_go(&a[0], 60),
					sm_probe_bare(&a[0], 300), sm_go_bare(&a[0], 60),
					sm_keep(60), worklist(),
				} {
					if l != 0 {
						fail <- fmt.Sprintf("probe %d: line %d", i, l)
						return
					}
				}
			}
		}
		go func() {
			defer wg.Done()
			// Stacks of 32 KiB and more are cut from the page heap. A stack
			// that moves twice during one call may end up where it overlaps
			// the freed old one in part.
			if i%2 == 1 {
				for k := 0; k < 20; k++ {
					deep((i*61+k*97)%700, probes)
				}
			} else {
				probes(20)
			}
		}()
	}
	wg.Wait()
	close(stop)
	select {
	case m := <-fail:
		fmt.Println("FAIL stackmove:", m)
		os.Exit(1)
	default:
	}
	fmt.Println("PASS stackmove")
}
