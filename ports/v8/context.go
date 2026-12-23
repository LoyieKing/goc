//go:build go1.21

package v8

import (
	"fmt"
	"strings"
)

func goc_v8_context_close(ctx uintptr)
func goc_v8_eval(ctx uintptr, source, name *cValue) int32
func goc_v8_global(ctx uintptr) int32
func goc_v8_object(ctx uintptr) int32
func goc_v8_array(ctx uintptr, elements *cValue, n int64) int32
func goc_v8_function(ctx uintptr, name *cValue, id int64) int32
func goc_v8_error(ctx uintptr, class int32, message *cValue) int32
func goc_v8_buffer(ctx uintptr, data *byte, size int64) int32
func goc_v8_json(ctx uintptr, value *cValue, parse int32) int32
func goc_v8_resolver(ctx uintptr) int32
func goc_v8_resolver_promise(ctx, resolver uintptr) int32
func goc_v8_settle(ctx, resolver uintptr, value *cValue, reject int32) int32

// Context is a global object with JavaScript's built-in objects. The contexts of
// an isolate can use each other's values.
type Context struct {
	iso *Isolate
	c   uintptr // 0 when closed
}

// Error is an exception that JavaScript did not catch. A Go function that
// JavaScript calls can return &Error{Value: v} to throw v.
type Error struct {
	Value        Value  // what was thrown
	Message      string // such as "TypeError: x is not a function"
	Script       string // where: the name given to Eval,
	Line, Column int    // from 1, or 0 if not known
	Stack        string // what the thrown object's stack property says

	cause error
}

func (e *Error) Error() string {
	if e.Message == "" {
		return "v8: thrown: " + e.Value.String()
	}
	if e.Line == 0 {
		return e.Message
	}
	return fmt.Sprintf("%s (%s:%d:%d)", e.Message, e.Script, e.Line, e.Column)
}

// Unwrap returns the error of a Go function that was thrown, if it was one.
func (e *Error) Unwrap() error { return e.cause }

// NewContext makes a context.
func (i *Isolate) NewContext() *Context {
	i.enter()
	c := &Context{iso: i, c: goc_v8_context_new(i.c)}
	if c.c == 0 {
		i.leave(nil)
		panic("v8: no memory for a context")
	}
	i.contexts[c.c] = c
	i.leave(nil)
	return c
}

// Isolate returns the isolate of the context.
func (c *Context) Isolate() *Isolate { return c.iso }

// Close gives the context up, so that its memory can be collected. A context
// also ends with its isolate. Closing it again does nothing.
func (c *Context) Close() {
	if c.c == 0 || c.iso.closed {
		return
	}
	c.iso.enter()
	delete(c.iso.contexts, c.c)
	goc_v8_context_close(c.c)
	c.c = 0
	c.iso.leave(nil)
}

// The results of the C++ functions.
const (
	statusOK = iota
	statusThrown
	statusTerminated
	statusHeapLimit
)

// run calls f, which calls C++, and returns what that has left.
func (c *Context) run(f func() int32) (Value, error) {
	var v Value
	i := c.iso
	i.enter()
	if c.c == 0 {
		i.leave(nil)
		panic("v8: the context is closed")
	}
	err := i.canceled()
	if err == nil {
		v, err = c.outcome(f())
	}
	if err = i.leave(err); err != nil {
		return Value{}, err
	}
	return v, nil
}

func (c *Context) outcome(status int32) (Value, error) {
	out := &c.iso.c.out
	switch status {
	case statusOK:
		return c.value(&out.value), nil
	case statusTerminated:
		return Value{}, c.iso.terminated()
	case statusHeapLimit:
		return Value{}, ErrHeapLimit
	}
	e := &Error{
		Value:   c.value(&out.value),
		Message: strings.TrimPrefix(out.message.String(), "Uncaught "),
		Script:  out.script.String(),
		Line:    int(out.line),
		Column:  int(out.column),
		Stack:   out.stack.String(),
	}
	if out.cause != 0 {
		e.cause, _ = c.iso.held[out.cause].(error)
	}
	return Value{}, e
}

// noValue is for C++ functions without a value: what is in out is from a call
// inside this one.
func (c *Context) noValue(status int32) int32 {
	if status == statusOK {
		c.iso.c.out.value = cValue{}
	}
	return status
}

