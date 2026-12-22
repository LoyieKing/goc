/* Part of libc_shim.c, which includes it; not compiled on its own.
 * pthread mutex / cond / once for goroutines. The lock words live in the C
 * objects; a goroutine that has to wait parks in Go (linuxabi/futex.go), so
 * it never blocks its thread. All-zero objects are the static initializers. */

__go_extern("main.gocGoFutexWait")
int32_t goc_x_FutexWait(uint32_t *word, uint32_t value, int64_t timeout_ns);
__go_extern("main.gocGoFutexWake")
void goc_x_FutexWake(uint32_t *word, int32_t count);

#define GOC_ETIMEDOUT 110

/* 0 free, 1 locked, 2 locked with waiters. */
int goc_pthread_mutex_lock(void *m) {
  uint32_t *w = (uint32_t *)m, c = 0;
  if (__atomic_compare_exchange_n(w, &c, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
    return 0;
  while (__atomic_exchange_n(w, 2, __ATOMIC_ACQUIRE) != 0)
    goc_x_FutexWait(w, 2, -1);
  return 0;
}
int goc_pthread_mutex_unlock(void *m) {
  uint32_t *w = (uint32_t *)m;
  if (__atomic_exchange_n(w, 0, __ATOMIC_RELEASE) == 2)
    goc_x_FutexWake(w, 1);
  return 0;
}
int goc_pthread_mutex_init(void *m, const void *a) {
  (void)a;
  __atomic_store_n((uint32_t *)m, 0, __ATOMIC_RELAXED);
  return 0;
}
int goc_pthread_mutex_destroy(void *m) { (void)m; return 0; }

/* 0 not run, 1 running, 2 done. */
int goc_pthread_once(void *o, void (*f)(void)) {
  uint32_t *w = (uint32_t *)o, c = 0;
  if (__atomic_load_n(w, __ATOMIC_ACQUIRE) == 2)
    return 0;
  if (__atomic_compare_exchange_n(w, &c, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_ACQUIRE)) {
    if (f)
      f();
    __atomic_store_n(w, 2, __ATOMIC_RELEASE);
    goc_x_FutexWake(w, INT32_MAX);
    return 0;
  }
  while (__atomic_load_n(w, __ATOMIC_ACQUIRE) != 2)
    goc_x_FutexWait(w, 1, -1);
  return 0;
}
int pthread_once(void *o, void (*f)(void)) { return goc_pthread_once(o, f); }

/* Word 0 counts signals; word 1 is the clock of timed waits. A waiter that
 * reads the count under the mutex cannot miss a later signal. */
int goc_pthread_condattr_init(void *a) { *(int32_t *)a = 0; return 0; }
int goc_pthread_condattr_destroy(void *a) { (void)a; return 0; }
int goc_pthread_condattr_setclock(void *a, int c) { *(int32_t *)a = c; return 0; }
int goc_pthread_cond_init(void *c, const void *a) {
  __atomic_store_n((uint32_t *)c, 0, __ATOMIC_RELAXED);
  ((int32_t *)c)[1] = a ? *(const int32_t *)a : 0;
  return 0;
}
int goc_pthread_cond_destroy(void *c) { (void)c; return 0; }
static int gh_cond_wake(void *c, int32_t count) {
  __atomic_add_fetch((uint32_t *)c, 1, __ATOMIC_RELEASE);
  goc_x_FutexWake((uint32_t *)c, count);
  return 0;
}
int goc_pthread_cond_signal(void *c) { return gh_cond_wake(c, 1); }
int goc_pthread_cond_broadcast(void *c) { return gh_cond_wake(c, INT32_MAX); }
static int gh_cond_wait(void *c, void *m, int64_t timeout_ns) {
  uint32_t seq = __atomic_load_n((uint32_t *)c, __ATOMIC_RELAXED);
  goc_pthread_mutex_unlock(m);
  int timed_out = goc_x_FutexWait((uint32_t *)c, seq, timeout_ns);
  goc_pthread_mutex_lock(m);
  return timed_out ? GOC_ETIMEDOUT : 0;
}
int goc_pthread_cond_wait(void *c, void *m) { return gh_cond_wait(c, m, -1); }

typedef struct { int64_t sec; int64_t nsec; } goc_go_timespec;
__go_extern("main.gocGoClockGettime")
goc_go_timespec goc_x_ClockGettime(int64_t clk);

int goc_pthread_cond_timedwait(void *c, void *m, const void *t) {
  goc_go_timespec now = goc_x_ClockGettime(((int32_t *)c)[1]);
  const goc_go_timespec *until = (const goc_go_timespec *)t;
  int64_t sec = until->sec - now.sec;
  if (sec > INT64_MAX / 1000000000 - 1)
    return gh_cond_wait(c, m, -1);
  int64_t ns = sec * 1000000000 + (until->nsec - now.nsec);
  return gh_cond_wait(c, m, ns > 0 ? ns : 0);
}
