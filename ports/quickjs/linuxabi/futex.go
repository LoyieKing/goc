package linuxabi

import (
	"sync"
	"sync/atomic"
	"time"
	"unsafe"
)

// futexes maps the address of a C lock word to the goroutines parked on it,
// oldest first. The pthread shims (host/libc_shim_sync.inc) come here only
// when they have to wait or have somebody to wake.
var futexes = struct {
	sync.Mutex
	m map[uintptr][]chan struct{}
}{m: map[uintptr][]chan struct{}{}}

// FutexWait parks the goroutine until FutexWake(addr), unless *addr is no
// longer val. ns < 0 waits forever. It returns 1 if the time ran out, else 0.
// addr is C memory.
func FutexWait(addr *uint32, val uint32, ns int64) int32 {
	key := uintptr(unsafe.Pointer(addr))
	c := make(chan struct{})
	futexes.Lock()
	if atomic.LoadUint32(addr) != val {
		futexes.Unlock()
		return 0
	}
	futexes.m[key] = append(futexes.m[key], c)
	futexes.Unlock()
	if ns < 0 {
		<-c
		return 0
	}
	t := time.NewTimer(time.Duration(ns))
	defer t.Stop()
	select {
	case <-c:
		return 0
	case <-t.C:
	}
	futexes.Lock()
	defer futexes.Unlock()
	q := futexes.m[key]
	for i, w := range q {
		if w == c {
			setQueue(key, append(q[:i:i], q[i+1:]...))
			return 1
		}
	}
	return 0 // woken just as the time ran out
}

// FutexWake wakes up to n goroutines parked on addr.
func FutexWake(addr *uint32, n int32) {
	key := uintptr(unsafe.Pointer(addr))
	futexes.Lock()
	defer futexes.Unlock()
	q := futexes.m[key]
	for ; n > 0 && len(q) > 0; n-- {
		close(q[0])
		q = q[1:]
	}
	setQueue(key, q)
}

func setQueue(key uintptr, q []chan struct{}) {
	if len(q) == 0 {
		delete(futexes.m, key)
	} else {
		futexes.m[key] = q
	}
}
