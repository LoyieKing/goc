package lower

import (
	"fmt"
	"sort"
	"strings"
)

// emitGoExternTables writes the .goc.* records of the C → Go stubs: pcsp
// so a morestack in the Go callee can unwind and copy the stub's frame.
// A stub has no Go-visible arguments (its caller is C; the Go callee's own
// maps cover the argument area). Its locals hold raw stack addresses a
// copy must adjust: the saved X29 on arm64 (varp-8, as in the Go → C
// thunks) and the saved sret pointer, which may point into the C caller's
// frame.
func emitGoExternTables(a abiSet, xs []goExtern) (string, error) {
	if len(xs) == 0 {
		return "", nil
	}
	a64 := a.arch == "arm64"
	var b strings.Builder
	strs := map[string]int{}
	var list []string
	ref := func(s string) string {
		i, ok := strs[s]
		if !ok {
			i = len(list)
			strs[s] = i
			list = append(list, s)
		}
		return fmt.Sprintf(".Lgocx_s%d-.Lgoc_strtab", i)
	}
	rec := 0
	begin := func() string {
		l := fmt.Sprintf(".Lgocx_q%d", rec)
		rec++
		fmt.Fprintf(&b, "%s:\n\t.uleb128 %se-%sb\n%sb:\n", l, l, l, l)
		return l
	}
	end := func(l string) { fmt.Fprintf(&b, "%se:\n", l) }
	uleb := func(v any) { fmt.Fprintf(&b, "\t.uleb128 %v\n", v) }
	u8 := func(v int) { fmt.Fprintf(&b, "\t.byte %d\n", v) }

	// The frame below varp (x86-64: BP = entry SP - 8; arm64: entry SP - 8)
	// and the stack-address slots in it, as bytes below varp.
	type frameInfo struct {
		size, nlocals int
		slots         []int
	}
	fs := make([]frameInfo, len(xs))
	for i, x := range xs {
		f := frameInfo{size: 8 + x.Frame, nlocals: x.Frame / 8}
		top := x.Frame // varp is the frame top on x86-64 (after pushq)
		if a64 {
			f.size = x.Frame
			f.nlocals = (x.Frame - 8) / 8
			top = x.Frame - 8
			f.slots = append(f.slots, 8) // the saved X29
		}
		if x.Plan.Sret >= 0 {
			f.slots = append(f.slots, top-(x.ScratchBase+x.Plan.Sret))
		}
		sort.Ints(f.slots)
		fs[i] = f
	}

	if a64 {
		b.WriteString("// .goc.* records of the arm64 C → Go stubs (lower go_extern)\n")
	} else {
		b.WriteString("# .goc.* records of the C → Go stubs (lower go_extern)\n")
	}
	pcv := make([]string, len(xs))
	b.WriteString("\t.section .goc.pcvalue,\"\",%progbits\n")
	for i, x := range xs {
		l := begin()
		pcv[i] = l
		at := func(lbl string, v int) {
			fmt.Fprintf(&b, "\t.uleb128 .Lgocx_%s%d-%s\n\t.sleb128 %d\n", lbl, i, x.CName, v)
		}
		uleb(1)
		u8(1) // SP_DELTA
		uleb(5)
		uleb(0)
		fmt.Fprintf(&b, "\t.sleb128 0\n")
		if a64 {
			at("p", 16) // after the X29/X30 push
			at("a", x.Frame)
			at("m", 16)
		} else {
			at("p", 8) // after pushq %rbp
			at("a", 8+x.Frame)
			at("m", 8)
		}
		at("o", 0)
		end(l)
	}

	gc := make([]string, len(xs))
	b.WriteString("\t.section .goc.gcmaps,\"\",%progbits\n")
	for i, x := range xs {
		f := fs[i]
		locals := make([]byte, (f.nlocals+7)/8)
		for _, o := range f.slots {
			if o < 8 || o%8 != 0 || o/8 > f.nlocals {
				return "", fmt.Errorf("go_extern: %s: stack slot varp-%d outside the frame", x.CName, o)
			}
			bit := f.nlocals - o/8
			locals[bit/8] |= 1 << (bit % 8)
		}
		l := begin()
		gc[i] = l
		uleb(0) // nargs
		uleb(f.nlocals)
		uleb(1)
		uleb(fmt.Sprintf(".Lgocx_r%d-%s", i, x.CName))
		for _, v := range locals {
			u8(int(v))
		}
		uleb(0) // ncolor
		end(l)
	}

	b.WriteString("\t.section .goc.funcs,\"\",%progbits\n")
	for i, x := range xs {
		f := fs[i]
		l := begin()
		uleb(ref(x.CName))
		uleb(fmt.Sprintf(".Lgocx_e%d-%s", i, x.CName))
		uleb(f.size) // frame
		uleb(0)      // arg_size: C callers only
		u8(0)        // ABI0: callable from C
		u8(1)        // kind: ABI wrapper
		uleb(4 | 8)  // nosplit | has_frame_pointer
		u8(0)
		uleb(0)
		uleb(0)
		uleb(pcv[i] + "-.Lgoc_pcvbase+1")
		uleb(gc[i] + "-.Lgoc_gcbase+1")
		uleb(0)
		uleb(0) // sysv_ptr_regs
		uleb(len(f.slots))
		for _, o := range f.slots {
			uleb(o)
		}
		end(l)
	}

	b.WriteString("\t.section .goc.wrappers,\"\",%progbits\n")
	for _, x := range xs {
		if x.FuncVal {
			continue // no Go symbol: the callee is whatever the value holds
		}
		l := begin()
		uleb(ref(x.CName))
		uleb(ref(x.GoSym + ".goabi"))
		u8(2) // from the C ABI
		u8(1) // to ABIInternal
		uleb(len(x.Plan.Spills))
		for _, sp := range x.Plan.Spills {
			uleb(ref(sp.Reg))
			uleb(sp.Off)
			uleb(sp.Size)
			if sp.Ptr {
				u8(1)
			} else {
				u8(0)
			}
		}
		uleb(0)
		end(l)
	}

	b.WriteString("\t.section .goc.relocs,\"\",%progbits\n")
	for i, x := range xs {
		if x.FuncVal {
			continue // an indirect call
		}
		l := begin()
		uleb(ref(x.CName))
		if a64 {
			uleb(fmt.Sprintf(".Lgocx_c%d-%s", i, x.CName))
			u8(4)
			u8(11) // ARM64_CALL26: on the BL itself
			uleb(ref(x.GoSym + ".goabi"))
			fmt.Fprintf(&b, "\t.sleb128 0\n")
		} else {
			uleb(fmt.Sprintf(".Lgocx_r%d-4-%s", i, x.CName))
			u8(4)
			u8(1) // CALL
			uleb(ref(x.GoSym + ".goabi"))
			fmt.Fprintf(&b, "\t.sleb128 -4\n")
		}
		u8(0)
		end(l)
	}

	b.WriteString("\t.section .goc.strtab,\"\",%progbits\n")
	for i, s := range list {
		fmt.Fprintf(&b, ".Lgocx_s%d:\n\t.asciz %q\n", i, s)
	}
	return b.String(), nil
}
