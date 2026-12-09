/* Minimal ctype.h: ASCII-only inline implementations, no libc call. */
#ifndef GOC_INC_CTYPE_H
#define GOC_INC_CTYPE_H
static __inline int goc_isdigit(int c) { return (unsigned)c - '0' < 10u; }
static __inline int goc_isxdigit(int c) {
  return goc_isdigit(c) || ((unsigned)c | 32u) - 'a' < 6u;
}
static __inline int goc_islower(int c) { return (unsigned)c - 'a' < 26u; }
static __inline int goc_isupper(int c) { return (unsigned)c - 'A' < 26u; }
static __inline int goc_isalpha(int c) { return goc_islower(c) || goc_isupper(c); }
static __inline int goc_isalnum(int c) { return goc_isalpha(c) || goc_isdigit(c); }
static __inline int goc_isspace(int c) {
  return c == ' ' || (unsigned)c - '\t' < 5u;
}
static __inline int goc_isprint(int c) { return (unsigned)c - 0x20 < 0x5f; }
static __inline int goc_toupper(int c) { return goc_islower(c) ? c - 32 : c; }
static __inline int goc_tolower(int c) { return goc_isupper(c) ? c + 32 : c; }
#define isdigit(c) goc_isdigit(c)
#define isxdigit(c) goc_isxdigit(c)
#define islower(c) goc_islower(c)
#define isupper(c) goc_isupper(c)
#define isalpha(c) goc_isalpha(c)
#define isalnum(c) goc_isalnum(c)
#define isspace(c) goc_isspace(c)
#define isprint(c) goc_isprint(c)
#define toupper(c) goc_toupper(c)
#define tolower(c) goc_tolower(c)
#endif
