/* musl keeps what belongs to a thread in struct pthread and finds it through
 * the thread pointer. Here a goroutine is the thread, and the thread pointer
 * is Go's: the struct is found by goroutine (src/thread.c). A call never
 * changes goroutines, so one result is good for a whole function. */
hidden struct __pthread *__goc_self(void) __attribute__((const));
static inline uintptr_t __get_tp(void) { return (uintptr_t)__goc_self(); }

#if defined(__x86_64__)
#define MC_PC gregs[REG_RIP]
#endif
