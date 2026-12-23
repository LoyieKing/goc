// Tests of package v8's Go API. They are a program, not go test, because
// ports/tools/prog.py has to link V8.
package main

import (
	"bytes"
	"context"
	"errors"
	"flag"
	"fmt"
	"math"
	"math/big"
	"os"
	"reflect"
	"runtime"
	"runtime/debug"
	"runtime/pprof"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/LoyieKing/goc/ports/v8"
)

type T struct {
	name   string
	failed bool
	end    time.Time // for tests that run as long as they may
}

func (t *T) errorf(format string, args ...interface{}) {
	_, _, line, _ := runtime.Caller(2)
	fmt.Printf("FAIL v8 api: %s: main.go:%d: %s\n", t.name, line, fmt.Sprintf(format, args...))
	t.failed = true
}

func (t *T) eq(got, want interface{}) {
	if !reflect.DeepEqual(got, want) {
		t.errorf("got %#v, want %#v", got, want)
	}
}

func (t *T) ok(err error) {
	if err != nil {
		t.errorf("%v", err)
	}
}

func (t *T) is(err, target error) {
	if !errors.Is(err, target) {
		t.errorf("error %v, want %v", err, target)
	}
}

func (t *T) panics(want string, f func()) {
	defer func() {
		if p := recover(); p == nil || !strings.Contains(fmt.Sprint(p), want) {
			t.errorf("panic %v, want %q", p, want)
		}
	}()
	f()
}

func (t *T) eval(c *v8.Context, source string) v8.Value {
	v, err := c.Eval(source, "test.js")
	if err != nil {
		t.errorf("%s: %v", source, err)
	}
	return v
}

func open(o v8.Options) (*v8.Isolate, *v8.Context) {
	i := v8.NewIsolate(o)
	return i, i.NewContext()
}

func set(t *T, c *v8.Context, name string, f func(*v8.Call) (v8.Value, error)) {
	t.ok(c.Global().Set(name, c.NewFunction(name, f)))
}

func values(t *T) {
	i, c := open(v8.Options{})
	defer i.Close()
	for _, x := range []struct{ source, kind, text string }{
		{"undefined", "undefined", "undefined"},
		{"null", "null", "null"},
		{"1 < 2", "boolean", "true"},
		{"'aé'", "string", "aé"},
		{"'😀'.repeat(2)", "string", "😀😀"},
		{"'\\ud83d'", "string", "\ufffd"},
		{"''", "string", ""},
		{"'a\\0b'", "string", "a\x00b"},
		{"'x'.repeat(100000)", "string", strings.Repeat("x", 100000)},
		{"-(2n ** 130n) - 5n", "bigint", "-1361129467683753853853498429727072845829"},
		{"0n", "bigint", "0"},
		{"Symbol('s')", "symbol", "Symbol(s)"},
		{"({})", "object", "[object Object]"},
		{"[1,[2,3]]", "object", "1,2,3"},
		{"x => x", "object", "x => x"},
	} {
		v := t.eval(c, x.source)
		t.eq(v.Kind().String(), x.kind)
		t.eq(v.String(), x.text)
		// To JavaScript and back.
		id, err := t.eval(c, "x => x").Call(v8.Undefined(), v)
		t.ok(err)
		if !id.Equal(v) || !v.Equal(id) {
			t.errorf("%s is not the same after a round trip: %v", x.source, id)
		}
	}
	// Numbers are formatted in Go: V8 says how.
	show := t.eval(c, "String")
	for _, f := range []float64{0, math.Copysign(0, -1), 1, -1.5, 0.1, 1e-6, 1e-7, 1.25e-7, 123456789012345680000, 1e21, -1.5e300, 5e-324,
		math.MaxFloat64, 1 << 53, math.NaN(), math.Inf(1), math.Inf(-1), 1e100, 1e-10} {
		want, err := show.Call(v8.Undefined(), v8.Number(f))
		t.ok(err)
		t.eq(v8.Number(f).String(), want.String())
	}
	for _, s := range []string{"0", "1", "-1", "18446744073709551615", "18446744073709551616", "-340282366920938463463374607431768211456"} {
		n, _ := new(big.Int).SetString(s, 10)
		v, err := t.eval(c, "x => x + 1n").Call(v8.Undefined(), v8.BigInt(n))
		t.ok(err)
		t.eq(v.BigInt().String(), new(big.Int).Add(n, big.NewInt(1)).String())
	}
	truth := t.eval(c, "Boolean")
	for _, v := range []v8.Value{{}, v8.Null(), v8.Bool(true), v8.Bool(false), v8.Number(0), v8.Number(math.NaN()), v8.Number(2), v8.String(""),
		v8.String("0"), v8.BigInt(new(big.Int)), v8.BigInt(big.NewInt(3)), c.NewObject(), t.eval(c, "'long'.repeat(1000)"), t.eval(c, "Symbol()")} {
		want, err := truth.Call(v8.Undefined(), v)
		t.ok(err)
		t.eq(v.Bool(), want.Float64() == 1)
	}
	t.eq(v8.Number(-7.9).Int64(), int64(-7))
	t.eq(v8.Number(1e30).Int64(), int64(math.MaxInt64))
	t.eq(v8.String("7").Int64(), int64(0))
	t.eq(v8.String("a\xffb").Equal(t.eval(c, "'a\\ufffdb'")), false) // as Go has it
	back, _ := t.eval(c, "x => x === 'a\\ufffdb'").Call(v8.Undefined(), v8.String("a\xffb"))
	t.eq(back.Bool(), true)
	t.eq(v8.Number(1).Equal(v8.String("1")), false)
	t.eq(v8.Number(math.NaN()).Equal(v8.Number(math.NaN())), false)

	is := func(v v8.Value) (s string) {
		for _, x := range []struct {
			name string
			is   bool
		}{{"function", v.IsFunction()}, {"array", v.IsArray()}, {"promise", v.IsPromise()}, {"bytes", v.IsBytes()}, {"error", v.IsError()},
			{"date", v.IsDate()}, {"map", v.IsMap()}, {"set", v.IsSet()}, {"regexp", v.IsRegExp()}} {
			if x.is {
				s += x.name
			}
		}
		return
	}
	for source, want := range map[string]string{"() => 1": "function", "[]": "array", "Promise.resolve()": "promise", "new Uint8Array(2)": "bytes",
		"new ArrayBuffer(2)": "bytes", "new (class A extends Error {})": "error", "new Date": "date", "new Map": "map", "new Set": "set", "/a/": "regexp", "({})": "", "1": ""} {
		t.eq(source+is(t.eval(c, source)), source+want)
	}
}

