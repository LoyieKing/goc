package libc

import (
	"runtime"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
	"unsafe"
)

// The kernel's futex, for goroutines: all of musl's locks, condition
// variables, semaphores and so on wait here (src/syscall.c). Waiters of one
// word wake in the order they came.

type waiter struct {
	word       uintptr
	next, prev *waiter
	queued     bool
	wake       chan struct{} // one token, sent by whoever takes it off the queue
}

type bucket struct {
	sync.Mutex
	first, last *waiter
	_           [64 - 24]byte
}

var (
	buckets [1 << bucketBits]bucket
	waiters = sync.Pool{New: func() any { return &waiter{wake: make(chan struct{}, 1)} }}
)

const bucketBits = 8

func bucketOf(word uintptr) *bucket {
	return &buckets[uint32(word>>2)*0x9E3779B9>>(32-bucketBits)]
}

func (b *bucket) remove(w *waiter) {
	if w.prev != nil {
		w.prev.next = w.next
	} else {
		b.first = w.next
	}
	if w.next != nil {
		w.next.prev = w.prev
	} else {
		b.last = w.prev
	}
	w.next, w.prev, w.queued = nil, nil, false
}

// goFutexWait parks the goroutine while *word is value, until a goFutexWake or
// for ns nanoseconds (forever if negative). word is C memory. The result is 0
// or a negative errno, as from the kernel.
func goFutexWait(word uintptr, value uint32, ns int64) int32 {
	b := bucketOf(word)
	w := waiters.Get().(*waiter)
	b.Lock()
	if atomic.LoadUint32(*(**uint32)(unsafe.Pointer(&word))) != value {
		b.Unlock()
		waiters.Put(w)
		return -int32(syscall.EAGAIN)
	}
	w.word, w.prev, w.queued = word, b.last, true
	if b.last != nil {
		b.last.next = w
	} else {
		b.first = w
	}
	b.last = w
	b.Unlock()
	r := int32(0)
	if ns < 0 {
		<-w.wake
	} else {
		t := time.NewTimer(time.Duration(ns))
		select {
		case <-w.wake:
		case <-t.C:
			b.Lock()
			if w.queued {
				b.remove(w)
				r = -int32(syscall.ETIMEDOUT)
			}
			b.Unlock()
			if r == 0 {
				<-w.wake // woken just as the time ran out
			}
		}
		t.Stop()
	}
	waiters.Put(w)
	return r
}

// goFutexWake wakes up to n waiters of word and returns how many.
func goFutexWake(word uintptr, n int32) int32 {
	b := bucketOf(word)
	woken := int32(0)
	b.Lock()
	for w := b.first; w != nil && woken < n; {
		next := w.next
		if w.word == word {
			b.remove(w)
			w.wake <- struct{}{}
			woken++
		}
		w = next
	}
	b.Unlock()
	return woken
}

func goSleep(ns int64) { time.Sleep(time.Duration(ns)) }
func goYield()         { runtime.Gosched() }

//go:linkname nanotime runtime.nanotime
func nanotime() int64

func goMonotonic() int64 { return nanotime() } // CLOCK_MONOTONIC on Linux
func goRealtime() int64  { return time.Now().UnixNano() }

// goSyscall is a system call during which the thread's other goroutines
// go on. The result is the kernel's: a negative errno for an error.
func goSyscall(n, a, b, c, d, e, f uintptr) uintptr {
	r, _, errno := syscall.Syscall6(n, a, b, c, d, e, f)
	if errno != 0 {
		return -uintptr(errno)
	}
	return r
}

func goc_libc_thread_main(thread uintptr)

func goStartThread(thread uintptr) { go goc_libc_thread_main(thread) }
func goExit()                      { runtime.Goexit() }
