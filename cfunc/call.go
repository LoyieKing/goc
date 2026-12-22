//go:build (linux && amd64) || (linux && arm64) || (darwin && arm64)

package cfunc

import (
	"fmt"
	"reflect"
	"runtime"
	"unsafe"
)

// A move takes one leaf from where C has it to where Go wants it (an
// argument), or back (a result).
type move struct {
	c      cloc
	g      gloc
	size   uint8
	signed bool
	ptr    bool
}

// A sig is how one Go function is called from C.
type sig struct {
	fn   any     // the function (keeps the closure alive)
	fv   uintptr // its funcval
	args []move
	rets []move
	// retExt: the result is one integer scalar, extended to 64 bits in the
	// C result register.
	retExt bool
	sret   bool
	// The VaList parameter, if any: its Go location and where the first
	// variadic argument is on the C side.
	va             bool
	vaGo           gloc
	vaInt, vaFloat int
	vaStack        uintptr
	area           uintptr // Go argument area bytes
	fix            []int32 // Go locations of pointer leaves (see goCall)
	frame          uint8   // which callGo: 0 256 bytes, 1 4 KiB, 2 32 KiB of area
	addr           Func
}

// maxArea bounds the Go argument area (the largest callGo frame).
const maxArea = 32 << 10

// plan works out how C passes fn's arguments and result and how Go
// ABIInternal wants them.
func plan(v reflect.Value) (*sig, error) {
	t := v.Type()
	if t.IsVariadic() {
		return nil, fmt.Errorf("%v is variadic (take a cfunc.VaList as the last parameter for a variadic C function)", t)
	}
	params := make([]*layout, t.NumIn())
	for i := range params {
		l, err := layoutOf(t.In(i))
		if err != nil {
			return nil, fmt.Errorf("parameter %d: %v", i, err)
		}
		if l.vaList && i != len(params)-1 {
			return nil, fmt.Errorf("parameter %d: a VaList must be the last parameter", i)
		}
		params[i] = l
	}
	res, parts, err := resultLayout(t)
	if err != nil {
		return nil, err
	}
	cp := classifyC(params, res)
	ga, gr, area := goFrame(params, parts)
	if area > maxArea {
		return nil, fmt.Errorf("%v needs %d bytes of Go stack arguments (at most %d)", t, area, maxArea)
	}
	fn := v.Interface()
	s := &sig{fn: fn, fv: uintptr((*[2]unsafe.Pointer)(unsafe.Pointer(&fn))[1]), sret: cp.sret, area: area}
	for i, l := range params {
		if l.vaList {
			s.va, s.vaGo = true, ga[i][0]
			s.vaInt, s.vaFloat, s.vaStack = cp.vaInt, cp.vaFloat, cp.vaStack
			continue
		}
		for j, f := range l.leaves {
			m := move{c: cp.args[i][j], g: ga[i][j], size: uint8(f.size), signed: f.signed, ptr: f.ptr}
			s.args = append(s.args, m)
			if f.ptr {
				s.fix = append(s.fix, fixCode(m.g))
			}
		}
	}
	k := 0
	for i, p := range parts {
		for j, f := range p.leaves {
			s.rets = append(s.rets, move{c: cp.ret[k], g: gr[i][j], size: uint8(f.size), signed: f.signed})
			k++
		}
	}
	s.retExt = res != nil && !res.agg && !res.leaves[0].float
	switch {
	case area <= 256:
		s.frame = 0
	case area <= 4<<10:
		s.frame = 1
	default:
		s.frame = 2
	}
	return s, nil
}

// fixCode names a Go integer location for callGo's pointer adjustment:
// register n is n, the argument-area word at byte offset o is 16+o/8.
func fixCode(g gloc) int32 {
	if g.kind == gInt {
		return int32(g.idx)
	}
	return int32(16 + g.idx/8)
}

