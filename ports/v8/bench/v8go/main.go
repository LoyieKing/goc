// The embedding comparison on github.com/tommie/v8go (V8 through cgo; the
// module's prebuilt V8 is 15.9 like ports/v8). Values are released as soon as
// Go is done with them, as a careful v8go program does.
//
//	cd ports/v8/bench/v8go && go build -o /tmp/v8bench-v8go .
package main

import (
	"fmt"
	"math"
	"strings"

	v8 "github.com/tommie/v8go"
	"goc.local/v8harness"
)

type engine struct{}

func (engine) SetFlags(flags string) { v8.SetFlags(strings.Fields(flags)...) }

func (engine) New() harness.Runtime {
	iso := v8.NewIsolate()
	return &rt{iso: iso, ctx: v8.NewContext(iso)}
}

type rt struct {
	iso *v8.Isolate
	ctx *v8.Context
}

func number(v *v8.Value) float64 {
	if v == nil || !v.IsNumber() {
		return math.NaN()
	}
	return v.Number()
}

func (r *rt) Eval(src, name string) (float64, error) {
	v, err := r.ctx.RunScript(src, name)
	if err != nil {
		return math.NaN(), err
	}
	defer v.Release()
	return number(v), nil
}

func (r *rt) set(name string, f v8.FunctionCallback) {
	t := v8.NewFunctionTemplate(r.iso, f)
	if err := r.ctx.Global().Set(name, t.GetFunction(r.ctx)); err != nil {
		panic(err)
	}
}

func (r *rt) SetFunc(name string, f func(float64) float64) {
	r.set(name, func(info *v8.FunctionCallbackInfo) *v8.Value {
		args := info.Args()
		x := args[0].Number()
		for _, a := range args {
			a.Release()
		}
		v, err := v8.NewValue(r.iso, f(x))
		if err != nil {
			panic(err)
		}
		return v
	})
}

func (r *rt) SetPrint() {
	r.set("print", func(info *v8.FunctionCallbackInfo) *v8.Value {
		args := info.Args()
		words := make([]string, len(args))
		for k, a := range args {
			words[k] = a.String()
			a.Release()
		}
		fmt.Println(strings.Join(words, " "))
		return nil
	})
}

func (r *rt) global(name string) *v8.Value {
	v, err := r.ctx.Global().Get(name)
	if err != nil {
		panic(err)
	}
	return v
}

func (r *rt) Func(name string) harness.Fn {
	f, err := r.global(name).AsFunction()
	if err != nil {
		panic(err)
	}
	return fn{r, f}
}

func (r *rt) Object(name string) harness.Obj {
	o, err := r.global(name).AsObject()
	if err != nil {
		panic(err)
	}
	return obj{o}
}

func (r *rt) Context() { v8.NewContext(r.iso).Close() }

func (r *rt) Close() {
	r.ctx.Close()
	r.iso.Dispose()
}

type fn struct {
	r *rt
	f *v8.Function
}

func (f fn) call(arg interface{}) *v8.Value {
	var args []v8.Valuer
	if arg != nil {
		a, err := v8.NewValue(f.r.iso, arg)
		if err != nil {
			panic(err)
		}
		defer a.Release()
		args = append(args, a)
	}
	v, err := f.f.Call(v8.Undefined(f.r.iso), args...)
	if err != nil {
		panic(err)
	}
	return v
}

func (f fn) Number(x float64) float64 {
	v := f.call(x)
	defer v.Release()
	return number(v)
}

func (f fn) StringArg(s string) float64 {
	v := f.call(s)
	defer v.Release()
	return number(v)
}

func (f fn) StringResult() string {
	v := f.call(nil)
	defer v.Release()
	return v.String()
}

type obj struct{ o *v8.Object }

func (o obj) Number(key string) float64 {
	v, err := o.o.Get(key)
	if err != nil {
		panic(err)
	}
	defer v.Release()
	return number(v)
}

func main() { harness.Main(engine{}) }