func objects(t *T) {
	i, c := open(v8.Options{})
	defer i.Close()
	o := c.NewObject()
	t.ok(o.Set("b", v8.Number(2)))
	t.ok(o.Set("a", v8.String("x")))
	t.ok(o.SetIndex(7, v8.Null()))
	keys, err := o.Keys()
	t.ok(err)
	t.eq(keys, []string{"7", "b", "a"})
	js, err := c.JSON(o)
	t.ok(err)
	t.eq(js, `{"7":null,"b":2,"a":"x"}`)
	has, err := o.Has("toString")
	t.ok(err)
	t.eq(has, true)
	gone, err := o.Delete("b")
	t.ok(err)
	t.eq(gone, true)
	has, _ = o.Has("b")
	t.eq(has, false)
	b, err := o.Get("b")
	t.ok(err)
	t.eq(b.Kind(), v8.KindUndefined)

	a, err := c.NewArray(v8.Number(1), v8.String("two"), o)
	t.ok(err)
	t.eq(a.IsArray(), true)
	third, err := a.GetIndex(2)
	t.ok(err)
	t.eq(third.Equal(o), true)
	t.eq(third.Equal(c.NewObject()), false)
	empty, err := c.NewArray()
	t.ok(err)
	n, _ := empty.Get("length")
	t.eq(n.Float64(), 0.0)

	_, err = t.eval(c, "({get x() { throw new RangeError('no x') }, set x(v) { throw v }})").Get("x")
	t.eq(err.Error(), "RangeError: no x (test.js:1:13)")
	err = t.eval(c, "({set x(v) { throw v }})").Set("x", v8.Number(5))
	var e *v8.Error
	t.eq(errors.As(err, &e) && e.Value.Float64() == 5, true)
	_, err = v8.String("abc").Get("length")
	t.eq(err.Error(), "v8: Get of string")
	_, err = o.Call(v8.Undefined())
	t.eq(err.Error(), "v8: Call of object")

	point := t.eval(c, "class P { constructor(x, y) { this.x = x; this.y = y } sum() { return this.x + this.y } }; P")
	p, err := point.New(v8.Number(3), v8.Number(4))
	t.ok(err)
	sum, err := p.Get("sum")
	t.ok(err)
	s, err := sum.Call(p)
	t.ok(err)
	t.eq(s.Float64(), 7.0)
	_, err = point.Call(v8.Undefined())
	t.eq(errors.As(err, &e) && strings.HasPrefix(e.Message, "TypeError: Class constructor P"), true)

	parsed, err := c.ParseJSON(`{"a": [1, {"b": "é"}]}`)
	t.ok(err)
	js, _ = c.JSON(parsed)
	t.eq(js, `{"a":[1,{"b":"é"}]}`)
	_, err = c.ParseJSON(`{`)
	t.eq(errors.As(err, &e) && strings.HasPrefix(e.Message, "SyntaxError"), true)
	js, err = c.JSON(v8.Undefined())
	t.ok(err)
	t.eq(js, "undefined")

	data := []byte{1, 2, 3, 250}
	buffer, err := c.NewArrayBuffer(data)
	t.ok(err)
	data[0] = 9
	view, err := t.eval(c, "b => { let v = new Uint8Array(b, 1, 2); v[0] = 77; return v }").Call(v8.Undefined(), buffer)
	t.ok(err)
	t.eq(view.Bytes(), []byte{77, 3})
	t.eq(buffer.Bytes(), []byte{1, 77, 3, 250})
	none, err := c.NewArrayBuffer(nil)
	t.ok(err)
	t.eq(len(none.Bytes()), 0)
	t.eq(o.Bytes() == nil, true)
}

