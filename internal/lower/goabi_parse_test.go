package lower

import (
	"reflect"
	"testing"
)

// A comma or a bracket in a string is not syntax.
func TestSplitParams(t *testing.T) {
	const params = `ptr noundef "k"="a)b" %0, [2 x i64] "goc.ptrwords"="0,8" %1, ptr byval(%"class.T<(1, 2)>") align 8 %2`
	want := []string{`ptr noundef "k"="a)b" %0`, `[2 x i64] "goc.ptrwords"="0,8" %1`,
		`ptr byval(%"class.T<(1, 2)>") align 8 %2`}
	if got := splitTopLevel(params); !reflect.DeepEqual(got, want) {
		t.Errorf("splitTopLevel: %q", got)
	}
	if got := matchingParen("("+params+") #1", 0); got != len(params)+1 {
		t.Errorf("matchingParen: %d, want %d", got, len(params)+1)
	}
}
