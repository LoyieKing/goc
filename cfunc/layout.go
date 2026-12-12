//go:build (linux && amd64) || (linux && arm64) || (darwin && arm64)

package cfunc

import (
	"fmt"
	"reflect"
)

// A leaf is one scalar of a value's memory image: an integer, pointer or
// float at a byte offset. A struct is its leaves in order; an array field
// repeats its element's. The C and the Go calling conventions both place
// values leaf by leaf.
type leaf struct {
	off    uintptr
	size   uintptr
	float  bool
	signed bool
	// ptr: a pointer word. If it points into the C caller's stack it is
	// adjusted when the stack moves, and an encoded uptr is decoded.
	ptr bool
}

// layout is a Go type as C sees it: its size, alignment and leaves.
type layout struct {
	t           reflect.Type
	size, align uintptr
	leaves      []leaf
	agg         bool // a struct (or string, slice, interface); else one scalar
	// stackOnly: holds an array of two or more elements. Go ABIInternal
	// never passes such a value in registers.
	stackOnly bool
	vaList    bool // the VaList parameter
}

func (l *layout) banks() (ints, floats int) {
	for _, f := range l.leaves {
		if f.float {
			floats++
		} else {
			ints++
		}
	}
	return
}

var vaListType = reflect.TypeOf(VaList{})

// layoutOf describes t, or says why it has no C counterpart.
func layoutOf(t reflect.Type) (*layout, error) {
	if t == vaListType {
		return &layout{t: t, size: 8, align: 8, vaList: true,
			leaves: []leaf{{size: 8}}}, nil
	}
	l := &layout{t: t, size: t.Size(), align: uintptr(t.Align())}
	if l.size == 0 {
		return nil, fmt.Errorf("%v has size zero (C has no zero-size types)", t)
	}
	switch t.Kind() {
	case reflect.Struct, reflect.String, reflect.Slice, reflect.Interface:
		l.agg = true
	case reflect.Array:
		return nil, fmt.Errorf("%v is an array (C passes arrays as pointers: use *%v)", t, t)
	}
	if err := l.add(t, 0); err != nil {
		return nil, err
	}
	return l, nil
}

func (l *layout) add(t reflect.Type, off uintptr) error {
	scalar := func(size uintptr, float, signed, ptr bool) {
		l.leaves = append(l.leaves, leaf{off: off, size: size, float: float, signed: signed, ptr: ptr})
	}
	switch t.Kind() {
	case reflect.Bool, reflect.Uint8:
		scalar(1, false, false, false)
	case reflect.Int8:
		scalar(1, false, true, false)
	case reflect.Uint16:
		scalar(2, false, false, false)
	case reflect.Int16:
		scalar(2, false, true, false)
	case reflect.Uint32:
		scalar(4, false, false, false)
	case reflect.Int32:
		scalar(4, false, true, false)
	case reflect.Uint, reflect.Uint64, reflect.Uintptr:
		scalar(8, false, false, false)
	case reflect.Int, reflect.Int64:
		scalar(8, false, true, false)
	case reflect.Float32:
		scalar(4, true, false, false)
	case reflect.Float64:
		scalar(8, true, false, false)
	case reflect.Ptr, reflect.UnsafePointer:
		scalar(8, false, false, true)
	case reflect.String: // goc_string: data, len
		scalar(8, false, false, true)
		off += 8
		scalar(8, false, true, false)
	case reflect.Slice: // goc_slice: data, len, cap
		scalar(8, false, false, true)
		off += 8
		scalar(8, false, true, false)
		off += 8
		scalar(8, false, true, false)
	case reflect.Interface: // goc_iface: type word, data
		scalar(8, false, false, true)
		off += 8
		scalar(8, false, false, true)
	case reflect.Array:
		if t.Len() > 1 {
			l.stackOnly = true
		}
		for i := 0; i < t.Len(); i++ {
			if err := l.add(t.Elem(), off+uintptr(i)*t.Elem().Size()); err != nil {
				return err
			}
		}
	case reflect.Struct:
		for i := 0; i < t.NumField(); i++ {
			f := t.Field(i)
			if f.Type.Size() == 0 {
				return fmt.Errorf("%v has a zero-size field %s (C has no zero-size types)", l.t, f.Name)
			}
			if err := l.add(f.Type, off+f.Offset); err != nil {
				return err
			}
		}
	default:
		return fmt.Errorf("%v has no C counterpart", t)
	}
	return nil
}

// resultLayout is the C type of fn's results: void (nil), the one result,
// or for two or more a C struct of them in order. Each result's leaves are
// at its field offset.
func resultLayout(t reflect.Type) (*layout, []*layout, error) {
	n := t.NumOut()
	if n == 0 {
		return nil, nil, nil
	}
	parts := make([]*layout, n)
	for i := range parts {
		p, err := layoutOf(t.Out(i))
		if err != nil {
			return nil, nil, fmt.Errorf("result %d: %v", i, err)
		}
		if p.vaList {
			return nil, nil, fmt.Errorf("result %d: a VaList is a parameter", i)
		}
		parts[i] = p
	}
	if n == 1 {
		return parts[0], parts, nil
	}
	s := &layout{agg: true, align: 1}
	for _, p := range parts {
		s.size = alignUp(s.size, p.align)
		for _, f := range p.leaves {
			f.off += s.size
			s.leaves = append(s.leaves, f)
		}
		s.size += p.size
		if p.align > s.align {
			s.align = p.align
		}
		s.stackOnly = s.stackOnly || p.stackOnly
	}
	s.size = alignUp(s.size, s.align)
	return s, parts, nil
}

func alignUp(n, a uintptr) uintptr { return (n + a - 1) &^ (a - 1) }
