/* Part of libc_shim.c, which includes it; not compiled on its own.
 * The C heap: coalescing first-fit blocks bump-allocated from mmap slabs.
 *
 * Every QuickJS runtime has a heap of its own (runtime_heap.c), so runtimes
 * on different goroutines allocate without locks; QuickJS never runs one
 * runtime on two goroutines at once. JS_FreeRuntime unmaps it. goc_malloc,
 * for memory that belongs to no runtime, uses one shared heap under a mutex.
 * A block's header names its heap: free and realloc need only the pointer. */
#define GOC_SLAB_MIN (256u * 1024u)
#define GOC_SLAB_MAX (64u * 1024u * 1024u)

struct GocHeap;
typedef struct GocAllocHeader {
  size_t size;
  size_t capacity;
  struct GocAllocHeader *prev_phys, *next_phys;
  struct GocAllocHeader *prev_free, *next_free;
  size_t is_free;
  struct GocHeap *heap;
} GocAllocHeader;
_Static_assert(sizeof(GocAllocHeader) % 16 == 0, "blocks are 16-aligned");

typedef struct GocSlab {
  struct GocSlab *next;
  size_t bytes;
} GocSlab;

/* Size-class cache for small blocks. A freed block with capacity <= 512 goes
 * on the LIFO list for capacity/16 instead of the coalescing first-fit list,
 * and a small malloc pops that list first (exact fit, O(1)). Cached blocks
 * are marked GOC_BLOCK_CACHED: not free for coalescing (neighbours skip them),
 * but a second free() still traps. */
#define GOC_BLOCK_FREE 1u
#define GOC_BLOCK_CACHED 2u
#define GOC_SMALL_MAX 512u

typedef struct GocHeap {
  unsigned char *bump, *end; /* the unused tail of the newest slab */
  GocAllocHeader *last;      /* the block right before bump, or NULL */
  GocAllocHeader *free_blocks;
  GocAllocHeader *small_free[GOC_SMALL_MAX / 16u + 1u];
  GocSlab *slabs;
  size_t next_slab;
  uint32_t shared; /* the goc_malloc heap: take lock */
  uint32_t lock;
} GocHeap;

static GocHeap g_heap = {.next_slab = 1024u * 1024u, .shared = 1};

static void gh_unlink_free(GocHeap *H, GocAllocHeader *h) {
  if (h->prev_free)
    h->prev_free->next_free = h->next_free;
  else
    H->free_blocks = h->next_free;
  if (h->next_free)
    h->next_free->prev_free = h->prev_free;
  h->prev_free = h->next_free = NULL;
  h->is_free = 0;
}

static void gh_link_free(GocHeap *H, GocAllocHeader *h) {
  h->is_free = GOC_BLOCK_FREE;
  h->prev_free = NULL;
  h->next_free = H->free_blocks;
  if (H->free_blocks)
    H->free_blocks->prev_free = h;
  H->free_blocks = h;
}

static void gh_split_block(GocHeap *H, GocAllocHeader *h, size_t capacity) {
  if (h->capacity < capacity + sizeof(GocAllocHeader) + 16)
    return;
  GocAllocHeader *rest = (GocAllocHeader *)((unsigned char *)(h + 1) + capacity);
  rest->size = 0;
  rest->capacity = h->capacity - capacity - sizeof(GocAllocHeader);
  rest->heap = H;
  rest->prev_phys = h;
  rest->next_phys = h->next_phys;
  if (rest->next_phys)
    rest->next_phys->prev_phys = rest;
  if (H->last == h)
    H->last = rest;
  h->next_phys = rest;
  h->capacity = capacity;
  gh_link_free(H, rest);
}

/* Cuts a block of exactly `capacity` bytes off the bump tail. */
static GocAllocHeader *gh_bump(GocHeap *H, size_t capacity) {
  GocAllocHeader *h = (GocAllocHeader *)H->bump;
  h->size = 0;
  h->capacity = capacity;
  h->heap = H;
  h->prev_phys = H->last;
  h->next_phys = NULL;
  h->prev_free = h->next_free = NULL;
  h->is_free = 0;
  if (H->last)
    H->last->next_phys = h;
  H->last = h;
  H->bump += sizeof(GocAllocHeader) + capacity;
  return h;
}

static GocSlab *gh_map_slab(size_t bytes) {
  /* mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS) */
  long address = goc_sys6(9, 0, (long)bytes, 3, 0x22, -1, 0);
  if ((unsigned long)address >= (unsigned long)-4095)
    return NULL;
  GocSlab *slab = (GocSlab *)address;
  slab->bytes = bytes;
  return slab;
}

/* A new slab with room for a block of `aligned` bytes. */
static int gh_grow(GocHeap *H, size_t aligned) {
  size_t head = sizeof(GocSlab) + sizeof(GocAllocHeader);
  if (aligned > SIZE_MAX / 2 - head)
    return 0;
  size_t bytes = (aligned + head + 16383) & ~(size_t)16383;
  if (bytes < H->next_slab)
    bytes = H->next_slab;
  GocSlab *slab = gh_map_slab(bytes);
  if (!slab)
    return 0;
  if (H->next_slab < GOC_SLAB_MAX)
    H->next_slab *= 2;
  /* What is left of the old slab stays usable. */
  if ((size_t)(H->end - H->bump) >= sizeof(GocAllocHeader) + 16)
    gh_link_free(H, gh_bump(H, (size_t)(H->end - H->bump) - sizeof(GocAllocHeader)));
  slab->next = H->slabs;
  H->slabs = slab;
  H->bump = (unsigned char *)(slab + 1);
  H->end = (unsigned char *)slab + bytes;
  H->last = NULL;
  return 1;
}

