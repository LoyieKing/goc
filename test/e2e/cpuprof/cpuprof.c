/* Small functions that spend much of their time in the prologue and the
 * epilogue: a CPU profile's signal lands between their pushes and pops. */
__attribute__((noinline)) static long prof_leaf(long a, long b, long c, long d) {
  register long r __asm__("rbx") = a ^ b;
  long s = c + d;
  __asm__ volatile("" : "+r"(r), "+r"(s) : : "r12", "r13", "r14", "r15");
  return r + s;
}

__attribute__((noinline)) static long prof_mid(long a, long b) {
  long x = prof_leaf(a, b, a + 1, b + 1);
  if (x & 1) /* two epilogues, one in the middle */
    return x + prof_leaf(b, a, x, x);
  return prof_leaf(x, x, a, b) - a;
}

long prof_run(long n) {
  long s = 0;
  for (long i = 0; i < n; i++)
    s += prof_mid(i, s);
  return s;
}
