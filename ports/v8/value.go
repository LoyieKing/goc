//go:build go1.21

package v8

import (
	"math"
	"math/big"
	"math/bits"
	"runtime"
	"strconv"
	"unsafe"
)

func goc_v8_bytes(ctx, ref uintptr, data *byte, size int64) int64
func goc_v8_get(ctx, object uintptr, key *cValue) int32
func goc_v8_set(ctx, object uintptr, key, value *cValue) int32
func goc_v8_has(ctx, object uintptr, key *cValue, remove int32) int32
func goc_v8_keys(ctx, object uintptr) int32
func goc_v8_call(ctx, function uintptr, this, args *cValue, n int64, construct int32) int32
func goc_v8_string(ctx, ref uintptr) int32
func goc_v8_same(ctx, a, b uintptr) int32
func goc_v8_promise(ctx, ref uintptr) int32

// Kind is what typeof tells apart, and null.
type Kind uint32

// The same as Kind in api.cc.
const (
	KindUndefined Kind = iota
	KindNull
	KindBoolean
	KindNumber
	KindString
	KindBigInt
	KindSymbol
	KindObject // functions, too
)

func (k Kind) String() string {
	return [...]string{"undefined", "null", "boolean", "number", "string", "bigint", "symbol", "object"}[k]
}

// The same as Flag in api.cc.
const (
	flagFunction = 1 << iota
	flagArray
	flagPromise
	flagBytes
	flagError
	flagDate
	flagMap
	flagSet
	flagRegExp
)

// cValue is Val in api.cc.
type cValue struct {
	kind, flags uint32
	number      float64
	ref         uintptr
	data        unsafe.Pointer
	size        int64
}

// Value is a JavaScript value. The zero Value is undefined.
//
// Undefined, null, booleans, numbers, BigInts and short strings are copies in
// Go, which any goroutine can use. The others refer to the isolate; they keep
// their object alive for as long as Go can reach the Value.
type Value struct {
	_     [0]func() // == would not be JavaScript's: see Equal
	ref   *ref
	str   string
	num   float64
	kind  Kind
	flags uint32
}

// ref is what a Value has besides: a handle of the isolate, or a BigInt.
type ref struct {
	ctx  *Context
	c    uintptr
	int  *big.Int
	text *string // of a string, once it has been read
}

// Undefined returns undefined, the zero Value.
func Undefined() Value { return Value{} }

// Null returns null.
func Null() Value { return Value{kind: KindNull} }

// Bool returns a boolean.
func Bool(b bool) Value {
	v := Value{kind: KindBoolean}
	if b {
		v.num = 1
	}
	return v
}

// Number returns a number.
func Number(f float64) Value { return Value{kind: KindNumber, num: f} }

// String returns a string. Bytes that are not UTF-8 become U+FFFD.
func String(s string) Value { return Value{kind: KindString, str: s} }

// BigInt returns a BigInt with a copy of n.
func BigInt(n *big.Int) Value {
	return Value{kind: KindBigInt, ref: &ref{int: new(big.Int).Set(n)}}
}

func first[T any](s []T) *T {
	if len(s) == 0 {
		return nil
	}
	return &s[0]
}

// value makes a Value of what C++ has written.
func (c *Context) value(x *cValue) Value {
	v := Value{kind: Kind(x.kind), flags: x.flags, num: x.number}
	switch {
	case x.ref != 0:
		v.ref = &ref{ctx: c, c: x.ref}
		runtime.SetFinalizer(v.ref, func(r *ref) {
			i := r.ctx.iso
			i.releaseMu.Lock()
			i.released = append(i.released, r.c)
			i.releases.Store(1)
			i.releaseMu.Unlock()
		})
	case v.kind == KindString:
		v.str = cString{x.data, x.size}.String()
	case v.kind == KindBigInt:
		n := new(big.Int)
		words := unsafe.Slice((*uint64)(x.data), x.size)
		if bits.UintSize == 64 {
			b := make([]big.Word, len(words))
			for i, w := range words {
				b[i] = big.Word(w)
			}
			n.SetBits(b)
		} else {
			for i := len(words) - 1; i >= 0; i-- {
				n.Lsh(n, 64).Or(n, new(big.Int).SetUint64(words[i]))
			}
		}
		if x.number != 0 {
			n.Neg(n)
		}
		v.num = 0
		v.ref = &ref{int: n}
	}
	return v
}

