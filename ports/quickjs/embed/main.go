// End-to-end smoke: quickjs-ng (colored, compiled by goc) executing on a
// goroutine stack, called from Go through goc ABIInternal entry thunks.
//
// The QJS bodies live in the packed goobj (build/qjs/qjs.o): TEXT symbols are
// Go-ABI thunks (main.JS_*) + SysV bodies (main.JS_*.impl). stubs_amd64.s only
// satisfies Go's "bodyless func needs assembly in the package" rule.
package main

import (
	"fmt"
	"math"
	"os"
	"runtime"
	"strconv"
	"time"
	"unsafe"

	"goc.local/quickjs/linuxabi"
)

// cgo import forces external linking so the packed quickjs-ng object resolves
// its libc symbols (malloc/memcpy/printf/...). QJS keeps using its own C heap.

/*
#include <stdlib.h>
#include <math.h>
#cgo LDFLAGS: -lm
*/
import "C"

// quickjs-ng entry points (Go-ABI thunk over the clang-compiled body):
//
//	const char *JS_GetVersion(void)
//	JSRuntime *JS_NewRuntime(void)
//	void JS_FreeRuntime(JSRuntime *rt)
//
//go:linkname JS_GetVersion main.JS_GetVersion
//go:linkname JS_NewRuntime main.JS_NewRuntime
//go:linkname JS_FreeRuntime main.JS_FreeRuntime
//go:linkname JS_NewContext main.JS_NewContext
//go:linkname JS_FreeContext main.JS_FreeContext
//go:linkname JS_Eval main.JS_Eval
//go:linkname JS_EvalFunction main.JS_EvalFunction
//go:linkname JS_GetException main.JS_GetException
//go:linkname JS_ToCStringLen2 main.JS_ToCStringLen2
//go:linkname JS_FreeCString main.JS_FreeCString
//go:linkname JS_FreeValue main.JS_FreeValue
//go:linkname goc_qjs_install_promise_hook main.goc_qjs_install_promise_hook
//go:linkname goc_qjs_promise_parent_hooks main.goc_qjs_promise_parent_hooks
//go:linkname goc_qjs_link_copy_probe main.goc_qjs_link_copy_probe
//go:linkname goc_qjs_frame_chain_probe main.goc_qjs_frame_chain_probe
func JS_GetVersion() *byte
func JS_NewRuntime() unsafe.Pointer
func JS_FreeRuntime(rt unsafe.Pointer)
func JS_NewContext(rt unsafe.Pointer) unsafe.Pointer
func JS_FreeContext(ctx unsafe.Pointer)
func JS_Eval(ctx unsafe.Pointer, input *byte, inputLen uint64, filename *byte, flags int32) jsValue
func JS_EvalFunction(ctx unsafe.Pointer, code jsValue) jsValue
func JS_GetException(ctx unsafe.Pointer) jsValue
func JS_ToCStringLen2(ctx unsafe.Pointer, length *uint64, val jsValue, cesu8 bool) *byte
func JS_FreeCString(ctx unsafe.Pointer, str *byte)
func JS_FreeValue(ctx unsafe.Pointer, val jsValue)
func goc_qjs_install_promise_hook(rt unsafe.Pointer)
func goc_qjs_promise_parent_hooks() int32
func goc_qjs_link_copy_probe() int32
func goc_qjs_frame_chain_probe(heapFrame int32) int32

// JS_NAN_BOXING=0 returns the pointer/scalar word and tag in a 16-byte value.
// The goc ABIInternal thunk maps SysV RAX:RDX to Go's AX:BX struct result.
type jsValue struct {
	payload uint64
	tag     int64
}

const (
	jsEvalGlobal  = 0
	jsCompileOnly = 1 << 5
)

func cstr(p *byte) string {
	if p == nil {
		return "<nil>"
	}
	b := make([]byte, 0, 32)
	for q := p; *q != 0 && len(b) < 64; q = (*byte)(unsafe.Add(unsafe.Pointer(q), 1)) {
		b = append(b, *q)
	}
	return string(b)
}

