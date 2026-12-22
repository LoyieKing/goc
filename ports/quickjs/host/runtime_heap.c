/* JS_NewRuntime and JS_FreeRuntime: every runtime gets a C heap of its own
 * (libc_shim_heap.inc), so runtimes on different goroutines run in parallel.
 * build.sh renames the engine's two functions to goc_engine_JS_*.
 *
 * A runtime made with JS_NewRuntime2 directly must use the shim's allocator
 * (goc_malloc, or a gocheap): JS_FreeRuntime reads the block header of rt. */
#ifdef GOC_QJS_BELLARD
#include "../../../third_party/quickjs-bellard/quickjs.h"
#else
#include "../../../third_party/quickjs-ng/quickjs.h"
#endif

void *gocheap_new(void);
void gocheap_delete(void *heap);
void *gocheap_of(void *p);
void *gocheap_malloc(void *heap, size_t n);
void *goc_memset(void *d, int c, size_t n);
void goc_free(void *p);
void *goc_realloc(void *p, size_t n);
size_t goc_malloc_usable_size(void *p);
void goc_engine_JS_FreeRuntime(JSRuntime *rt);

static size_t rh_usable(const void *p) {
  return goc_malloc_usable_size((void *)p);
}

#ifdef GOC_QJS_BELLARD
/* js_def_malloc & co. of Bellard's quickjs.c: the hooks do the accounting. */
#define OVERHEAD 8 /* MALLOC_OVERHEAD */
static void *rh_malloc(JSMallocState *s, size_t n) {
  if (s->malloc_size + n > s->malloc_limit)
    return NULL;
  void *p = gocheap_malloc(s->opaque, n);
  if (!p)
    return NULL;
  s->malloc_count++;
  s->malloc_size += rh_usable(p) + OVERHEAD;
  return p;
}
static void rh_free(JSMallocState *s, void *p) {
  if (!p)
    return;
  s->malloc_count--;
  s->malloc_size -= rh_usable(p) + OVERHEAD;
  goc_free(p);
}
static void *rh_realloc(JSMallocState *s, void *p, size_t n) {
  if (!p)
    return n ? rh_malloc(s, n) : NULL;
  if (n == 0) {
    rh_free(s, p);
    return NULL;
  }
  size_t old = rh_usable(p);
  if (s->malloc_size + n - old > s->malloc_limit)
    return NULL;
  p = goc_realloc(p, n);
  if (p)
    s->malloc_size += rh_usable(p) - old;
  return p;
}
static const JSMallocFunctions rh_funcs = {rh_malloc, rh_free, rh_realloc,
                                           rh_usable};
void goc_bellard_run_finalizers(JSRuntime *rt);
#else
static void *rh_calloc(void *heap, size_t count, size_t size) {
  if (size && count > SIZE_MAX / size)
    return NULL;
  void *p = gocheap_malloc(heap, count * size);
  return p ? goc_memset(p, 0, count * size) : NULL;
}
static void rh_free(void *heap, void *p) { goc_free(p); }
static void *rh_realloc(void *heap, void *p, size_t n) {
  return p ? goc_realloc(p, n) : gocheap_malloc(heap, n);
}
static const JSMallocFunctions rh_funcs = {rh_calloc, gocheap_malloc, rh_free,
                                           rh_realloc, rh_usable};
#endif

JSRuntime *JS_NewRuntime(void) {
  void *heap = gocheap_new();
  if (!heap)
    return NULL;
  JSRuntime *rt = JS_NewRuntime2(&rh_funcs, heap);
  if (!rt)
    gocheap_delete(heap);
  return rt;
}

void JS_FreeRuntime(JSRuntime *rt) {
  void *heap = gocheap_of(rt);
#ifdef GOC_QJS_BELLARD
  goc_bellard_run_finalizers(rt);
#endif
  goc_engine_JS_FreeRuntime(rt);
  if (heap)
    gocheap_delete(heap);
}
