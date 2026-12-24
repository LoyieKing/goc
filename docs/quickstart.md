# 上手

C 写函数体，Go 来调用。这不是 cgo：goc 把 C 编成 Go 的对象文件，C 在 goroutine 的栈上跑，由 Go 链接器直接接上。

需要 linux/amd64，或 Apple 芯片的 macOS（darwin/arm64，发布页没有 macOS 包，按 [build-from-source.md](build-from-source.md) 自己编），以及 Go 1.18–1.27（`go version`）。arm64 目标要 Go 1.21 以上。目标默认是本机（和 `go build` 一样），`--goos`/`--arch` 交叉编译；目标有 linux/amd64、linux/arm64、darwin/arm64，darwin/amd64 不是目标（`goc env` 列出它们）。C 里不能调用 libc（`printf`、`malloc`），要输出就用 Go 的 `fmt`；`memcpy`、`memmove`、`memset`、`memcmp` 例外，C 没有定义时 `goc go` 会补上。

## 1. 下载

发布页：<https://github.com/LoyieKing/goc/releases>

发布包需要 glibc 2.38 以上（Ubuntu 24.04、Debian 13、Fedora 39 或更新，`ldd --version` 查看）。更旧的系统上 `goc check` 会报 ``version `GLIBC_2.38' not found``，要在那台机器上[从源码编](build-from-source.md)。goc 编出的程序没有这个要求。

```bash
tar -xzf goc-0.0.5-linux-amd64.tar.gz
cd goc-0.0.5-linux-amd64
export PATH="$PWD/bin:$PATH"
goc version
goc check            # 编出并运行 examples/hello，打印 PASS goc check
```

包里有 `goc` 和配套的 Clang、LLVM 工具。换机器时把整个目录拷走。自己从源码编这个包见 [build-from-source.md](build-from-source.md)。

## 2. 第一个程序

```bash
mkdir -p "$HOME/src/goc-hello" && cd "$HOME/src/goc-hello"
```

`go.mod`：

```go
module goc.local/hello

go 1.18
```

`add.c`：

```c
#include "goc.h"

int hello_add(int a, int b) { return a + b; }
```

`main.go`：

```go
package main

import "fmt"

func hello_add(a, b int32) int32

func main() {
	fmt.Printf("hello %d\n", hello_add(20, 22))
}
```

```bash
goc go .              # 产出 ./goc-hello；-o 换路径
./goc-hello           # hello 42
```

`goc go [dir] [-o bin] [参数] [-- clang 参数]` 做三件事：

1. 用 goc 编译目录下的每个 C 和 C++ 文件（`*.c`、`*.cc`、`*.cpp`、`*.cxx`，不递归），得到 Go 可以直接调用的 `hello_add`。这个包导入的其它 goc 包一起编译：同一模块里带这些文件的包，以及其它模块里带这些文件、又没有文件 `import "C"` 的包（和 cgo 放在一起的 `.c` 不碰）。C 可以跨包互相调用（同一个被调用的符号不能有两个包定义）。对象默认在 goc 树的 `build/goc-go/<目录哈希>/`，`--objdir DIR` 换位置（其它包的对象在 `DIR/deps/` 下）。
2. 以 `CGO_ENABLED=0` 和 `go build -a` 编译 Go 部分。`hello_add(20, 22)` 就是一次普通的函数调用。
3. `goc toolexec` 在 Go 的 asm 和 compile 阶段把对象打进包里，由 Go 链接器接上。

几条规矩：

- C++ 里要给 Go 调用的函数写在 `extern "C"` 里。没有异常和 RTTI（[language.md](language.md) §9.1）；标准库不在发布包里，要用仓库里的 [ports/libcxx](../ports/libcxx/README.md)。
- Go 侧为每个 C 函数写同名、无函数体的声明。C 的 `int` 写成 `int32`，`long` 写成 `int64`，`float` 写成 `float32`，`double` 写成 `float64`，结构体写成字段相同的 Go 结构体（参数和返回值都可以，大小不限于寄存器）。写错时 `goc go` 报错并给出正确的签名。不支持变参（[language.md](language.md) §8.2）。
- 包里没有 `.s` 时，goc 写入一个空的 `goc_marker_amd64.s`。Go 拒绝没有任何汇编文件的无函数体声明。它不是 C 函数的桩，把它加入 `.gitignore`。要作为模块发布给别人用的 goc 包例外：模块缓存只读，goc 写不进去，所以要自带每个目标架构的一个 `.s`（内容照抄 `goc_marker_<arch>.s`，例子见 `test/e2e/extmod/dep/calc`）。
- `package main` 产出二进制，默认是 `<目录>/<目录名>`。其它包只编译并打进构建缓存，不接受 `-o`。程序要用带 C 的库包时，对 `main` 包运行 `goc go`（`main` 自己可以没有 C）；单独对库包运行的结果，之后普通的 `go build` 用不上。
- C 在 `main` 以外的包里时，`__go_extern` 写完整的导入路径，例如 `__go_extern("example.com/m/lib.goTwice")`。

C 指针按 goroutine 栈 / C 堆 / Go 堆分色（`sptr`、`cptr`、`gptr`、`uptr`），规则见 [language.md](language.md)。例如：

```c
int goabi_store(sptr(int) out, int v) { *out = v; return v * 2; }
```

```go
//go:noescape
func goabi_store(out *int32, v int32) int32
```

`//go:noescape` 表示这次调用不留下这个指针。

## 3. 参数

