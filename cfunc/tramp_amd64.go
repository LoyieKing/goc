//go:build linux

package cfunc

// A block's code is one 4 KiB page; trampTemplate is two pages and a slot
// long, so it holds a whole page of slots wherever it lands.
const (
	blockBytes    = 4 << 10
	templateBytes = 2*blockBytes + slotBytes
)

// The slot (template_amd64.s): lea blockBytes-7(%rip),%r11 (its data
// entry); jmp *8(%r11) (adapterEntry). adapterEntry and the adapter read
// the number from (%r11).

// sretPtr is where the C caller wants a MEMORY result: the buffer address
// it passed in rdi.
//
//go:nosplit
func sretPtr(f *frame) uintptr { return uintptr(f.ints[0]) }

// sretReturn: the callee returns the buffer's address in rax.
//
//go:nosplit
func sretReturn(f *frame, buf uintptr) { f.ints[0] = uint64(buf) }

func flushCode(p, n uintptr) {}