// goCall is what callGo loads into the Go registers and argument area, and
// where it stores the results. Its layout is fixed: callgo_*.s addresses it
// by offset.
type goCall struct {
	fv     uintptr        // 0: the funcval
	lo, hi uintptr        // 8, 16: g.stack when the C call arrived
	fix    unsafe.Pointer // 24: *int32, fixCode of each pointer leaf
	nfix   uintptr        // 32
	n      uintptr        // 40: argument area bytes, a multiple of 8
	big    unsafe.Pointer // 48: the area when it is larger than area
	ints   [16]uint64     // 56: integer registers
	floats [16]uint64     // 184: float registers (low 64 bits)
	area   [256]byte      // 312
}

// callGo calls c.fv with c's registers and argument area. A pointer leaf
// that pointed into the C caller's stack when the call arrived is moved to
// where the stack is now (callGo's own prologue may grow it), and an
// encoded uptr is decoded, after the prologue. Then it stores the result
// registers and copies the area back (stack results).
//
//go:noescape
func callGo256(c *goCall)

//go:noescape
func callGo4K(c *goCall)

//go:noescape
func callGo32K(c *goCall)

// dispatch is called by the adapter with the C arguments it saved.
func dispatch(f *frame) {
	s := lookup(f.index)
	var c goCall
	var va *vaState
	if s.va {
		va = s.newVa(f)
	}
	if s.area > uintptr(len(c.area)) {
		buf := make([]byte, s.area)
		c.big = unsafe.Pointer(&buf[0])
	}
	s.prepare(f, &c, va)
	// Direct calls, so that c stays on this frame.
	switch s.frame {
	case 0:
		callGo256(&c)
	case 1:
		callGo4K(&c)
	default:
		callGo32K(&c)
	}
	runtime.KeepAlive(va)
	if va != nil {
		va.done = true
	}
	s.finish(f, &c)
}

func lookup(n uint64) *sig {
	mu.RLock()
	var s *sig
	if n < uint64(len(sigs)) {
		s = sigs[n]
	}
	mu.RUnlock()
	if s == nil {
		panic(fmt.Sprintf("cfunc: C called trampoline %d after its Func was freed", n))
	}
	return s
}

// stackFix turns addresses C computed when its call arrived (g.stack was
// lo..hi) into addresses on the stack as it is now, delta further on.
//
// Only a word that nobody else corrects may go through at: the argument
// registers the adapter saved. The words C passed on its stack or in a copy it
// made there are in the C caller's stack map, so Go moves them with the stack,
// and they are up to date when they are read. (The old stack and the new one
// can overlap in part: a second correction is not harmless.)
type stackFix struct{ lo, hi, delta, nowLo uintptr }

//go:nosplit
func newStackFix(f *frame) stackFix {
	lo, hi := stackBounds()
	return stackFix{f.lo, f.hi, hi - f.hi, lo}
}

//go:nosplit
func (x stackFix) at(p uintptr) uintptr {
	if p >= x.lo && p < x.hi {
		return p + x.delta
	}
	return p
}

// back is the inverse of at: what the up-to-date address p was when the call
// arrived. callGo corrects every pointer leaf from there.
//
//go:nosplit
func (x stackFix) back(p uintptr) uintptr {
	if p >= x.nowLo && p < x.hi+x.delta {
		return p - x.delta
	}
	return p
}

// prepare moves the C arguments to c. Nothing between reading the stack
// bounds and the last move may grow the stack: everything it calls is
// nosplit.
func (s *sig) prepare(f *frame, c *goCall, va *vaState) {
	c.fv, c.lo, c.hi, c.n = s.fv, f.lo, f.hi, s.area
	if len(s.fix) > 0 {
		c.fix, c.nfix = unsafe.Pointer(&s.fix[0]), uintptr(len(s.fix))
	}
	area := c.areaPtr()
	if va != nil {
		vm := move{g: s.vaGo, size: 8}
		writeGo(&vm, c, area, uint64(uintptr(unsafe.Pointer(va))))
	}
	x := newStackFix(f)
	stackArgs := x.at(f.stack)
	for i := range s.args {
		m := &s.args[i]
		writeGo(m, c, area, readC(m, f, stackArgs, x))
	}
}

