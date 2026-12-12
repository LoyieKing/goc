//go:build linux

#include "textflag.h"

// One trampoline slot, 16 bytes: lea 4089(%rip),%r11 (the slot's data
// entry, blockBytes past the slot); jmp *8(%r11); int3 padding. Every slot
// is the same bytes, so any page of the run is a page of slots.
#define SLOT LONG $0xf91d8d4c; LONG $0x4100000f; LONG $0xcc0863ff; LONG $0xcccccccc
#define S4 SLOT; SLOT; SLOT; SLOT
#define S16 S4; S4; S4; S4
#define S64 S16; S16; S16; S16
#define S256 S64; S64; S64; S64

// trampTemplate: 513 slots (templateBytes). Never called; its pages are
// mapped as trampoline code (tramp.go).
TEXT ·trampTemplate(SB), NOSPLIT|NOFRAME, $0-0
	S256
	S256
	SLOT

TEXT ·templatePC(SB), NOSPLIT, $0-8
	LEAQ	·trampTemplate(SB), AX
	MOVQ	AX, ret+0(FP)
	RET
