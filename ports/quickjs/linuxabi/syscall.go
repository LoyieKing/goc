package linuxabi

import (
	"crypto/rand"
	"reflect"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"
	"unsafe"
)

// Syscall runs Linux x86-64 syscall nr on the host and returns its Linux
// result: a non-negative value, or -errno. Numbers the host never issues
// return -ENOSYS.
func Syscall(nr, a1, a2, a3, a4, a5, a6 int64) int64 {
	switch nr {
	case sysRead:
		return result(rw(syscall.Read, a1, a2, a3))
	case sysWrite:
		return result(rw(syscall.Write, a1, a2, a3))
	case sysOpen:
		return openat(linuxAtFdcwd, a1, a2, a3)
	case sysOpenat:
		return openat(a1, a2, a3, a4)
	case sysClose:
		dirents.drop(int(a1))
		return result(0, syscall.Close(int(a1)))
	case sysLseek:
		dirents.drop(int(a1))
		off, err := syscall.Seek(int(a1), a2, int(a3))
		return result(off, err)
	case sysMunmap:
		return munmap(a1, a2)
	case sysMmap:
		return mmap(a1, a2, a3, a4, a5, a6)
	case sysIoctl:
		if a2 != linuxTCGETS {
			return -linuxENOTTY
		}
		// isatty is the only caller: report whether a1 is a terminal.
		// The termios at a3 is not filled in.
		return result(0, isTerminal(int(a1)))
	case sysDup:
		fd, err := syscall.Dup(int(a1))
		return result(int64(fd), err)
	case sysDup2:
		return result(a2, dup2(int(a1), int(a2)))
	case sysNanosleep:
		ts := (*[2]int64)(unsafe.Pointer(uintptr(a1)))
		if ts[0] < 0 || ts[1] < 0 || ts[1] >= 1e9 {
			return -linuxEINVAL
		}
		time.Sleep(time.Duration(ts[0])*time.Second + time.Duration(ts[1]))
		return 0
	case sysGetpid:
		return int64(syscall.Getpid())
	case sysKill:
		sig, ok := HostSignal(int(a2))
		if !ok {
			return -linuxEINVAL
		}
		return result(0, syscall.Kill(int(a1), sig))
	case sysFcntl:
		return fcntl(a1, a2, a3)
	case sysGetcwd:
		return getcwd(a1, a2)
	case sysChdir:
		return result(0, syscall.Chdir(cString(a1)))
	case sysGetdents64:
		return dirents.read(int(a1), bytesAt(a2, a3))
	case sysClockGettime:
		return clockGettime(a1, a2)
	case sysMkdirat:
		return result(0, syscall.Mkdir(resolveAt(a1, cString(a2)), uint32(a3)))
	case sysNewfstatat:
		return newfstatat(a1, a2, a3, a4)
	case sysUnlinkat:
		path := resolveAt(a1, cString(a2))
		if a3&linuxAtRemovedir != 0 {
			return result(0, syscall.Rmdir(path))
		}
		return result(0, syscall.Unlink(path))
	case sysRenameat:
		return result(0, syscall.Rename(resolveAt(a1, cString(a2)), resolveAt(a3, cString(a4))))
	case sysSymlinkat:
		return result(0, syscall.Symlink(cString(a1), resolveAt(a2, cString(a3))))
	case sysReadlinkat:
		return readlinkat(a1, a2, a3, a4)
	case sysUtimensat:
		return utimensat(a1, a2, a3, a4)
	case sysPipe2:
		return pipe2(a1, a2)
	case sysGetrandom:
		n, err := rand.Read(bytesAt(a1, a2))
		return result(int64(n), err)
	}
	return -linuxENOSYS
}

func rw(f func(int, []byte) (int, error), fd, p, n int64) (int64, error) {
	got, err := f(int(fd), bytesAt(p, n))
	return int64(got), err
}

// resolveAt is path relative to the directory descriptor dirfd.
func resolveAt(dirfd int64, path string) string {
	if dirfd == linuxAtFdcwd || strings.HasPrefix(path, "/") {
		return path
	}
	dir, err := fdPath(int(dirfd))
	if err != nil {
		// The lookup fails the way the kernel would on a bad dirfd.
		return "\x00"
	}
	return dir + "/" + path
}

