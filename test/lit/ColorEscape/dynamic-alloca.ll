; Dynamic allocas and VLA scopes are lowered before coloring: alloca(n) and
; a VLA of any element type to goc_dynalloc(count * sizeof(T)), clang's
; stacksave / stackrestore pair to goc_dynsave / goc_dynrestore on the same
; scope, and goc_dynrelease before every return. goc-uptr-inline then gives
; each call a pool or malloc body. An alignment above 16 pads and rounds up.
; RUN: %goc-color-escape %s -o %t.ll -default-ptr-color=cptr 2>%t.err
; RUN: FileCheck %s < %t.ll
; RUN: FileCheck --check-prefix=SUMMARY %s < %t.err
; RUN: %opt-goc -passes=goc-uptr-inline -goc-fast-stack-alloca -S %t.ll -o - | FileCheck --check-prefix=POOL %s
; RUN: %opt-goc -passes=goc-uptr-inline -S %t.ll -o - | FileCheck --check-prefix=HEAP %s

target triple = "x86_64-unknown-linux-gnu"

declare void @use(ptr)
declare ptr @llvm.stacksave.p0()
declare void @llvm.stackrestore.p0(ptr)

; for (...) { int a[n]; use(a); }
define void @vla_loop(i64 %n, i64 %iters) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %mark = call ptr @llvm.stacksave.p0()
  %a = alloca i32, i64 %n, align 16
  call void @use(ptr %a)
  call void @llvm.stackrestore.p0(ptr %mark)
  %next = add i64 %i, 1
  %done = icmp eq i64 %next, %iters
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; CHECK-LABEL: define void @vla_loop(
; CHECK: %goc.dynalloc.head = alloca ptr
; CHECK: store ptr null, ptr %goc.dynalloc.head
; CHECK: %goc.dynsave = call ptr @goc_dynsave(ptr %goc.dynalloc.head)
; CHECK: call { i64, i1 } @llvm.umul.with.overflow.i64(i64 %n, i64 4)
; CHECK: select i1 %{{.*}}, i64 -1, i64 %{{.*}}
; CHECK: %goc.dynalloc = call ptr @goc_dynalloc(i64 %{{.*}}, ptr %goc.dynalloc.head)
; CHECK: call void @use(ptr %goc.dynalloc)
; CHECK: call void @goc_dynrestore(ptr %goc.dynalloc.head, ptr %goc.dynsave)
; CHECK-NOT: llvm.stack
; CHECK: call void @goc_dynrelease(ptr %goc.dynalloc.head)
; CHECK-NEXT: ret void

; alloca(n): i8, no multiply.
define void @plain(i64 %n) {
entry:
  %p = alloca i8, i64 %n, align 16
  call void @use(ptr %p)
  ret void
}

; CHECK-LABEL: define void @plain(
; CHECK-NOT: umul
; CHECK: call ptr @goc_dynalloc(i64 %n, ptr %goc.dynalloc.head)
; CHECK: call void @goc_dynrelease(

; Over-aligned: goc_dynalloc's storage is 16-byte aligned, so ask for
; Align - 16 more bytes (overflow to ~0) and round the result up.
define void @aligned(i64 %n) {
entry:
  %p = alloca i8, i64 %n, align 4096
  call void @use(ptr %p)
  ret void
}
; CHECK-LABEL: define void @aligned(
; CHECK: call { i64, i1 } @llvm.uadd.with.overflow.i64(i64 %n, i64 4080)
; CHECK: %goc.dynalloc = call ptr @goc_dynalloc(
; CHECK: %[[INT:.*]] = ptrtoint ptr %goc.dynalloc to i64
; CHECK: %[[NEG:.*]] = sub i64 0, %[[INT]]
; CHECK: %[[PAD:.*]] = and i64 %[[NEG]], 4095
; CHECK: %goc.dynalloc.aligned = getelementptr i8, ptr %goc.dynalloc, i64 %[[PAD]]
; CHECK: call void @use(ptr %goc.dynalloc.aligned)

; SUMMARY: scoped dynamic allocas=3

; The pool: one per goroutine, found through the table by g. Save pushes the
; function's header first if it has none and reads the cursor; restore
; checks the mark and writes it back; release gives the entry back once the
; pool is empty (owner g|1: the same g takes it again with one CAS). The
; inline push and pop hold only the usual case; goc.alloca.push and
; goc.alloca.pop do everything else. A push that does not fit takes a new segment (cold
; goc.alloca.grow); moving the cursor below the current segment pops
; segments (goc.alloca.unwind); an emptied pool that grew is trimmed before
; it is given back (goc.alloca.trim). A header's depth word also records the
; machine frame (g.stack.hi - SP), so a scope inlined into the same frame is
; not taken for a dead callee's. A goroutine that does not own its home slot takes the cold claim path
; (a CAS on the owner word); a full table chunk gets a next chunk (a CAS on
; the chunk's last word), so there is no table-full FATAL.
; POOL: @goc.alloca.tab = linkonce hidden global { [16384 x [8 x i64]], i64 } zeroinitializer, align 64
; POOL-NOT: goc.alloca.htab
; POOL-NOT: table full
; POOL: c"goc FATAL uptr: alloca pool watermark corrupt\0A\00"
; POOL: c"goc FATAL uptr: alloca pool exhausted (over -goc-shadow-stack-max, 1024 MiB)\0A\00"
; POOL-LABEL: define internal ptr @goc.inline.dynsave(
; POOL: call ptr @goc.inline.dynalloc(i64 0, ptr %0)
; POOL-LABEL: define internal ptr @goc.inline.dynalloc(
; POOL: call i64 asm sideeffect "movq %rsp, $0", "=r"()
; POOL: load atomic i64, ptr %{{.*}} monotonic
; POOL: cmpxchg ptr %{{.*}}, i64 %{{.*}}, i64 %{{.*}} acq_rel monotonic
; POOL: call i64 @goc.alloca.push(i64 %{{.*}}, i64 %{{.*}})
; POOL: call ptr @goc.alloca.grow(ptr %{{[0-9]+}}, i64
; POOL-LABEL: define internal i64 @goc.alloca.push(
; POOL-DAG: call ptr @goc.alloca.claim(
; POOL-DAG: call i1 @goc.alloca.unwind(ptr %{{.*}}, i64 %{{.*}}, i1 true)
; POOL-DAG: call ptr @goc.alloca.grow(ptr %{{.*}}, i64
; POOL-LABEL: define internal ptr @goc.alloca.claim(
; POOL-DAG: cmpxchg ptr %{{.*}}, i64 0, i64 %{{.*}} acq_rel acquire
; POOL-DAG: cmpxchg ptr %{{.*}}, i64 %{{.*}}, i64 %0 acq_rel monotonic
; POOL-LABEL: define internal i1 @goc.alloca.unwind(
; POOL: call void @goc.uptr.fatal(
; POOL-LABEL: define internal ptr @goc.alloca.grow(
; POOL: call void @goc.uptr.fatal(ptr @goc.uptr.fatal.msg{{.*}}, i64 77)
; POOL-LABEL: define internal void @goc.inline.dynrestore(
; POOL: call void @goc.uptr.fatal(
; POOL: call i1 @goc.alloca.unwind(ptr %{{.*}}, i64 %{{.*}}, i1 false)
; POOL-LABEL: define internal void @goc.inline.dynrelease(
; POOL: store atomic i64 %{{.*}}, ptr %{{.*}} release
; POOL: call void @goc.alloca.pop(ptr
; POOL-LABEL: define internal void @goc.alloca.pop(
; POOL: call void @goc.uptr.fatal(
; POOL: call void @goc.alloca.trim(
; POOL: store atomic i64 %{{.*}}, ptr %{{.*}} release
; POOL-LABEL: define internal void @goc.alloca.trim(
; POOL: call i1 @goc.alloca.unwind(ptr %0, i64 %{{.*}}, i1 true)

; The heap: one chain of malloc blocks per goroutine, found through its own
; table (base 1 marks a used slot). The first allocation of a function frees
; dead frames' blocks; restore frees down to the mark or the function's own
; block; release frees down to and including its block, then gives the entry
; back when the chain is empty.
; HEAP-NOT: goc.alloca.tab =
; HEAP: @goc.alloca.htab = linkonce hidden global { [16384 x [8 x i64]], i64 } zeroinitializer, align 64
; HEAP: c"goc FATAL uptr: dynamic alloca scope corrupt\0A\00"
; HEAP-LABEL: define internal ptr @goc.inline.dynsave.heap(
; HEAP: call ptr @goc.inline.dynalloc.heap(i64 0, ptr %0)
; HEAP-LABEL: define internal ptr @goc.inline.dynalloc.heap(
; HEAP: call ptr @malloc(
; HEAP: call ptr @goc.alloca.hclaim(
; HEAP: call void @free(
; HEAP-LABEL: define internal ptr @goc.alloca.hclaim(
; HEAP: cmpxchg ptr %{{.*}}, i64 %{{.*}}, i64 %0 acq_rel monotonic
; HEAP: store atomic i64 1, ptr %{{.*}} monotonic
; HEAP-LABEL: define internal void @goc.inline.dynrestore.heap(
; HEAP: call void @free(
; HEAP-LABEL: define internal void @goc.inline.dynrelease.heap(
; HEAP: store atomic i64 %{{.*}}, ptr %{{.*}} release
; HEAP: call void @free(
