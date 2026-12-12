//go:build (linux && amd64) || (linux && arm64)

package cfunc

import (
	"bufio"
	"os"
	"strconv"
	"strings"
	"syscall"
)

// executablePage opens the running executable and returns the file offset
// of the page mapped at p, from /proc/self/maps.
func executablePage(p uintptr) (int, int64, bool) {
	f, err := os.Open("/proc/self/maps")
	if err != nil {
		return 0, 0, false
	}
	defer f.Close()
	sc := bufio.NewScanner(f)
	for sc.Scan() {
		// start-end perms offset dev inode path
		fs := strings.Fields(sc.Text())
		if len(fs) < 6 {
			continue
		}
		lo, hi, ok := strings.Cut(fs[0], "-")
		start, err1 := strconv.ParseUint(lo, 16, 64)
		end, err2 := strconv.ParseUint(hi, 16, 64)
		off, err3 := strconv.ParseUint(fs[2], 16, 64)
		if !ok || err1 != nil || err2 != nil || err3 != nil || uint64(p) < start || uint64(p) >= end {
			continue
		}
		fd, err := syscall.Open("/proc/self/exe", syscall.O_RDONLY|syscall.O_CLOEXEC, 0)
		if err != nil {
			return 0, 0, false
		}
		return fd, int64(uint64(p) - start + off), true
	}
	return 0, 0, false
}

// mmapFixed maps length bytes of fd at off to exactly addr.
func mmapFixed(addr, length uintptr, prot int, fd int, off int64) bool {
	r, _, e := syscall.Syscall6(syscall.SYS_MMAP, addr, length, uintptr(prot),
		uintptr(syscall.MAP_PRIVATE|syscall.MAP_FIXED), uintptr(fd), uintptr(off))
	return e == 0 && r == addr
}