// must is run for what cannot fail.
func (c *Context) must(f func() int32) Value {
	var v Value
	c.use(func() {
		var err error
		if v, err = c.outcome(f()); err != nil {
			c.iso.leave(nil)
			panic("v8: " + err.Error())
		}
	})
	return v
}

// use calls f, which calls C++, also when the isolate is being terminated.
func (c *Context) use(f func()) {
	c.iso.enter()
	if c.c == 0 {
		c.iso.leave(nil)
		panic("v8: the context is closed")
	}
	f()
	c.iso.leave(nil)
}

// Eval runs a script and returns the value of its last expression. The name is
// for messages and stack traces.
//
// Promise jobs run before the outermost call into the isolate returns, here and
// in all other functions that run JavaScript.
func (c *Context) Eval(source, name string) (Value, error) {
	return c.run(func() int32 {
		s, n := c.pass(String(source)), c.pass(String(name))
		c.iso.ran = true
		return goc_v8_eval(c.c, &s, &n)
	})
}

// Global returns the global object.
func (c *Context) Global() Value {
	return c.must(func() int32 { return goc_v8_global(c.c) })
}

// NewObject returns a new object, {}.
func (c *Context) NewObject() Value {
	return c.must(func() int32 { return goc_v8_object(c.c) })
}

// NewArray returns an array of the elements.
func (c *Context) NewArray(elements ...Value) (Value, error) {
	return c.run(func() int32 {
		e := c.passAll(elements)
		return goc_v8_array(c.c, first(e), int64(len(e)))
	})
}

// NewArrayBuffer returns an ArrayBuffer with a copy of data. It fails when
// Options.BufferLimit does not allow it.
func (c *Context) NewArrayBuffer(data []byte) (Value, error) {
	return c.run(func() int32 { return goc_v8_buffer(c.c, first(data), int64(len(data))) })
}

// ErrorClass is a class of JavaScript's exceptions.
type ErrorClass int

const (
	PlainError ErrorClass = iota // Error
	TypeError
	RangeError
	SyntaxError
	ReferenceError
)

// NewError returns a new exception, for Error.Value or Resolver.Reject.
func (c *Context) NewError(class ErrorClass, message string) Value {
	return c.must(func() int32 {
		m := c.pass(String(message))
		return goc_v8_error(c.c, int32(class), &m)
	})
}

// ParseJSON is JSON.parse.
func (c *Context) ParseJSON(text string) (Value, error) {
	return c.run(func() int32 {
		t := c.pass(String(text))
		return goc_v8_json(c.c, &t, 1)
	})
}

// JSON is JSON.stringify. It returns "undefined" for what JSON does not have,
// such as functions.
func (c *Context) JSON(v Value) (string, error) {
	r, err := c.run(func() int32 {
		x := c.pass(v)
		return goc_v8_json(c.c, &x, 0)
	})
	if err != nil {
		return "", err
	}
	return r.Text()
}

// Resolver settles a promise that Go has made. Like all else in the isolate it
// belongs to one goroutine at a time: work that another goroutine has done has
// to be handed to the one that uses the isolate.
type Resolver struct {
	Promise Value

	resolver Value
}

// NewPromise returns a pending promise with its resolver.
func (c *Context) NewPromise() (*Resolver, error) {
	r, err := c.run(func() int32 { return goc_v8_resolver(c.c) })
	if err != nil {
		return nil, err
	}
	p, err := c.run(func() int32 { return goc_v8_resolver_promise(c.c, r.ref.c) })
	if err != nil {
		return nil, err
	}
	return &Resolver{Promise: p, resolver: r}, nil
}

// Resolve resolves the promise with v, which can be a promise itself.
func (r *Resolver) Resolve(v Value) error { return r.settle(v, 0) }

// Reject rejects the promise.
func (r *Resolver) Reject(v Value) error { return r.settle(v, 1) }

func (r *Resolver) settle(v Value, reject int32) error {
	c := r.resolver.ref.ctx
	_, err := c.run(func() int32 {
		x := c.pass(v)
		c.iso.ran = true
		return c.noValue(goc_v8_settle(c.c, r.resolver.ref.c, &x, reject))
	})
	return err
}
