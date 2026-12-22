// gen writes a Go package of random C functions that take and return
// structs, and the Go code that calls them: gen [-seed N] [-n N] DIR.
//
// Every C function folds all fields of all of its arguments into a hash and
// returns values made from it; the Go side computes the same. Half of the
// result is written before the C function grows the stack, half after. Then
// it adds one to what each pointer argument points to, half of them Go stack
// variables, which have moved.
package main

import (
	"flag"
	"fmt"
	"math/rand"
	"os"
	"path/filepath"
	"strings"
)

type typ struct {
	c, goT string
	fields []typ // struct
	n      int   // array of fields[0]
	kind   string
}

var scalars = []typ{
	{c: "int8_t", goT: "int8", kind: "int"}, {c: "uint8_t", goT: "uint8", kind: "int"},
	{c: "int16_t", goT: "int16", kind: "int"}, {c: "uint16_t", goT: "uint16", kind: "int"},
	{c: "int32_t", goT: "int32", kind: "int"}, {c: "uint32_t", goT: "uint32", kind: "int"},
	{c: "int64_t", goT: "int64", kind: "int"}, {c: "uint64_t", goT: "uint64", kind: "int"},
	{c: "int32_t", goT: "int32", kind: "int"}, {c: "int64_t", goT: "int64", kind: "int"},
	{c: "float", goT: "float32", kind: "float"}, {c: "double", goT: "float64", kind: "float"},
	{c: "float", goT: "float32", kind: "float"}, {c: "double", goT: "float64", kind: "float"},
	{c: "_Bool", goT: "bool", kind: "bool"},
	{c: "int64_t *", goT: "*int64", kind: "ptr"}, {c: "int64_t *", goT: "*int64", kind: "ptr"},
}

type gen struct {
	r     *rand.Rand
	c, g  strings.Builder
	n     int
	types int
}

func (g *gen) scalar() typ { return scalars[g.r.Intn(len(scalars))] }

func (g *gen) strct(depth int) typ {
	max := []int{1, 2, 2, 3, 4, 4, 6, 12}[g.r.Intn(8)]
	same := g.r.Intn(3) == 0 // homogeneous: AAPCS64 HFAs, arrays of registers
	one := g.scalar()
	var fs []typ
	for i := 0; i < max; i++ {
		f := one
		if !same {
			f = g.scalar()
		}
		if depth < 2 && g.r.Intn(8) == 0 {
			f = g.strct(depth + 1)
		}
		if g.r.Intn(10) == 0 {
			f = typ{kind: "array", n: 1 + g.r.Intn(4), fields: []typ{f}}
		}
		fs = append(fs, f)
	}
	g.types++
	name := fmt.Sprintf("s%d", g.types)
	fmt.Fprintf(&g.c, "typedef struct {\n")
	fmt.Fprintf(&g.g, "type %s struct {\n", name)
	for i, f := range fs {
		if f.kind == "array" {
			fmt.Fprintf(&g.c, "  %s f%d[%d];\n", f.fields[0].c, i, f.n)
			fmt.Fprintf(&g.g, "\tf%d [%d]%s\n", i, f.n, f.fields[0].goT)
			continue
		}
		fmt.Fprintf(&g.c, "  %s f%d;\n", f.c, i)
		fmt.Fprintf(&g.g, "\tf%d %s\n", i, f.goT)
	}
	fmt.Fprintf(&g.c, "} %s;\n", name)
	fmt.Fprintf(&g.g, "}\n\n")
	return typ{c: name, goT: name, kind: "struct", fields: fs}
}

// leaf calls f for each scalar in t, reached by the expression e.
func leaf(t typ, e string, f func(typ, string)) {
	switch t.kind {
	case "struct":
		for i, x := range t.fields {
			leaf(x, fmt.Sprintf("%s.f%d", e, i), f)
		}
	case "array":
		for i := 0; i < t.n; i++ {
			leaf(t.fields[0], fmt.Sprintf("%s[%d]", e, i), f)
		}
	default:
		f(t, e)
	}
}

// layout is t's C size and alignment.
func layout(t typ) (size, align int) {
	switch t.kind {
	case "struct":
		align = 1
		for _, f := range t.fields {
			s, a := layout(f)
			size = (size+a-1)/a*a + s
			if a > align { // no max: the e2e builds this with Go 1.18 too
				align = a
			}
		}
		return (size + align - 1) / align * align, align
	case "array":
		size, align = layout(t.fields[0])
		return size * t.n, align
	}
	size = map[string]int{"bool": 1, "int8": 1, "uint8": 1, "int16": 2, "uint16": 2, "int32": 4, "uint32": 4, "float32": 4}[t.goT]
	if size == 0 {
		size = 8
	}
	return size, size
}

