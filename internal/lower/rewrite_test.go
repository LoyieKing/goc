package lower

import "testing"

func TestCapVectorAlign(t *testing.T) {
	in := `  %a = load <2 x i64>, ptr %6, align 16, !dbg !63
  %b = load volatile <4 x i32>, ptr %p, align 32
  store <2 x i64> %v, ptr %q, align 16
  %c = load <2 x i64>, ptr %6, align 8
  %d = load i64, ptr %6, align 16
  store i128 %w, ptr %q, align 16
  %e = load i128, ptr %q, align 16
  %f = load atomic i128, ptr %q seq_cst, align 16
`
	want := `  %a = load <2 x i64>, ptr %6, align 8, !dbg !63
  %b = load volatile <4 x i32>, ptr %p, align 8
  store <2 x i64> %v, ptr %q, align 8
  %c = load <2 x i64>, ptr %6, align 8
  %d = load i64, ptr %6, align 16
  store i128 %w, ptr %q, align 8
  %e = load i128, ptr %q, align 8
  %f = load atomic i128, ptr %q seq_cst, align 16
`
	if got := capVectorAlign(in); got != want {
		t.Errorf("got\n%s\nwant\n%s", got, want)
	}
}
