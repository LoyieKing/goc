package main

import (
	"fmt"
	"unsafe"

	"github.com/LoyieKing/goc/cfunc"
)

// The C structs of callback.c, field for field.
type pair struct{ a, b int32 }
type vec2 struct{ x, y float64 }
type mixed struct {
	a int64
	b float64
}
type big struct {
	a, b, c int64
	d       float64
}
type quad struct{ a, b, c, d float32 }
type arr5 struct{ v [5]int32 }
type small3 struct {
	a uint8
	b int16
	c float32
}
type span struct {
	p *[16]int64
	n int64
}

func lib_pair(f cfunc.Func) int64
func lib_vec2(f cfunc.Func) float64
func lib_mixed(f cfunc.Func) float64
func lib_big(f cfunc.Func) int64
func lib_quad(f cfunc.Func) float64
func lib_arr5(f cfunc.Func) int64
func lib_small3(f cfunc.Func) int64
func lib_span(f cfunc.Func) int64
func lib_two(f cfunc.Func) float64
func lib_three(f cfunc.Func) int64
func lib_crowd(f cfunc.Func) int64
func lib_str(f cfunc.Func) int64
func lib_slice(f cfunc.Func) int64
func lib_va(f cfunc.Func) int64
func lib_vamix(f cfunc.Func) float64

func checkF(what string, got, want float64) {
	if got != want {
		fail("%s: got %v want %v", what, got, want)
	}
}

// hash is lib_str's checksum of a string.
func hash(s string) int64 {
	h := int64(len(s))
	for i := 0; i < len(s); i++ {
		h = h*31 + int64(s[i])
	}
	return h
}

func structs() {
	var fs []cfunc.Func
	add := func(fn any) cfunc.Func {
		f := cfunc.New(fn)
		fs = append(fs, f)
		return f
	}

	check("pair", lib_pair(add(func(p pair, k int64) pair {
		return pair{p.a * int32(k), p.b - int32(k)}
	})), 30*1000-14)
	checkF("vec2", lib_vec2(add(func(a, b vec2) vec2 {
		return vec2{a.x + b.x, a.y * b.y}
	})), 11.5*1000+50)
	checkF("mixed", lib_mixed(add(func(m mixed) mixed {
		return mixed{m.a * 2, m.b + 0.5}
	})), 14.75)
	check("big (sret, stack moved)", lib_big(add(func(b big, k int64) big {
		grow(64)
		return big{b.a + k, b.b + k, b.c + k, b.d * 2}
	})), 101+102*10+103*100+9000)
	checkF("quad", lib_quad(add(func(q quad) quad {
		return quad{q.d, q.c, q.b, q.a}
	})), 4+30+200+1000)
	check("arr5", lib_arr5(add(func(a arr5, k int64) int64 {
		s := k
		for i, v := range a.v {
			s += int64(v) * int64(i+1)
		}
		return s
	})), 1000+1+4+9+16+25)
	check("small3", lib_small3(add(func(s small3) small3 {
		return small3{s.a / 2, s.b * 2, s.c * 2}
	})), 100*1000000-6000*10+10)
	check("span (stack moved)", lib_span(add(func(s span) int64 {
		grow(64)
		for i := int64(0); i < s.n; i++ {
			s.p[i] *= 2
		}
		return s.n
	})), 16*10000+240)
	checkF("two results", lib_two(add(func(n int32) (int32, float64) {
		return n * 2, 0.5
	})), 42.5)
	check("three results (sret)", lib_three(add(func(n int64) (int64, int64, int64) {
		return n, n + 1, n + 2
	})), 500+60+7)
	check("crowd", lib_crowd(add(func(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15, a16 int64,
		p pair, v vec2, b big) int64 {
		ints := a1 + a2 + a3 + a4 + a5 + a6 + a7 + a8 + a9 + a10 + a11 + a12 + a13 + a14 + a15 + a16
		if v.x != 0.5 || v.y != 0.25 || b.d != 0.125 {
			fail("crowd floats: %v %v", v, b.d)
		}
		return ints + int64(p.a+p.b) + b.a + b.b + b.c
	})), 136+300+6000)
	keep := "from Go"
	check("string", lib_str(add(func(s string) string {
		if s != "hello, goc" {
			fail("string arg %q", s)
		}
		return keep
	})), hash(keep))
	check("slice (stack moved)", lib_slice(add(func(s []int64) int64 {
		grow(64)
		s[0], s[len(s)-1] = -s[0], -s[len(s)-1]
		return int64(len(s)*100 + cap(s))
	})), 808*1000-1-8)
	check("variadic", lib_va(add(func(n int32, va cfunc.VaList) int64 {
		s := int64(0)
		for i := int32(0); i < n; i++ {
			s += va.Int() * int64(i+1)
		}
		return s
	})), 650)
	var saved cfunc.VaList
	checkF("variadic mixed (stack moved)", lib_vamix(add(func(format *byte, va cfunc.VaList) float64 {
		grow(64)
		saved = va
		s := 0.0
		for p := unsafe.Pointer(format); *(*byte)(p) != 0; p = unsafe.Add(p, 1) {
			switch *(*byte)(p) {
			case 'i':
				s += float64(va.Int32())
			case 'd':
				s += va.Float()
			case 'p':
				s += float64(*(*int64)(va.Pointer()))
			}
		}
		return s
	})), 15+50+4*42)
	func() {
		defer func() {
			if r := recover(); r == nil {
				fail("VaList used after its call: no panic")
			}
		}()
		saved.Int()
	}()
	for _, f := range fs {
		f.Free()
	}
	fmt.Println("structs: static trampolines:", cfunc.StaticTrampolines())
}
