// The embedding comparison on ports/v8 (V8 compiled by goc).
//
//	ports/tools/prog.py ports/v8/bench/goc -o /tmp/v8bench-goc --lib libc --lib libcxx --lib v8
package main

import (
	"fmt"
	"math"
	"strings"

	"github.com/LoyieKing/goc/ports/v8"
	"goc.local/v8harness"
)

type engine struct{}

func (engine) SetFlags(flags string) { v8.SetFlags(strings.Fields(flags)...) }

func (engine) New() harness.Runtime {
	iso := v8.NewIsolate(v8.Options{})
	return &rt{iso: iso, ctx: iso.NewContext()}
}

type rt struct {
	iso *v8.Isolate
	ctx *v8.Context
}

func number(v v8.Value) float64 {
	if v.Kind() != v8.KindNumber {
		return math.NaN()
	}
	return v.Float64()
}

func (r *rt) Eval(src, name string) (float64, error) {
	v, err := r.ctx.Eval(src, name)
	return number(v), err
}

func (r *rt) set(name string, f func(*v8.Call) (v8.Value, error)) {
	if err := r.ctx.Global().Set(name, r.ctx.NewFunction(name, f)); err != nil {
		panic(err)
	}
}

func (r *rt) SetFunc(name string, f func(float64) float64) {
	r.set(name, func(c *v8.Call) (v8.Value, error) { return v8.Number(f(c.Arg(0).Float64())), nil })
}

func (r *rt) SetPrint() {
	r.set("print", func(c *v8.Call) (v8.Value, error) {
		words := make([]string, len(c.Args))
		for k, a := range c.Args {
			words[k] = a.String()
		}
		fmt.Println(strings.Join(words, " "))
		return v8.Undefined(), nil
	})
}

func (r *rt) global(name string) v8.Value {
	v, err := r.ctx.Global().Get(name)
	if err != nil {
		panic(err)
	}
	return v
}

func (r *rt) Func(name string) harness.Fn    { return fn{r.global(name)} }
func (r *rt) Object(name string) harness.Obj { return obj{r.global(name)} }
func (r *rt) Context()                       { r.iso.NewContext().Close() }

func (r *rt) Close() {
	r.ctx.Close()
	r.iso.Close()
}

type fn struct{ v v8.Value }

func (f fn) call(args ...v8.Value) v8.Value {
	v, err := f.v.Call(v8.Undefined(), args...)
	if err != nil {
		panic(err)
	}
	return v
}

func (f fn) Number(x float64) float64   { return number(f.call(v8.Number(x))) }
func (f fn) StringArg(s string) float64 { return number(f.call(v8.String(s))) }

func (f fn) StringResult() string {
	s, err := f.call().Text()
	if err != nil {
		panic(err)
	}
	return s
}

type obj struct{ v v8.Value }

func (o obj) Number(key string) float64 {
	v, err := o.v.Get(key)
	if err != nil {
		panic(err)
	}
	return number(v)
}

func main() { harness.Main(engine{}) }