// owns is whether the isolate can use the value.
func (i *Isolate) owns(v Value) bool {
	return v.ref == nil || v.ref.ctx == nil || v.ref.ctx.iso == i
}

// pass makes what C++ reads of a Value. v has to stay reachable until C++ has
// done so: i has been entered before, and handles are freed only by enter.
func (i *Isolate) pass(v Value) cValue {
	x := cValue{kind: uint32(v.kind), number: v.num}
	switch {
	case !i.owns(v):
		i.leave(nil)
		panic("v8: a value of another isolate")
	case v.ref != nil && v.ref.ctx != nil:
		x.ref = v.ref.c
	case v.kind == KindString:
		x.data, x.size = unsafe.Pointer(unsafe.StringData(v.str)), int64(len(v.str))
	case v.kind == KindBigInt:
		n := v.ref.int
		words := make([]uint64, (n.BitLen()+63)/64)
		for k, w := range n.Bits() {
			words[k*bits.UintSize/64] |= uint64(w) << (k * bits.UintSize % 64)
		}
		if n.Sign() < 0 {
			x.number = 1
		}
		x.data, x.size = unsafe.Pointer(first(words)), int64(len(words))
	}
	return x
}

func (c *Context) pass(v Value) cValue { return c.iso.pass(v) }

func (c *Context) passAll(vs []Value) []cValue {
	x := make([]cValue, len(vs))
	for n, v := range vs {
		x[n] = c.pass(v)
	}
	return x
}

// Kind returns the kind of the value.
func (v Value) Kind() Kind { return v.kind }

// IsNullish is whether the value is undefined or null.
func (v Value) IsNullish() bool { return v.kind <= KindNull }

// IsObject is whether the value is an object or a function.
func (v Value) IsObject() bool { return v.kind == KindObject }

// IsFunction is whether the value can be called.
func (v Value) IsFunction() bool { return v.flags&flagFunction != 0 }

// IsArray is Array.isArray, but not for a Proxy.
func (v Value) IsArray() bool { return v.flags&flagArray != 0 }

// IsPromise is whether the value is a Promise.
func (v Value) IsPromise() bool { return v.flags&flagPromise != 0 }

// IsBytes is whether the value is an ArrayBuffer, a typed array or a DataView.
func (v Value) IsBytes() bool { return v.flags&flagBytes != 0 }

// IsError is whether the value is an Error, or an object of a derived class.
func (v Value) IsError() bool { return v.flags&flagError != 0 }

// IsDate is whether the value is a Date.
func (v Value) IsDate() bool { return v.flags&flagDate != 0 }

// IsMap is whether the value is a Map.
func (v Value) IsMap() bool { return v.flags&flagMap != 0 }

// IsSet is whether the value is a Set.
func (v Value) IsSet() bool { return v.flags&flagSet != 0 }

// IsRegExp is whether the value is a RegExp.
func (v Value) IsRegExp() bool { return v.flags&flagRegExp != 0 }

// Bool is what an if statement makes of the value.
func (v Value) Bool() bool {
	switch v.kind {
	case KindUndefined, KindNull:
		return false
	case KindBoolean, KindNumber:
		return v.num != 0 && v.num == v.num
	case KindString:
		return v.str != "" || v.ref != nil
	case KindBigInt:
		return v.ref.int.Sign() != 0
	}
	return true
}

// Float64 returns a number, or 0 or 1 for a boolean, and NaN for all else.
func (v Value) Float64() float64 {
	if v.kind == KindNumber || v.kind == KindBoolean {
		return v.num
	}
	return math.NaN()
}

