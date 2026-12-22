
%struct.big = type { i64, ptr, i16 }
@.str = private unnamed_addr constant [47 x i8] c"goc.abi|{8,4:f32@0,i32@4}|{8,4:f32@0,i32@4}|i8\00", section "llvm.metadata"
@.str.1 = private unnamed_addr constant [4 x i8] c"g.c\00", section "llvm.metadata"
@.str.2 = private unnamed_addr constant [78 x i8] c"goc.abi|{24,8:i64@0,p@8,i16@16}|{8,4:f32@0,i32@4}|{24,8:i64@0,p@8,i16@16}|i32\00", section "llvm.metadata"
@llvm.global.annotations = appending global [2 x { ptr, ptr, ptr, i32, ptr }] [{ ptr, ptr, ptr, i32, ptr } { ptr @mk.impl, ptr @.str, ptr @.str.1, i32 3, ptr null }, { ptr, ptr, ptr, i32, ptr } { ptr @sum.impl, ptr @.str.2, ptr @.str.1, i32 4, ptr null }], section "llvm.metadata"
define i64 @mk.impl(i64 returned %0, i8 signext %1) {
  ret i64 %0
}
define void @sum.impl(ptr sret(%struct.big) align 8 %0, i64 %1, ptr byval(%struct.big) align 8 %2, i32 %3) {
  ret void
}
