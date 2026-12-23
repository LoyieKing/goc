// thread_local and __thread: one instance per goroutine, made anew for a
// goroutine that runs on the g of a dead one.
package main

import (
	"fmt"
	"os"
	"runtime"
	"sync"
	"time"

	_ "goc.local/e2e/cxxtls/lib"
)

func tls_run(id, rounds int64) int64
func tls_made() int64
func tls_gone() int64
func tls_address() *int64
func tls_read(p *int64) int64
func tls_order(n int64)
func tls_order_log() int64
func tls_local() int64
func c_hits() int64
func tls_finish() int64
func tls_reap()
func tls_shared_uses() int64

var sink []byte

func churn(i int64) {
	if i%3 == 0 {
		runtime.Gosched()
	}
	sink = make([]byte, 64)
}

func fail(format string, args ...any) {
	fmt.Printf("FAIL cxxtls: "+format+"\n", args...)
	os.Exit(1)
}

func run(id, rounds int64) {
	if line := tls_run(id, rounds); line != 0 {
		fail("goroutine %d: tls.cc:%d", id, line)
	}
	if a, b, c, d := tls_local(), tls_local(), c_hits(), c_hits(); a != 1 || b != 2 || c != 1 || d != 2 {
		fail("goroutine %d: a function's thread_local: %d %d, C: %d %d", id, a, b, c, d)
	}
}

func main() {
	// Many at once.
	var wg sync.WaitGroup
	for i := int64(0); i < 64; i++ {
		i := i
		wg.Add(1)
		go func() {
			defer wg.Done()
			run(i, 20)
		}()
	}
	wg.Wait()
	// One after the other: each gets the g of the one before.
	const n = 5000
	for i := int64(0); i < n; i++ {
		i := i
		done := make(chan bool)
		go func() {
			run(i, 1)
			close(done)
		}()
		<-done
	}
	run(-1, 3) // the main goroutine's own

	// Another goroutine reads the variable of a living one.
	addr, quit := make(chan *int64), make(chan bool)
	go func() {
		p := tls_address()
		addr <- p
		<-quit
		if p != tls_address() {
			fail("the address changed")
		}
		quit <- true
	}()
	p := <-addr
	if v := tls_read(p); v != 1000 || p == tls_address() {
		fail("another goroutine's variable: %d", v)
	}
	quit <- true
	<-quit

	// Destructors of the dead run, two objects each, and nobody else's.
	done := make(chan bool)
	go func() { tls_order(7); close(done) }()
	<-done
	made := tls_made()
	if want := int64(2 * (64 + n + 1)); made != want {
		fail("%d objects made, want %d", made, want)
	}
	deadline := time.Now().Add(20 * time.Second)
	for tls_gone() < made-2 || tls_order_log() == 0 {
		if time.Now().After(deadline) {
			fail("%d of %d objects destroyed, order %d", tls_gone(), made, tls_order_log())
		}
		done := make(chan bool)
		go func() { c_hits(); close(done) }() // a first use looks for the dead
		<-done
	}
	time.Sleep(10 * time.Millisecond)
	if gone := tls_gone(); gone != made-2 {
		fail("%d of %d objects destroyed: the main goroutine's two live", gone, made)
	}
	if o := tls_order_log(); o != 721 {
		fail("destruction order %d, want 721", o)
	}
	run2 := make(chan bool)
	go func() { run(1, 1); close(run2) }()
	<-run2

	// On request: a goroutine's own, and those of the dead. First nobody
	// but the main goroutine may have any left, for the counts to be exact.
	for i := 0; tls_gone() != tls_made()-2; i++ {
		if i == 1000 {
			fail("goc_tls_reap: %d of %d objects destroyed", tls_gone(), tls_made())
		}
		time.Sleep(time.Millisecond) // a goroutine ends after its last send
		tls_reap()
	}
	for i := 0; i < 100; i++ {
		line := make(chan int64)
		go func() { line <- tls_finish() }()
		if l := <-line; l != 0 {
			fail("goc_tls_finish: tls.cc:%d", l)
		}
	}
	tls_shared_uses() // this goroutine's survive the reaping of others'
	uses := tls_shared_uses()
	before := tls_gone()
	var ended sync.WaitGroup
	for i := int64(0); i < 20; i++ {
		i := i
		ended.Add(1)
		go func() { defer ended.Done(); run(i, 1) }()
	}
	ended.Wait()
	for i := 0; tls_gone() != before+40; i++ {
		if i == 1000 {
			fail("goc_tls_reap: %d of 40 objects destroyed", tls_gone()-before)
		}
		time.Sleep(time.Millisecond) // Done is before the end of the goroutine
		tls_reap()
	}
	if n := tls_shared_uses(); n != uses+1 {
		fail("goc_tls_reap: the caller's own variable is %d, want %d", n, uses+1)
	}
	fmt.Println("PASS cxxtls")
}
