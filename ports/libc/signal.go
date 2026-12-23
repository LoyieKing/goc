package libc

import (
	"os"
	"os/signal"
	"sync"
	"syscall"
)

func goc_libc_signal(sig int32) int32

var cSignals struct {
	once sync.Once
	c    chan os.Signal
}

// goSetSignal is C's sigaction. how: 0 the default action, 1 ignore, 2 call the
// C handler.
func goSetSignal(sig, how int32) {
	s := syscall.Signal(sig)
	switch how {
	case 0:
		signal.Reset(s)
	case 1:
		signal.Ignore(s)
	case 2:
		cSignals.once.Do(func() {
			cSignals.c = make(chan os.Signal, 64)
			go func() {
				for s := range cSignals.c {
					goc_libc_signal(int32(s.(syscall.Signal)))
				}
			}()
		})
		signal.Notify(cSignals.c, s)
	}
}
