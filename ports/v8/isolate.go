//go:build go1.21

package v8

import (
	"context"
	"errors"
	"runtime/debug"
	"strings"
	"sync"
	"sync/atomic"
	"unsafe"
)

// The C++ side is src/api.cc.
func goc_v8_version() *byte
func goc_v8_init(flags *byte, singleThreaded int32) int32
func goc_v8_isolate_new(i *Isolate, heapLimit, bufferLimit uint64) *shared
func goc_v8_isolate_dispose(iso *shared)
func goc_v8_terminate(iso *shared)
func goc_v8_cancel_terminate(iso *shared)
func goc_v8_left(iso *shared)
func goc_v8_dead(iso *shared) int64
func goc_v8_release(iso *shared, refs *uintptr, n int64)
func goc_v8_low_memory(iso *shared)
func goc_v8_heap(iso *shared, out *[4]uint64)
func goc_v8_context_new(iso *shared) uintptr

// getg tells goroutines apart.
func getg() uintptr

// shared is the start of the C++ side's isolate.
type shared struct {
	deadCount int64
	overLimit int64
	out       outcome
}

type outcome struct {
	value                  cValue
	message, script, stack cString
	line, column           int64
	cause                  int64
}

type cString struct {
	data unsafe.Pointer
	size int64
}

func (s cString) String() string {
	return string(unsafe.Slice((*byte)(s.data), s.size))
}

var (
	// ErrTerminated is in the error of an execution that Isolate.Terminate or
	// Isolate.CancelOn has ended. The latter's error has the context's, too.
	ErrTerminated = errors.New("v8: execution terminated")
	// ErrHeapLimit is the error of an execution that would have needed more
	// than Options.HeapLimit.
	ErrHeapLimit = errors.New("v8: heap limit reached")
)

type terminated struct{ cause error }

func (e *terminated) Error() string {
	if e.cause == nil {
		return ErrTerminated.Error()
	}
	return ErrTerminated.Error() + ": " + e.cause.Error()
}
func (e *terminated) Is(target error) bool { return target == ErrTerminated }
func (e *terminated) Unwrap() error        { return e.cause }

var (
	start      sync.Once
	startFlags struct {
		sync.Mutex
		flags   []string
		started bool
	}
)

// Version is the version of V8.
func Version() string {
	p := goc_v8_version()
	n := 0
	for *(*byte)(unsafe.Add(unsafe.Pointer(p), n)) != 0 {
		n++
	}
	return string(unsafe.Slice(p, n))
}

// SetFlags sets switches of V8, such as "--jitless" (no code is generated at
// run time). It panics after the first NewIsolate.
func SetFlags(flags ...string) {
	startFlags.Lock()
	defer startFlags.Unlock()
	if startFlags.started {
		panic("v8: SetFlags after NewIsolate")
	}
	startFlags.flags = append(startFlags.flags, flags...)
}

func initialize() {
	startFlags.Lock()
	defer startFlags.Unlock()
	startFlags.started = true
	var single int32
	for _, f := range startFlags.flags {
		if strings.ReplaceAll(strings.TrimLeft(f, "-"), "_", "-") == "single-threaded" {
			single = 1
		}
	}
	flags := append([]byte(strings.Join(startFlags.flags, " ")), 0)
	if goc_v8_init(&flags[0], single) == 0 {
		panic("v8: V8 does not start")
	}
}

// Options of an isolate. The zero value has V8's defaults.
type Options struct {
	// HeapLimit is how many bytes JavaScript's objects may take. An execution
	// that needs more ends with ErrHeapLimit. V8 notices at a garbage
	// collection and ends the execution at the next opportunity, so there can be
	// more for a short time: a built-in function such as Array.prototype.fill
	// finishes first.
	HeapLimit uint64
	// BufferLimit is how many bytes the ArrayBuffers may take, which are outside
	// the heap. JavaScript gets a RangeError when it wants more.
	BufferLimit uint64
}

// Isolate is an instance of V8 with a heap of its own. It has to be closed: the
// garbage collector does not do it.
type Isolate struct {
	c *shared

	// The goroutine that is using the isolate, and how many calls of this
	// package it is in.
	owner atomic.Uintptr
	depth int
	ran   bool // a script or function: V8 may have put off tasks

	contexts map[uintptr]*Context
	held     map[int64]interface{} // functions and errors JavaScript refers to
	lastID   int64
	keep     Value // what a Go function returned, until C++ has read it
	cancels  *cancel
	closed   bool
	lost     bool // runtime.Goexit has left V8's frames behind

	mu        sync.Mutex
	stopped   bool // V8 has been told to terminate
	stoppedBy *cancel
	stopCause error

	releaseMu sync.Mutex
	released  []uintptr // handles without a Value
	releases  atomic.Int32
}

// NewIsolate makes an isolate. The first one starts V8.
func NewIsolate(o Options) *Isolate {
	start.Do(initialize)
	i := &Isolate{contexts: map[uintptr]*Context{}, held: map[int64]interface{}{}}
	i.c = goc_v8_isolate_new(i, o.HeapLimit, o.BufferLimit)
	return i
}

func (i *Isolate) enter() {
	g := getg()
	if i.owner.Load() != g || i.lost {
		if i.lost {
			panic("v8: the isolate was lost when a Go function in it called runtime.Goexit")
		}
		if !i.owner.CompareAndSwap(0, g) {
			panic("v8: two goroutines are using an isolate")
		}
		if i.closed {
			i.owner.Store(0)
			panic("v8: the isolate is closed")
		}
	}
	i.depth++
	if i.releases.Load() != 0 {
		i.release()
	}
}

