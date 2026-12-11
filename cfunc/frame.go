//go:build (linux && amd64) || (linux && arm64) || (darwin && arm64)

package cfunc

// frame is what the assembly adapter saves on entry and reads back on
// return. Its layout is fixed: adapter_*.s addresses it by offset.
type frame struct {
	ints     [8]uint64 // integer argument registers (amd64: rdi..r9; arm64: x0..x7)
	floats   [8]uint64 // xmm0..7 / d0..7, low 64 bits
	stack    uintptr   // the caller's stack arguments
	index    uint64    // the trampoline's number
	lo, hi   uintptr   // g.stack when the adapter was entered
	retInt   uint64    // rax / x0
	retFloat uint64    // xmm0 / d0
}

// adapter is the code every trampoline jumps to (adapter_*.s). It is not
// called from Go.
func adapter()

// adapterPC is adapter's ABI0 entry, the trampolines' jump target.
func adapterPC() uintptr

// stackBounds returns the current goroutine's g.stack.
func stackBounds() (lo, hi uintptr)