func exceptions(t *T) {
	i, c := open(v8.Options{})
	defer i.Close()
	_, err := c.Eval("let a = 1;\n  a.b.c()", "dir/x.js")
	var e *v8.Error
	if !errors.As(err, &e) {
		t.errorf("%v", err)
		return
	}
	t.eq(e.Message, "TypeError: Cannot read properties of undefined (reading 'c')")
	t.eq([]interface{}{e.Script, e.Line, e.Column}, []interface{}{"dir/x.js", 2, 7})
	t.eq(strings.HasSuffix(e.Stack, "at dir/x.js:2:7"), true)
	t.eq(e.Value.IsError(), true)
	_, err = c.Eval("let = ;", "bad.js")
	t.eq(errors.As(err, &e) && strings.HasPrefix(e.Message, "SyntaxError") && e.Line == 1, true)
	_, err = c.Eval("throw null", "")
	t.eq(errors.As(err, &e) && e.Value.Kind() == v8.KindNull && e.Stack == "", true)
	_, err = c.Eval("(function f() { f() })()", "")
	t.eq(errors.As(err, &e) && e.Message == "RangeError: Maximum call stack size exceeded", true)

	// What the exception runs comes back into Go, and does not disturb it.
	set(t, c, "inner", func(call *v8.Call) (v8.Value, error) {
		_, err := call.Context.Eval("throw new Error('from inside, long enough to overwrite the other')", "inner.js")
		return v8.String("prepared"), func() error {
			if err == nil {
				return errors.New("no error")
			}
			return nil
		}()
	})
	_, err = c.Eval("Error.prepareStackTrace = () => inner(); throw new Error('outer')", "outer.js")
	t.eq(errors.As(err, &e) && e.Message == "Error: outer" && e.Script == "outer.js" && e.Stack == "prepared", true)
	_, err = c.Eval("throw {toString() { throw 1 }, get stack() { throw 2 }}", "")
	t.eq(errors.As(err, &e) && e.Value.IsObject(), true)
	t.eq(strings.HasPrefix(e.Value.String(), "<"), true)
}

type myError struct{ code int }

func (e *myError) Error() string { return fmt.Sprint("code ", e.code) }

