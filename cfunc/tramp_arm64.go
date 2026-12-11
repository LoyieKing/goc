//go:build linux || darwin

package cfunc

import "encoding/binary"

const intRegs = 8

// writeTrampoline: add x9, sp, #16 (the caller's stack arguments: goc C
// passes them above a 16-byte LR area at 0(SP), see internal/lower
// a64LRArea); movz/movk x10, n; ldr x11, target; br x11; nop; target.
func writeTrampoline(b []byte, n uint32, target uintptr) {
	w := []uint32{
		0x910043e9,                      // add x9, sp, #16
		0xd2800000 | (n&0xffff)<<5 | 10, // movz x10, #lo
		0xf2a00000 | (n>>16)<<5 | 10,    // movk x10, #hi, lsl #16
		0x5800006b,                      // ldr x11, .+12
		0xd61f0160,                      // br x11
		0xd503201f,                      // nop
	}
	for i, x := range w {
		binary.LittleEndian.PutUint32(b[4*i:], x)
	}
	binary.LittleEndian.PutUint64(b[24:], uint64(target))
}

func flushCode(p, n uintptr) { flushICache(p, n) }

func flushICache(p, n uintptr)

// adapter2 is adapter's second half (adapter_arm64.s). Not called from Go.
func adapter2()
