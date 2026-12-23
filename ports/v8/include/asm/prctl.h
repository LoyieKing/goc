// arch_prctl's codes on x86-64 (Linux user API); V8 defines the one it uses
// if it is not here.
#pragma once
#define ARCH_SET_GS 0x1001
#define ARCH_SET_FS 0x1002
#define ARCH_GET_FS 0x1003
#define ARCH_GET_GS 0x1004