func functions(t *T) {
	i, c := open(v8.Options{})
	defer i.Close()
	set(t, c, "add", func(call *v8.Call) (v8.Value, error) {
		sum := 0.0
		for _, a := range call.Args {
			sum += a.Float64()
		}
		t.eq(call.Arg(100).Kind(), v8.KindUndefined)
		return v8.Number(sum), nil
	})
	t.eq(t.eval(c, "add() + add(1, 2, 3) + [4, 5].map(x => add(x, 1)).join()").String(), "65,6")
	t.eq(t.eval(c, "add.name").String(), "add")

	set(t, c, "self", func(call *v8.Call) (v8.Value, error) {
		if call.New {
			return v8.Value{}, call.This.Set("made", v8.Bool(true))
		}
		return call.This, nil
	})
	t.eq(t.eval(c, "self() === undefined && self.call(5) == 5 && (o => o.self() === o)({self}) && new self().made").Bool(), true)

	// Errors, there and back.
	set(t, c, "fail", func(call *v8.Call) (v8.Value, error) {
		return v8.Value{}, fmt.Errorf("wrapped: %w", &myError{int(call.Arg(0).Int64())})
	})
	t.eq(t.eval(c, "try { fail(7) } catch (e) { `${e instanceof Error} ${e.message}` }").String(), "true wrapped: code 7")
	_, err := c.Eval("function f() { fail(8) }; f()", "f.js")
	var mine *myError
	t.eq(errors.As(err, &mine) && mine.code == 8, true)
	t.eq(err.Error(), "Error: wrapped: code 8 (f.js:1:16)")
	// Through two levels of each.
	set(t, c, "again", func(call *v8.Call) (v8.Value, error) { return call.Context.Eval("fail(9)", "") })
	_, err = c.Eval("try { again() } catch (e) { throw e }", "")
	t.eq(errors.As(err, &mine) && mine.code == 9, true)
	set(t, c, "throwing", func(call *v8.Call) (v8.Value, error) {
		return v8.Value{}, &v8.Error{Value: call.Context.NewError(v8.TypeError, "not that")}
	})
	t.eq(t.eval(c, "try { throwing() } catch (e) { e.constructor === TypeError && e.message }").String(), "not that")
	set(t, c, "throwArg", func(call *v8.Call) (v8.Value, error) { return v8.Value{}, &v8.Error{Value: call.Arg(0)} })
	t.eq(t.eval(c, "let thrown = {}; try { throwArg(thrown) } catch (e) { e === thrown }").Bool(), true)

	set(t, c, "panics", func(call *v8.Call) (v8.Value, error) {
		var m map[string]int
		m["x"] = 1
		return v8.Value{}, nil
	})
	_, err = c.Eval("panics()", "")
	var p *v8.PanicError
	var r runtime.Error
	t.eq(errors.As(err, &p) && errors.As(err, &r) && strings.Contains(string(p.Stack), "functions"), true)
	t.eq(t.eval(c, "try { panics() } catch (e) { e.message }").String(), "panic: assignment to entry in nil map")

	// JavaScript and Go on top of each other until V8 says stop.
	deepest := 0
	set(t, c, "down", func(call *v8.Call) (v8.Value, error) {
		if n := int(call.Arg(0).Int64()); n > deepest {
			deepest = n
		}
		return call.Arg(1).Call(v8.Undefined(), call.Arg(0))
	})
	t.eq(t.eval(c, "let f1 = n => n < 200 ? down(n + 1, f1) : n; f1(0)").Float64(), 200.0)
	_, err = c.Eval("let f2 = n => down(n + 1, f2); f2(0)", "")
	var e *v8.Error
	t.eq(errors.As(err, &e) && strings.HasPrefix(e.Message, "RangeError"), true)
	t.eq(deepest > 300, true)

	// A Go function can block, move its stack, and wait for other isolates.
	set(t, c, "other", func(call *v8.Call) (v8.Value, error) {
		done := make(chan string)
		go func() {
			i, c := open(v8.Options{})
			defer i.Close()
			done <- t.eval(c, "'from the other'").String()
		}()
		grow(200)
		runtime.GC()
		i, c := open(v8.Options{})
		defer i.Close()
		return v8.String(<-done + t.eval(c, "' and a third'").String()), nil
	})
	t.eq(t.eval(c, "other() + '!'").String(), "from the other and a third!")
}

func grow(n int) int {
	var pad [512]byte
	if n == 0 {
		return int(pad[0])
	}
	pad[n%512] = byte(n)
	return grow(n-1) + int(pad[(n+1)%512])
}

func promises(t *T) {
	i, c := open(v8.Options{})
	defer i.Close()
	state, v := t.eval(c, "(async () => { await null; return 5 })()").Promise()
	t.eq([]interface{}{state, v.Float64()}, []interface{}{v8.Fulfilled, 5.0})
	state, v = t.eval(c, "Promise.reject(new Error('r'))").Promise()
	t.eq([]interface{}{state, v.String()}, []interface{}{v8.Rejected, "Error: r"})
	state, v = v8.Number(3).Promise()
	t.eq([]interface{}{state, v.Float64()}, []interface{}{v8.Fulfilled, 3.0})

	type job struct {
		r *v8.Resolver
		n int64
	}
	jobs := make(chan job, 10)
	pending := 0
	set(t, c, "later", func(call *v8.Call) (v8.Value, error) {
		r, err := call.Context.NewPromise()
		if err != nil {
			return v8.Value{}, err
		}
		pending++
		n := call.Arg(0).Int64()
		go func() { time.Sleep(time.Millisecond); jobs <- job{r, n} }()
		return r.Promise, nil
	})
	set(t, c, "note", func(call *v8.Call) (v8.Value, error) { return call.Context.Eval("({noted: 1})", "") })
	p := t.eval(c, `(async () => { let all = await Promise.all([1, 2, 3].map(later)); note();
		try { await later(-1) } catch (e) { all.push(e.message) }; note(); return all.join() })()`)
	for pending > 0 {
		state, _ = p.Promise()
		t.eq(state, v8.Pending)
		j := <-jobs
		pending--
		if j.n < 0 {
			t.ok(j.r.Reject(c.NewError(v8.PlainError, "negative")))
		} else {
			t.ok(j.r.Resolve(v8.Number(float64(j.n * j.n))))
		}
	}
	state, v = p.Promise()
	t.eq([]interface{}{state, v.String()}, []interface{}{v8.Fulfilled, "1,4,9,negative"})
}

