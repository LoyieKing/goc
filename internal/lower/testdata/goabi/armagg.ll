
%struct.pair = type { double, double }
define [2 x i64] @val.impl(ptr %ctx, [2 x i64] %v) {
  ret [2 x i64] %v
}
define i64 @late.impl(i64, i64, i64, i64, i64, i64, i64, [2 x i64] %v, i64 %after) {
  ret i64 0
}
define %struct.pair @hfa.impl(double %x) {
  ret %struct.pair zeroinitializer
}
