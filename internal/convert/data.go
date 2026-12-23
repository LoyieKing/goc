package convert

import (
	"debug/elf"
	"fmt"
	"sort"
	"strings"

	"github.com/LoyieKing/goc/internal/goobj"
)

func isDataSection(name string) bool {
	for _, p := range []string{".rodata", ".data", ".bss", ".sdata", ".sbss", ".tdata", ".tbss"} {
		if strings.HasPrefix(name, p) {
			return true
		}
	}
	return false
}

// setAlign gives ls, what is at off in section sc, its alignment if the Go
// linker would not: that aligns data by its size, to 32 at most. ELF has the
// alignment of a section only; that of off limits it.
func setAlign(ls *goobj.Sym, sc *elf.Section, off, size uint64) {
	align := uint64(1)
	for align < sc.Addralign && off%(2*align) == 0 {
		align *= 2
	}
	bySize := uint64(32)
	for bySize > size && bySize > 1 {
		bySize /= 2
	}
	if align > bySize {
		ls.Align = int32(align)
	}
}

// emitData copies the program data: one Go symbol per named global (other
// objects reference it by name) and one per allocated data section for the
// rest. C data holds C pointers, not Go pointers, so all of it is NOPTR.
func (c *converter) emitData() error {
	ctxt := c.ctxt
	secs := c.ef.Sections
	ranges := map[int]spans{}
	// A static variable that also has a global name: references to it are
	// relative to the section and must find the global symbol.
	static := map[place]bool{}
	for _, es := range c.syms {
		if p, ok := atPlace(es); ok && elf.ST_BIND(es.Info) == elf.STB_LOCAL {
			static[p] = true
		}
	}
	for i, es := range c.syms {
		sec := int(es.Section)
		if es.Section == elf.SHN_UNDEF || es.Section >= elf.SHN_LORESERVE || sec >= len(secs) || es.Size == 0 || es.Name == "" || c.isText(sec) {
			continue
		}
		if ty := elf.ST_TYPE(es.Info); ty != elf.STT_OBJECT && ty != elf.STT_NOTYPE {
			continue
		}
		if b := elf.ST_BIND(es.Info); b != elf.STB_GLOBAL && b != elf.STB_WEAK {
			continue
		}
		sc := secs[sec]
		if sc.Flags&elf.SHF_ALLOC == 0 {
			continue
		}
		name, fl, define := c.dataName(es)
		ls := ctxt.Lookup(name)
		if !define {
			c.dataSym[i] = ls
			if c.alias[es.Name] == "" {
				ranges[sec] = append(ranges[sec], span{es.Value, es.Value + es.Size, nil})
			}
			continue
		}
		setAlign(ls, sc, es.Value, es.Size)
		if sc.Type == elf.SHT_NOBITS {
			if err := ctxt.Globl(ls, int64(es.Size), fl); err != nil {
				return err
			}
		} else {
			b, err := sc.Data()
			if err != nil {
				return err
			}
			if es.Value+es.Size > uint64(len(b)) {
				continue
			}
			ls.Kind = "SDATA"
			if err := ctxt.Globl(ls, int64(es.Size), fl); err != nil {
				return err
			}
			ls.WriteBytes(0, b[es.Value:es.Value+es.Size])
		}
		c.dataSym[i] = ls
		ranges[sec] = append(ranges[sec], span{es.Value, es.Value + es.Size, ls})
		if static[place{es.Section, es.Value}] {
			c.shared[sec] = append(c.shared[sec], span{es.Value, es.Value + es.Size, ls})
		}
	}
	for _, r := range ranges {
		r.sort()
	}
	for _, r := range c.shared {
		r.sort()
	}
	for i, sc := range secs {
		if sc.Flags&elf.SHF_ALLOC == 0 || c.isText(i) || sc.Size == 0 ||
			(sc.Type != elf.SHT_PROGBITS && sc.Type != elf.SHT_NOBITS) || !isDataSection(sc.Name) {
			continue
		}
		ls := ctxt.Lookup("goc.data." + c.pkg + "." + c.tu + "." + sanitize(sc.Name))
		setAlign(ls, sc, 0, sc.Size)
		if sc.Type == elf.SHT_NOBITS {
			if err := ctxt.Globl(ls, int64(sc.Size), goobj.NOPTR); err != nil {
				return err
			}
		} else {
			b, err := sc.Data()
			if err != nil {
				return err
			}
			fl := goobj.RODATA | goobj.DUPOK
			if sc.Flags&elf.SHF_WRITE != 0 {
				ls.Kind = "SDATA"
				fl = goobj.NOPTR
			}
			if err := ctxt.Globl(ls, int64(len(b)), fl); err != nil {
				return err
			}
			ls.WriteBytes(0, b)
		}
		c.secSym[i] = ls
	}

	// Jump tables: LLVM emits `.long case - table` as R_X86_64_PC32 against
	// the text section with addend case + (field - table). Each table base
	// is the target of a PC-relative code reference; recover the case
	// address from it before resolving the function.
	type tableBase struct {
		sec   int
		off   uint64
		owner *goobj.Sym
	}
	var codeRels []struct {
		sec int
		r   rela
	}
	for _, sec := range c.textSecs() {
		rs, err := c.relas(sec)
		if err != nil {
			return err
		}
		for _, r := range rs {
			codeRels = append(codeRels, struct {
				sec int
				r   rela
			}{sec, r})
		}
	}
	for _, i := range sortedKeys(c.secSym) {
		ls := c.secSym[i]
		rs, err := c.relas(i)
		if err != nil {
			return err
		}
		if len(rs) == 0 {
			continue
		}
		for int64(len(ls.P)) < ls.Size {
			ls.WriteInt(int64(len(ls.P)), 1, 0)
		}
		pcTextAt := map[uint64]bool{}
		for _, r := range rs {
			if !c.arm64 && elf.R_X86_64(r.Type) == elf.R_X86_64_PC32 && r.Sym > 0 && int(r.Sym-1) < len(c.syms) && c.isText(int(c.syms[r.Sym-1].Section)) {
				pcTextAt[r.Off] = true
			}
		}
		var tables []tableBase
		for _, cr := range codeRels {
			r := cr.r
			if c.arm64 || elf.R_X86_64(r.Type) != elf.R_X86_64_PC32 || r.Sym == 0 || int(r.Sym-1) >= len(c.syms) {
				continue
			}
			es := c.syms[r.Sym-1]
			if int(es.Section) != i {
				continue
			}
			base := int64(es.Value) + r.Add + 4
			if base < 0 || !pcTextAt[uint64(base)] {
				continue
			}
			owner, _ := c.resolveText(cr.sec, int64(r.Off))
			if owner == nil {
				return fmt.Errorf("jump table %s+%#x has no owning function", secs[i].Name, base)
			}
			tables = append(tables, tableBase{cr.sec, uint64(base), owner})
		}
		sort.Slice(tables, func(a, b int) bool { return tables[a].off < tables[b].off })
		for j := 1; j < len(tables); j++ {
			if tables[j-1].off == tables[j].off && tables[j-1].owner != tables[j].owner {
				return fmt.Errorf("jump table %s+%#x has two owners", secs[i].Name, tables[j].off)
			}
		}
		for _, r := range rs {
			var target *goobj.Sym
			var add int64
			var ename string
			switch {
			case pcTextAt[r.Off]:
				j := sort.Search(len(tables), func(j int) bool { return tables[j].off > r.Off }) - 1
				if j < 0 {
					return fmt.Errorf("no base for jump table entry %s+%#x", secs[i].Name, r.Off)
				}
				idx := int64(r.Off - tables[j].off)
				es := c.syms[r.Sym-1]
				actual := int64(es.Value) + r.Add - idx
				if actual < 0 {
					return fmt.Errorf("negative jump table target %s+%#x", secs[i].Name, r.Off)
				}
				var delta int64
				target, delta = c.resolveText(int(es.Section), actual)
				if target != tables[j].owner {
					return fmt.Errorf("jump table %s+%#x targets another function than its owner", secs[i].Name, r.Off)
				}
				// Go's R_PCREL subtracts the field address+4; keep the
				// word equal to case - table.
				add, ename = delta+idx+4, target.Name
			case r.Sym == 0:
				target, add, ename = ls, r.Add, secs[i].Name
			default:
				target, add, ename = c.resolveTarget(r)
			}
			if target == nullSym {
				continue // the bytes are 0 already
			}
			if target == nil {
				return fmt.Errorf("data reloc at %s+%#x: unresolved %q", secs[i].Name, r.Off, ename)
			}
			host, off := ls, int64(r.Off)
			if nr, ok := ranges[i].at(r.Off); ok {
				host, off = nr.sym, int64(r.Off-nr.start)
			}
			if host == nil {
				continue
			}
			var typ string
			siz := uint8(4)
			if c.arm64 {
				var ok bool
				if typ, siz, ok = arm64DataReloc(r.Type); !ok {
					return fmt.Errorf("unsupported arm64 data reloc type %d in %s at %#x", r.Type, secs[i].Name, r.Off)
				}
				host.AddRel(goobj.Reloc{Off: int32(off), Siz: siz, Type: typ, Add: add, Sym: target})
				continue
			}
			d, ok := gv.X86Data[elf.R_X86_64(r.Type)]
			if !ok {
				return fmt.Errorf("unsupported data reloc type %d in %s at %#x", r.Type, secs[i].Name, r.Off)
			}
			typ, siz = d.Type, d.Siz
			host.AddRel(goobj.Reloc{Off: int32(off), Siz: siz, Type: typ, Add: add, Sym: target})
		}
	}
	return nil
}
