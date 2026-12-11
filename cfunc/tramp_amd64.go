//go:build linux

package cfunc

import "encoding/binary"

const intRegs = 6

// writeTrampoline: lea 8(%rsp),%rax (the caller's stack arguments); mov
// $n,%r11d; movabs $target,%r10; jmp *%r10. The rest is int3.
func writeTrampoline(b []byte, n uint32, target uintptr) {
	copy(b, []byte{0x48, 0x8d, 0x44, 0x24, 0x08, 0x41, 0xbb})
	binary.LittleEndian.PutUint32(b[7:], n)
	b[11], b[12] = 0x49, 0xba
	binary.LittleEndian.PutUint64(b[13:], uint64(target))
	copy(b[21:], []byte{0x41, 0xff, 0xe2})
	for i := 24; i < len(b); i++ {
		b[i] = 0xcc
	}
}

func flushCode(p, n uintptr) {}
