// Package linuxabi gives the goc-compiled QuickJS host the Linux x86-64
// syscall ABI on any Go target: syscall numbers, flag values, struct
// layouts and -errno results as on linux/amd64 (ports/quickjs/host/goc_sys.h).
//
// On linux/amd64 the C host traps directly and never calls Syscall. On
// other targets (darwin, linux/arm64) the host's goc_sys6 calls Syscall
// through a __go_extern stub; the per-OS files implement each number on the
// host kernel and translate flags, structs and errno values.
//
// The values the JavaScript side sees (os.O_*, os.SIG*, errno, waitpid
// status) are therefore the Linux ones on every host.
package linuxabi

import (
	"syscall"
	"unsafe"
)

// Linux x86-64 errno values, keyed by the host's syscall.Errno.
var hostToLinuxErrno = map[syscall.Errno]int64{
	syscall.EPERM: 1, syscall.ENOENT: 2, syscall.ESRCH: 3, syscall.EINTR: 4,
	syscall.EIO: 5, syscall.ENXIO: 6, syscall.E2BIG: 7, syscall.ENOEXEC: 8,
	syscall.EBADF: 9, syscall.ECHILD: 10, syscall.EAGAIN: 11, syscall.ENOMEM: 12,
	syscall.EACCES: 13, syscall.EFAULT: 14, syscall.ENOTBLK: 15, syscall.EBUSY: 16,
	syscall.EEXIST: 17, syscall.EXDEV: 18, syscall.ENODEV: 19, syscall.ENOTDIR: 20,
	syscall.EISDIR: 21, syscall.EINVAL: 22, syscall.ENFILE: 23, syscall.EMFILE: 24,
	syscall.ENOTTY: 25, syscall.ETXTBSY: 26, syscall.EFBIG: 27, syscall.ENOSPC: 28,
	syscall.ESPIPE: 29, syscall.EROFS: 30, syscall.EMLINK: 31, syscall.EPIPE: 32,
	syscall.EDOM: 33, syscall.ERANGE: 34, syscall.EDEADLK: 35,
	syscall.ENAMETOOLONG: 36, syscall.ENOLCK: 37, syscall.ENOSYS: 38,
	syscall.ENOTEMPTY: 39, syscall.ELOOP: 40, syscall.ENOMSG: 42, syscall.EIDRM: 43,
	syscall.ENOLINK: 67, syscall.EPROTO: 71, syscall.EMULTIHOP: 72,
	syscall.EBADMSG: 74, syscall.EOVERFLOW: 75, syscall.EILSEQ: 84,
	syscall.EUSERS: 87, syscall.ENOTSOCK: 88, syscall.EDESTADDRREQ: 89,
	syscall.EMSGSIZE: 90, syscall.EPROTOTYPE: 91, syscall.ENOPROTOOPT: 92,
	syscall.EPROTONOSUPPORT: 93, syscall.ESOCKTNOSUPPORT: 94,
	syscall.EOPNOTSUPP: 95, syscall.EPFNOSUPPORT: 96, syscall.EAFNOSUPPORT: 97,
	syscall.EADDRINUSE: 98, syscall.EADDRNOTAVAIL: 99, syscall.ENETDOWN: 100,
	syscall.ENETUNREACH: 101, syscall.ENETRESET: 102, syscall.ECONNABORTED: 103,
	syscall.ECONNRESET: 104, syscall.ENOBUFS: 105, syscall.EISCONN: 106,
	syscall.ENOTCONN: 107, syscall.ESHUTDOWN: 108, syscall.ETOOMANYREFS: 109,
	syscall.ETIMEDOUT: 110, syscall.ECONNREFUSED: 111, syscall.EHOSTDOWN: 112,
	syscall.EHOSTUNREACH: 113, syscall.EALREADY: 114, syscall.EINPROGRESS: 115,
	syscall.ESTALE: 116, syscall.EDQUOT: 122, syscall.ECANCELED: 125,
	syscall.EOWNERDEAD: 130, syscall.ENOTRECOVERABLE: 131,
}

var linuxToHostErrno = func() map[int64]syscall.Errno {
	m := make(map[int64]syscall.Errno, len(hostToLinuxErrno))
	for host, linux := range hostToLinuxErrno {
		m[linux] = host
	}
	return m
}()

// Linux EIO stands in for a host errno Linux has no number for.
const linuxEIO = 5

// Errno is the Linux errno of a host error: an Errno is translated, any
// other error is EIO.
func Errno(err error) int64 {
	if e, ok := err.(syscall.Errno); ok {
		if v, ok := hostToLinuxErrno[e]; ok {
			return v
		}
	}
	return linuxEIO
}

// HostErrno is the host errno of a Linux errno, for strerror.
func HostErrno(linux int64) syscall.Errno {
	if e, ok := linuxToHostErrno[linux]; ok {
		return e
	}
	return syscall.Errno(linux)
}

// result is a syscall return value: n, or -errno when err is not nil.
func result(n int64, err error) int64 {
	if err != nil {
		return -Errno(err)
	}
	return n
}