func (g *gen) fn(id int) {
	value := func() typ {
		if g.r.Intn(2) == 0 {
			return g.scalar()
		}
		return g.strct(0)
	}
	// The thunk copies structs into its frame, at most 512 bytes; goc go
	// refuses a Go declaration of a function that needs more.
	var ps []typ
	room := 320
	for i, n := 0, []int{0, 1, 1, 2, 2, 3, 4, 6, 9}[g.r.Intn(9)]; i < n; i++ {
		p := value()
		if size, _ := layout(p); p.kind == "struct" {
			if size > room {
				p = g.scalar()
			} else {
				room -= size
			}
		}
		ps = append(ps, p)
	}
	ret := typ{c: "void", kind: "void"}
	if g.r.Intn(8) != 0 {
		ret = value()
	}
	if ret.kind != "struct" && g.r.Intn(3) != 0 {
		ret = g.strct(0)
	}

	var cp, gp, args []string
	for i, p := range ps {
		cp = append(cp, fmt.Sprintf("%s a%d", p.c, i))
		gp = append(gp, fmt.Sprintf("a%d %s", i, p.goT))
		args = append(args, fmt.Sprintf("a%d", i))
	}
	if len(cp) == 0 {
		cp = []string{"void"}
	}
	// C
	fmt.Fprintf(&g.c, "%s f%d(%s) {\n", ret.c, id, strings.Join(cp, ", "))
	fold := func() {
		for i, p := range ps {
			leaf(p, fmt.Sprintf("a%d", i), func(t typ, e string) {
				if t.kind == "ptr" {
					e = "(" + e + " ? *" + e + " : 9)"
				}
				fmt.Fprintf(&g.c, "  h = h * 31 + (uint64_t)(int64_t)%s;\n", e)
			})
		}
	}
	var outs []string // C lvalue assignments, in field order
	k := 0
	made := func(t typ) string {
		k++
		switch t.kind {
		case "bool":
			return fmt.Sprintf("((h >> %d) & 1) != 0", k%40)
		case "float":
			return fmt.Sprintf("(%s)(int64_t)((h >> %d) & 1023)", t.c, k%40)
		case "ptr":
			return "pick"
		}
		return fmt.Sprintf("(%s)(h * %d)", t.c, 2*k+1)
	}
	leaf(ret, "r", func(t typ, e string) {
		if t.kind != "void" {
			outs = append(outs, fmt.Sprintf("  %s = %s;\n", e, made(t)))
		}
	})
	pick := "0"
	for i, p := range ps {
		leaf(p, fmt.Sprintf("a%d", i), func(t typ, e string) {
			if t.kind == "ptr" {
				pick = e
			}
		})
	}
	fmt.Fprintf(&g.c, "  uint64_t h = %d;\n", id)
	fold()
	if ret.kind != "void" {
		fmt.Fprintf(&g.c, "  %s r;\n", ret.c)
	}
	usesPick := false
	leaf(ret, "r", func(t typ, e string) { usesPick = usesPick || t.kind == "ptr" })
	half := len(outs) / 2
	for i, o := range outs {
		if i == half {
			fmt.Fprintf(&g.c, "  grow(%d);\n", 1+g.r.Intn(40))
		}
		fmt.Fprint(&g.c, strings.ReplaceAll(o, "pick", pick))
	}
	if len(outs) == 0 {
		fmt.Fprintf(&g.c, "  grow(3);\n")
	}
	// The arguments again, after the stack moved.
	fmt.Fprintf(&g.c, "  uint64_t first = h; h = %d;\n", id)
	fold()
	fmt.Fprintf(&g.c, "  if (h != first) goc_gostruct_bad = %d;\n", id)
	// Through a pointer that was not corrected this writes the old stack.
	for i, p := range ps {
		leaf(p, fmt.Sprintf("a%d", i), func(t typ, e string) {
			if t.kind == "ptr" {
				fmt.Fprintf(&g.c, "  if (%s) ++*%s;\n", e, e)
			}
		})
	}
	if ret.kind != "void" {
		fmt.Fprintf(&g.c, "  return r;\n")
	} else {
		fmt.Fprintf(&g.c, "  goc_gostruct_last = h;\n")
	}
	fmt.Fprintf(&g.c, "}\n\n")

	// Go
	res := ret.goT
	fmt.Fprintf(&g.g, "//go:noescape\nfunc f%d(%s) %s\n\n", id, strings.Join(gp, ", "), res)
	fmt.Fprintf(&g.g, "func test%d(x *rng) bool {\n", id)
	// Half of the pointers are to variables of this function, on its stack.
	var after strings.Builder
	cells := 0
	for i, p := range ps {
		fmt.Fprintf(&g.g, "\tvar a%d %s\n", i, p.goT)
		leaf(p, fmt.Sprintf("a%d", i), func(t typ, e string) {
			switch t.kind {
			case "bool":
				fmt.Fprintf(&g.g, "\t%s = x.next()&1 != 0\n", e)
			case "float":
				fmt.Fprintf(&g.g, "\t%s = %s(int64(x.next() >> 50))\n", e, t.goT)
			case "ptr":
				cells++
				if cells%2 == 0 {
					fmt.Fprintf(&g.g, "\t%s = x.ptr()\n", e)
				} else {
					fmt.Fprintf(&g.g, "\tc%d := int64(x.next())\n\t%s = &c%d\n", cells, e, cells)
				}
				fmt.Fprintf(&after, "\tif deref(%s) != old%d+b2i(%s != nil) {\n\t\tprintln(\"f%d: *%s\")\n\t\treturn false\n\t}\n", e, cells, e, id, e)
				fmt.Fprintf(&g.g, "\told%d := deref(%s)\n", cells, e)
			default:
				fmt.Fprintf(&g.g, "\t%s = %s(x.next())\n", e, t.goT)
			}
		})
	}
	fmt.Fprintf(&g.g, "\th := uint64(%d)\n", id)
	for i, p := range ps {
		leaf(p, fmt.Sprintf("a%d", i), func(t typ, e string) {
			switch t.kind {
			case "bool":
				e = "b2i(" + e + ")"
			case "ptr":
				e = "deref(" + e + ")"
			}
			fmt.Fprintf(&g.g, "\th = h*31 + uint64(int64(%s))\n", e)
		})
	}
	if ret.kind == "void" {
		fmt.Fprintf(&g.g, "\tf%d(%s)\n%s\treturn last() == h\n}\n\n", id, strings.Join(args, ", "), after.String())
		return
	}
	fmt.Fprintf(&g.g, "\t_ = h\n\tvar w %s\n", ret.goT)
	k = 0
	leaf(ret, "w", func(t typ, e string) {
		k++
		switch t.kind {
		case "bool":
			fmt.Fprintf(&g.g, "\t%s = (h>>%d)&1 != 0\n", e, k%40)
		case "float":
			fmt.Fprintf(&g.g, "\t%s = %s(int64((h >> %d) & 1023))\n", e, t.goT, k%40)
		case "ptr":
			if pick != "0" {
				fmt.Fprintf(&g.g, "\t%s = %s\n", e, pick)
			}
		default:
			fmt.Fprintf(&g.g, "\t%s = %s(h * %d)\n", e, t.goT, 2*k+1)
		}
	})
	fmt.Fprintf(&g.g, "\tr := f%d(%s)\n%s\tif r != w {\n\t\tprintln(\"f%d: result\")\n\t}\n\treturn r == w\n}\n\n",
		id, strings.Join(args, ", "), after.String(), id)
}

