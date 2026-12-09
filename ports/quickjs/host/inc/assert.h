/* Minimal assert.h: the port builds with -DNDEBUG everywhere. */
#ifndef GOC_INC_ASSERT_H
#define GOC_INC_ASSERT_H
#undef assert
#ifdef NDEBUG
#define assert(e) ((void)0)
#else
#define assert(e) ((e) ? (void)0 : __builtin_trap())
#endif
#endif