var failed bool

//go:noinline
func gocGoMathPow(x, y float64) float64 { return float64(C.pow(C.double(x), C.double(y))) }

//go:noinline
func gocGoMathSqrt(x float64) float64 { return float64(C.sqrt(C.double(x))) }

//go:noinline
func gocGoMathTrunc(x float64) float64 { return float64(C.trunc(C.double(x))) }

//go:noinline
func gocGoMathFloor(x float64) float64 { return float64(C.floor(C.double(x))) }

//go:noinline
func gocGoMathCeil(x float64) float64 { return float64(C.ceil(C.double(x))) }

//go:noinline
func gocGoMathHypot(x, y float64) float64 { return float64(C.hypot(C.double(x), C.double(y))) }

//go:noinline
func gocGoMathMod(x, y float64) float64 { return float64(C.fmod(C.double(x), C.double(y))) }

//go:noinline
func gocGoMathRound(x float64) float64 { return float64(C.round(C.double(x))) }

//go:noinline
func gocGoMathAcos(x float64) float64 { return float64(C.acos(C.double(x))) }

//go:noinline
func gocGoMathAcosh(x float64) float64 { return float64(C.acosh(C.double(x))) }

//go:noinline
func gocGoMathAsin(x float64) float64 { return float64(C.asin(C.double(x))) }

//go:noinline
func gocGoMathAsinh(x float64) float64 { return float64(C.asinh(C.double(x))) }

//go:noinline
func gocGoMathAtan(x float64) float64 { return float64(C.atan(C.double(x))) }

//go:noinline
func gocGoMathAtan2(y, x float64) float64 { return float64(C.atan2(C.double(y), C.double(x))) }

//go:noinline
func gocGoMathAtanh(x float64) float64 { return float64(C.atanh(C.double(x))) }

//go:noinline
func gocGoMathCbrt(x float64) float64 { return float64(C.cbrt(C.double(x))) }

//go:noinline
func gocGoMathCos(x float64) float64 { return float64(C.cos(C.double(x))) }

//go:noinline
func gocGoMathCosh(x float64) float64 { return float64(C.cosh(C.double(x))) }

//go:noinline
func gocGoMathExp(x float64) float64 { return float64(C.exp(C.double(x))) }

//go:noinline
func gocGoMathExpm1(x float64) float64 { return float64(C.expm1(C.double(x))) }

//go:noinline
func gocGoMathLog(x float64) float64 { return float64(C.log(C.double(x))) }

//go:noinline
func gocGoMathLog10(x float64) float64 { return float64(C.log10(C.double(x))) }

//go:noinline
func gocGoMathLog1p(x float64) float64 { return float64(C.log1p(C.double(x))) }

//go:noinline
func gocGoMathLog2(x float64) float64 { return float64(C.log2(C.double(x))) }

//go:noinline
func gocGoMathSin(x float64) float64 { return float64(C.sin(C.double(x))) }

//go:noinline
func gocGoMathSinh(x float64) float64 { return float64(C.sinh(C.double(x))) }

//go:noinline
func gocGoMathTan(x float64) float64 { return float64(C.tan(C.double(x))) }

//go:noinline
func gocGoMathTanh(x float64) float64 { return float64(C.tanh(C.double(x))) }

//go:noinline
func gocGoMathRoundToEven(x float64) int64 { return int64(math.RoundToEven(x)) }

//go:noinline
func gocGoMathFrexp(x float64) (float64, float64) {
	var exponent C.int
	fraction := C.frexp(C.double(x), &exponent)
	return float64(fraction), float64(exponent)
}

//go:noinline
func gocGoMathLdexp(x float64, exponent int32) float64 {
	return float64(C.ldexp(C.double(x), C.int(exponent)))
}

//go:noinline
func gocGoMathModf(x float64) (float64, float64) {
	var integer C.double
	fraction := C.modf(C.double(x), &integer)
	return float64(integer), float64(fraction)
}