// Linux x86-64 signal numbers, keyed by the host's syscall.Signal.
var hostToLinuxSignal = map[syscall.Signal]int{
	syscall.SIGHUP: 1, syscall.SIGINT: 2, syscall.SIGQUIT: 3, syscall.SIGILL: 4,
	syscall.SIGTRAP: 5, syscall.SIGABRT: 6, syscall.SIGBUS: 7, syscall.SIGFPE: 8,
	syscall.SIGKILL: 9, syscall.SIGUSR1: 10, syscall.SIGSEGV: 11,
	syscall.SIGUSR2: 12, syscall.SIGPIPE: 13, syscall.SIGALRM: 14,
	syscall.SIGTERM: 15, syscall.SIGCHLD: 17, syscall.SIGCONT: 18,
	syscall.SIGSTOP: 19, syscall.SIGTSTP: 20, syscall.SIGTTIN: 21,
	syscall.SIGTTOU: 22, syscall.SIGURG: 23, syscall.SIGXCPU: 24,
	syscall.SIGXFSZ: 25, syscall.SIGVTALRM: 26, syscall.SIGPROF: 27,
	syscall.SIGWINCH: 28, syscall.SIGIO: 29, syscall.SIGSYS: 31,
}

var linuxToHostSignal = func() map[int]syscall.Signal {
	m := make(map[int]syscall.Signal, len(hostToLinuxSignal))
	for host, linux := range hostToLinuxSignal {
		m[linux] = host
	}
	return m
}()

// Signal is the Linux number of a host signal (the host number if Linux
// has none).
func Signal(host syscall.Signal) int {
	if v, ok := hostToLinuxSignal[host]; ok {
		return v
	}
	return int(host)
}

// HostSignal is the host signal of a Linux signal number; ok is false for a
// number the host does not have. 0 (the kill probe) maps to 0.
func HostSignal(linux int) (syscall.Signal, bool) {
	if linux == 0 {
		return 0, true
	}
	s, ok := linuxToHostSignal[linux]
	return s, ok
}

// WaitStatus re-encodes a host wait status with Linux signal numbers. The
// bit layout (exit code << 8, signal in the low 7 bits, 0x7f for a stopped
// child) is the same on Linux and the BSDs.
func WaitStatus(status syscall.WaitStatus) int32 {
	raw := int32(status)
	switch {
	case status.Signaled():
		return raw&^0x7f | int32(Signal(status.Signal()))
	case status.Stopped():
		return raw&^0xff00 | int32(Signal(status.StopSignal()))<<8
	}
	return raw
}

// bytesAt views n bytes of C memory at address p.
func bytesAt(p int64, n int64) []byte {
	if n <= 0 {
		return nil
	}
	return unsafe.Slice((*byte)(unsafe.Pointer(uintptr(p))), int(n))
}

// cString copies the NUL-terminated C string at address p.
func cString(p int64) string {
	if p == 0 {
		return ""
	}
	n := 0
	for *(*byte)(unsafe.Pointer(uintptr(p) + uintptr(n))) != 0 {
		n++
	}
	return string(bytesAt(p, int64(n)))
}

// Linux x86-64 syscall numbers the host uses.
const (
	sysRead          = 0
	sysWrite         = 1
	sysOpen          = 2
	sysClose         = 3
	sysLseek         = 8
	sysMmap          = 9
	sysMunmap        = 11
	sysIoctl         = 16
	sysDup           = 32
	sysDup2          = 33
	sysNanosleep     = 35
	sysGetpid        = 39
	sysKill          = 62
	sysFcntl         = 72
	sysGetcwd        = 79
	sysChdir         = 80
	sysGetdents64    = 217
	sysClockGettime  = 228
	sysOpenat        = 257
	sysMkdirat       = 258
	sysNewfstatat    = 262
	sysUnlinkat      = 263
	sysRenameat      = 264
	sysSymlinkat     = 266
	sysReadlinkat    = 267
	sysUtimensat     = 280
	sysPipe2         = 293
	sysGetrandom     = 318
	linuxAtFdcwd     = -100
	linuxENOSYS      = 38
	linuxEINVAL      = 22
	linuxERANGE      = 34
	linuxENOTTY      = 25
	linuxEBADF       = 9
	linuxTCGETS      = 0x5401
	linuxAtRemovedir = 0x200
	linuxAtNofollow  = 0x100
	linuxAtEmptyPath = 0x1000
)

// Linux open(2) flags.
const (
	linuxOAccmode   = 0o3
	linuxOCreat     = 0o100
	linuxOExcl      = 0o200
	linuxONoctty    = 0o400
	linuxOTrunc     = 0o1000
	linuxOAppend    = 0o2000
	linuxONonblock  = 0o4000
	linuxODsync     = 0o10000
	linuxODirectory = 0o200000
	linuxONofollow  = 0o400000
	linuxOCloexec   = 0o2000000
	linuxOSync      = 0o4010000
	linuxOPath      = 0o10000000
)

// linuxStat is struct stat of linux/amd64 (GocQjsCliStat in cli_os.inc).
type linuxStat struct {
	Dev, Ino, Nlink     uint64
	Mode, UID, GID, Pad uint32
	Rdev                uint64
	Size, Blksize       int64
	Blocks              int64
	Atim, Mtim, Ctim    [2]int64
	Reserved            [3]int64
}

// linuxDirentHeader is the fixed part of struct linux_dirent64.
const linuxDirentHeader = 19
