//go:build darwin && arm64

package cfunc

import (
	"os"
	"syscall"
	"unsafe"
)

// executablePage opens the running executable and returns the file offset
// of the page mapped at p. __TEXT starts with the Mach-O header at file
// offset 0 and is mapped contiguously, so the header is the nearest page
// at or below p that starts with the 64-bit Mach-O magic.
func executablePage(p uintptr) (int, int64, bool) {
	page := uintptr(syscall.Getpagesize())
	hdr := p
	for i := 0; ; i++ {
		if *(*uint32)(unsafe.Pointer(hdr)) == 0xfeedfacf {
			break
		}
		if i == 1<<16 || hdr < page {
			return 0, 0, false
		}
		hdr -= page
	}
	exe, err := os.Executable()
	if err != nil {
		return 0, 0, false
	}
	fd, err := syscall.Open(exe, syscall.O_RDONLY|syscall.O_CLOEXEC, 0)
	if err != nil {
		return 0, 0, false
	}
	return fd, int64(p - hdr), true
}

// mmapFixed maps length bytes of fd at off to exactly addr.
func mmapFixed(addr, length uintptr, prot int, fd int, off int64) bool {
	r, _, e := syscall.Syscall6(syscall.SYS_MMAP, addr, length, uintptr(prot),
		uintptr(syscall.MAP_PRIVATE|syscall.MAP_FIXED), uintptr(fd), uintptr(off))
	return e == 0 && r == addr
}
