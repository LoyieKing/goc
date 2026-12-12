//go:build linux || darwin

#include "textflag.h"

// One trampoline slot, 16 bytes: adr x10, . ; add x10, x10, #0x10000 (the
// slot's data entry, blockBytes past the slot); ldr x11, [x10, #8];
// br x11. Every slot is the same instructions, so any page of the run is a
// page of slots.
#define SLOT WORD $0x1000000a; WORD $0x9140414a; WORD $0xf940054b; WORD $0xd61f0160
#define S4 SLOT; SLOT; SLOT; SLOT
#define S16 S4; S4; S4; S4
#define S64 S16; S16; S16; S16
#define S256 S64; S64; S64; S64
#define S1024 S256; S256; S256; S256

// trampTemplate: 2049 slots (templateBytes). Never called; its pages are
// mapped as trampoline code (tramp.go).
TEXT ·trampTemplate(SB), NOSPLIT|NOFRAME, $0-0
	S1024
	S1024
	SLOT

TEXT ·templatePC(SB), NOSPLIT, $0-8
	MOVD	$·trampTemplate(SB), R0
	MOVD	R0, ret+0(FP)
	RET
