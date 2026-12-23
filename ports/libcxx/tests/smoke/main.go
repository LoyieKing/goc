package main

import (
	"fmt"
	"os"
	"sync"

	"github.com/LoyieKing/goc/ports/libc"
	_ "github.com/LoyieKing/goc/ports/libcxx"
)

func smoke(id int32) int32
func smokeEnd() int32

func main() {
	var wg sync.WaitGroup
	bad := make([]int32, 32)
	for id := range bad {
		wg.Add(1)
		go func(id int) {
			defer wg.Done()
			bad[id] = smoke(int32(id))
		}(id)
	}
	wg.Wait()
	last := smokeEnd()
	libc.Flush()
	for id, line := range append(bad, last) {
		if line != 0 {
			fmt.Println("FAIL smoke: goroutine", id, "line", line)
			os.Exit(1)
		}
	}
	fmt.Println("PASS smoke")
}
