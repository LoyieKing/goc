//go:build (linux && amd64) || (linux && arm64) || (darwin && arm64)

package cfunc

// frame is what the assembly adapter saves on entry and reads back on
// return. Its layout is fixed: adapter_*.s addresses it by offset. On
// return the adapter loads the C result registers from the front of ints
// and floats (amd64 rax, rdx and xmm0-1; arm64 x0-x1 and v0-v3).
type frame struct {
	ints   [8]uint64 // 0: integer argument registers (amd64: rdi..r9; arm64: x0..x7)
	floats [8]uint64 // 64: xmm0..7 / d0..7, low 64 bits
	stack  uintptr   // 128: the caller's stack arguments
	index  uint64    // 136: the trampoline's number
	lo, hi uintptr   // 144, 152: g.stack when the adapter was entered
	x8     uintptr   // 160: arm64 x8, the caller's result buffer
}

// adapter is the code every trampoline reaches through adapterEntry
// (adapter_*.s). It is not called from Go.
func adapter()

// stackBounds returns the current goroutine's g.stack.
func stackBounds() (lo, hi uintptr)
