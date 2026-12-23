package gocobj

import (
	"bytes"
	"debug/elf"
	"encoding/binary"
	"fmt"
	"io"
	"os"
)

// Open reads a .gocobj from disk.
func Open(path string) (*File, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	return Parse(f)
}

// Parse reads a .gocobj. It checks the encoding; Verify checks the meaning.
func Parse(ra io.ReaderAt) (*File, error) {
	ef, err := elf.NewFile(ra)
	if err != nil {
		return nil, err
	}
	sec := func(name string) ([]byte, error) {
		s := ef.Section(name)
		if s == nil {
			return nil, nil
		}
		return s.Data()
	}
	out := &File{Symbols: map[string]*Symbol{}, Text: map[string][]byte{},
		pcvStarts: map[uint64]bool{}, gcStarts: map[uint64]bool{}}

	hdr, err := sec(SecHeader)
	if err != nil {
		return nil, err
	}
	if hdr == nil {
		return nil, fmt.Errorf("not a gocobj: no %s section", SecHeader)
	}
	if len(hdr) < HeaderSize || string(hdr[:8]) != Magic {
		return nil, fmt.Errorf("%s: bad magic or size", SecHeader)
	}
	le := binary.LittleEndian
	out.Header.Major = le.Uint16(hdr[8:])
	out.Header.Minor = le.Uint16(hdr[10:])
	if out.Header.Major != Major {
		return nil, fmt.Errorf("gocobj major %d, reader supports %d", out.Header.Major, Major)
	}
	out.Header.Arch = hdr[12]
	out.Header.Flags = hdr[13]

	strtab, err := sec(SecStrtab)
	if err != nil {
		return nil, err
	}
	var strErr error
	str := func(off uint64) string {
		if off >= uint64(len(strtab)) {
			if off != 0 && strErr == nil {
				strErr = fmt.Errorf("strref %d out of range", off)
			}
			return ""
		}
		end := bytes.IndexByte(strtab[off:], 0)
		if end < 0 {
			strErr = fmt.Errorf("strref %d not terminated", off)
			return ""
		}
		return string(strtab[off : off+uint64(end)])
	}
	out.Header.Profile = str(uint64(le.Uint32(hdr[16:])))
	out.Header.Producer = str(uint64(le.Uint32(hdr[20:])))

	syms, err := ELFSymbols(ef)
	if err != nil && err != elf.ErrNoSymbols {
		return nil, err
	}
	for _, s := range syms {
		if s.Name == "" || elf.ST_TYPE(s.Info) == elf.STT_SECTION || elf.ST_TYPE(s.Info) == elf.STT_FILE {
			continue
		}
		e := out.Symbols[s.Name]
		if e == nil {
			e = &Symbol{Name: s.Name}
			out.Symbols[s.Name] = e
		}
		e.Count++
		e.Func = elf.ST_TYPE(s.Info) == elf.STT_FUNC
		e.Defined = s.Section != elf.SHN_UNDEF && int(s.Section) < len(ef.Sections)
		e.Size = s.Size
		e.Value = s.Value
		if e.Defined {
			e.Section = ef.Sections[s.Section].Name
			if e.Func && ef.Sections[s.Section].Type == elf.SHT_PROGBITS {
				if d, err := ef.Sections[s.Section].Data(); err == nil && s.Value+s.Size <= uint64(len(d)) {
					out.Text[s.Name] = d[s.Value : s.Value+s.Size]
				}
			}
		}
	}

	out.ELFRelocs = elfCallRelocs(ef, syms)

	files, _ := sec(SecFiles)
	if err := records(SecFiles, files, func(_ uint64, r *buf) error {
		out.Files = append(out.Files, str(r.uleb()))
		return nil
	}); err != nil {
		return nil, err
	}

	pcv := map[uint64][]PCTable{}
	b, _ := sec(SecPCValue)
	if err := records(SecPCValue, b, func(off uint64, r *buf) error {
		out.pcvStarts[off] = true
		n := r.uleb()
		var ts []PCTable
		for i := uint64(0); i < n && r.err == nil; i++ {
			t := PCTable{Kind: PCKind(r.u8())}
			c := r.uleb()
			if c > uint64(len(r.b)) {
				return errShort
			}
			for j := uint64(0); j < c && r.err == nil; j++ {
				e := PCEntry{r.uleb(), r.sleb()}
				// 1.4: a FILE/LINE/INL_INDEX row on an instruction that
				// emits no bytes shares its pc with the next row, which wins.
				if n := len(t.Entries); n > 0 && t.Entries[n-1].PC == e.PC && t.Kind.lineKind() {
					t.Entries[n-1] = e
					continue
				}
				t.Entries = append(t.Entries, e)
			}
			ts = append(ts, t)
		}
		pcv[off] = ts
		return nil
	}); err != nil {
		return nil, err
	}

	gcs := map[uint64]*GCMap{}
	b, _ = sec(SecGCMaps)
	if err := records(SecGCMaps, b, func(off uint64, r *buf) error {
		out.gcStarts[off] = true
		g := &GCMap{NArgs: r.uleb(), NLocals: r.uleb()}
		n := r.uleb()
		if n > uint64(len(r.b)) {
			return errShort
		}
		for i := uint64(0); i < n && r.err == nil; i++ {
			sp := Safepoint{PC: r.uleb()}
			sp.Args = r.bytes((g.NArgs + 7) / 8)
			sp.Locals = r.bytes((g.NLocals + 7) / 8)
			sp.Color = r.bytes(r.uleb())
			g.Safepoints = append(g.Safepoints, sp)
		}
		gcs[off] = g
		return nil
	}); err != nil {
		return nil, err
	}

	inls := map[uint64][]InlNode{}
	b, _ = sec(SecInlTree)
	if err := records(SecInlTree, b, func(off uint64, r *buf) error {
		n := r.uleb()
		if n > uint64(len(r.b)) {
			return errShort
		}
		var ns []InlNode
		for i := uint64(0); i < n && r.err == nil; i++ {
			ns = append(ns, InlNode{Parent: r.sleb(), File: r.uleb(), Line: r.uleb(), Func: str(r.uleb()),
				ParentPC: r.uleb(), StartLine: r.uleb()})
		}
		inls[off] = ns
		return nil
	}); err != nil {
		return nil, err
	}

	b, _ = sec(SecFuncs)
	if err := records(SecFuncs, b, func(_ uint64, r *buf) error {
		fn := Func{Name: str(r.uleb()), TextSize: r.uleb(), FrameSize: r.uleb(), ArgSize: r.uleb(),
			ABI: r.u8(), Kind: r.u8(), Flags: r.uleb(), FuncID: r.u8(), File: r.uleb(), StartLine: r.uleb()}
		fn.pcvOff = r.uleb()
		fn.gcOff = r.uleb()
		fn.inlOff = r.uleb() // 1.4; 0 before
		if len(r.b) > 0 {    // 1.1
			fn.SysvPtrRegs = r.uleb()
		}
		if len(r.b) > 0 { // 1.2
			for n := r.uleb(); n > 0 && r.err == nil; n-- {
				fn.SptrSlots = append(fn.SptrSlots, r.uleb())
			}
		}
		if fn.pcvOff != 0 {
			fn.PCValue = pcv[fn.pcvOff-1]
		}
		if fn.gcOff != 0 {
			fn.GC = gcs[fn.gcOff-1]
		}
		if fn.inlOff != 0 {
			fn.Inl = inls[fn.inlOff-1]
		}
		out.Funcs = append(out.Funcs, fn)
		return nil
	}); err != nil {
		return nil, err
	}

	b, _ = sec(SecStackmaps)
	if err := records(SecStackmaps, b, func(_ uint64, r *buf) error {
		sm := Stackmap{Func: str(r.uleb()), InsnOff: r.uleb(), ID: r.uleb()}
		for n := r.uleb(); n > 0 && r.err == nil; n-- {
			sm.Locs = append(sm.Locs, StackmapLoc{Type: r.u8(), Size: r.uleb(), Reg: r.uleb(), Off: r.sleb()})
		}
		out.Stackmaps = append(out.Stackmaps, sm)
		return nil
	}); err != nil {
		return nil, err
	}
	b, _ = sec(SecWrappers)
	if err := records(SecWrappers, b, func(_ uint64, r *buf) error {
		w := Wrapper{Sym: str(r.uleb()), Target: str(r.uleb()), FromABI: r.u8(), ToABI: r.u8()}
		for n := r.uleb(); n > 0 && r.err == nil; n-- {
			w.ArgSpills = append(w.ArgSpills, ArgSpill{Reg: str(r.uleb()), Off: r.uleb(), Size: r.uleb(), Ptr: r.u8() != 0})
		}
		for n := r.uleb(); n > 0 && r.err == nil; n-- {
			w.StackPtrArgs = append(w.StackPtrArgs, r.uleb())
		}
		out.Wrappers = append(out.Wrappers, w)
		return nil
	}); err != nil {
		return nil, err
	}
	b, _ = sec(SecRelocs)
	if err := records(SecRelocs, b, func(_ uint64, r *buf) error {
		out.Relocs = append(out.Relocs, Reloc{Func: str(r.uleb()), Offset: r.uleb(), Width: r.u8(),
			Kind: RelocKind(r.u8()), Target: str(r.uleb()), Addend: r.sleb(), Flags: r.u8()})
		return nil
	}); err != nil {
		return nil, err
	}

	b, _ = sec(SecData)
	if err := records(SecData, b, func(_ uint64, r *buf) error {
		d := Data{Name: str(r.uleb()), Size: r.uleb(), Log2Align: r.u8(), Flags: r.uleb(), NBits: r.uleb()}
		d.Bitmap = r.bytes((d.NBits + 7) / 8)
		out.Data = append(out.Data, d)
		return nil
	}); err != nil {
		return nil, err
	}
	if strErr != nil {
		return nil, fmt.Errorf("%s: %w", SecStrtab, strErr)
	}
	return out, nil
}

