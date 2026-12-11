module goc.local/e2e

go 1.18

require goc.local/extdep v0.0.0

replace goc.local/extdep => ./extmod/dep

require github.com/LoyieKing/goc/cfunc v0.0.0

replace github.com/LoyieKing/goc/cfunc => ../../cfunc
