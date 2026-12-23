package gocobj

import (
	"bytes"
	"debug/elf"
	"encoding/binary"
	"testing"
)

// An object with more sections than a symbol's 16-bit field can name, made
// small: the symbols say SHN_XINDEX, the indexes are in .symtab_shndx.
func TestELFSymbolsExtendedIndex(t *testing.T) {
	names := []byte("\x00f\x00g\x00a\x00")
	strs := []byte("\x00.text.f\x00.text.g\x00.rela.text.g\x00.symtab\x00.symtab_shndx\x00.strtab\x00")
	name := func(s string) uint32 { return uint32(bytes.Index(strs, []byte(s+"\x00"))) }
	put := func(vs ...any) []byte {
		var b bytes.Buffer
		for _, v := range vs {
			if err := binary.Write(&b, binary.LittleEndian, v); err != nil {
				t.Fatal(err)
			}
		}
		return b.Bytes()
	}
	fun := elf.ST_INFO(elf.STB_GLOBAL, elf.STT_FUNC)
	syms := put(elf.Sym64{},
		elf.Sym64{Name: 1, Info: fun, Shndx: uint16(elf.SHN_XINDEX), Size: 1},
		elf.Sym64{Name: 3, Info: fun, Shndx: uint16(elf.SHN_XINDEX), Size: 1},
		elf.Sym64{Name: 5, Info: elf.ST_INFO(elf.STB_GLOBAL, elf.STT_NOTYPE), Shndx: uint16(elf.SHN_ABS)})
	secs := []struct {
		h    elf.Section64
		data []byte
	}{
		{},
		{elf.Section64{Name: name(".text.f"), Type: uint32(elf.SHT_PROGBITS)}, []byte{0xc3}},
		{elf.Section64{Name: name(".text.g"), Type: uint32(elf.SHT_PROGBITS)}, []byte{0xc3}},
		{elf.Section64{Name: name(".rela.text.g"), Type: uint32(elf.SHT_RELA), Link: 4, Info: 2, Entsize: 24}, nil},
		{elf.Section64{Name: name(".symtab"), Type: uint32(elf.SHT_SYMTAB), Link: 6, Info: 1, Entsize: 24}, syms},
		{elf.Section64{Name: name(".symtab_shndx"), Type: uint32(elf.SHT_SYMTAB_SHNDX), Link: 4, Entsize: 4}, put([]uint32{0, 1, 2, 0})},
		{elf.Section64{Name: name(".strtab"), Type: uint32(elf.SHT_STRTAB)}, names},
		{elf.Section64{Name: 0, Type: uint32(elf.SHT_STRTAB)}, strs},
	}
	var body, table []byte
	for _, s := range secs {
		s.h.Off, s.h.Size = uint64(64+len(body)), uint64(len(s.data))
		body = append(body, s.data...)
		table = append(table, put(s.h)...)
	}
	h := elf.Header64{Type: uint16(elf.ET_REL), Machine: uint16(elf.EM_X86_64), Version: 1, Ehsize: 64,
		Shoff: uint64(64 + len(body)), Shentsize: 64, Shnum: uint16(len(secs)), Shstrndx: uint16(len(secs) - 1)}
	copy(h.Ident[:], "\x7fELF\x02\x01\x01")
	ef, err := elf.NewFile(bytes.NewReader(append(append(put(h), body...), table...)))
	if err != nil {
		t.Fatal(err)
	}
	got, err := ELFSymbols(ef)
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != 3 || got[0].Section != 1 || got[1].Section != 2 {
		t.Errorf("sections of f and g: %v, want 1 and 2", got)
	}
	if int(got[2].Section) < len(ef.Sections) {
		t.Errorf("SHN_ABS became section %d", got[2].Section)
	}
	if r := ELFRelas(ef); len(r) != 1 || r[2] != ef.Sections[3] {
		t.Errorf("relocation sections: %v", r)
	}
}