func termination(t *T) {
	i, c := open(v8.Options{})
	defer i.Close()
	i.Terminate() // nothing runs: no effect
	t.eq(t.eval(c, "1").Float64(), 1.0)
	for _, loop := range []string{"while (true) {}", "try { while (true) {} } catch (e) {} finally { while (true) {} }",
		// V8 used to lose the interrupt checks of these two (see README.md).
		"for (;;) new Array(1000).fill(1.5)", "let g = n => { for (let k = 0; k < 3; k++) for (;;) if (n) break }; for (let k = 0; k < 1e5; k++) g(1); g(0)",
		"let f = () => { Promise.resolve().then(f) }; f()", "[1].map(() => { while (true) {} })", "/(a+)+b/.test('a'.repeat(100))", "new Array(3e7).fill(1).sort(() => 1)"} {
		time.AfterFunc(30*time.Millisecond, i.Terminate)
		_, err := c.Eval("{"+loop+"}", "")
		if !errors.Is(err, v8.ErrTerminated) {
			t.errorf("%s: %v", loop, err)
		}
		t.eq(t.eval(c, "6 * 7").Float64(), 42.0)
	}

	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Millisecond)
	stop := i.CancelOn(ctx)
	_, err := c.Eval("while (true) {}", "")
	t.is(err, v8.ErrTerminated)
	t.is(err, context.DeadlineExceeded)
	t.eq(err.Error(), "v8: execution terminated: context deadline exceeded")
	_, err = c.Eval("1", "") // still over
	t.is(err, context.DeadlineExceeded)
	stop()
	stop()
	cancel()
	t.eq(t.eval(c, "2").Float64(), 2.0)

	// Only what the Go function runs ends, not its caller.
	set(t, c, "limited", func(call *v8.Call) (v8.Value, error) {
		ctx, cancel := context.WithTimeout(context.Background(), 20*time.Millisecond)
		defer cancel()
		defer i.CancelOn(ctx)()
		_, err := call.Arg(0).Call(v8.Undefined())
		t.is(err, context.DeadlineExceeded)
		// These work all the same.
		o := call.Context.NewObject()
		call.Context.NewFunction("f", nil)
		call.Context.NewError(v8.RangeError, "r")
		t.eq(o.IsObject(), true)
		return v8.String("limited"), nil
	})
	t.eq(t.eval(c, "limited(() => { while (true) {} }) + limited(() => { while (true) {} })").String(), "limitedlimited")
	// An outer end goes through.
	ctx, cancel = context.WithCancel(context.Background())
	stop = i.CancelOn(ctx)
	set(t, c, "end", func(call *v8.Call) (v8.Value, error) {
		cancel()
		_, err := call.Context.Eval("1", "")
		t.is(err, context.Canceled)
		return v8.Value{}, err
	})
	_, err = c.Eval("try { end() } catch (e) {} while (true) {}", "")
	t.is(err, context.Canceled)
	stop()
	t.eq(t.eval(c, "3").Float64(), 3.0)

	// Terminate at any moment hits what runs, or nothing.
	var done atomic.Bool
	var wg sync.WaitGroup
	wg.Add(1)
	go func() {
		defer wg.Done()
		for !done.Load() {
			i.Terminate()
			time.Sleep(20 * time.Microsecond)
		}
	}()
	good, bad := 0, 0
	for end := time.Now().Add(300 * time.Millisecond); time.Now().Before(end); {
		v, err := c.Eval("{ let s = 0; for (let k = 0; k < 300; k++) s += k; s }", "")
		switch {
		case err == nil && v.Float64() == 44850:
			good++
		case errors.Is(err, v8.ErrTerminated):
			bad++
		default:
			t.errorf("%v %v", v, err)
		}
	}
	done.Store(true)
	wg.Wait()
	fmt.Printf("terminate at random: %d ran, %d ended\n", good, bad)
	t.eq(t.eval(c, "4").Float64(), 4.0)
}

