package main

import (
	"sync"
	"unsafe"
)

// The blocks gomalloc.c hands out, by address: the map keeps them alive (C
// holds them as plain addresses) and counts them. heapBad counts frees of
// addresses that are not live.
var (
	heapMu   sync.Mutex
	heapLive = map[uintptr][]byte{}
	heapBad  int
)

func goMalloc(n int64) int64 {
	if n < 16 {
		n = 16
	}
	b := make([]byte, n)
	p := uintptr(unsafe.Pointer(&b[0]))
	heapMu.Lock()
	heapLive[p] = b
	heapMu.Unlock()
	return int64(p)
}

func goFree(p int64) {
	heapMu.Lock()
	if _, ok := heapLive[uintptr(p)]; !ok {
		heapBad++
	}
	delete(heapLive, uintptr(p))
	heapMu.Unlock()
}

// heapStats returns the live blocks and the bad frees.
func heapStats() (live, bad int) {
	heapMu.Lock()
	defer heapMu.Unlock()
	return len(heapLive), heapBad
}