//go:noinline
func gocGoParseFloat(p *byte, length uint64) float64 {
	value, _ := strconv.ParseFloat(bytesString(p, int(length)), 64)
	return value
}

type gocTM struct {
	Sec, Min, Hour, Mday, Mon, Year, Wday, Yday, Isdst int32
	_                                                  int32
	GmtOff                                             int64
	Zone                                               *byte
}

//go:linkname gocRuntimeNanotime runtime.nanotime
func gocRuntimeNanotime() int64

// gocGoClockGettime backs goc_clock_gettime for CLOCK_REALTIME (0) and
// CLOCK_MONOTONIC (1). C calls via __go_extern stub (SysV callee-saved
// preserved, pcsp for morestack). time.Now may grow the stack; that is OK.
func gocGoClockGettime(clk int64) (int64, int64) {
	if clk == 1 {
		n := gocRuntimeNanotime()
		return n / 1e9, n % 1e9
	}
	now := time.Now()
	return now.Unix(), int64(now.Nanosecond())
}

// gocGoLinuxSyscall backs goc_sys6 (host/goc_sys.h) on every target but
// linux/amd64: the host's Linux x86-64 syscalls, run by linuxabi.
//
//go:noinline
func gocGoLinuxSyscall(nr, a1, a2, a3, a4, a5, a6 int64) int64 {
	return linuxabi.Syscall(nr, a1, a2, a3, a4, a5, a6)
}

// gocGoFutexWait and gocGoFutexWake park and wake goroutines for the C
// host's mutex, cond and once (host/libc_shim_sync.inc).
//
//go:noinline
func gocGoFutexWait(addr *uint32, val uint32, ns int64) int32 {
	return linuxabi.FutexWait(addr, val, ns)
}

//go:noinline
func gocGoFutexWake(addr *uint32, n int32) { linuxabi.FutexWake(addr, n) }

//go:noinline
func gocGoLocaltime(seconds int64, out *gocTM, zone *byte) {
	t := time.Unix(seconds, 0).Local()
	name, offset := t.Zone()
	out.Sec, out.Min, out.Hour = int32(t.Second()), int32(t.Minute()), int32(t.Hour())
	out.Mday, out.Mon, out.Year = int32(t.Day()), int32(t.Month()-1), int32(t.Year()-1900)
	out.Wday, out.Yday = int32(t.Weekday()), int32(t.YearDay()-1)
	if t.IsDST() {
		out.Isdst = 1
	} else {
		out.Isdst = 0
	}
	out.GmtOff, out.Zone = int64(offset), zone
	for i := 0; i < 63; i++ {
		if i < len(name) {
			*(*byte)(unsafe.Add(unsafe.Pointer(zone), i)) = name[i]
		} else {
			*(*byte)(unsafe.Add(unsafe.Pointer(zone), i)) = 0
			break
		}
	}
	*(*byte)(unsafe.Add(unsafe.Pointer(zone), 63)) = 0
}

func checkEval(ctx unsafe.Pointer, label string, result jsValue) {
	if result.tag == 0 && int32(result.payload) == 7 {
		fmt.Printf("PASS %s: 7\n", label)
		JS_FreeValue(ctx, result)
		return
	}
	fmt.Printf("FAIL %s: lo=%#x tag=%#x\n", label, result.payload, result.tag)
	if result.tag == 6 {
		exc := JS_GetException(ctx)
		text := JS_ToCStringLen2(ctx, nil, exc, false)
		fmt.Printf("%s exception: %s\n", label, cstr(text))
		if text != nil {
			JS_FreeCString(ctx, text)
		}
		JS_FreeValue(ctx, exc)
	} else {
		JS_FreeValue(ctx, result)
	}
	failed = true
}

// padStack burns about big*~112 + small*~32 bytes of goroutine stack before
// calling f, so a fresh goroutine (8 KiB initial stack) reaches morestack at
// a different point inside QuickJS for every (big, small) pair.
//
//go:noinline
func padStack(big, small int, f func()) {
	var buf [64]byte
	buf[big&63] = byte(big)
	if big > 0 {
		padStack(big-1, small, f)
	} else if small > 0 {
		padSmall(small-1, f)
	} else {
		f()
	}
	runtime.KeepAlive(&buf)
}

