/* Included twice by stackmove.c. */
/* p: {10, 20, 30} on the Go caller's stack. Returns 0 or the failing line. */
int64_t PROBE(sm_probe)(PARAM, int64_t rounds) {
  for (int64_t i = 1; i <= rounds; i++) {
    trip t = mk(i & 63, p);
    CHECK(t.a == (i & 63) && t.b == 10 && t.c == 20);
    t = mk_wide(1, 2, 3, 4, 5, 6, 7, p);
    CHECK(t.a == 10 && t.b == 18 && t.c == 20);
    view v;
    v.p = p;
    v.n = 3;
    CHECK(view_at(v, p, 1) == 43);
    CHECK(view_odd(1, v, p) == 43);
    CHECK(view_split(1, 2, 3, 4, 5, 6, 7, v, p) == 28 + 43);
    goc_slice s;
    s.ptr = p;
    s.len = s.cap = 3;
    CHECK(slice_at(s, 1) == 23);
    CHECK(slice_at(slice(p + 1, 2), 1) == 32);
    hfa2 h;
    h.x = 1;
    h.y = 2;
    CHECK(after_hfa(h, 3, p) == 26);
    CHECK(opaque_len((void *)(intptr_t)(i & 15), p) == (i & 15) + 10);
  }
  return 0;
}

/* The same Go stack memory goes back to Go inside slice headers. */
int64_t PROBE(sm_go)(PARAM, int64_t rounds) {
  for (int64_t i = 1; i <= rounds; i++) {
    CHECK(goc_x_sum(slice(p, 3)) == 60);
    goc_string s;
    s.ptr = (const char *)p;
    s.len = 8;
    CHECK(goc_x_many(slice(p, 1), slice(p, 2), slice(p, 3), slice(p + 1, 1), slice(p + 2, 1),
                     s, i) == 10 + 30 + 60 + 20 + 30 + 10 + i);
    trip t = goc_x_grow_big(slice(p, 3), i & 7);
    CHECK(t.a == (i & 7) && t.b == 60 && t.c == -1);
  }
  return 0;
}
