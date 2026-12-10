// Golden: struct results through sret while the stack grows (sret.c).
package main

import (
	"fmt"
	"os"
	"sync"
)

func sret_probe(n int64) int64
func sret_copy_probe(n int64) int64
func sret_nested_probe(n int64) int64
func out_probe(n int64) int64

func main() {
	probes := []func(int64) int64{sret_probe, sret_copy_probe, sret_nested_probe, out_probe}
	var wg sync.WaitGroup
	var mu sync.Mutex
	bad := map[int64]int{}
	for i := 1; i <= 32; i++ {
		for _, f := range probes {
			wg.Add(1)
			// A fresh goroutine: its small stack grows inside the probe.
			go func(f func(int64) int64, n int64) {
				defer wg.Done()
				if r := f(n); r != 0 {
					mu.Lock()
					bad[r]++
					mu.Unlock()
				}
			}(f, int64(i*8))
		}
	}
	wg.Wait()
	if len(bad) > 0 {
		fmt.Println("FAIL sret: failing probe -> count:", bad)
		os.Exit(1)
	}
	fmt.Println("PASS sret")
}
