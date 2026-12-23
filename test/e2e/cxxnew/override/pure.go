package main

func user_pure()

func onPure() { panic("pure") }

func pureCalls() (r any) {
	defer func() { r = recover() }()
	user_pure()
	return nil
}
