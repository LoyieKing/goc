package harness

// Go → Go controls: the same shapes as the C cases, not inlined.

//go:noinline
func GoEmpty() {}

//go:noinline
func GoInt2(a, b int64) int64 { return a + b }

//go:noinline
func GoInt6(a, b, c, d, e, f int64) int64 { return a + b + c + d + e + f }

//go:noinline
func GoPtr(p *int64) int64 { return *p + 1 }

//go:noinline
func GoFloat3(x, y, z float64) float64 { return x*y + z }

// GoBig has a 16 KiB frame: called on a fresh goroutine it grows the stack.
//
//go:noinline
func GoBig() int64 {
	var buf [16384]byte
	buf[Cell&16383] = byte(Cell)
	return int64(buf[(Cell+1)&16383]) + int64(buf[Cell&16383])
}

// GoCases are the Go → Go rows.
func GoCases() []Case {
	return []Case{
		{"empty", func(n int) {
			for i := 0; i < n; i++ {
				GoEmpty()
			}
		}},
		{"int2", func(n int) {
			s := int64(0)
			for i := 0; i < n; i++ {
				s = GoInt2(s, int64(i))
			}
			Sink = s
		}},
		{"int6", func(n int) {
			s := int64(0)
			for i := 0; i < n; i++ {
				s = GoInt6(s, 1, 2, 3, 4, int64(i))
			}
			Sink = s
		}},
		{"ptr", func(n int) {
			s := int64(0)
			for i := 0; i < n; i++ {
				s += GoPtr(&Cell)
			}
			Sink = s
		}},
		{"float3", func(n int) {
			s := 0.0
			for i := 0; i < n; i++ {
				s = GoFloat3(s, 0.5, 1)
			}
			SinkF = s
		}},
		// The callback rows' floor: a Go loop calling Go.
		{"cb_int2", func(n int) {
			s := int64(0)
			for i := 0; i < n; i++ {
				s = GoInt2(s, 1)
			}
			Sink = s
		}},
		{"spawn", func(n int) { Grow(n, GoEmpty) }},
		{"grow", func(n int) { Grow(n, func() { Sink = GoBig() }) }},
	}
}
