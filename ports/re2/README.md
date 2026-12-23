# ports/re2

RE2 (C++) compiled by goc, on [ports/abseil](../abseil/README.md): a test of
the C++ library from end to end on code of moderate size. For regular
expressions in a Go program use Go's own `regexp`.

| Path | What |
|------|------|
| `VERSION`, `fetch.sh [TARBALL]` | the pinned release; downloads it to `third_party/re2` |
| `build.py` | `build/ports/re2/objects` |
| `tests/re2_test.py [--move] [--quick]` | RE2's own tests, all of its Makefile, with GoogleTest from the V8 tree (`V8_DIR`, see ports/abseil) |

```bash
ports/libcxx/build.py && ports/abseil/build.py
ports/re2/fetch.sh && ports/re2/build.py && ports/re2/tests/re2_test.py
```

All 20 programs (168 tests) pass. On moving stacks 17 of them were run to the
end and pass; `exhaustive_test`, `exhaustive1_test` and `exhaustive2_test`
take three to ten minutes each on the normal runtime and several times that
there. `--quick` leaves out the long ones.