func memory(t *T) {
	i, c := open(v8.Options{HeapLimit: 64 << 20, BufferLimit: 10 << 20})
	defer i.Close()
	for round := 0; round < *rounds; round++ {
		for _, source := range []string{
			"{ let a = []; while (true) a.push({a}) }",
			"{ let m = new Map; for (let k = 0; ; k++) m.set(k, 'v' + k) }",
			"{ let s = []; for (;;) s.push(new Array(1000).fill(1.5)) }",
			"{ let a = []; for (;;) a.push('abcdefgh'.repeat(1e5).split('')) }",
			"new Array(3e7).fill(1.5).length",
			"{ let a = [1.5]; for (;;) a = a.concat(a) }",
			"'x'.repeat(2 ** 24).split('').length",
			"JSON.stringify(new Array(1e7).fill('abcdefghijkl')).length",
			"Promise.resolve().then(() => { let a = []; while (true) a.push({a}) })",
		} {
			start := time.Now()
			_, err := c.Eval(source, "")
			if d := time.Since(start); *verbose || d > 5*time.Second {
				fmt.Printf("  %-70s %6d ms: %v\n", source, d.Milliseconds(), err)
			}
			var e *v8.Error
			// V8 may also notice only when the script is done and all is garbage.
			if err != nil && err != v8.ErrHeapLimit && !errors.As(err, &e) {
				t.errorf("%s: %v", source, err)
			}
			if err == nil {
				i.GC()
				if h := i.HeapStats(); h.Used > 32<<20 {
					t.errorf("%s ended with %+v", source, h)
				}
			}
			if h := i.HeapStats(); h.Limit > 80<<20 || h.Used > h.Limit {
				t.errorf("after %s: %+v", source, h)
			}
			t.eq(t.eval(c, "1 + 1").Float64(), 2.0)
		}
		_, err := c.Eval("new Uint8Array(11e6)", "")
		var e *v8.Error
		t.eq(errors.As(err, &e) && strings.HasPrefix(e.Message, "RangeError"), true)
		_, err = c.NewArrayBuffer(make([]byte, 11<<20))
		t.eq(errors.As(err, &e) && strings.HasPrefix(e.Message, "RangeError"), true)
		// Garbage does not count.
		t.eq(t.eval(c, "let n = 0; for (let k = 0; k < 100; k++) n += new Uint8Array(3e6).length; n").Float64(), 3e8)
		t.eval(c, "n = undefined")
		c.Close()
		c = i.NewContext()
	}
}

// Values, functions and contexts are collected, on both sides.
func garbage(t *T) {
	i, c := open(v8.Options{})
	defer i.Close()
	keep := t.eval(c, "globalThis.kept = {n: 1}; kept")
	var freed atomic.Int32
	for k := 0; k < 100; k++ {
		big := make([]byte, 1<<20)
		runtime.SetFinalizer(&big[0], func(*byte) { freed.Add(1) })
		f := c.NewFunction("f", func(*v8.Call) (v8.Value, error) { return v8.Number(float64(len(big))), nil })
		v, err := f.Call(v8.Undefined())
		t.ok(err)
		t.eq(v.Float64(), float64(1<<20))
		_, err = t.eval(c, "x => { new Uint8Array(1e6).x = x }").Call(v8.Undefined(), f)
		t.ok(err)
	}
	clean := func(done func() bool) bool {
		for k := 0; k < 50; k++ {
			runtime.GC()
			time.Sleep(5 * time.Millisecond)
			i.GC()
			if done() {
				return true
			}
		}
		return false
	}
	if !clean(func() bool { return freed.Load() >= 95 }) {
		t.errorf("%d of 100 Go functions were collected", freed.Load())
	}
	before := i.HeapStats().Used
	for k := 0; k < 50; k++ {
		c := i.NewContext()
		t.eval(c, "globalThis.x = new Array(1e5).fill({})")
		if k%2 == 0 {
			set(t, c, "f", func(*v8.Call) (v8.Value, error) { return v8.Value{}, nil })
		}
		c.Close()
		c.Close()
	}
	if !clean(func() bool { return i.HeapStats().Used < before+4<<20 }) {
		t.errorf("contexts are not collected: %d before, %d after", before, i.HeapStats().Used)
	}
	n, err := keep.Get("n")
	t.ok(err)
	t.eq(n.Float64(), 1.0)
}