func openFlags(linux int64) int {
	host := 0
	switch linux & linuxOAccmode {
	case 0:
		host = syscall.O_RDONLY
	case 1:
		host = syscall.O_WRONLY
	case 2:
		host = syscall.O_RDWR
	}
	for _, f := range []struct {
		linux int64
		host  int
	}{
		{linuxOCreat, syscall.O_CREAT}, {linuxOExcl, syscall.O_EXCL},
		{linuxONoctty, syscall.O_NOCTTY}, {linuxOTrunc, syscall.O_TRUNC},
		{linuxOAppend, syscall.O_APPEND}, {linuxONonblock, syscall.O_NONBLOCK},
		{linuxODirectory, syscall.O_DIRECTORY}, {linuxONofollow, syscall.O_NOFOLLOW},
		{linuxOCloexec, syscall.O_CLOEXEC}, {linuxOPath, hostOPath},
	} {
		if linux&f.linux == f.linux {
			host |= f.host
		}
	}
	switch {
	case linux&linuxOSync == linuxOSync:
		host |= syscall.O_SYNC
	case linux&linuxODsync != 0:
		host |= syscall.O_DSYNC
	}
	return host
}

// linuxOpenFlags is the inverse of openFlags for the F_GETFL status bits.
func linuxOpenFlags(host int) int64 {
	var linux int64
	switch host & syscall.O_ACCMODE {
	case syscall.O_WRONLY:
		linux = 1
	case syscall.O_RDWR:
		linux = 2
	}
	if host&syscall.O_APPEND != 0 {
		linux |= linuxOAppend
	}
	if host&syscall.O_NONBLOCK != 0 {
		linux |= linuxONonblock
	}
	return linux
}

func openat(dirfd, path, flags, mode int64) int64 {
	fd, err := syscall.Open(resolveAt(dirfd, cString(path)), openFlags(flags), uint32(mode))
	return result(int64(fd), err)
}

// munmap releases a whole mapping mmap returned.
func munmap(addr, length int64) int64 {
	var b []byte
	h := (*reflect.SliceHeader)(unsafe.Pointer(&b))
	h.Data, h.Len, h.Cap = uintptr(addr), int(length), int(length)
	if err := syscall.Munmap(b); err != nil {
		return -Errno(err)
	}
	return 0
}

func mmap(addr, length, prot, flags, fd, off int64) int64 {
	const linuxMapPrivateAnon = 0x22
	if addr != 0 || flags != linuxMapPrivateAnon || fd != -1 || off != 0 {
		return -linuxEINVAL
	}
	b, err := syscall.Mmap(-1, 0, int(length), int(prot), syscall.MAP_ANON|syscall.MAP_PRIVATE)
	if err != nil {
		return -Errno(err)
	}
	return int64(uintptr(unsafe.Pointer(&b[0])))
}

const (
	linuxFGetfd = 1
	linuxFSetfd = 2
	linuxFGetfl = 3
	linuxFSetfl = 4
)

func fcntl(fd, cmd, arg int64) int64 {
	switch cmd {
	case linuxFGetfd, linuxFSetfd: // FD_CLOEXEC is 1 on every host
		r, _, e := syscall.Syscall(syscall.SYS_FCNTL, uintptr(fd), uintptr(cmd), uintptr(arg))
		if e != 0 {
			return -Errno(e)
		}
		return int64(r)
	case linuxFGetfl:
		r, _, e := syscall.Syscall(syscall.SYS_FCNTL, uintptr(fd), syscall.F_GETFL, 0)
		if e != 0 {
			return -Errno(e)
		}
		return linuxOpenFlags(int(r))
	case linuxFSetfl:
		_, _, e := syscall.Syscall(syscall.SYS_FCNTL, uintptr(fd), syscall.F_SETFL, uintptr(openFlags(arg&^linuxOAccmode)))
		if e != 0 {
			return -Errno(e)
		}
		return 0
	}
	return -linuxEINVAL
}