func main() {
	seed := flag.Int64("seed", 1, "")
	n := flag.Int("n", 80, "functions")
	flag.Parse()
	g := &gen{r: rand.New(rand.NewSource(*seed))}
	g.c.WriteString(`// Code generated by gen; DO NOT EDIT.
#include "goc.h"
#include <stdint.h>

static int goc_gostruct_bad;
static uint64_t goc_gostruct_last;
int gostruct_bad(void) { return goc_gostruct_bad; }
uint64_t gostruct_last(void) { return goc_gostruct_last; }

__attribute__((noinline)) static int grow(int n) {
  volatile char b[256];
  b[n & 255] = (char)n;
  return n <= 0 ? b[0] : grow(n - 1) + 1;
}

`)
	g.g.WriteString("// Code generated by gen; DO NOT EDIT.\n\npackage main\n\n")
	for i := 1; i <= *n; i++ {
		g.fn(i)
	}
	g.g.WriteString("var tests = []func(*rng) bool{\n")
	for i := 1; i <= *n; i++ {
		fmt.Fprintf(&g.g, "\ttest%d,\n", i)
	}
	g.g.WriteString("}\n")
	for f, s := range map[string]string{"funcs.c": g.c.String(), "funcs.go": g.g.String()} {
		if err := os.WriteFile(filepath.Join(flag.Arg(0), f), []byte(s), 0o644); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
	}
}
