//go:build (linux && amd64) || (linux && arm64) || (darwin && arm64)

package cfunc

import (
	"sync"
	"syscall"
	"unsafe"
)

// Trampolines come in blocks: blockBytes of code (slots of slotBytes, all
// the same instructions) followed by blockBytes of data (one 16-byte entry
// per slot: its number and the adapter's address). A slot finds its entry
// at its own address plus blockBytes, so the code never changes and holds
// no addresses.
//
// The code pages are mapped from the executable itself: trampTemplate
// (template_*.s) is a run of slots longer than two pages, so one page of
// it holds exactly the slot instructions, and every code page of every
// block maps that file page. No memory is ever written and then made
// executable, which also works where the system forbids that (SELinux
// deny_execmem, hardened runtimes). If the executable cannot be mapped,
// blocks fall back to anonymous pages written and then made read-only
// executable.
const slotBytes = 16

var (
	blocks     []uintptr // code address of each block
	initOnce   sync.Once
	static     bool     // code pages come from the executable
	staticFile int      // its descriptor
	staticOff  int64    // the file offset of a page of slots
	slotCode   [16]byte // one slot, for the fallback
)

func perBlock() int { return blockBytes / slotBytes }

// slotAddr is the address of trampoline n; its blocks must exist.
func slotAddr(n uint32) uintptr {
	return blocks[int(n)/perBlock()] + uintptr(int(n)%perBlock())*slotBytes
}

// ensureSlot makes the block of trampoline n and writes n's data entry.
func ensureSlot(n uint32) {
	initOnce.Do(initStatic)
	for len(blocks)*perBlock() <= int(n) {
		blocks = append(blocks, newBlock())
	}
	e := (*[2]uintptr)(unsafe.Pointer(slotAddr(n) + blockBytes))
	e[0], e[1] = uintptr(n), adapterEntryPC()
}

// initStatic finds a page of trampTemplate in the executable file.
func initStatic() {
	copy(slotCode[:], unsafe.Slice((*byte)(unsafe.Pointer(templatePC())), slotBytes))
	page := uintptr(syscall.Getpagesize())
	if blockBytes%page != 0 {
		return
	}
	start := templatePC()
	p := alignUp(start, page)
	if p+page > start+templateBytes {
		return // pages larger than the template allows
	}
	fd, off, ok := executablePage(p)
	if !ok {
		return
	}
	// The file page must hold exactly the slots in memory.
	buf := make([]byte, page)
	if n, err := syscall.Pread(fd, buf, off); err != nil || n != len(buf) ||
		string(buf) != string(unsafe.Slice((*byte)(unsafe.Pointer(p)), page)) {
		syscall.Close(fd)
		return
	}
	static, staticFile, staticOff = true, fd, off
}

// newBlock maps one block of trampolines.
func newBlock() uintptr {
	mem, err := syscall.Mmap(-1, 0, 2*blockBytes, syscall.PROT_READ|syscall.PROT_WRITE,
		syscall.MAP_ANON|syscall.MAP_PRIVATE)
	if err != nil {
		panic("cfunc: mmap: " + err.Error())
	}
	base := uintptr(unsafe.Pointer(&mem[0]))
	if static {
		if mapCode(base) {
			return base
		}
		// Some code pages may already be the file's: start over.
		static = false
		syscall.Munmap(mem)
		return newBlock()
	}
	for i := 0; i < blockBytes; i += slotBytes {
		copy(mem[i:], slotCode[:])
	}
	flushCode(base, blockBytes)
	if err := syscall.Mprotect(mem[:blockBytes], syscall.PROT_READ|syscall.PROT_EXEC); err != nil {
		panic("cfunc: mprotect: " + err.Error())
	}
	return base
}

// mapCode replaces the code half of a block with the executable's page of
// slots, page by page.
func mapCode(base uintptr) bool {
	page := uintptr(syscall.Getpagesize())
	for p := uintptr(0); p < blockBytes; p += page {
		if !mmapFixed(base+p, page, syscall.PROT_READ|syscall.PROT_EXEC, staticFile, staticOff) {
			return false
		}
	}
	return true
}

// StaticTrampolines reports whether Funcs run code mapped from the
// executable file (true), or from memory cfunc wrote and then made
// executable (false: the executable could not be mapped).
func StaticTrampolines() bool {
	mu.Lock()
	defer mu.Unlock()
	ensureSlot(0)
	return static
}

// trampTemplate is the run of slots (template_*.s). Not called from Go.
func trampTemplate()

// templatePC is trampTemplate's address.
func templatePC() uintptr

// adapterEntry is the code every slot jumps to (adapter_*.s): it records
// where the C caller's stack arguments are and goes on to adapter.
func adapterEntry()

// adapterEntryPC is adapterEntry's address.
func adapterEntryPC() uintptr