// elfCallRelocs indexes the 4-byte PC-relative relocations of every text
// section by "function+offset", where function is the enclosing STT_FUNC.
func elfCallRelocs(ef *elf.File, syms []elf.Symbol) map[string]string {
	out := map[string]string{}
	a64 := ef.Machine == elf.EM_AARCH64
	if ef.Machine != elf.EM_X86_64 && !a64 {
		return out
	}
	bySec := map[elf.SectionIndex][]elf.Symbol{}
	for _, y := range syms {
		if elf.ST_TYPE(y.Info) == elf.STT_FUNC {
			bySec[y.Section] = append(bySec[y.Section], y)
		}
	}
	relas := ELFRelas(ef)
	for si, s := range ef.Sections {
		if s.Flags&elf.SHF_EXECINSTR == 0 {
			continue
		}
		rs := relas[si]
		if rs == nil {
			continue
		}
		data, err := rs.Data()
		if err != nil {
			continue
		}
		funcs := bySec[elf.SectionIndex(si)]
		for i := 0; i+24 <= len(data); i += 24 {
			off := binary.LittleEndian.Uint64(data[i:])
			info := binary.LittleEndian.Uint64(data[i+8:])
			idx := info >> 32
			bias := int64(4) // x86 PC-relative fields count from their end
			if a64 {
				typ := elf.R_AARCH64(info & 0xffffffff)
				if typ != elf.R_AARCH64_CALL26 && typ != elf.R_AARCH64_JUMP26 {
					continue
				}
				bias = 0
			} else if typ := elf.R_X86_64(info & 0xffffffff); typ != elf.R_X86_64_PLT32 && typ != elf.R_X86_64_PC32 {
				continue
			}
			if idx == 0 || int(idx) > len(syms) {
				continue
			}
			target := syms[idx-1]
			name := target.Name
			if elf.ST_TYPE(target.Info) == elf.STT_SECTION {
				// A section-relative reference names the function there, or
				// before it: C++ code that rounds up the address of a function
				// adds a constant to it (or the first one, for a negative constant).
				at := int64(target.Value+binary.LittleEndian.Uint64(data[i+16:])) + bias
				name = ""
				best := int64(0)
				for _, y := range bySec[target.Section] {
					if v := int64(y.Value); name == "" || v <= at && (v > best || best > at) || at < v && v < best {
						name, best = y.Name, v
					}
				}
			}
			for _, f := range funcs {
				if off >= f.Value && off < f.Value+f.Size {
					out[fmt.Sprintf("%s+%d", f.Name, off-f.Value)] = name
				}
			}
		}
	}
	return out
}
