package libc

import (
	"path/filepath"
	"strconv"
	"syscall"
	"unsafe"
)

// spawnOp is one of posix_spawn's file actions (struct op in src/spawn.c).
type spawnOp struct {
	cmd, fd, src, flags, mode int64
	path                      *byte
}

const (
	opClose = 1 + iota // FDOP_* in musl's fdop.h
	opDup2
	opOpen
	opChdir
	opFchdir

	spawnResetIDs = 1
	spawnSetPgrp  = 2
	spawnSetSid   = 128
)

// childFD is what a descriptor of the new process will be.
type childFD struct {
	fd   int  // ours; -1: closed
	keep bool // stays open over exec
}

// goSpawn is posix_spawn. The process is made by syscall.ForkExec, which takes
// the final directory and descriptors: the file actions are carried out on a
// table, and files to open are opened here. The result is an errno.
func goSpawn(pid *int32, path *byte, argv, envp **byte, ops *spawnOp, n int64, flags, pgrp int32) int32 {
	list := unsafe.Slice(ops, n)
	max := int64(2)
	for _, o := range list {
		for _, fd := range []int64{o.fd, o.src} {
			if (o.cmd == opClose || o.cmd == opDup2 || o.cmd == opOpen) && fd > max && fd < 1<<16 {
				max = fd
			}
		}
	}
	table := make([]childFD, max+1)
	for fd := range table {
		f, _, e := syscall.RawSyscall(syscall.SYS_FCNTL, uintptr(fd), syscall.F_GETFD, 0)
		table[fd] = childFD{fd, f&syscall.FD_CLOEXEC == 0}
		if e != 0 {
			table[fd] = childFD{-1, false}
		}
	}
	at := func(fd int64) *childFD {
		if fd < 0 || fd > max {
			return nil
		}
		return &table[fd]
	}
	dir := ""
	from := func(p string) string {
		if dir == "" || filepath.IsAbs(p) {
			return p
		}
		return dir + "/" + p
	}
	for _, o := range list {
		c := at(o.fd)
		switch o.cmd {
		case opClose:
			if c != nil {
				*c = childFD{-1, false}
			}
		case opDup2:
			s := at(o.src)
			if s == nil || s.fd < 0 || c == nil {
				return int32(syscall.EBADF)
			}
			*c = childFD{s.fd, true}
		case opOpen:
			fd, err := syscall.Open(from(goString(o.path)), int(o.flags)|syscall.O_CLOEXEC, uint32(o.mode))
			if err != nil {
				return errnoOf(err)
			}
			defer syscall.Close(fd)
			if c == nil {
				return int32(syscall.EBADF)
			}
			*c = childFD{fd, o.flags&syscall.O_CLOEXEC == 0}
		case opChdir:
			dir = from(goString(o.path))
		case opFchdir:
			fd := int(o.fd)
			if c != nil {
				fd = c.fd
			}
			if fd < 0 {
				return int32(syscall.EBADF)
			}
			dir = "/proc/self/fd/" + strconv.Itoa(fd)
		}
	}
	attr := &syscall.ProcAttr{Dir: dir, Env: goStrings(envp), Sys: &syscall.SysProcAttr{}}
	if attr.Env == nil {
		attr.Env = []string{}
	}
	for _, c := range table {
		fd := ^uintptr(0)
		if c.fd >= 0 && c.keep {
			fd = uintptr(c.fd)
		}
		attr.Files = append(attr.Files, fd)
	}
	attr.Sys.Setsid = flags&spawnSetSid != 0
	if flags&spawnSetPgrp != 0 {
		attr.Sys.Setpgid, attr.Sys.Pgid = true, int(pgrp)
	}
	if flags&spawnResetIDs != 0 {
		attr.Sys.Credential = &syscall.Credential{Uid: uint32(syscall.Getuid()), Gid: uint32(syscall.Getgid()), NoSetGroups: true}
	}
	p, err := syscall.ForkExec(goString(path), goStrings(argv), attr)
	if err != nil {
		return errnoOf(err)
	}
	*pid = int32(p)
	return 0
}

// goAllThreads is a system call made by every thread of the process.
func goAllThreads(n, a, b, c uintptr) uintptr {
	r, _, e := syscall.AllThreadsSyscall(n, a, b, c)
	if e != 0 {
		return -uintptr(e)
	}
	return r
}

func errnoOf(err error) int32 {
	if e, ok := err.(syscall.Errno); ok {
		return int32(e)
	}
	return int32(syscall.EINVAL)
}

func goString(p *byte) string {
	if p == nil {
		return ""
	}
	n := 0
	for *(*byte)(unsafe.Add(unsafe.Pointer(p), n)) != 0 {
		n++
	}
	return string(unsafe.Slice(p, n))
}

func goStrings(p **byte) []string {
	var v []string
	for ; p != nil && *p != nil; p = (**byte)(unsafe.Add(unsafe.Pointer(p), 8)) {
		v = append(v, goString(*p))
	}
	return v
}
