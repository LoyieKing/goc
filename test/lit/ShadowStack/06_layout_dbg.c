/* Layout of a shadow frame (docs/design/shadow-stack.md §5): members by
 * decreasing alignment, the size rounded to 16, over-aligned frames padded at
 * run time, byval parameters copied in. Each #dbg_declare names the member
 * and comes after its definition. */
#include "goc.h"
#include <stdint.h>

extern void ext(void *);

// 8 + 4 + 1 + 5 = 18 bytes, rounded to 32.
// CHECK-LABEL: define {{.*}}@pack(
// CHECK-NOT: #dbg_declare
// CHECK: %[[F:[^ ]+]] = call ptr @goc_shadowalloc(i64 32,
// CHECK-NOT: #dbg_declare
// CHECK: %[[Q:[^ ]+]] = getelementptr inbounds i8, ptr %[[F]], i64 0,
// CHECK-NEXT: %[[W:[^ ]+]] = getelementptr inbounds i8, ptr %[[F]], i64 8,
// CHECK-NEXT: %[[C:[^ ]+]] = getelementptr inbounds i8, ptr %[[F]], i64 12,
// CHECK-NEXT: %[[A:[^ ]+]] = getelementptr inbounds i8, ptr %[[F]], i64 13,
// CHECK-DAG: #dbg_declare(ptr %[[C]], ![[VC:[0-9]+]],
// CHECK-DAG: #dbg_declare(ptr %[[Q]], ![[VQ:[0-9]+]],
// CHECK-DAG: #dbg_declare(ptr %[[W]], ![[VW:[0-9]+]],
// CHECK-DAG: #dbg_declare(ptr %[[A]], ![[VA:[0-9]+]],
// CHECK: store i8 1, ptr %[[C]]
void pack(void) {
  char c = 1;
  int64_t q = 2;
  int32_t w = 3;
  char arr[5] = {0};
  ext(&c);
  ext(&q);
  ext(&w);
  ext(arr);
}

// 64 + 1 rounded to 80, plus 48 to align a 16-aligned block to 64.
// CHECK-LABEL: define {{.*}}@over(
// CHECK-NOT: #dbg_declare
// CHECK: %[[O:[^ ]+]] = call ptr @goc_shadowalloc(i64 128,
// CHECK: %[[I:[^ ]+]] = ptrtoint ptr %[[O]] to i64
// CHECK-NEXT: %[[N:[^ ]+]] = sub i64 0, %[[I]]
// CHECK-NEXT: %[[P:[^ ]+]] = and i64 %[[N]], 63
// CHECK-NEXT: %[[G:[^ ]+]] = getelementptr i8, ptr %[[O]], i64 %[[P]]
// CHECK-NOT: #dbg_declare
// CHECK: %[[B:[^ ]+]] = getelementptr inbounds i8, ptr %[[G]], i64 0,
// CHECK-NEXT: %[[OC:[^ ]+]] = getelementptr inbounds i8, ptr %[[G]], i64 64,
// CHECK-DAG: #dbg_declare(ptr %[[B]], ![[VB:[0-9]+]],
// CHECK-DAG: #dbg_declare(ptr %[[OC]], ![[VOC:[0-9]+]],
// CHECK: ret void
void over(void) {
  char c = 1;
  _Alignas(64) char buf[64];
  ext(&c);
  ext(buf);
}

struct big {
  int64_t a[8];
};

// CHECK-LABEL: define {{.*}}@parm(ptr noundef byval(%struct.big) align 8 %0)
// CHECK-NOT: #dbg_declare
// CHECK: %[[BF:[^ ]+]] = call ptr @goc_shadowalloc(i64 64,
// CHECK-NEXT: %[[BS:[^ ]+]] = getelementptr inbounds i8, ptr %[[BF]], i64 0,
// CHECK-NEXT: #dbg_declare(ptr %[[BS]], ![[VP:[0-9]+]],
// CHECK-NEXT: call void @llvm.memcpy{{.*}}(ptr align 8 %[[BS]], ptr align 8 %0, i64 64,
// CHECK: call void @ext(ptr noundef %[[BS]])
void parm(struct big b) { ext(&b); }

// A frame allocated where it is needed: the declaration moves along.
// CHECK-LABEL: define {{.*}}@sunk(
// CHECK: %[[BASE:goc.shadow.base]] = phi ptr
// CHECK-NEXT: %[[IN:[^ ]+]] = getelementptr inbounds i8, ptr %[[BASE]], i64 0,
// CHECK-NEXT: #dbg_declare(ptr %[[IN]], ![[VI:[0-9]+]],
void sunk(int n) {
  if (n > 3) {
    int64_t in = n;
    ext(&in);
  }
}

// CHECK-DAG: ![[VC]] = !DILocalVariable(name: "c"
// CHECK-DAG: ![[VQ]] = !DILocalVariable(name: "q"
// CHECK-DAG: ![[VW]] = !DILocalVariable(name: "w"
// CHECK-DAG: ![[VA]] = !DILocalVariable(name: "arr"
// CHECK-DAG: ![[VB]] = !DILocalVariable(name: "buf"
// CHECK-DAG: ![[VOC]] = !DILocalVariable(name: "c"
// CHECK-DAG: ![[VP]] = !DILocalVariable(name: "b", arg: 1
// CHECK-DAG: ![[VI]] = !DILocalVariable(name: "in"

// RUN: %goc-clang-ll -target x86_64-linux-gnu -ffreestanding -g -o %t.ll %s
// RUN: %goc-color-escape -default-ptr-color=cptr %t.ll -o %t.out.ll
// RUN: FileCheck %s < %t.out.ll
