/* A struct of one pointer that no longer gets a register is an i64 on the
 * stack. The IR says so only at the front end's load; a parameter handed on
 * is a bare i64 after SROA. The map of each call lists its words (offsets
 * from SP; arm64 has 16 bytes below them), and none that is a plain long.
 * RUN: %goc-clang-ll --target=x86_64-unknown-linux-gnu %s -o %t.x86.ll
 * RUN: %opt-goc -passes='goc-color-escape,sroa,function(goc-stackmap)' -S %t.x86.ll -o - | FileCheck --check-prefixes=ALL,X86 %s
 * RUN: %goc-clang-ll --target=aarch64-unknown-linux-gnu %s -o %t.a64.ll
 * RUN: %opt-goc -passes='goc-color-escape,sroa,function(goc-stackmap)' -S %t.a64.ll -o - | FileCheck --check-prefixes=ALL,A64 %s
 */
typedef struct { long *p; } one;
long last(long, long, long, long, long, long, long, long, one, long, one);

/* ALL-LABEL: @mid(
 * X86: llvm.experimental.stackmap(i64 {{[0-9]+}}, i32 0{{.*}}, i64 16, i64 32)
 * A64: llvm.experimental.stackmap(i64 {{[0-9]+}}, i32 0{{.*}}, i64 16, i64 32)
 * ALL: call i64 @last(
 */
long mid(long a, long b, long c, long d, long e, long f, long g, long h, one v, long n, one w) {
  return last(h, g, f, e, d, c, b, a, w, n, v) + 1;
}

/* ALL-LABEL: @at(
 * ALL: llvm.experimental.stackmap(i64 {{[0-9]+}}, i32 0{{.*}}, i64 16, i64 32)
 * ALL: call i64 @last(
 */
long at(const one *v, long n) {
  return last(n, n, n, n, n, n, n, n, v[0], n, v[1]) + 1;
}
