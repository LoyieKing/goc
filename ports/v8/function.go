//go:build go1.21

package v8

import (
	"errors"
	"fmt"
	"unsafe"
)

// Call is a call of a Go function by JavaScript.
type Call struct {
	// Context is the one the function was made in.
	Context *Context
	// This is undefined in a plain call, f(). In new f() it is the new object.
	This Value
	Args []Value
	// New is whether the call is new f().
	New bool
}

// Arg returns an argument, undefined if there are not so many.
func (c *Call) Arg(n int) Value {
	if n < len(c.Args) {
		return c.Args[n]
	}
	return Value{}
}

// callFrame is CallFrame in api.cc.
type callFrame struct {
	iso       *Isolate
	function  int64
	ctx       uintptr
	args      *cValue
	nargs     int64
	receiver  cValue
	result    cValue
	construct int64
	threw     int64
	cause     int64
}

// NewFunction returns a JavaScript function that calls f. An error that f
// returns is thrown: an *Error throws its Value, any other an Error with its
// text. The function can call JavaScript, and it can block; its goroutine is
// the one that has called into the isolate. f can be collected when JavaScript
// has no use for the function any more.
func (c *Context) NewFunction(name string, f func(*Call) (Value, error)) Value {
	return c.must(func() int32 {
		n := c.pass(String(name))
		return goc_v8_function(c.c, &n, c.iso.hold(f))
	})
}

// goCall is called by C++ for every call of such a function.
func goCall(frame *callFrame) {
	i := frame.iso
	depth, cancels := i.depth, i.cancels
	returned := false
	defer func() {
		if returned {
			return
		}
		p := recover()
		if p == nil {
			i.lost = true // runtime.Goexit
			return
		}
		i.depth, i.cancels = depth, cancels
		i.throw(frame, newPanicError(p))
	}()
	if i.releases.Load() != 0 {
		i.release()
	}
	c := i.contexts[frame.ctx]
	if c == nil {
		i.throw(frame, errors.New("v8: a Go function was called whose context is closed"))
		returned = true
		return
	}
	call := &Call{Context: c, This: c.value(&frame.receiver), New: frame.construct != 0}
	if frame.nargs != 0 {
		call.Args = make([]Value, frame.nargs)
		args := unsafe.Slice(frame.args, frame.nargs)
		for n := range args {
			call.Args[n] = c.value(&args[n])
		}
	}
	v, err := i.held[frame.function].(func(*Call) (Value, error))(call)
	if err == nil && !i.owns(v) {
		err = errors.New("v8: a Go function returned a value of another isolate")
	}
	if err != nil {
		i.throw(frame, err)
	} else {
		i.keep = v
		frame.result = i.pass(v)
	}
	returned = true
}

func (i *Isolate) throw(frame *callFrame, err error) {
	frame.threw = 1
	if e, ok := err.(*Error); ok && i.owns(e.Value) {
		i.keep = e.Value
	} else {
		i.keep = String(err.Error())
		frame.cause = i.hold(err)
	}
	frame.result = i.pass(i.keep)
}

func panicText(v interface{}) string {
	return fmt.Sprint(v)
}
