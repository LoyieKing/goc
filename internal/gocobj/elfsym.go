package gocobj

import "debug/elf"

// ELFSymbols is ef.Symbols with the section of every symbol as an index into
// ef.Sections. A symbol has 16 bits for it: with more than 65279 sections
// (one per function, one for its relocations) the index is in a section of
// its own, which debug/elf does not read. SHN_ABS, SHN_COMMON and the like
// become numbers that no section has.
func ELFSymbols(ef *elf.File) ([]elf.Symbol, error) {
	syms, err := ef.Symbols()
	if err != nil {
		return nil, err
	}
	var ext []byte
	for _, s := range ef.Sections {
		if s.Type == elf.SHT_SYMTAB_SHNDX {
			if ext, err = s.Data(); err != nil {
				return nil, err
			}
		}
	}
	for i := range syms {
		s := &syms[i].Section
		at := 4 * (i + 1) // Symbols leaves out the first, null symbol
		switch {
		case *s == elf.SHN_XINDEX && at+4 <= len(ext):
			*s = elf.SectionIndex(ef.ByteOrder.Uint32(ext[at:]))
		case *s >= elf.SHN_LORESERVE:
			*s += 1 << 30
		}
	}
	return syms, nil
}

// ELFRelas maps the index of a section to the section with its relocations.
func ELFRelas(ef *elf.File) map[int]*elf.Section {
	m := map[int]*elf.Section{}
	for _, s := range ef.Sections {
		if s.Type == elf.SHT_RELA {
			m[int(s.Info)] = s
		}
	}
	return m
}