func getcwd(buf, size int64) int64 {
	dir, err := syscall.Getwd()
	if err != nil {
		return -Errno(err)
	}
	if int64(len(dir))+1 > size {
		return -linuxERANGE
	}
	out := bytesAt(buf, size)
	copy(out, dir)
	out[len(dir)] = 0
	return int64(len(dir)) + 1
}

//go:linkname runtimeNanotime runtime.nanotime
func runtimeNanotime() int64

func clockGettime(clk, ts int64) int64 {
	const (
		realtime    = 0
		monotonic   = 1
		processCPU  = 2
		monoRaw     = 4
		realCoarse  = 5
		monoCoarse  = 6
		boottime    = 7
		nsPerSecond = int64(time.Second)
	)
	var ns int64
	switch clk {
	case realtime, realCoarse:
		ns = time.Now().UnixNano()
	case monotonic, monoRaw, monoCoarse, boottime:
		ns = runtimeNanotime()
	case processCPU:
		var ru syscall.Rusage
		if err := syscall.Getrusage(syscall.RUSAGE_SELF, &ru); err != nil {
			return -Errno(err)
		}
		ns = ru.Utime.Nano() + ru.Stime.Nano()
	default:
		return -linuxEINVAL
	}
	out := (*[2]int64)(unsafe.Pointer(uintptr(ts)))
	out[0], out[1] = ns/nsPerSecond, ns%nsPerSecond
	return 0
}

func newfstatat(dirfd, path, buf, flags int64) int64 {
	var st syscall.Stat_t
	var err error
	name := cString(path)
	switch {
	case name == "" && flags&linuxAtEmptyPath != 0:
		err = syscall.Fstat(int(dirfd), &st)
	case flags&linuxAtNofollow != 0:
		err = syscall.Lstat(resolveAt(dirfd, name), &st)
	default:
		err = syscall.Stat(resolveAt(dirfd, name), &st)
	}
	if err != nil {
		return -Errno(err)
	}
	*(*linuxStat)(unsafe.Pointer(uintptr(buf))) = toLinuxStat(&st)
	return 0
}

const procSelfFd = "/proc/self/fd/"

func readlinkat(dirfd, path, buf, size int64) int64 {
	name := cString(path)
	var target string
	if strings.HasPrefix(name, procSelfFd) && !procFS {
		// realpath() in qjs:os reads the descriptor's path back.
		fd, err := strconv.Atoi(name[len(procSelfFd):])
		if err != nil {
			return -2 // ENOENT
		}
		if target, err = fdPath(fd); err != nil {
			return -Errno(err)
		}
	} else {
		out := make([]byte, size)
		n, err := syscall.Readlink(resolveAt(dirfd, name), out)
		if err != nil {
			return -Errno(err)
		}
		target = string(out[:n])
	}
	return int64(copy(bytesAt(buf, size), target))
}

func utimensat(dirfd, path, times, flags int64) int64 {
	const (
		linuxUtimeNow  = 1<<30 - 1
		linuxUtimeOmit = 1<<30 - 2
	)
	if flags != 0 {
		return -linuxEINVAL
	}
	name := resolveAt(dirfd, cString(path))
	now := time.Now().UnixNano()
	ts := []syscall.Timespec{syscall.NsecToTimespec(now), syscall.NsecToTimespec(now)}
	if times != 0 {
		in := (*[4]int64)(unsafe.Pointer(uintptr(times)))
		var st syscall.Stat_t
		statted := false
		for i := 0; i < 2; i++ {
			sec, nsec := in[2*i], in[2*i+1]
			switch nsec {
			case linuxUtimeNow:
			case linuxUtimeOmit:
				if !statted {
					if err := syscall.Stat(name, &st); err != nil {
						return -Errno(err)
					}
					statted = true
				}
				old := toLinuxStat(&st)
				t := old.Atim
				if i == 1 {
					t = old.Mtim
				}
				ts[i] = syscall.Timespec{Sec: t[0], Nsec: t[1]}
			default:
				if nsec < 0 || nsec >= 1e9 {
					return -linuxEINVAL
				}
				ts[i] = syscall.NsecToTimespec(sec*1e9 + nsec)
			}
		}
	}
	return result(0, syscall.UtimesNano(name, ts))
}

