module goc.local/v8go-bench

go 1.25.0

require (
	github.com/tommie/v8go v0.46.0
	goc.local/v8harness v0.0.0
)

require (
	github.com/tommie/v8go/deps/android_amd64 v0.0.0-20261219184049-ce8b817686fd // indirect
	github.com/tommie/v8go/deps/android_arm64 v0.0.0-20261219184049-ce8b817686fd // indirect
	github.com/tommie/v8go/deps/darwin_amd64 v0.0.0-20261219184049-ce8b817686fd // indirect
	github.com/tommie/v8go/deps/darwin_arm64 v0.0.0-20261219184049-ce8b817686fd // indirect
	github.com/tommie/v8go/deps/linux_amd64 v0.0.0-20261219184049-ce8b817686fd // indirect
	github.com/tommie/v8go/deps/linux_arm64 v0.0.0-20261219184049-ce8b817686fd // indirect
	github.com/tommie/v8go/deps/windows_amd64 v0.0.0-20261219184049-ce8b817686fd // indirect
)

replace goc.local/v8harness => ../harness