// Int64 returns a number without its fraction, the nearest int64 if it is out of
// range, and 0 for what Float64 gives NaN.
func (v Value) Int64() int64 {
	switch f := v.Float64(); {
	case f != f:
		return 0
	case f >= math.MaxInt64:
		return math.MaxInt64
	case f <= math.MinInt64:
		return math.MinInt64
	default:
		return int64(f)
	}
}

// BigInt returns a copy of a BigInt, and nil for all else.
func (v Value) BigInt() *big.Int {
	if v.kind != KindBigInt {
		return nil
	}
	return new(big.Int).Set(v.ref.int)
}

// Text converts the value to a string as String(v) does in JavaScript. For an
// object that can run JavaScript, and fail. Half a surrogate pair becomes
// U+FFFD.
func (v Value) Text() (string, error) {
	switch v.kind {
	case KindUndefined, KindNull:
		return v.kind.String(), nil
	case KindBoolean:
		return strconv.FormatBool(v.num != 0), nil
	case KindBigInt:
		return v.ref.int.String(), nil
	case KindNumber:
		return formatNumber(v.num), nil
	case KindString:
		if v.ref == nil {
			return v.str, nil
		}
		if v.ref.text != nil {
			return *v.ref.text, nil
		}
	}
	var text string
	c := v.ref.ctx
	_, err := c.run(func() int32 {
		status := goc_v8_string(c.c, v.ref.c)
		if status == statusOK {
			text = c.iso.c.out.message.String()
		}
		return c.noValue(status)
	})
	if err == nil && v.kind == KindString {
		v.ref.text = &text
	}
	return text, err
}

// String is Text for printing: in place of an error it returns its message in
// angle brackets.
func (v Value) String() string {
	s, err := v.Text()
	if err != nil {
		return "<" + err.Error() + ">"
	}
	return s
}

// formatNumber is Number.prototype.toString.
func formatNumber(f float64) string {
	switch {
	case f != f:
		return "NaN"
	case math.IsInf(f, 1):
		return "Infinity"
	case math.IsInf(f, -1):
		return "-Infinity"
	case f == 0:
		return "0"
	}
	if a := math.Abs(f); a >= 1e-6 && a < 1e21 {
		return strconv.FormatFloat(f, 'f', -1, 64)
	}
	s := strconv.FormatFloat(f, 'e', -1, 64)
	// Go writes at least two digits of the exponent.
	if n := len(s); s[n-2] == '0' && (s[n-3] == '-' || s[n-3] == '+') {
		s = s[:n-2] + s[n-1:]
	}
	return s
}

// Equal is JavaScript's ===.
func (v Value) Equal(w Value) bool {
	if v.kind != w.kind {
		return false
	}
	switch v.kind {
	case KindUndefined, KindNull:
		return true
	case KindBoolean, KindNumber:
		return v.num == w.num
	case KindBigInt:
		return v.ref.int.Cmp(w.ref.int) == 0
	case KindString:
		if v.ref == nil && w.ref == nil {
			return v.str == w.str
		}
		if v.ref == nil || w.ref == nil {
			// V8 has the longer ones, and those that are not Latin-1.
			return v.String() == w.String()
		}
	}
	var same bool
	c := v.ref.ctx
	c.use(func() {
		a, b := c.pass(v), c.pass(w)
		same = goc_v8_same(c.c, a.ref, b.ref) != 0
	})
	return same
}

// Bytes returns a copy of the bytes of an ArrayBuffer, a typed array or a
// DataView, and nil for all else.
func (v Value) Bytes() []byte {
	if !v.IsBytes() {
		return nil
	}
	var b []byte
	c := v.ref.ctx
	c.use(func() {
		b = make([]byte, goc_v8_bytes(c.c, v.ref.c, nil, 0))
		goc_v8_bytes(c.c, v.ref.c, first(b), int64(len(b)))
	})
	return b
}

