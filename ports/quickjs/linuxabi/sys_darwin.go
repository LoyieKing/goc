package linuxabi

import (
	"syscall"
	"unsafe"
)

// O_PATH has no darwin equivalent; O_EVTONLY likewise opens a file or
// directory without read or write access.
const hostOPath = syscall.O_EVTONLY

// darwin has no /proc: readlinkat of /proc/self/fd/N is answered by fdPath.
const procFS = false

// fdPath is the path of an open descriptor (fcntl F_GETPATH).
func fdPath(fd int) (string, error) {
	var buf [1024]byte // MAXPATHLEN
	_, _, e := syscall.Syscall(syscall.SYS_FCNTL, uintptr(fd), syscall.F_GETPATH, uintptr(unsafe.Pointer(&buf[0])))
	if e != 0 {
		return "", e
	}
	for i, c := range buf {
		if c == 0 {
			return string(buf[:i]), nil
		}
	}
	return string(buf[:]), nil
}

func isTerminal(fd int) error {
	var termios syscall.Termios
	_, _, e := syscall.Syscall(syscall.SYS_IOCTL, uintptr(fd), syscall.TIOCGETA, uintptr(unsafe.Pointer(&termios)))
	if e != 0 {
		return e
	}
	return nil
}

func dup2(from, to int) error { return syscall.Dup2(from, to) }

func toLinuxStat(st *syscall.Stat_t) linuxStat {
	return linuxStat{
		Dev: uint64(uint32(st.Dev)), Ino: st.Ino, Nlink: uint64(st.Nlink),
		Mode: uint32(st.Mode), UID: st.Uid, GID: st.Gid,
		Rdev: uint64(uint32(st.Rdev)), Size: st.Size,
		Blksize: int64(st.Blksize), Blocks: st.Blocks,
		Atim: [2]int64{st.Atimespec.Sec, st.Atimespec.Nsec},
		Mtim: [2]int64{st.Mtimespec.Sec, st.Mtimespec.Nsec},
		Ctim: [2]int64{st.Ctimespec.Sec, st.Ctimespec.Nsec},
	}
}

func poll(fds unsafe.Pointer, count, timeoutMs int32) (int, error) {
	// A negative timeout is sign-extended, so -1 still waits forever.
	n, _, e := syscall.Syscall(syscall.SYS_POLL, uintptr(fds), uintptr(count), uintptr(timeoutMs))
	if e != 0 {
		return 0, e
	}
	return int(n), nil
}