// leave returns err, or why the execution was ended if err does not say it.
func (i *Isolate) leave(err error) error {
	for i.c.deadCount != 0 {
		delete(i.held, goc_v8_dead(i.c))
	}
	if i.depth > 1 {
		i.depth--
		return err
	}
	if i.c.overLimit != 0 && err == nil {
		err = ErrHeapLimit // in a promise's job, after the script
	}
	if i.ran || i.c.overLimit != 0 {
		i.ran = false
		goc_v8_left(i.c)
	}
	i.mu.Lock()
	if i.stopped {
		if err == nil {
			err = &terminated{i.stopCause}
		}
		i.resume()
	}
	i.depth = 0
	i.owner.Store(0)
	i.mu.Unlock()
	return err
}

// release frees the handles whose Values are garbage.
func (i *Isolate) release() {
	i.releaseMu.Lock()
	refs := i.released
	i.released = nil
	i.releases.Store(0)
	i.releaseMu.Unlock()
	if len(refs) != 0 {
		goc_v8_release(i.c, &refs[0], int64(len(refs)))
	}
}

func (i *Isolate) hold(x interface{}) int64 {
	i.lastID++
	i.held[i.lastID] = x
	return i.lastID
}

// Close frees the isolate and everything in it. Its contexts and values cannot
// be used any more. Closing it again does nothing.
func (i *Isolate) Close() {
	if i.closed {
		return
	}
	i.enter()
	if i.depth > 1 {
		i.depth--
		panic("v8: Close in a function that JavaScript called")
	}
	i.mu.Lock()
	i.closed = true // Terminate does nothing from here on
	i.mu.Unlock()
	goc_v8_isolate_dispose(i.c)
	i.contexts, i.held, i.keep, i.cancels = nil, nil, Value{}, nil
	i.c, i.depth = nil, 0
	i.owner.Store(0)
}

// Terminate ends the JavaScript that is running, whose caller gets
// ErrTerminated. JavaScript cannot catch it. If none is running, Terminate does
// nothing. Any goroutine can call it at any time.
func (i *Isolate) Terminate() {
	i.mu.Lock()
	defer i.mu.Unlock()
	i.stop(nil, nil)
}

// stop and resume are called with i.mu held.
func (i *Isolate) stop(by *cancel, cause error) {
	if i.owner.Load() == 0 || i.closed || i.stopped && by != nil {
		return
	}
	i.stopped, i.stoppedBy, i.stopCause = true, by, cause
	goc_v8_terminate(i.c)
}

func (i *Isolate) resume() {
	goc_v8_cancel_terminate(i.c)
	i.stopped, i.stoppedBy, i.stopCause = false, nil, nil
}

// cancel is one CancelOn.
type cancel struct {
	ctx    context.Context
	parent *cancel
	done   bool
}

// CancelOn ends every execution in the isolate when ctx is done, until the
// function it returns is called:
//
//	defer iso.CancelOn(ctx)()
//
// The error of such an execution is ErrTerminated and also the cause of ctx's
// end. Used in a Go function that JavaScript has called, it ends only what that
// function executes, if the function calls the result before it returns.
func (i *Isolate) CancelOn(ctx context.Context) (stop func()) {
	i.enter()
	t := &cancel{ctx: ctx, parent: i.cancels}
	i.cancels = t
	i.leave(nil)
	unregister := context.AfterFunc(ctx, func() {
		i.mu.Lock()
		defer i.mu.Unlock()
		if !t.done {
			i.stop(t, context.Cause(ctx))
		}
	})
	return func() {
		unregister()
		i.mu.Lock()
		again := t.done
		t.done = true
		i.mu.Unlock()
		if again || i.closed {
			return
		}
		i.enter()
		for p := &i.cancels; *p != nil; p = &(*p).parent {
			if *p == t {
				*p = t.parent
				break
			}
		}
		i.mu.Lock()
		if i.stopped && i.stoppedBy == t {
			i.resume()
		}
		i.mu.Unlock()
		i.leave(nil)
	}
}

func (i *Isolate) canceled() error {
	for t := i.cancels; t != nil; t = t.parent {
		if t.ctx.Err() != nil {
			return &terminated{context.Cause(t.ctx)}
		}
	}
	return nil
}

func (i *Isolate) terminated() error {
	i.mu.Lock()
	defer i.mu.Unlock()
	return &terminated{i.stopCause}
}

// GC collects all garbage in the isolate that can be found.
func (i *Isolate) GC() {
	i.enter()
	goc_v8_low_memory(i.c)
	i.ran = true
	i.leave(nil)
}

// HeapStats says how much memory an isolate uses, in bytes.
type HeapStats struct {
	Used    uint64 // JavaScript's objects, also those not yet collected
	Total   uint64 // the memory for them
	Limit   uint64
	Buffers uint64 // ArrayBuffers, outside the heap
}

// HeapStats returns the present use of memory.
func (i *Isolate) HeapStats() HeapStats {
	var h [4]uint64
	i.enter()
	goc_v8_heap(i.c, &h)
	i.leave(nil)
	return HeapStats{Used: h[0], Total: h[1], Limit: h[2], Buffers: h[3]}
}

// PanicError is a panic in a Go function that JavaScript called.
type PanicError struct {
	Value interface{}
	Stack []byte // of the goroutine, at the panic
}

func (e *PanicError) Error() string { return "panic: " + panicText(e.Value) }

func (e *PanicError) Unwrap() error {
	err, _ := e.Value.(error)
	return err
}

func newPanicError(v interface{}) *PanicError {
	return &PanicError{Value: v, Stack: debug.Stack()}
}
