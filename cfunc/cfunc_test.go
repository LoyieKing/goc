//go:build (linux && amd64) || (linux && arm64) || (darwin && arm64)

package cfunc

import (
	"strings"
	"testing"
	"unsafe"

	"github.com/LoyieKing/goc/cfunc/internal/ccall"
)

func call2(f Func, a, b int64) int64 { return int64(ccall.Call2(uintptr(f), uint64(a), uint64(b))) }

// grow makes the callee move the stack.
//
//go:noinline
func grow(n int) int {
	var b [512]byte
	b[n&511] = byte(n)
	if n == 0 {
		return 0
	}
	return grow(n-1) + int(b[n&511]&0)
}

func TestStaticTrampolines(t *testing.T) {
	if !StaticTrampolines() {
		t.Fatal("trampolines are not mapped from the executable")
	}
	k := int64(3)
	f := New(func(a, b int64) int64 { grow(32); return a*k + b })
	defer f.Free()
	if got := call2(f, 5, 7); got != 22 {
		t.Fatalf("got %d", got)
	}
}

// The fallback, written code, as when the executable cannot be mapped.
func TestWrittenTrampolines(t *testing.T) {
	mu.Lock()
	saved := static
	static = false
	b := newBlock()
	static = saved
	mu.Unlock()
	for i := uintptr(0); i < blockBytes; i += slotBytes {
		if *(*[slotBytes]byte)(unsafe.Pointer(b + i)) != slotCode {
			t.Fatalf("slot at %#x is not the slot code", i)
		}
	}
	// Point one written slot at a live Func's number and call it.
	f := New(func(a, b int64) int64 { return a - b })
	defer f.Free()
	mu.RLock()
	n := byPC[f]
	mu.RUnlock()
	e := (*[2]uintptr)(unsafe.Pointer(b + blockBytes))
	e[0], e[1] = uintptr(n), adapterEntryPC()
	if got := call2(Func(b), 50, 8); got != 42 {
		t.Fatalf("got %d", got)
	}
}

func TestManyBlocks(t *testing.T) {
	fs := make([]Func, 3*perBlock()+1)
	for i := range fs {
		i := int64(i)
		fs[i] = New(func(a, b int64) int64 { return a + b + i })
	}
	for i, f := range fs {
		if got := call2(f, 1, 2); got != 3+int64(i) {
			t.Fatalf("Func %d: got %d", i, got)
		}
	}
	for _, f := range fs {
		f.Free()
	}
}

func TestPlanErrors(t *testing.T) {
	for _, c := range []struct {
		fn   any
		want string
	}{
		{func(a ...int) {}, "is variadic"},
		{func(a [4]int) {}, "is an array"},
		{func(a struct{}) {}, "size zero"},
		{func(va VaList, a int) {}, "must be the last parameter"},
		{func() VaList { return VaList{} }, "is a parameter"},
		{func(m map[int]int) {}, "no C counterpart"},
		{func(c chan int) {}, "no C counterpart"},
		{func(a [8192]int64) {}, "is an array"},
		{func(a struct{ v [8192]int64 }) {}, "bytes of Go stack arguments"},
		{42, "is not a non-nil func"},
	} {
		func() {
			defer func() {
				r, _ := recover().(string)
				if !strings.Contains(r, c.want) {
					t.Errorf("New(%T): panic %q, want %q", c.fn, r, c.want)
				}
			}()
			New(c.fn)
		}()
	}
}

func TestFreedCall(t *testing.T) {
	f := New(func(a, b int64) int64 { return 0 })
	f.Free()
	defer func() {
		if r, _ := recover().(string); !strings.Contains(r, "after its Func was freed") {
			t.Fatalf("panic %q", r)
		}
	}()
	call2(f, 1, 2)
}

func BenchmarkCall(b *testing.B) {
	f := New(func(a, c int64) int64 { return a + c })
	defer f.Free()
	for i := 0; i < b.N; i++ {
		call2(f, int64(i), 1)
	}
}