// object calls f with the handle of an object.
func (v Value) object(what string, f func(c *Context, object uintptr) int32) (Value, error) {
	if v.kind != KindObject {
		return Value{}, &NotObjectError{what, v.kind}
	}
	c := v.ref.ctx
	return c.run(func() int32 { return f(c, v.ref.c) })
}

// NotObjectError is the error of a method of Value that needs an object, or a
// function, and has something else.
type NotObjectError struct {
	Method string
	Kind   Kind
}

func (e *NotObjectError) Error() string { return "v8: " + e.Method + " of " + e.Kind.String() }

// Get returns a property of an object, undefined if there is none.
func (v Value) Get(key string) (Value, error) { return v.get(String(key)) }

// GetIndex returns an element of an array, or of another object with indices.
func (v Value) GetIndex(n uint32) (Value, error) { return v.get(Number(float64(n))) }

func (v Value) get(key Value) (Value, error) {
	return v.object("Get", func(c *Context, object uintptr) int32 {
		k := c.pass(key)
		return goc_v8_get(c.c, object, &k)
	})
}

// Set sets a property of an object.
func (v Value) Set(key string, value Value) error { return v.set(String(key), value) }

// SetIndex sets an element of an array, or of another object with indices.
func (v Value) SetIndex(n uint32, value Value) error { return v.set(Number(float64(n)), value) }

func (v Value) set(key, value Value) error {
	_, err := v.object("Set", func(c *Context, object uintptr) int32 {
		k, x := c.pass(key), c.pass(value)
		return c.noValue(goc_v8_set(c.c, object, &k, &x))
	})
	return err
}

// Has is JavaScript's key in v.
func (v Value) Has(key string) (bool, error) { return v.has("Has", key, 0) }

// Delete deletes a property. It returns false if the object does not allow it.
func (v Value) Delete(key string) (bool, error) { return v.has("Delete", key, 1) }

func (v Value) has(what, key string, remove int32) (bool, error) {
	r, err := v.object(what, func(c *Context, object uintptr) int32 {
		k := c.pass(String(key))
		return goc_v8_has(c.c, object, &k, remove)
	})
	return r.Bool(), err
}

// Keys is Object.keys.
func (v Value) Keys() ([]string, error) {
	a, err := v.object("Keys", func(c *Context, object uintptr) int32 { return goc_v8_keys(c.c, object) })
	if err != nil {
		return nil, err
	}
	n, err := a.Get("length")
	if err != nil {
		return nil, err
	}
	keys := make([]string, n.Int64())
	for i := range keys {
		k, err := a.GetIndex(uint32(i))
		if err == nil {
			keys[i], err = k.Text()
		}
		if err != nil {
			return nil, err
		}
	}
	return keys, nil
}

// Call calls a function.
func (v Value) Call(this Value, args ...Value) (Value, error) { return v.call("Call", this, args, 0) }

// New is JavaScript's new v(args...).
func (v Value) New(args ...Value) (Value, error) { return v.call("New", Value{}, args, 1) }

func (v Value) call(what string, this Value, args []Value, construct int32) (Value, error) {
	if !v.IsFunction() {
		return Value{}, &NotObjectError{what, v.kind}
	}
	return v.object(what, func(c *Context, function uintptr) int32 {
		t, a := c.pass(this), c.passAll(args)
		c.iso.ran = true
		return goc_v8_call(c.c, function, &t, first(a), int64(len(a)), construct)
	})
}

// PromiseState is the state of a promise.
type PromiseState int

const (
	Pending PromiseState = iota
	Fulfilled
	Rejected
)

// Promise returns the state of a promise, and its value or the reason of its
// rejection. All else is taken as fulfilled with itself, as await does.
func (v Value) Promise() (PromiseState, Value) {
	if !v.IsPromise() {
		return Fulfilled, v
	}
	var state PromiseState
	var result Value
	c := v.ref.ctx
	c.use(func() {
		state = PromiseState(goc_v8_promise(c.c, v.ref.c))
		result = c.value(&c.iso.c.out.value)
	})
	return state, result
}
