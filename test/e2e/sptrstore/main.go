// A Go stack array passed to C, kept in C globals as uptr while the callee
// grows the goroutine stack (docs/language.md §8.5). Each call runs on a
// fresh goroutine so the first grow() usually copies the stack under the C
// frame; another goroutine keeps the GC busy.
package main

import (
	"fmt"
	"os"
	"runtime"
	"sync"
	"sync/atomic"
	"unsafe"
)

// noescape keeps arr on the goroutine stack.
//
//go:noescape
func sptrstore_probe(p *int64, depth int64) int64

func grow(n int64) int64 {
	var buf [512]byte
	buf[n&511] = byte(n)
	if n == 0 {
		return 1 + int64(buf[0])
	}
	return grow(n-1) + int64(buf[n&511]&1)
}

var moved int64

func probe() string {
	var arr [2]int64
	arr[0], arr[1] = 5, 6
	before := uintptr(unsafe.Pointer(&arr[0]))
	if r := sptrstore_probe(&arr[0], 64); r != 0 {
		return fmt.Sprintf("sptrstore.c:%d", r)
	}
	if arr[0] != 50 || arr[1] != 60 {
		return fmt.Sprintf("wrote %v", arr)
	}
	// Go may start a goroutine with a stack big enough for grow()
	// (adaptive stack start), so not every call moves it.
	if uintptr(unsafe.Pointer(&arr[0])) != before {
		atomic.AddInt64(&moved, 1)
	}
	return ""
}

func main() {
	var stop int32
	gcDone := make(chan struct{})
	go func() {
		for atomic.LoadInt32(&stop) == 0 {
			runtime.GC()
		}
		close(gcDone)
	}()
	// One at a time: the probe keeps its pointer in C globals.
	for i := 0; i < 64; i++ {
		var wg sync.WaitGroup
		var msg string
		wg.Add(1)
		go func() { defer wg.Done(); msg = probe() }()
		wg.Wait()
		if msg != "" {
			fmt.Println("FAIL sptrstore:", msg)
			os.Exit(1)
		}
	}
	atomic.StoreInt32(&stop, 1)
	<-gcDone
	if moved == 0 {
		fmt.Println("FAIL sptrstore: the stack never moved")
		os.Exit(1)
	}
	fmt.Printf("PASS sptrstore (%d moved)\n", moved)
}
