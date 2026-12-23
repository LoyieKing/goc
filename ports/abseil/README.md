# ports/abseil

Abseil (C++) compiled by goc, on [ports/libcxx](../libcxx/README.md). The
source is the copy in the V8 tree (`ports/v8/fetch.sh`), because V8 patches it;
the port changes nothing.

| Path | What |
|------|------|
| `build.py` | compiles every file that is not a test or a benchmark: `build/ports/abseil/objects`. V8's `d8` uses 148 of the 160 |
| `abseil.go` | Go package `abseil`, for a program to import |
| `tests/abseil_test.py` | Abseil's own tests, with the reasons for what fails in `abseil.expect` |

`V8_DIR` is the directory `fetch.sh` filled, if that is not `third_party/v8`.

A stack trace (`absl::GetStackTrace`, and so the ones in log messages) follows
frame pointers and symbols of the C kind; Go's traceback is the one to read.
