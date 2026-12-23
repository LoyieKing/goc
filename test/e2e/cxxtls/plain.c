/* The C spelling. */
__thread long c_tls = 3;
static __thread long hits;
long c_hits(void) { return ++hits; }
