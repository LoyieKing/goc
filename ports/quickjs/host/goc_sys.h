/* The Linux x86-64 syscall ABI the QuickJS host is written against: the
 * syscall numbers, flag values, struct layouts and -errno results of
 * linux/amd64.
 *
 * On linux/amd64 goc_sys6 is the raw `syscall` instruction. On every other
 * target (arm64, darwin) it calls Go through a __go_extern stub, and
 * ports/quickjs/linuxabi implements the same numbers with the same
 * layouts on the host OS. The C callers do not change between the two.
 *
 * __go_extern stubs are global symbols, so each translation unit names its
 * own: define GOC_SYS_TU (an identifier) before including this header. */
#ifndef GOC_QJS_SYS_H
#define GOC_QJS_SYS_H

#include <stdint.h>
#include "../../../include/goc.h"

#if defined(__x86_64__) && !defined(GOC_QJS_DARWIN)
#define GOC_QJS_RAW_SYSCALL 1
static inline long goc_sys6(long nr, long a1, long a2, long a3, long a4,
                            long a5, long a6) {
  long result;
  register long r10 __asm__("r10") = a4;
  register long r8 __asm__("r8") = a5;
  register long r9 __asm__("r9") = a6;
  __asm__ volatile("syscall"
                   : "=a"(result)
                   : "a"(nr), "D"(a1), "S"(a2), "d"(a3), "r"(r10), "r"(r8),
                     "r"(r9)
                   : "rcx", "r11", "memory");
  return result;
}
#else
#ifndef GOC_SYS_TU
#error "define GOC_SYS_TU before including goc_sys.h"
#endif
#define GOC_SYS_CAT2(a, b) a##b
#define GOC_SYS_CAT(a, b) GOC_SYS_CAT2(a, b)
#define goc_x_LinuxSyscall GOC_SYS_CAT(goc_x_LinuxSyscall_, GOC_SYS_TU)
__go_extern("main.gocGoLinuxSyscall")
int64_t goc_x_LinuxSyscall(int64_t nr, int64_t a1, int64_t a2, int64_t a3,
                           int64_t a4, int64_t a5, int64_t a6);
static inline long goc_sys6(long nr, long a1, long a2, long a3, long a4,
                            long a5, long a6) {
  return (long)goc_x_LinuxSyscall(nr, a1, a2, a3, a4, a5, a6);
}
#endif

static inline long goc_sys0(long nr) { return goc_sys6(nr, 0, 0, 0, 0, 0, 0); }
static inline long goc_sys1(long nr, long a1) {
  return goc_sys6(nr, a1, 0, 0, 0, 0, 0);
}
static inline long goc_sys2(long nr, long a1, long a2) {
  return goc_sys6(nr, a1, a2, 0, 0, 0, 0);
}
static inline long goc_sys3(long nr, long a1, long a2, long a3) {
  return goc_sys6(nr, a1, a2, a3, 0, 0, 0);
}
static inline long goc_sys4(long nr, long a1, long a2, long a3, long a4) {
  return goc_sys6(nr, a1, a2, a3, a4, 0, 0);
}

#endif