func pipe2(fds, flags int64) int64 {
	var p [2]int
	syscall.ForkLock.RLock()
	err := syscall.Pipe(p[:])
	if err == nil && flags&linuxOCloexec != 0 {
		syscall.CloseOnExec(p[0])
		syscall.CloseOnExec(p[1])
	}
	syscall.ForkLock.RUnlock()
	if err != nil {
		return -Errno(err)
	}
	if flags&linuxONonblock != 0 {
		for _, fd := range p {
			if err := syscall.SetNonblock(fd, true); err != nil {
				syscall.Close(p[0])
				syscall.Close(p[1])
				return -Errno(err)
			}
		}
	}
	out := (*[2]int32)(unsafe.Pointer(uintptr(fds)))
	out[0], out[1] = int32(p[0]), int32(p[1])
	return 0
}

// dirents re-encodes host directory entries as struct linux_dirent64. The
// whole directory is read on the first getdents64 of a descriptor and
// handed out in buffer-sized pieces; close and lseek drop the state.
var dirents = direntTable{pending: map[int][]byte{}}

type direntTable struct {
	sync.Mutex
	pending map[int][]byte
}

func (t *direntTable) drop(fd int) {
	t.Lock()
	delete(t.pending, fd)
	t.Unlock()
}

func (t *direntTable) read(fd int, out []byte) int64 {
	t.Lock()
	defer t.Unlock()
	rest, ok := t.pending[fd]
	if !ok {
		var err error
		if rest, err = readAllDirents(fd); err != nil {
			return -Errno(err)
		}
	}
	n := 0
	for len(rest) > 0 {
		reclen := int(*(*uint16)(unsafe.Pointer(&rest[16])))
		if n+reclen > len(out) {
			break
		}
		copy(out[n:], rest[:reclen])
		n += reclen
		rest = rest[reclen:]
	}
	if n == 0 && len(rest) > 0 {
		return -linuxEINVAL // the buffer cannot hold one entry
	}
	t.pending[fd] = rest
	return int64(n)
}

func readAllDirents(fd int) ([]byte, error) {
	var linux []byte
	buf := make([]byte, 64<<10)
	for {
		n, err := syscall.ReadDirent(fd, buf)
		if err != nil {
			return nil, err
		}
		if n <= 0 {
			return linux, nil
		}
		for b := buf[:n]; len(b) > 0; {
			d := (*syscall.Dirent)(unsafe.Pointer(&b[0]))
			if d.Reclen == 0 || int(d.Reclen) > len(b) {
				break
			}
			if d.Ino != 0 {
				name := direntName(d)
				reclen := (linuxDirentHeader + len(name) + 1 + 7) &^ 7
				rec := make([]byte, reclen)
				*(*uint64)(unsafe.Pointer(&rec[0])) = uint64(d.Ino)
				*(*int64)(unsafe.Pointer(&rec[8])) = int64(len(linux) + reclen)
				*(*uint16)(unsafe.Pointer(&rec[16])) = uint16(reclen)
				rec[18] = d.Type
				copy(rec[linuxDirentHeader:], name)
				linux = append(linux, rec...)
			}
			b = b[d.Reclen:]
		}
	}
}

func direntName(d *syscall.Dirent) []byte {
	name := (*[len(d.Name)]byte)(unsafe.Pointer(&d.Name[0]))[:]
	for i, c := range name {
		if c == 0 {
			return name[:i]
		}
	}
	return name
}

// Poll is poll(2) on the host: fds points at count struct pollfd (the same
// layout and event bits on every host). It returns the number of ready
// descriptors, 0 when interrupted, or -errno (Linux).
func Poll(fds unsafe.Pointer, count, timeoutMs int32) int32 {
	n, err := poll(fds, count, timeoutMs)
	if err == syscall.EINTR {
		return 0
	}
	if err != nil {
		return int32(-Errno(err))
	}
	return int32(n)
}