//go:noinline
func padSmall(n int, f func()) {
	var b [1]byte
	b[0] = byte(n)
	if n > 0 {
		padSmall(n-1, f)
	} else {
		f()
	}
	runtime.KeepAlive(&b)
}

// growthSweepSource touches the parser (arrow functions, nested blocks, loop
// labels), the interpreter (closures, exceptions, generators), libregexp and
// JSON while the goroutine stack is still small, so the copy lands in a
// different C frame on each iteration. It evaluates to 7 only if every
// sub-result is right.
const growthSweepSource = `
var r = [1, 2, 3].map(x => x * 2).reduce((a, b) => a + b, 0);
function f(a) { try { throw new Error("e" + a); } catch (e) { return e.message.length; } }
var s = JSON.stringify({a: [1, {b: 2}]});
var m = /(\d+)-(\d+)/.exec("10-20");
var t = 0; outer: for (let i = 0; i < 4; i++) { for (let j = 0; j < 4; j++) { if (j == 2) continue outer; t += i + j; } }
function* g() { yield 1; yield 2; }
var gs = 0; for (const v of g()) gs += v;
var o = {k: 1, get kk() { return this.k + 1; }};
Promise.resolve(1).then(x => x + 6);
(r === 12 && f(5) === 2 && s.length === 17 && m[2] === "20" && t === 16 && gs === 3 && o.kk === 2) ? 7 : 0
`

// runGrowthSweep evaluates growthSweepSource on n fresh goroutines with
// different stack pre-fills, each with its own runtime and context. It is the
// stack-copy stress for frame addresses that live in registers or spill slots
// across calls: any stale address shows up as a wrong result or a crash.
func runGrowthSweep(n int) {
	text := growthSweepSource
	if f := os.Getenv("QJS_GROWTH_FILE"); f != "" {
		// Debug/stress: any script without host bindings; the sweep
		// appends ";7" so a clean run still evaluates to 7.
		b, err := os.ReadFile(f)
		if err != nil {
			fmt.Printf("FAIL qjs-growth-sweep: %v\n", err)
			failed = true
			return
		}
		text = string(b) + "\n;7\n"
	}
	src := append([]byte(text), 0)
	filename := []byte("<qjs-growth>\x00")
	bad := 0
	type result struct {
		ok  bool
		msg string
	}
	done := make(chan result)
	pregrow := os.Getenv("QJS_GROWTH_PREGROW") == "1"
	for i := 0; i < n; i++ {
		big, small := i/4, i%4*3
		go padStack(big, small, func() {
			if pregrow {
				padStack(4096, 0, func() {}) // grow first: no copy while C runs
			}
			rt := JS_NewRuntime()
			ctx := JS_NewContext(rt)
			res := JS_Eval(ctx, &src[0], uint64(len(src)-1), &filename[0], jsEvalGlobal)
			r := result{ok: res.tag == 0 && int32(res.payload) == 7}
			if !r.ok {
				r.msg = fmt.Sprintf("lo=%#x tag=%#x", res.payload, res.tag)
				if res.tag == 6 {
					exc := JS_GetException(ctx)
					text := JS_ToCStringLen2(ctx, nil, exc, false)
					r.msg += " " + cstr(text)
					if text != nil {
						JS_FreeCString(ctx, text)
					}
					JS_FreeValue(ctx, exc)
				}
			}
			JS_FreeValue(ctx, res)
			JS_FreeContext(ctx)
			JS_FreeRuntime(rt)
			done <- r
		})
		if r := <-done; !r.ok {
			if bad < 5 {
				fmt.Printf("FAIL qjs-growth-sweep[%d]: %s\n", i, r.msg)
			}
			bad++
		}
	}
	runtime.KeepAlive(src)
	runtime.KeepAlive(filename)
	if bad != 0 {
		fmt.Printf("FAIL qjs-growth-sweep: %d/%d iterations wrong\n", bad, n)
		failed = true
	} else {
		fmt.Printf("PASS qjs-growth-sweep: %d stack pre-fills\n", n)
	}
}

