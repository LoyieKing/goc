// Package v8 runs JavaScript with V8, compiled by goc: a Go program that uses
// it is built with CGO_ENABLED=0.
//
//	iso := v8.NewIsolate(v8.Options{HeapLimit: 64 << 20})
//	defer iso.Close()
//	ctx := iso.NewContext()
//	ctx.Global().Set("greet", ctx.NewFunction("greet", func(call *v8.Call) (v8.Value, error) {
//		return v8.String("hello " + call.Arg(0).String()), nil
//	}))
//	v, err := ctx.Eval(`greet("world")`, "main.js")
//
// The package stays close to V8. An Isolate is a JavaScript engine with a heap
// of its own; a Context is a global object in it; a Value is a JavaScript
// value. Nothing is converted behind the caller's back: Go values become
// JavaScript values with String, Number and so on, and back with the methods of
// Value. Context.ParseJSON and Context.JSON carry whole trees.
//
// # Goroutines
//
// Isolates are independent of each other and run at the same time. One isolate,
// with its contexts and values, can go from goroutine to goroutine, but only one
// of them can be using it at a time: a second one panics. Isolate.Terminate is
// the exception. While JavaScript calls a Go function, the isolate belongs to
// the goroutine of that call.
//
// # Errors
//
// What JavaScript throws is returned as an *Error. An error that a Go function
// returns to JavaScript is thrown there as an Error, and if nothing catches it,
// errors.Is and errors.As find it in the *Error. A panic in a Go function is
// thrown in the same way, as a *PanicError: it cannot unwind V8's frames. After
// runtime.Goexit in such a function (testing.T.FailNow calls it) the isolate
// cannot be used any more.
//
// Mistakes in the use of this package panic: a closed Isolate or Context, a
// value of another isolate, two goroutines at once.
//
// The build and the plan are in README.md and docs/design/v8.md.
package v8

import _ "github.com/LoyieKing/goc/ports/libcxx"