// finish moves the Go results to the C result registers or buffer.
func (s *sig) finish(f *frame, c *goCall) {
	x := newStackFix(f)
	var buf uintptr
	if s.sret {
		buf = x.at(sretPtr(f))
	}
	f.ints[0], f.ints[1] = 0, 0
	f.floats[0], f.floats[1], f.floats[2], f.floats[3] = 0, 0, 0, 0
	area := c.areaPtr()
	for i := range s.rets {
		m := &s.rets[i]
		v := readGo(m, c, area)
		if s.retExt {
			v = extend(v, m.size, m.signed)
		}
		writeC(m, f, buf, v)
	}
	if s.sret {
		sretReturn(f, buf)
	}
}

//go:nosplit
func (c *goCall) areaPtr() uintptr {
	if c.big != nil {
		return uintptr(c.big)
	}
	return uintptr(unsafe.Pointer(&c.area[0]))
}

//go:nosplit
func load(p uintptr, size uint8) uint64 {
	switch size {
	case 1:
		return uint64(*(*uint8)(unsafe.Pointer(p)))
	case 2:
		return uint64(*(*uint16)(unsafe.Pointer(p)))
	case 4:
		return uint64(*(*uint32)(unsafe.Pointer(p)))
	}
	return *(*uint64)(unsafe.Pointer(p))
}

//go:nosplit
func store(p uintptr, size uint8, v uint64) {
	switch size {
	case 1:
		*(*uint8)(unsafe.Pointer(p)) = uint8(v)
	case 2:
		*(*uint16)(unsafe.Pointer(p)) = uint16(v)
	case 4:
		*(*uint32)(unsafe.Pointer(p)) = uint32(v)
	default:
		*(*uint64)(unsafe.Pointer(p)) = v
	}
}

//go:nosplit
func mask(v uint64, size uint8) uint64 {
	if size >= 8 {
		return v
	}
	return v & (1<<(8*size) - 1)
}

//go:nosplit
func extend(v uint64, size uint8, signed bool) uint64 {
	v = mask(v, size)
	if signed && size < 8 && v&(1<<(8*size-1)) != 0 {
		v |= ^uint64(0) << (8 * size)
	}
	return v
}

//go:nosplit
func readC(m *move, f *frame, stackArgs uintptr, x stackFix) uint64 {
	var v uint64
	switch m.c.kind {
	case cInt:
		v = f.ints[m.c.reg] >> (8 * m.c.shift)
	case cFloat:
		v = f.floats[m.c.reg] >> (8 * m.c.shift)
	case cStack:
		v = load(stackArgs+m.c.off, m.size)
	case cIndInt:
		v = load(x.at(uintptr(f.ints[m.c.reg]))+m.c.off, m.size)
	case cIndStack:
		v = load(uintptr(load(stackArgs+m.c.ptrOff, 8))+m.c.off, m.size)
	}
	if m.ptr && m.c.kind != cInt {
		v = uint64(x.back(uintptr(v)))
	}
	return mask(v, m.size)
}

//go:nosplit
func writeGo(m *move, c *goCall, area uintptr, v uint64) {
	switch m.g.kind {
	case gInt:
		c.ints[m.g.idx] = extend(v, m.size, m.signed)
	case gFloat:
		c.floats[m.g.idx] = v
	default:
		store(area+m.g.idx, m.size, v)
	}
}

//go:nosplit
func readGo(m *move, c *goCall, area uintptr) uint64 {
	switch m.g.kind {
	case gInt:
		return mask(c.ints[m.g.idx], m.size)
	case gFloat:
		return mask(c.floats[m.g.idx], m.size)
	}
	return load(area+m.g.idx, m.size)
}

//go:nosplit
func writeC(m *move, f *frame, buf uintptr, v uint64) {
	switch m.c.kind {
	case cInt:
		f.ints[m.c.reg] |= v << (8 * m.c.shift)
	case cFloat:
		f.floats[m.c.reg] |= v << (8 * m.c.shift)
	case cMem:
		store(buf+m.c.off, m.size, v)
	}
}