static void *gh_heap_alloc(GocHeap *H, size_t n) {
  if (n > SIZE_MAX - 15u)
    return NULL;
  size_t aligned = (n + 15u) & ~(size_t)15u;
  if (aligned <= GOC_SMALL_MAX) {
    GocAllocHeader *c = H->small_free[aligned >> 4];
    if (c) {
      H->small_free[aligned >> 4] = c->next_free;
      c->next_free = NULL;
      c->is_free = 0;
      c->size = n;
      return c + 1;
    }
  }
  GocAllocHeader *h;
  for (h = H->free_blocks; h; h = h->next_free) {
    if (h->capacity < aligned)
      continue;
    gh_unlink_free(H, h);
    gh_split_block(H, h, aligned);
    h->size = n;
    return h + 1;
  }
  size_t left = (size_t)(H->end - H->bump);
  if ((left < sizeof(GocAllocHeader) || left - sizeof(GocAllocHeader) < aligned) &&
      !gh_grow(H, aligned))
    return NULL;
  h = gh_bump(H, aligned);
  h->size = n;
  return h + 1;
}

static void gh_heap_release(GocHeap *H, GocAllocHeader *h) {
  if (h->is_free)
    __builtin_trap();
  if (h->capacity <= GOC_SMALL_MAX) {
    /* capacity is a multiple of 16 (aligned request or split remainder). */
    h->is_free = GOC_BLOCK_CACHED;
    h->prev_free = NULL;
    h->next_free = H->small_free[h->capacity >> 4];
    H->small_free[h->capacity >> 4] = h;
    return;
  }
  if (h->prev_phys && h->prev_phys->is_free == GOC_BLOCK_FREE) {
    GocAllocHeader *prev = h->prev_phys;
    gh_unlink_free(H, prev);
    prev->capacity += sizeof(GocAllocHeader) + h->capacity;
    prev->next_phys = h->next_phys;
    if (h->next_phys)
      h->next_phys->prev_phys = prev;
    if (H->last == h)
      H->last = prev;
    h = prev;
  }
  if (h->next_phys && h->next_phys->is_free == GOC_BLOCK_FREE) {
    GocAllocHeader *next = h->next_phys;
    gh_unlink_free(H, next);
    h->capacity += sizeof(GocAllocHeader) + next->capacity;
    h->next_phys = next->next_phys;
    if (h->next_phys)
      h->next_phys->prev_phys = h;
    if (H->last == next)
      H->last = h;
  }
  gh_link_free(H, h);
}

/* The runtime heaps (runtime_heap.c). Not goc_-prefixed: build.sh turns
 * every goc_X of the shim into a -DX=goc_X for the engine. */
void *gocheap_new(void) {
  GocSlab *slab = gh_map_slab(GOC_SLAB_MIN);
  if (!slab)
    return NULL;
  slab->next = NULL;
  GocHeap *H = (GocHeap *)(slab + 1); /* mmap memory is zero */
  H->slabs = slab;
  H->bump = (unsigned char *)H + ((sizeof(GocHeap) + 15u) & ~(size_t)15u);
  H->end = (unsigned char *)slab + slab->bytes;
  H->next_slab = 2 * GOC_SLAB_MIN;
  return H;
}

/* Unmaps the heap and every block in it. */
void gocheap_delete(void *heap) {
  GocSlab *slab = ((GocHeap *)heap)->slabs;
  while (slab) {
    GocSlab *next = slab->next; /* H is in the last one */
    goc_sys2(11, (long)slab, (long)slab->bytes);
    slab = next;
  }
}

/* The runtime heap p was allocated from, NULL for goc_malloc memory. */
void *gocheap_of(void *p) {
  GocHeap *H = ((GocAllocHeader *)p - 1)->heap;
  return H->shared ? NULL : H;
}

void *gocheap_malloc(void *heap, size_t n) { return gh_heap_alloc(heap, n); }

void *goc_malloc(size_t n) {
  goc_pthread_mutex_lock(&g_heap.lock);
  void *p = gh_heap_alloc(&g_heap, n);
  goc_pthread_mutex_unlock(&g_heap.lock);
  return p;
}

void goc_free(void *p) {
  if (!p)
    return;
  GocAllocHeader *h = (GocAllocHeader *)p - 1;
  GocHeap *H = h->heap;
  if (__builtin_expect(!H->shared, 1)) {
    gh_heap_release(H, h);
    return;
  }
  goc_pthread_mutex_lock(&H->lock);
  gh_heap_release(H, h);
  goc_pthread_mutex_unlock(&H->lock);
}

void *goc_memcpy(void *d, const void *s, size_t n);
void *goc_memset(void *d, int c, size_t n);

void *goc_calloc(size_t n, size_t sz) {
  if (sz && n > SIZE_MAX / sz)
    return NULL;
  void *p = goc_malloc(n * sz);
  return p ? goc_memset(p, 0, n * sz) : NULL;
}

void *goc_realloc(void *p, size_t n) {
  if (!p)
    return goc_malloc(n);
  if (n == 0) {
    goc_free(p);
    return NULL;
  }
  GocAllocHeader *h = (GocAllocHeader *)p - 1;
  if (n <= h->capacity) {
    h->size = n;
    return p;
  }
  void *np = h->heap->shared ? goc_malloc(n) : gh_heap_alloc(h->heap, n);
  if (!np)
    return NULL;
  /* Callers may write up to usable size, which is the rounded capacity,
   * not the size passed to malloc. Copy that whole region. */
  goc_memcpy(np, p, h->capacity);
  goc_free(p);
  return np;
}

size_t goc_malloc_usable_size(void *p) {
  return p ? ((GocAllocHeader *)p - 1)->capacity : 0;
}