func misuse(t *T) {
	i, c := open(v8.Options{})
	j, d := open(v8.Options{})
	o := c.NewObject()
	t.panics("another isolate", func() { d.Global().Set("x", o) })
	t.panics("another isolate", func() { d.NewArray(v8.Number(1), o) })
	t.eq(t.eval(d, "1").Float64(), 1.0)
	set(t, d, "foreign", func(*v8.Call) (v8.Value, error) { return o, nil })
	_, err := d.Eval("foreign()", "")
	t.eq(strings.Contains(err.Error(), "another isolate"), true)
	set(t, d, "foreignThrow", func(*v8.Call) (v8.Value, error) { return v8.Value{}, &v8.Error{Value: o} })
	_, err = d.Eval("foreignThrow()", "")
	t.eq(err != nil, true)

	set(t, c, "busy", func(*v8.Call) (v8.Value, error) {
		done := make(chan bool)
		go func() {
			defer close(done)
			t.panics("two goroutines", func() { c.Eval("1", "") })
		}()
		<-done
		t.panics("Close in a function", i.Close)
		return v8.Number(1), nil
	})
	t.eq(t.eval(c, "busy() + 1").Float64(), 2.0)

	// A function of a closed context, called from another.
	e := i.NewContext()
	set(t, e, "g", func(*v8.Call) (v8.Value, error) { return v8.Number(1), nil })
	g := t.eval(e, "() => g()")
	t.ok(c.Global().Set("g", g))
	t.eq(t.eval(c, "g()").Float64(), 1.0)
	e.Close()
	i.GC()
	_, err = c.Eval("g()", "")
	t.eq(err != nil && strings.Contains(err.Error(), "context is closed"), true)
	t.panics("context is closed", func() { e.Eval("1", "") })

	i.Close()
	i.Close()
	i.Terminate()
	t.panics("isolate is closed", func() { c.Eval("1", "") })
	t.panics("isolate is closed", func() { o.Get("x") })
	c.Close()

	// runtime.Goexit cannot be stopped; the isolate is lost, the rest is not.
	done := make(chan bool)
	go func() {
		defer close(done)
		set(t, d, "exit", func(*v8.Call) (v8.Value, error) { runtime.Goexit(); return v8.Value{}, nil })
		d.Eval("exit()", "")
		t.errorf("runtime.Goexit came back")
	}()
	<-done
	t.panics("runtime.Goexit", func() { d.Eval("1", "") })
	t.panics("runtime.Goexit", j.Close)
	t.panics("SetFlags after", func() { v8.SetFlags("--jitless") })
}

func parallel(t *T) {
	var wg sync.WaitGroup
	pool := make(chan *v8.Context, 8)
	for k := 0; k < cap(pool); k++ {
		_, c := open(v8.Options{HeapLimit: 100 << 20})
		calls := 0
		set(t, c, "count", func(call *v8.Call) (v8.Value, error) {
			calls++
			grow(calls % 50)
			o := call.Context.NewObject()
			return o, o.Set("calls", v8.Number(float64(calls)))
		})
		pool <- c
	}
	for g := 0; g < 100; g++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for r := 0; r < 20; r++ {
				c := <-pool
				t.eq(t.eval(c, "{ let a = count().calls, b = [1, 2, 3].map(count)[2].calls; b - a }").Float64(), 3.0)
				pool <- c
			}
		}()
	}
	wg.Wait()
	total := 0.0
	for k := 0; k < cap(pool); k++ {
		c := <-pool
		total += t.eval(c, "count().calls - 1").Float64()
		c.Isolate().Close()
	}
	t.eq(total, 8000.0)
}

// Both collectors without a pause: Go's runs all the time and moves shrinking
// stacks, V8's after every few objects. What each side can reach only through
// the other must stay, and stay as it was.
func pressure(t *T) {
	defer debug.SetGCPercent(debug.SetGCPercent(5))
	stop := make(chan bool)
	var collector, workers sync.WaitGroup
	collector.Add(1)
	go func() {
		defer collector.Done()
		for {
			select {
			case <-stop:
				return
			default:
				runtime.GC()
			}
		}
	}()
	const kept = 64
	for w := 0; w < 8; w++ {
		workers.Add(1)
		go func(w int) {
			defer workers.Done()
			i, c := open(v8.Options{HeapLimit: 200 << 20})
			defer i.Close()
			type node struct {
				next *node
				n    int
			}
			// A function that only JavaScript has, with Go memory that only it has.
			set(t, c, "make", func(call *v8.Call) (v8.Value, error) {
				k := int(call.Arg(0).Int64())
				var list *node
				for j := 0; j < 20; j++ {
					list = &node{list, k + j}
				}
				text := strings.Repeat(fmt.Sprint(k, " "), 10)
				return call.Context.NewFunction("made", func(call *v8.Call) (v8.Value, error) {
					grow(k % 40)
					sum := 0
					for l := list; l != nil; l = l.next {
						sum += l.n
					}
					o := call.Context.NewObject()
					if err := o.Set("text", v8.String(text)); err != nil {
						return v8.Value{}, err
					}
					return o, o.Set("sum", v8.Number(float64(sum)))
				}), nil
			})
			step := t.eval(c, `{
				const made = [];
				(k) => {
					made[k % 64] = make(k);
					if (k < 64) return {k, bytes: new Uint8Array(100).fill(k), young: []};
					const old = k - 63 + k * 7 % 64, o = made[old % 64]();
					if (o.sum !== 20 * old + 190 || o.text !== (old + ' ').repeat(10)) throw new Error('call of ' + old + ' gives ' + JSON.stringify(o));
					let young = [];
					for (let j = 0; j < 200; j++) young.push({j, s: 'k' + k + j});
					return {k, bytes: new Uint8Array(100).fill(k), young};
				}
			}`)
			var objects [kept]v8.Value // only Go has these
			var buffers [kept]v8.Value
			for k := 0; time.Now().Before(t.end) && !t.failed; k++ {
				if old := objects[k%kept]; k >= kept {
					n, err := old.Get("k")
					t.ok(err)
					b, err := old.Get("bytes")
					t.ok(err)
					t.eq([]interface{}{n.Float64(), b.Bytes()[99]}, []interface{}{float64(k - kept), byte(k - kept)})
					t.eq(buffers[k%kept].Bytes()[999], byte(k-kept))
				}
				var err error
				objects[k%kept], err = step.Call(v8.Undefined(), v8.Number(float64(k)))
				t.ok(err)
				buffers[k%kept], err = c.NewArrayBuffer(bytes.Repeat([]byte{byte(k)}, 1000))
				t.ok(err)
				if k%50 == w {
					i.GC()
				}
				if *verbose && k%1000 == 999 {
					fmt.Printf("  worker %d: %d\n", w, k+1)
				}
			}
		}(w)
	}
	workers.Wait()
	close(stop)
	collector.Wait()
}