| 参数 | `goc go`、`goc check` 默认 | `goc build` 默认 |
|---|---|---|
| `-O0`…`-O3` | `-O3` | `-O0` |
| `--default-ptr-color cptr\|sptr\|uptr\|gptr`、`--no-default-ptr-color` | `cptr` | 不设 |
| `--fast-stack-alloca`、`--no-fast-stack-alloca` | 开 | 关 |
| `--goos linux\|darwin`、`--arch amd64\|arm64` | 本机 | 本机 |

`--fast-stack-alloca` 让 `alloca` 在每个 goroutine 自己的池里内联分配（分段增长，上限 `--shadow-stack-max`，默认 1 GiB），快很多；多个 goroutine 可以同时用。

`--color-report` 打印每个指针最后收成的颜色和来源，不改变编译结果。其余参数（`--opt-extra`、`--llc-extra`、`--pkg`、`--ir-renames`、`--libcall-impl`、`--abi0`、`--keep-tmp`）见 `goc go --help`。goc 不读任何 `GOC_*` 环境变量；不认识的 `-` 参数和 `--` 之后的参数交给 Clang。

morestack 前导、可分裂帧和 sptr 栈图总是打开的（amd64 和 arm64）。

## 4. C 调用 Go

在 C 里用 `__go_extern("pkg.Func")` 标记声明（`include/goc.h`）：

```c
#include "goc.h"
__go_extern("main.go_extern_add")
int64_t go_extern_add(int64_t a, int64_t b);

int64_t use(int64_t a, int64_t b) { return go_extern_add(a, b); }
```

goc 生成一个按 C ABI 调用的 stub：它把参数搬成 Go ABIInternal 的排法，预留溢出区，装好 `g`，带上帧表，然后调用 Go 入口。Go 被调方不需要 `//go:nosplit`，栈可以在调用中增长。Go 的 `string`、`[]T`、接口在 C 侧分别写成 `goc_string`、`goc_slice`、`goc_iface`。结构体可以按值传，多返回值在 C 侧写成结构体。类型对应和 GC 合同见 [language.md](language.md) §8.4，用例在 `test/e2e/go_extern/` 和 `test/e2e/go_extern_abi/`。

**函数指针和闭包。** 给 goc 写的 C 可以直接接收 Go 的 func 值（闭包、方法值、普通函数），像函数指针一样调用：

```c
typedef int64_t binop(int64_t, int64_t);
int64_t fold(gofunc(binop) f, int64_t n) { int64_t a = 1; for (int64_t i = 1; i <= n; i++) a = f(a, i); return a; }
```

Go 侧声明成 `func fold(f func(a, b int64) int64, n int64) int64`，直接传闭包。参数和返回值可以是标量、指针、按值结构体和 `goc_string` / `goc_slice` / `goc_iface`，和 `__go_extern` 相同（[language.md](language.md) §8.8，`test/e2e/gofunc/`）。现成的 C API 只收普通函数指针时（`qsort`、`JS_NewCFunction`），用 `github.com/LoyieKing/goc/cfunc`：`cfunc.New(fn)` 在运行时生成跳板，返回普通的 C 函数指针（§8.7，`test/e2e/callback/`）。

不要在对象里导出名叫 `malloc` 或 `printf` 的符号：外部链接时，进程启动时 libc 会调到它们。

## 5. 不用 goc go，自己链

`goc build foo.c -o foo.goobj` 编一个文件，旁边留下 `foo.gocobj`、`foo.symabis` 和 `foo.ll`，不要改名。一个包里可以有同名的源文件（`a/util.c` 和 `b/util.c`）：`static` 函数和数据的 Go 名字里带着命令行给出的相对路径，绝对路径则带一个目录的哈希。想让产物和目录无关，就用相对路径。然后：

```bash
CGO_ENABLED=0 go build -a -toolexec "goc toolexec -pkg main $PWD/foo.goobj --" -o prog .
```

包里要有一个 `.s`（空文件即可，作用同上面的 `goc_marker_amd64.s`）。`-pkg` 是要打进去的包的导入路径（默认 `main`），多个对象用空格分开，路径里不能有空格或引号；多个包就写多组 `-pkg P 对象…`。必须加 `-a`，否则增量编译可能跳过打包。这个 `.goobj` 只给 Go 链接器用，`gcc` 和 `ld` 读不了它。

C 跨包互相调用，或者用了 C++、弱符号、`thread_local` 时，链接前还要运行一次 `goc resolve`（`goc go` 自己会做）。参数是程序的全部对象，分组写法和 `toolexec` 相同；加 `--cxx-runtime DIR` 时它在需要时编出 C++ 运行时，并打印要把哪个对象加进哪个包。完整例子见 `test/e2e/cxx_cases.sh` 的 `case_cxxbuild`。

`goc cc` 是带 goc 头文件的那个 Clang；`goc env` 打印 goc 用的工具路径（发布包里是 `bin/` 和 `passes/`，仓库里是 `third_party/llvm-19.1.7-clang-build` 和 `build/llvm`），没有参数能换成别的工具。

## 6. 先不要假设这些能用

- 把一份现成的 C 工程丢进目录就链进 Go。C 里调用 libc，要像 `ports/quickjs/host` 那样自带 shim。
- 把 Go 栈上的指针（Go 传给 C 的 `&local`）存进 C 的堆或全局，或交给别的 goroutine（[language.md](language.md) §8.3、§8.5）。C 局部的地址可以：它们在影子栈上。
- 变参、x87、异常、AVX 的 Go 可调用入口。