func main() {
	fmt.Println("MARK start")
	if v := cstr(JS_GetVersion()); v == "" {
		fmt.Println("FAIL qjs-version: empty")
		failed = true
	} else {
		fmt.Printf("PASS qjs-version: %s\n", v)
	}

	rt := JS_NewRuntime()
	if rt == nil {
		fmt.Println("FAIL qjs-newruntime: nil")
		failed = true
	} else {
		fmt.Printf("PASS qjs-newruntime: %p\n", rt)
		moved := make(chan int32)
		go func() { moved <- goc_qjs_link_copy_probe() }()
		if got := <-moved; got != 3 {
			fmt.Printf("FAIL qjs-link-copy-after-growth: %d\n", got)
			failed = true
		} else {
			fmt.Println("PASS qjs-link-copy-after-growth: 3")
		}
		for _, heap := range []int32{0, 1} {
			go func(useHeap int32) { moved <- goc_qjs_frame_chain_probe(useHeap) }(heap)
			if got := <-moved; got != 3 {
				fmt.Printf("FAIL qjs-frame-chain-after-growth (heap=%d): %d\n", heap, got)
				failed = true
			} else {
				fmt.Printf("PASS qjs-frame-chain-after-growth (heap=%d): 3\n", heap)
			}
		}
		handoffTest()
		parallelTest()
		atomicsTest()
		if n, err := strconv.Atoi(os.Getenv("QJS_GROWTH_SWEEP")); err == nil && n > 0 {
			runGrowthSweep(n)
		}
		if os.Getenv("QJS_EVAL") == "1" {
			ctx := JS_NewContext(rt)
			if ctx == nil {
				fmt.Println("FAIL qjs-newcontext: nil")
				failed = true
			} else {
				fmt.Printf("qjs-context probe: %p\n", ctx)
				source := "1+2*3"
				script := append([]byte(source), 0) // QuickJS reads input[input_len]
				filename := []byte("<qjs-smoke>\x00")
				result := JS_Eval(ctx, &script[0], uint64(len(source)), &filename[0], jsEvalGlobal)
				runtime.KeepAlive(script)
				runtime.KeepAlive(filename)
				checkEval(ctx, "qjs-eval", result)
				if os.Getenv("QJS_PROMISE") == "1" {
					goc_qjs_install_promise_hook(rt)
					promiseSource := "Promise.resolve(1).then(x => x + 6); 1+2*3"
					promiseScript := append([]byte(promiseSource), 0)
					compiled := JS_Eval(ctx, &promiseScript[0], uint64(len(promiseSource)),
						&filename[0], jsEvalGlobal|jsCompileOnly)
					runtime.KeepAlive(promiseScript)
					if compiled.tag == 6 {
						checkEval(ctx, "qjs-promise-eval", compiled)
					} else {
						checkEval(ctx, "qjs-promise-eval", JS_EvalFunction(ctx, compiled))
					}
					if n := goc_qjs_promise_parent_hooks(); n == 0 {
						fmt.Println("FAIL qjs-promise-hook: no parent promise")
						failed = true
					} else {
						fmt.Printf("PASS qjs-promise-hook: %d parent promises\n", n)
					}
				}
				JS_FreeContext(ctx)
			}
		}
		JS_FreeRuntime(rt)
		fmt.Println("PASS qjs-freeruntime")
	}

	if failed {
		os.Exit(1)
	}
	fmt.Println("PASS qjs-embed (quickjs-ng on goroutine stack via goc)")
}

// bytesString views n bytes at p as a string without copying, as
// unsafe.String does (go1.20+; these programs build with go1.18).
func bytesString(p *byte, n int) string {
	return *(*string)(unsafe.Pointer(&struct {
		p *byte
		n int
	}{p, n}))
}
