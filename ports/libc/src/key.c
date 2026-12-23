/* pthread keys. musl clears a deleted key in the list of all threads, which
 * goroutines have none of. Here each key counts its uses and a value records
 * the count it was stored under, so values of a deleted key are not found. */
#include "goc_libc.h"
#include "lock.h"
#include <threads.h>

struct value {
	void *v;
	unsigned long use;
};

static struct {
	void (*dtor)(void *);
	unsigned long use; /* odd while the key exists */
} keys[PTHREAD_KEYS_MAX];
static volatile int lock[1];

int __pthread_key_create(pthread_key_t *k, void (*dtor)(void *))
{
	LOCK(lock);
	for (int i = 0; i < PTHREAD_KEYS_MAX; i++)
		if (!(keys[i].use & 1)) {
			keys[i].dtor = dtor;
			__atomic_store_n(&keys[i].use, keys[i].use+1, __ATOMIC_RELEASE);
			UNLOCK(lock);
			*k = i;
			return 0;
		}
	UNLOCK(lock);
	return EAGAIN;
}
weak_alias(__pthread_key_create, pthread_key_create);

int __pthread_key_delete(pthread_key_t k)
{
	LOCK(lock);
	int ok = k < PTHREAD_KEYS_MAX && (keys[k].use & 1);
	if (ok) __atomic_store_n(&keys[k].use, keys[k].use+1, __ATOMIC_RELEASE);
	UNLOCK(lock);
	return ok ? 0 : EINVAL;
}
weak_alias(__pthread_key_delete, pthread_key_delete);

static void *get(pthread_key_t k)
{
	struct value *t = (void *)__pthread_self()->tsd;
	if (!t || k >= PTHREAD_KEYS_MAX) return 0;
	return t[k].use == __atomic_load_n(&keys[k].use, __ATOMIC_ACQUIRE) ? t[k].v : 0;
}
void *pthread_getspecific(pthread_key_t k) { return get(k); }
void *tss_get(tss_t k) { return get(k); }

static void at_goroutine_exit(void *unused) { __goc_run_key_dtors(); }

static int set(pthread_key_t k, const void *v)
{
	struct pthread *self = __pthread_self();
	if (k >= PTHREAD_KEYS_MAX || !(keys[k].use & 1)) return EINVAL;
	if (!self->tsd) {
		if (!v) return 0;
		self->tsd = calloc(PTHREAD_KEYS_MAX, sizeof(struct value));
		if (!self->tsd) return ENOMEM;
		/* pthread_create threads run the destructors themselves. For
		 * other goroutines the C++ runtime does, some time after the
		 * goroutine is gone. */
		__cxa_thread_atexit(at_goroutine_exit, 0, 0);
	}
	struct value *t = (void *)self->tsd;
	t[k] = (struct value){ (void *)v, keys[k].use };
	return 0;
}
int pthread_setspecific(pthread_key_t k, const void *v) { return set(k, v); }
int tss_set(tss_t k, void *v) { return set(k, v) ? thrd_error : thrd_success; }

void __goc_run_key_dtors(void)
{
	struct pthread *self = __pthread_self();
	struct value *t = (void *)self->tsd;
	if (!t) return;
	for (int round = 0, again = 1; again && round < PTHREAD_DESTRUCTOR_ITERATIONS; round++) {
		again = 0;
		for (int i = 0; i < PTHREAD_KEYS_MAX; i++) {
			void *v = t[i].v;
			void (*dtor)(void *) = keys[i].dtor;
			int live = t[i].use == __atomic_load_n(&keys[i].use, __ATOMIC_ACQUIRE);
			t[i].v = 0;
			if (v && live && dtor) {
				dtor(v);
				again = 1;
			}
		}
	}
	self->tsd = 0;
	free(t);
}
