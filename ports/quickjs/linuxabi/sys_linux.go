package linuxabi

import (
	"strconv"
	"syscall"
	"unsafe"
)

// O_PATH is 010000000 on every Linux architecture.
const hostOPath = 0o10000000

// readlinkat passes /proc/self/fd/N straight to the kernel.
const procFS = true

func fdPath(fd int) (string, error) {
	buf := make([]byte, syscall.PathMax)
	n, err := syscall.Readlink(procSelfFd+strconv.Itoa(fd), buf)
	if err != nil {
		return "", err
	}
	return string(buf[:n]), nil
}

func isTerminal(fd int) error {
	var termios syscall.Termios
	_, _, e := syscall.Syscall(syscall.SYS_IOCTL, uintptr(fd), syscall.TCGETS, uintptr(unsafe.Pointer(&termios)))
	if e != 0 {
		return e
	}
	return nil
}

// dup2 on top of dup3, which linux/arm64 has instead of dup2.
func dup2(from, to int) error {
	if from == to {
		_, _, e := syscall.Syscall(syscall.SYS_FCNTL, uintptr(from), syscall.F_GETFD, 0)
		if e != 0 {
			return e
		}
		return nil
	}
	return syscall.Dup3(from, to, 0)
}

func toLinuxStat(st *syscall.Stat_t) linuxStat {
	return linuxStat{
		Dev: uint64(st.Dev), Ino: st.Ino, Nlink: uint64(st.Nlink),
		Mode: st.Mode, UID: st.Uid, GID: st.Gid, Rdev: uint64(st.Rdev),
		Size: st.Size, Blksize: int64(st.Blksize), Blocks: st.Blocks,
		Atim: [2]int64{int64(st.Atim.Sec), int64(st.Atim.Nsec)},
		Mtim: [2]int64{int64(st.Mtim.Sec), int64(st.Mtim.Nsec)},
		Ctim: [2]int64{int64(st.Ctim.Sec), int64(st.Ctim.Nsec)},
	}
}

func poll(fds unsafe.Pointer, count, timeoutMs int32) (int, error) {
	// ppoll exists on every Linux architecture (poll is missing on arm64).
	var ts *syscall.Timespec
	if timeoutMs >= 0 {
		t := syscall.NsecToTimespec(int64(timeoutMs) * 1e6)
		ts = &t
	}
	n, _, e := syscall.Syscall6(syscall.SYS_PPOLL, uintptr(fds), uintptr(count), uintptr(unsafe.Pointer(ts)), 0, 0, 0)
	if e != 0 {
		return 0, e
	}
	return int(n), nil
}
