/* Promise-hook path: an initialized child must observe the parent promise
 * through JSRuntime.parent_promise, even when the C call tree grows the g stack.
 */
#ifdef GOC_QJS_BELLARD
#include "../../../third_party/quickjs-bellard/quickjs.h"
#else
#include "../../../third_party/quickjs-ng/quickjs.h"
#endif
#include "../../../include/goc.h"
#include "../../../include/goc_uptr.h"

typedef struct GocLink {
  struct GocLink *next;
  int value;
} GocLink;

static GocLink *goc_parent_link;
extern void *goc_malloc(size_t);

static volatile int goc_growth_stride = 4096;

static __attribute__((noinline)) void goc_force_stack_growth(void) {
  volatile char pad[65536] __attribute__((aligned(8)));
  /* Touch the whole object at indices O3 cannot know (stride is volatile),
   * so it stays one 64 KiB frame object and the probe exercises an actual
   * stack copy. Not an asm "m" operand: under --shadow-stack an address
   * handed to asm escapes, and the buffer would leave the goroutine stack
   * (docs/design/shadow-stack.md §4.1). */
  for (int i = 0; i < 65536; i += goc_growth_stride)
    pad[i] = (char)i;
  pad[65535] = 2;
}

int goc_qjs_link_copy_probe(void) {
  GocLink outer = {NULL, 8}, link;
  goc_parent_link = &outer;
  uintptr_t before = goc_stack_hi();
  link = (GocLink){goc_parent_link, 9};
  goc_parent_link = &link;
  goc_force_stack_growth();
  uintptr_t after = goc_stack_hi();
  int ok = goc_parent_link == &link && goc_parent_link->next == &outer &&
           goc_parent_link->next->value == 8;
  goc_parent_link = NULL;
  return (ok ? 1 : 0) | (before != after ? 2 : 0);
}

int goc_qjs_frame_chain_probe(int heap_frame) {
  GocLink outer = {NULL, 8}, local = {NULL, 9};
  GocLink *sf = heap_frame ? goc_malloc(sizeof(GocLink)) : &local;
  sf->value = 9;
  goc_parent_link = &outer;
  sf->next = goc_parent_link;
  goc_parent_link = sf;
  uintptr_t before = goc_stack_hi();
  goc_force_stack_growth();
  uintptr_t after = goc_stack_hi();
  int ok = goc_parent_link == sf && sf->next == &outer &&
           sf->next->value == 8;
  goc_parent_link = sf->next;
  ok &= goc_parent_link == &outer;
  goc_parent_link = NULL;
  return (ok ? 1 : 0) | (before != after ? 2 : 0);
}

static int goc_qjs_parent_count;

#ifdef GOC_QJS_BELLARD
/* Bellard's QuickJS has neither JS_GetVersion nor JS_SetPromiseHook. The smoke
 * prints the release string and runs with QJS_PROMISE=0 (no hook probe). */
const char *JS_GetVersion(void) { return "bellard-" CONFIG_VERSION; }
void goc_qjs_install_promise_hook(JSRuntime *rt) { (void)rt; goc_qjs_parent_count = 0; }
int goc_qjs_promise_parent_hooks(void) { return goc_qjs_parent_count; }
#else

static void goc_qjs_promise_hook(JSContext *ctx, JSPromiseHookType type,
                                 JSValueConst promise, JSValueConst parent,
                                 void *opaque) {
  (void)ctx;
  (void)promise;
  (void)opaque;
  if (type == JS_PROMISE_HOOK_INIT && !JS_IsUndefined(parent))
    ++goc_qjs_parent_count;
}

void goc_qjs_install_promise_hook(JSRuntime *rt) {
  goc_qjs_parent_count = 0;
  JS_SetPromiseHook(rt, goc_qjs_promise_hook, NULL);
}

int goc_qjs_promise_parent_hooks(void) { return goc_qjs_parent_count; }
#endif

/* embed/goroutines.go: hostYield() lets another goroutine use the context
 * while this call is on the stack; `shared` is one SharedArrayBuffer over the
 * same memory in every runtime. */
__go_extern("main.gocQjsYield")
void goc_x_QjsYield(JSContext *ctx);

static JSValue goc_qjs_host_yield(JSContext *ctx, JSValueConst this_val,
                                  int argc, JSValueConst *argv) {
  (void)this_val, (void)argc, (void)argv;
  goc_x_QjsYield(ctx);
  return JS_UNDEFINED;
}

static int32_t goc_qjs_shared_words[4];

void goc_qjs_install_goroutine_probe(JSContext *ctx) {
  JSValue global = JS_GetGlobalObject(ctx);
  JS_SetPropertyStr(ctx, global, "hostYield",
                    JS_NewCFunction(ctx, goc_qjs_host_yield, "hostYield", 0));
  JS_SetPropertyStr(ctx, global, "shared",
#ifdef GOC_QJS_BELLARD
                    JS_NewArrayBuffer(ctx, (uint8_t *)goc_qjs_shared_words,
                                      sizeof(goc_qjs_shared_words), NULL, NULL, 1));
#else
                    JS_NewArrayBuffer(ctx, (uint8_t *)goc_qjs_shared_words,
                                      sizeof(goc_qjs_shared_words), 0, NULL, NULL, 1));
#endif
  JS_FreeValue(ctx, global);
  JS_SetCanBlock(JS_GetRuntime(ctx), 1);
}
