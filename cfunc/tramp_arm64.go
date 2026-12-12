//go:build linux || darwin

package cfunc

// A block's code is 64 KiB, a whole number of pages for 4, 16 and 64 KiB
// pages. trampTemplate holds a whole page of slots for 4 and 16 KiB pages;
// with 64 KiB pages blocks fall back to written code.
const (
	blockBytes    = 64 << 10
	templateBytes = 32<<10 + slotBytes
)

// The slot (template_arm64.s): adr x10, . ; add x10, x10, #blockBytes (its
// data entry); ldr x11, [x10, #8]; br x11 (adapterEntry). The adapter
// reads the number from [x10].

// sretPtr is where the C caller wants a large result: the buffer address
// it passed in x8.
//
//go:nosplit
func sretPtr(f *frame) uintptr { return f.x8 }

//go:nosplit
func sretReturn(f *frame, buf uintptr) {}

func flushCode(p, n uintptr) { flushICache(p, n) }

func flushICache(p, n uintptr)

// adapter2 is adapter's second half (adapter_arm64.s). Not called from Go.
func adapter2()
