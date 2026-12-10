// C working on Go memory through gptr (gptr.c). Run with
// GODEBUG=gccheckmark=1: after every mark phase the runtime marks again
// stop-the-world and dies if the concurrent mark missed a reachable object,
// which is what a missing write barrier or frame-map root looks like.
package main

import (
	"fmt"
	"os"
	"runtime"
	"sync"
	"sync/atomic"
	"time"
)

type node struct {
	next *node
	val  int64
	box  *int64
}

type pair struct {
	a   *node
	tag int64
	c   *int64
	b   *node
}

func gp_build(n int64) *node
func gp_shuffle(head *node, rounds int64, seed uint64) int64
func gp_sum(head *node) int64
func gp_keep(param *int64) int64
func gp_fill(buf *byte, n int64, seed uint8)
func gp_shift(buf *byte, n, by int64)
func gp_swap_pairs(xs, ys *pair, n, rounds int64, seed uint64)
func gp_clear(p *pair)
func gp_global(v int64) int64
func gp_fill_ptrs(elems **int64, n int64)
func gp_find(head *node, v int64) *node
func gp_deep(head *node) int64
func gp_plain_local(head *node) int64

var sink []byte

func newNode(v int64) *node { return &node{val: v} }
func newBox(v int64) *int64 { p := new(int64); *p = v; return p }

type tracked struct{ v [4]int64 }

var finalized int64

func newTracked(v int64) *int64 {
	t := &tracked{}
	t.v[0] = v
	runtime.SetFinalizer(t, func(*tracked) { atomic.AddInt64(&finalized, 1) })
	return &t.v[0]
}

// collect runs the collector and its finalizers; it returns how many
// tracked objects were finalized since the last call.
func collect() int64 {
	for i := 0; i < 3; i++ {
		runtime.GC()
		time.Sleep(time.Millisecond)
	}
	return atomic.SwapInt64(&finalized, 0)
}

func churn() {
	for i := 0; i < 64; i++ {
		sink = make([]byte, 256)
	}
}

func grow(n int64) int64 {
	var buf [256]byte
	buf[n&255] = byte(n)
	if n == 0 {
		return 1
	}
	return grow(n-1) + 1 + int64(buf[n&255]&0)
}

var gnode node

func globalNode() *node { return &gnode }

func fail(format string, args ...interface{}) {
	fmt.Printf("FAIL "+format+"\n", args...)
	os.Exit(1)
}

func checkList(head *node, n int64) {
	seen := make([]bool, n)
	count := int64(0)
	for p := head; p != nil; p = p.next {
		v := *p.box
		if v < 0 || v >= n || seen[v] {
			fail("list: box value %d", v)
		}
		seen[v] = true
		count++
	}
	if count != n {
		fail("list: %d nodes, want %d", count, n)
	}
}

func lists(seed uint64) {
	const n = 1500
	for iter := 0; iter < 4; iter++ {
		head := gp_build(n)
		gp_shuffle(head, 60, seed+uint64(iter))
		checkList(head, n)
		if s := gp_sum(head); s != n*(n-1)/2 {
			fail("sum %d", s)
		}
		if p := gp_find(head, 700); p == nil || p.val != 700 {
			fail("find")
		}
		if gp_find(head, n) != nil {
			fail("find missing")
		}
		// head is n-1, head.next n-2, head.next.next n-3.
		if d := gp_deep(head); d != 5+(n-2)+(n-2)+301+(n-1) {
			fail("deep %d", d)
		}
		if v := gp_plain_local(head); v != (n-2)+(n-3) {
			fail("plain local %d", v)
		}
	}
}

func pairs(seed uint64) {
	const n = 300
	xs, ys := make([]pair, n), make([]pair, n)
	mk := func(tag int64) pair {
		return pair{a: &node{val: tag}, tag: tag, c: newBox(tag + 2), b: &node{val: tag + 1}}
	}
	for i := range xs {
		xs[i], ys[i] = mk(int64(i)*4), mk(int64(i)*4+2)
	}
	gp_swap_pairs(&xs[0], &ys[0], n, 40, seed)
	seen := map[int64]bool{}
	for _, s := range [][]pair{xs, ys} {
		for _, p := range s {
			if p.a.val != p.tag || p.b.val != p.tag+1 || *p.c != p.tag+2 || seen[p.tag] {
				fail("pair %d: a=%d b=%d c=%d", p.tag, p.a.val, p.b.val, *p.c)
			}
			seen[p.tag] = true
		}
	}
	gp_clear(&xs[3])
	if x := xs[3]; x.a != nil || x.b != nil || x.c != nil || x.tag != -1 {
		fail("clear %+v", x)
	}
}

func bytes(seed uint8) {
	for n := int64(9); n <= 300; n += 37 {
		buf := make([]byte, n+16)
		for start := 0; start < 8; start++ {
			b := buf[start : start+int(n)]
			gp_fill(&b[0], n, seed)
			for j := int64(0); j < n; j++ {
				want := seed + uint8(j)
				if j >= n/2 && j < n-3 {
					want = 0xab
				}
				if b[j] != want {
					fail("fill n=%d start=%d: [%d]=%#x want %#x", n, start, j, b[j], want)
				}
			}
			old := append([]byte(nil), b...)
			gp_shift(&b[0], n, 3)
			for j := int64(3); j < n; j++ {
				if b[j] != old[j-3] {
					fail("shift n=%d start=%d: [%d]", n, start, j)
				}
			}
		}
		for j := n + 7; j < n+16; j++ {
			if buf[j] != 0 {
				fail("fill n=%d wrote past the end", n)
			}
		}
	}
}

func misc() {
	if f := gp_keep(newTracked(10)); f != 60 {
		fail("keep: %d (thousands: objects C held that were finalized)", f)
	}
	if v := gp_global(77); v != 77 || gnode.next != &gnode {
		fail("global %d", v)
	}
	gnode = node{}
	s := make([]*int64, 40)
	gp_fill_ptrs(&s[2], 38)
	collect()
	for i := 2; i < 40; i++ {
		if s[i] == nil || *s[i] != int64(i-2)*3 {
			fail("ptrs [%d]", i)
		}
	}
	if s[0] != nil || s[1] != nil {
		fail("ptrs before the interior pointer")
	}
}

func main() {
	stop := make(chan struct{})
	var gc sync.WaitGroup
	gc.Add(1)
	go func() {
		defer gc.Done()
		for {
			select {
			case <-stop:
				return
			default:
				runtime.GC()
			}
		}
	}()
	misc()
	var wg sync.WaitGroup
	for g := 0; g < 4; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			lists(uint64(g)*7919 + 1)
			pairs(uint64(g)*104729 + 3)
			bytes(uint8(g * 31))
		}(g)
	}
	wg.Wait()
	close(stop)
	gc.Wait()
	misc()
	fmt.Println("PASS gptr")
}
