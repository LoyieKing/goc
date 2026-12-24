module goc.local/v8bench

go 1.21

require (
	github.com/LoyieKing/goc/ports v0.0.0
	goc.local/v8harness v0.0.0
)

replace (
	github.com/LoyieKing/goc/ports => ../../..
	goc.local/v8harness => ../harness
)
