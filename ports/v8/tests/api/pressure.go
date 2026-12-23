package main

import (
	"bytes"
	"fmt"
	"runtime"
	"runtime/debug"
	"strings"
	"sync"
	"time"

	"github.com/LoyieKing/goc/ports/v8"
)

// Both collectors without a pause: Go's runs all the time and moves shrinking
// stacks, V8's after every few objects. What each side can reach only through
// the other must stay, and stay as it was.
func pressure(t *T) {
	defer debug.SetGCPercent(debug.SetGCPercent(5))
	stop := make(chan bool)
	var collector, workers sync.WaitGroup
	collector.Add(1)
	go func() {
		defer collector.Done()
		for {
			select {
			case <-stop:
				return
			default:
				runtime.GC()
			}
		}
	}()
	const kept = 64
	for w := 0; w < 8; w++ {
		workers.Add(1)
		go func(w int) {
			defer workers.Done()
			i, c := open(v8.Options{HeapLimit: 200 << 20})
			defer i.Close()
			type node struct {
				next *node
				n    int
			}
			// A function that only JavaScript has, with Go memory that only it has.
			set(t, c, "make", func(call *v8.Call) (v8.Value, error) {
				k := int(call.Arg(0).Int64())
				var list *node
				for j := 0; j < 20; j++ {
					list = &node{list, k + j}
				}
				text := strings.Repeat(fmt.Sprint(k, " "), 10)
				return call.Context.NewFunction("made", func(call *v8.Call) (v8.Value, error) {
					grow(k % 40)
					sum := 0
					for l := list; l != nil; l = l.next {
						sum += l.n
					}
					o := call.Context.NewObject()
					if err := o.Set("text", v8.String(text)); err != nil {
						return v8.Value{}, err
					}
					return o, o.Set("sum", v8.Number(float64(sum)))
				}), nil
			})
			step := t.eval(c, `{
				const made = [];
				(k) => {
					made[k % 64] = make(k);
					if (k < 64) return {k, bytes: new Uint8Array(100).fill(k), young: []};
					const old = k - 63 + k * 7 % 64, o = made[old % 64]();
					if (o.sum !== 20 * old + 190 || o.text !== (old + ' ').repeat(10)) throw new Error('call of ' + old + ' gives ' + JSON.stringify(o));
					let young = [];
					for (let j = 0; j < 200; j++) young.push({j, s: 'k' + k + j});
					return {k, bytes: new Uint8Array(100).fill(k), young};
				}
			}`)
			var objects [kept]v8.Value // only Go has these
			var buffers [kept]v8.Value
			for k := 0; time.Now().Before(t.end) && !t.failed; k++ {
				if old := objects[k%kept]; k >= kept {
					n, err := old.Get("k")
					t.ok(err)
					b, err := old.Get("bytes")
					t.ok(err)
					t.eq([]interface{}{n.Float64(), b.Bytes()[99]}, []interface{}{float64(k - kept), byte(k - kept)})
					t.eq(buffers[k%kept].Bytes()[999], byte(k-kept))
				}
				var err error
				objects[k%kept], err = step.Call(v8.Undefined(), v8.Number(float64(k)))
				t.ok(err)
				buffers[k%kept], err = c.NewArrayBuffer(bytes.Repeat([]byte{byte(k)}, 1000))
				t.ok(err)
				if k%50 == w {
					i.GC()
				}
				if *verbose && k%1000 == 999 {
					fmt.Printf("  worker %d: %d\n", w, k+1)
				}
			}
		}(w)
	}
	workers.Wait()
	close(stop)
	collector.Wait()
}