func bench() {
	i, c := open(v8.Options{})
	defer i.Close()
	t := &T{name: "bench"}
	set(t, c, "nop", func(*v8.Call) (v8.Value, error) { return v8.Value{}, nil })
	set(t, c, "obj", func(call *v8.Call) (v8.Value, error) { return call.Arg(0), nil })
	add := t.eval(c, "(a, b) => a + b")
	o := c.NewObject()
	const n = 200000
	timed := func(name string, f func()) {
		start := time.Now()
		f()
		fmt.Printf("%-34s %6d ns\n", name, time.Since(start).Nanoseconds()/n)
	}
	loop := func(call string) func() {
		return func() { t.eval(c, fmt.Sprintf("{ let o = {}; for (let k = 0; k < %d; k++) %s }", n, call)) }
	}
	each := func(f func()) func() {
		return func() {
			for k := 0; k < n; k++ {
				f()
			}
		}
	}
	timed("JavaScript calls Go", loop("nop()"))
	timed("  with 2 numbers", loop("nop(1, k)"))
	timed("  with an object, returned", loop("obj(o)"))
	timed("Go calls JavaScript, 2 numbers", each(func() { add.Call(v8.Undefined(), v8.Number(1), v8.Number(2)) }))
	timed("Set", each(func() { o.Set("x", v8.Number(1)) }))
	timed("Get", each(func() { o.Get("x") }))
	timed("NewObject", each(func() { c.NewObject() }))
}

var rounds = flag.Int("rounds", 3, "how often to use up the memory; stacks that always move make it slow")
var long = flag.Duration("long", 5*time.Second, "how long the test pressure runs")
var verbose = flag.Bool("v", false, "print how long the scripts take that need too much memory")

func main() {
	flags := flag.String("flags", "", "switches of V8")
	only := flag.String("only", "", "run only the test with this name")
	profile := flag.String("cpuprofile", "", "write a CPU profile of -bench to this file")
	withBench := flag.Bool("bench", false, "measure calls")
	flag.Parse()
	if *flags != "" {
		v8.SetFlags(strings.Fields(*flags)...)
	}
	fmt.Println("V8", v8.Version())
	if *withBench {
		if *profile != "" {
			f, err := os.Create(*profile)
			if err == nil {
				err = pprof.StartCPUProfile(f)
			}
			if err != nil {
				fmt.Println(err)
				os.Exit(1)
			}
			defer pprof.StopCPUProfile()
		}
		bench()
		return
	}
	failed := false
	for _, x := range []struct {
		name string
		f    func(*T)
	}{{"values", values}, {"objects", objects}, {"exceptions", exceptions}, {"functions", functions}, {"promises", promises},
		{"termination", termination}, {"memory", memory}, {"garbage", garbage}, {"pressure", pressure}, {"parallel", parallel}, {"misuse", misuse}} {
		if *only != "" && *only != x.name {
			continue
		}
		start := time.Now()
		t := &T{name: x.name, end: start.Add(*long)}
		x.f(t)
		failed = failed || t.failed
		fmt.Printf("%-12s %v\n", x.name, time.Since(start).Round(time.Millisecond))
	}
	if failed {
		os.Exit(1)
	}
	fmt.Println("PASS v8 api")
}
