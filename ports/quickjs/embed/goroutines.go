package main

import (
	"fmt"
	"runtime"
	"unsafe"
)

// One context used by many goroutines, and many runtimes used at the same
// time (docs/language.md §8.3, host/runtime_heap.c).

//go:linkname goc_qjs_install_goroutine_probe main.goc_qjs_install_goroutine_probe
func goc_qjs_install_goroutine_probe(ctx unsafe.Pointer)

var probeFile = []byte("<goroutines>\x00")

// evalInt runs src and returns its int32 result, or an error text.
func evalInt(ctx unsafe.Pointer, src string) (int32, string) {
	b := append([]byte(src), 0)
	r := JS_Eval(ctx, &b[0], uint64(len(src)), &probeFile[0], jsEvalGlobal)
	runtime.KeepAlive(b)
	if r.tag == 6 {
		exc := JS_GetException(ctx)
		text := JS_ToCStringLen2(ctx, nil, exc, false)
		msg := "exception " + cstr(text)
		if text != nil {
			JS_FreeCString(ctx, text)
		}
		JS_FreeValue(ctx, exc)
		return 0, msg
	}
	tag, v := r.tag, int32(r.payload)
	JS_FreeValue(ctx, r)
	if tag != 0 {
		return 0, fmt.Sprintf("result tag %d, not an int", tag)
	}
	return v, ""
}

// want7 is evalInt for scripts that must produce 7.
func want7(ctx unsafe.Pointer, src string) string {
	v, msg := evalInt(ctx, src)
	if msg == "" && v != 7 {
		msg = fmt.Sprintf("got %d, want 7", v)
	}
	return msg
}

func report(name, msg, ok string) {
	if msg != "" {
		fmt.Printf("FAIL %s: %s\n", name, msg)
		failed = true
		return
	}
	fmt.Printf("PASS %s: %s\n", name, ok)
}

// onGoroutine runs f on a new goroutine whose stack is filled to a depth that
// depends on i, so its growth lands at different points of the C code.
func onGoroutine(i int, f func() string) string {
	done := make(chan string)
	go padStack(i%97, i%7, func() { done <- f() })
	return <-done
}

var yields, yieldDepth int
var yieldError string

// gocQjsYield is called by JavaScript (hostYield) in the middle of f. Another
// goroutine then runs code in the same context: it walks the frames of this
// one (Error.stack) and calls back in here, four levels deep.
//
//go:noinline
func gocQjsYield(ctx unsafe.Pointer) {
	yields++
	yieldDepth++
	src := "hits++; (() => { try { null.x } catch (e) { return e.stack.length > 0 ? 7 : 0 } })()"
	if yieldDepth < 4 {
		src = "hits++; f(6) === 6 ? 7 : 0"
	}
	if msg := onGoroutine(yields, func() string { return want7(ctx, src) }); msg != "" && yieldError == "" {
		yieldError = msg
	}
	padStack(200, 3, func() {}) // move this goroutine's stack under its C frames
	yieldDepth--
}

// handoffTest passes one context from goroutine to goroutine.
func handoffTest() {
	const rounds = 400
	rt := JS_NewRuntime()
	ctx := JS_NewContext(rt)
	goc_qjs_install_goroutine_probe(ctx)
	msg := want7(ctx, `var hits = 0, st = {n: 0, a: []};
		function f(n) {
			let l = [n, {k: n}];
			let r = n ? f(n - 1) + 1 : (hostYield(), 0);
			if (l[1].k !== n) throw new Error("local lost");
			return r;
		}
		7`)
	for i := 0; i < rounds && msg == ""; i++ {
		msg = onGoroutine(i, func() string {
			return want7(ctx, `st.n++; st.a.push({i: st.n});
				if (st.n % 5 === 0) st.a.splice(0, 3);
				f(12) === 12 && /(a+)b/.exec("xaab")[1] === "aa" ? 7 : 0`)
		})
		if i%50 == 0 {
			runtime.GC()
		}
	}
	if msg == "" {
		msg = yieldError
	}
	if msg == "" {
		msg = want7(ctx, fmt.Sprintf("st.n === %d && hits === %d ? 7 : 0", rounds, yields))
	}
	JS_FreeContext(ctx)
	JS_FreeRuntime(rt)
	report("qjs-handoff", msg, fmt.Sprintf("one context, %d goroutines", rounds+yields))
}

// parallelTest runs independent runtimes on eight goroutines at once.
func parallelTest() {
	const goroutines, runtimes = 8, 12
	res := make(chan string)
	for g := 0; g < goroutines; g++ {
		go func() {
			msg := ""
			for k := 0; k < runtimes && msg == ""; k++ {
				rt := JS_NewRuntime()
				ctx := JS_NewContext(rt)
				msg = want7(ctx, `let o = {}, s = 0, big = [];
					for (let i = 0; i < 5000; i++) {
						o["k" + i % 500] = [i, "v" + i];
						s += o["k" + i % 500][0];
						if (i % 100 === 0) big.push(new Uint8Array(3000 + i).fill(i));
						if (i % 1000 === 999) big.splice(0, 5);
					}
					let j = JSON.parse(JSON.stringify(o));
					let d = new Date(2026, 5, 1, 12);
					s === 12497500 && j.k7[1] === "v4507" && d.getHours() === 12 &&
						/(\d+)-(\d+)/.exec("x12-34")[2] === "34" &&
						big.every(b => b[0] === b[b.length - 1]) ? 7 : 0`)
				JS_FreeContext(ctx)
				JS_FreeRuntime(rt)
			}
			res <- msg
		}()
	}
	msg := ""
	for g := 0; g < goroutines; g++ {
		if m := <-res; m != "" {
			msg = m
		}
	}
	report("qjs-parallel", msg, fmt.Sprintf("%d goroutines, %d runtimes each", goroutines, runtimes))
}

// atomicsTest parks one runtime in Atomics.wait and wakes it from another;
// both sides of the wait list are C locals of different goroutines.
func atomicsTest() {
	eval := func(src string) string {
		rt := JS_NewRuntime()
		ctx := JS_NewContext(rt)
		goc_qjs_install_goroutine_probe(ctx)
		msg := want7(ctx, "const w = new Int32Array(shared); "+src)
		JS_FreeContext(ctx)
		JS_FreeRuntime(rt)
		return msg
	}
	msg := eval(`Atomics.wait(w, 0, 0, 20) === "timed-out" && Atomics.wait(w, 0, 1) === "not-equal" ? 7 : 0`)
	const rounds = 50
	waiter := make(chan string)
	go func() {
		waiter <- eval(fmt.Sprintf(`let ok = 7;
			for (let i = 0; i < %d; i++)
				if (Atomics.wait(w, 1, 0, 30000) !== "ok") { ok = 0; break; }
			ok`, rounds))
	}()
	if m := eval(fmt.Sprintf(`for (let n = 0; n < %d;) n += Atomics.notify(w, 1, 1); 7`, rounds)); msg == "" {
		msg = m
	}
	if m := <-waiter; msg == "" {
		msg = m
	}
	report("qjs-atomics-wait", msg, fmt.Sprintf("%d wakes across runtimes", rounds))
}
