# C++

[← 影子栈](shadow-stack.md) · [ARCHITECTURE](../../ARCHITECTURE.md) · [语言合同](../language.md)

C++ 和 C 走同一条编译管线。这篇讲 C++ 多出来的东西：只有 ELF 链接器、C 启动代码和线程库才有定义的构造，怎样落到 Go 对象、Go 链接器和 goroutine 上。语言合同（用户能依赖什么）在 [language.md](../language.md) §9.1，**和标准 C++ 的全部行为差异列在它的 §9.1.1**，改动行为时要一起更新；移植 V8 的计划在 [v8.md](v8.md)。

## 1. 总览

| C++ 的构造 | 在普通工具链里靠谁 | goc 怎么做 | 代码 |
|---|---|---|---|
| 模板、内联函数、虚表、inline 变量 | ELF 弱符号 + comdat | Go 的 `DUPOK`，全程序一份（§3） | `internal/convert/weak.go`、`cmd/goc/csyms.go` |
| 全局构造函数 | `.init_array` | Go 包变量初始化时调用（§4） | `GocCxx.cpp`、`cmd/goc/hooks.go` |
| 全局析构、`atexit` | 进程退出 | 不运行（§4） | |
| 函数内 `static` | libc++abi 的 guard | goc 自带的运行时，等待时挂起 goroutine（§5） | `cmd/goc/cxxrt/goc_cxxrt.cc` |
| `thread_local`、`__thread` | 线程的 TLS 块 | 每个 goroutine 一份，按 g 查表（§6） | `CxxTLS.cpp`、`goc_cxxrt.cc` |
| `operator new` / `delete`、纯虚函数桩 | libc++abi | goc 自带，用户的定义优先（§5） | `goc_cxxrt.cc` |
| 异常、RTTI | libc++abi | 不支持，编译时报错 | `internal/pipeline/cxx.go`、`GocCxx.cpp` |

goc 给 clang 的 C++ 参数是 `-std=gnu++20`（在用户参数之前，可以改）和 `-fno-exceptions -fno-rtti`（在用户参数之后，改不了）。用户写 `-fexceptions` 或 `-frtti` 直接报错。

### 1.1 `goc-cxx`（module pass）

位置：`llvm/lib/Transforms/Cxx/`。它对 C 和 C++ 都运行，排在 `goc-color-escape` 之前，后面的 pass 因此只看到普通函数和普通全局变量：

- `comdat`、`section`、`partition`、`personality` 去掉。弱链接属性保留，转换器只需要它。私有链接（`.L` 名字）的函数改成内部链接，否则 ELF 里没有它的符号。
- 函数别名变成调用原函数的函数：Go 对象不能给一个地址起两个名字。clang 会把完整对象构造函数写成基类构造函数的别名。
- `musttail` 变成普通调用（§8）。
- `preserve_most`、`preserve_all`、`preserve_none` 变成普通的 C 调用约定：否则调用之后几乎没有空闲寄存器，修复帧地址的 pass 也得检查每一个寄存器。`ms_abi` 等别的约定报错。
- `thread_local` 变成控制记录加 `__goc_tls_get` 调用（§6）。
- `llvm.global_ctors` 变成 `__goc_ctor_<优先级>_<文件>`（§4）；`llvm.global_dtors` 去掉。
- IR 里有异常指令时报错退出。

C++ 文件在 `goc-cxx` 之前还跑 LLVM 的 `coro-early`、`coro-split`、`coro-cleanup`。协程帧在堆上，存进去的局部地址必须让影子栈的分类看见；`thread_local` 的地址也不能跨挂起点保存，因为恢复它的可能是另一个 goroutine。

## 2. 名字和 ABI

C 函数 `f` 在 Go 里有两个符号：`包.f.impl`（C 函数体，ABI0）和 `包.f`（给 Go 调用的 ABIInternal thunk）。C++ 链接的函数（`_Z…`、`_GLOBAL__…`、`__cxx_global_…`、`__tls_init…`，见 `internal/lower/cxx.go`）名字不改，也没有 thunk：Go 不能调用它们。Go 声明了一个只有 C++ 链接的同名函数时，`goc go` 报错并给出改法。

两个包里的文件级符号会重名（`foo.cc` 里的 `static`），所以转换器给数据段副本和 GOT 字的名字带上包和文件：`goc.data.<包>.<文件>`、`goc.got.<包>.<文件>`。`foo.c` 和 `foo.cc` 可以并存，后者的对象叫 `foo.cc.goobj`。

## 3. 弱定义：全程序一份

### 3.1 规则

弱定义指 `__attribute__((weak))`，以及 C++ 在每个用到它的文件里都生成的东西：内联函数、模板实例、虚表、inline 变量、模板静态成员、内联函数里的 `static` 和它的 guard。

- **没有强定义**：全程序保留一份。符号名是 `goc.weak.名字`，不带包名，带 `DUPOK`。所有包里的引用都指向它，所以函数地址、虚表地址、静态变量在整个程序里唯一。
- **有一个强定义**：强定义胜出，不管它在哪个包、哪个文件先链接。各处的弱定义不进对象，引用都改指强定义 `包.名字`。
- **有两个包给出强定义，而这个名字被第三个包弱定义或引用**：报错，列出两个包。两个强定义在同一个包里时，由 Go 链接器报重复定义。
- **弱引用**（`extern __attribute__((weak))`）找不到任何定义：地址是 0，C 代码可以判断。

### 3.2 为什么由 goc 判断，不交给 Go 链接器

Go 链接器有 `DUPOK`，没有「强的优先」。两个对象里有同名符号时，它先加载哪个就先留哪个；已经加载了 `DUPOK` 的，后面的强定义不会顶替它；两个都是 `DUPOK` 时，留**较大**的那个。所以谁胜出取决于加载顺序和大小。

goc 在链接前就知道程序的全部对象，由它决定（`cUnit.externs`，`cmd/goc/csyms.go`）：从每个对象的 `.gocobj` 读出强定义、弱定义和引用，算出每个名字该指向哪里，再用 `-extern-pkg 名字=包` 重新转换受影响的对象。`包` 还可以是 `goc.weak`（指向弱定义）或 `-`（没有定义）。重新转换只重跑转换器，不重新编译；所需参数记在 `foo.convert`，结果记在 `foo.resolved`。

手工用 `goc build` + `go build -toolexec` 时没有这一步，要自己运行 `goc resolve`（同样的代码，就地改写对象）。漏了这一步时 `goc toolexec` 报错，不会链接出错误的程序。

### 3.3 链接器可以保留任何一份

同一个内联函数在两个文件里编出来的机器码可以不同：优化器看到的被调函数不一样。goc 有几处结论是「看过函数体」才得出的，如果这份函数体最后没被选中，结论就错了。所以：

- **栈图按内容命名**（`gclocals.goc.sha256.…`）。如果按函数名命名，链接器可能把甲文件的代码和乙文件的栈图配在一起。
- **弱函数的指针形参一律当作可能的栈地址**（`stackPointerArguments`）。别的文件里的调用方也会调到这一份。
- **影子栈分类只相信到处都有的函数体**（`bodyDecides`，`CEShadowClassify.cpp`）：在弱函数里，被调方是 `static` 或 `linkonce_odr` 时才看它的函数体；普通强函数和显式实例化在别的文件里可能只有声明，按外部函数处理。声明、可被替换的定义、`available_externally` 的函数体从不相信。

`test/e2e/cxxodr` 检查地址唯一、强弱规则，以及两份不同的内联函数在搬栈时都正确。

## 4. 全局构造和析构

`goc-cxx` 把一个文件的构造函数按优先级合并成 `__goc_ctor_00200_foo_cc` 这样的函数（优先级固定五位数字，默认 65535）。`goc toolexec` 在编译这个包时，从 symabis 找出它们，生成一个 Go 文件 `goc_cxx_hooks.go`，放在包里其它 `.go` 文件**前面**：

```go
var _ = func() bool {
	__goc_ctor_00200_a_cc()
	__goc_ctor_65535_a_cc()
	__goc_ctor_65535_b_cc()
	return true
}()
```

Go 按声明顺序初始化没有依赖关系的包变量，再运行 `init`；一个包在它导入的包都初始化之后才初始化。由此得到顺序：

1. 被导入的包先构造，再轮到导入它的包。两个互不导入的包之间没有约定顺序。
2. 一个包之内先按优先级，优先级相同按文件名，一个文件之内按定义顺序。
3. 都在这个包自己的 Go 变量初始化和 `init` 之前。

构造函数在 goroutine 栈上运行，和从 Go 调用任何 C 函数一样：可以递归、可以调回 Go。inline 变量和模板静态成员在每个包含它的文件里都有构造代码，靠 guard 保证只构造一次。

**全局析构函数不运行**，`atexit`、`__attribute__((destructor))` 也一样。Go 程序在 `main` 返回或 `os.Exit` 时直接结束，其它 goroutine 可能还在用这些对象；这时析构只会制造崩溃。`__cxa_atexit` 是返回 0 的空函数，函数内 `static` 的析构也不运行。要在退出前做的事（刷新文件等）由 Go 代码显式调用。

没有汇编文件的包不能有 C 声明，Go 编译器也就拒绝这个钩子；`goc go` 会写 `goc_marker_<arch>.s`，手工构建时缺了会报错。

## 5. C++ 运行时：`goc_cxxrt.cc`

编译出来的 C++ 会自己调用一些函数。没有 libc++abi，goc 就把 `cmd/goc/cxxrt/goc_cxxrt.cc`（嵌在 goc 里）编进第一个用到它的包；整个程序只编一次，没用到就不编。里面可以替换的定义都是弱的，按 §3 的规则用户的定义优先。

**内存。** 运行时自带一个分配器：直接用 `mmap`，按大小分级，每级一条空闲链；256 KiB 以上单独映射和归还。`thread_local`、guard 等内部数据总是用它，不用程序自己的 `malloc`：那个 `malloc` 可能用到 `thread_local` 或函数内 `static`。`operator new` 平常也用它；程序里有完整的 C 库（定义了 `malloc`、`free` 和 `posix_memalign`，例如 `ports/libc`）时，`operator new` / `delete` 就是 `malloc` / `free`，对齐形式用 `posix_memalign`，和普通平台一样只有一个堆。程序定义了 `std::get_new_handler`（libc++）时，分配失败先反复调用 new handler。除 C 库的对齐形式外，所有形式（数组、带大小、对齐、`nothrow`）最后都落到 `operator new(size_t)` 和 `operator delete(void *)`，所以只替换这两个就替换了全部，和标准库一致；程序替换了 `operator new(size_t)` 时，对齐形式也总是落到它。没有异常，分配失败时普通形式以 `fatal error: goc: operator new: out of memory` 结束程序，`nothrow` 形式返回空指针。

**函数内 `static`。** guard 的第一个字节表示已经初始化，编译出来的代码先查它，不进运行时。没初始化时进 `__cxa_guard_acquire`：第一个到的 goroutine 登记自己（记 goroutine 编号）并去初始化，其余的把自己挂到登记项上，用 `internal/poll` 的信号量挂起。挂起的是 goroutine，不占线程，`GOMAXPROCS=1` 也能前进。初始化过程中又用到自己时，C++ 说这是未定义行为；goc 查得出来，以 fatal error 结束，不会死锁。

内部锁只保护几条指令，里面不运行用户代码；抢不到锁的 goroutine 让出（`runtime.goyield`）。持有者可能被抢占，所以不能一直空转。

**能引用哪些 runtime 函数。** Go 1.23 起链接器拒绝引用没有标记的标准库符号。这里只用各版本都允许的：`runtime.throw`、`runtime.goyield`、`internal/poll.runtime_Semacquire`、`runtime_Semrelease`。C 里不能启动 goroutine，所以析构用的 goroutine 由 §4 的钩子文件启动。

## 6. `thread_local`：每个 goroutine 一份

goroutine 会换线程，线程的 TLS 没有用。每个变量 `X` 变成一条控制记录：

```
__goc_tlsv_X = { 大小, 对齐, 初始映像（全零时为空）, 序号 }
```

取地址变成 `__goc_tls_get(&__goc_tlsv_X)`：按 g 查哈希表得到这个 goroutine 的块，再按序号取变量，第一次用到时分配并填初值。存储来自 §5 的分配器，不在 goroutine 栈上，所以地址在 goroutine 的一生里不变，可以交给别的 goroutine（在它结束之前）。查找和影子栈一样以 g 为键（[shadow-stack.md](shadow-stack.md) §6）；表项只增不减，查找不加锁。

地址在一个 goroutine 里不变，而一次函数调用不会跨两个 goroutine，所以 `__goc_tls_get` 标成 `memory(none)`，优化器可以合并多次查找。

**动态初始化**沿用 clang 的做法：第一次用到一个文件里的任何一个需要动态初始化的变量时，构造这个文件里所有这样的变量。别的文件经 `_ZTH<X>` 触发它。ELF 里 `_ZTH<X>` 可以不存在（弱引用）；这里让定义 `X` 的文件总是定义它，没有事做就是空函数。

### 6.1 g 会被重用

goroutine 结束后，它的 g 会给新的 goroutine 用；只用 g 作键，新的就会看到旧的值。runtime 从不重用的是 goroutine 编号（goid），所以表项同时记 g 和 goid：

- 查找时 goid 不同，说明旧主人已经结束。旧块从表项上摘下，新 goroutine 从空块开始。**每次查找都比较，所以新 goroutine 不可能看到旧值。**
- goid 和 g 的状态字（`atomicstatus`）在 `runtime.g` 里的偏移按 Go 版本取自 `internal/gometa`（`g_offsets`，由 `cmd/goc-gometa` 从 DWARF 读出）。

### 6.2 析构

runtime 不通知 goroutine 结束。结束的 goroutine 在两种时候被发现：它的 g 被重用，并且新主人用到了 `thread_local`；或者某个 goroutine 第一次用 `thread_local` 时做的清扫。清扫看一遍所有表项，每「表项数 + 16」次首次使用做一次，均摊是常数。

有析构函数要运行的块交给一个专门的 goroutine。它把块挂到自己名下再逐个调用（后登记的先析构），所以析构函数里看到的 `thread_local` 是那个已结束 goroutine 的。

因此：**析构函数会运行，但时间不确定，而且不在原来的 goroutine 上**；程序结束时还没清扫到的不运行。

需要确定的时间时，C++ 代码自己调用 `goc.h` 的两个函数：

- `goc_tls_finish` 在当前 goroutine 上运行它的析构函数，再把每个变量的存储**原地**恢复成初始映像。不能释放存储：`__goc_tls_get` 是 `memory(none)`，调用者的寄存器里可能还有旧地址。「这个文件的动态初始化做过没有」的标志本身也是 `thread_local`，一起复原，所以下次使用时重新构造。
- `goc_tls_reap` 做一次清扫，然后在当前 goroutine 上运行所有待运行的析构函数。运行期间表项临时指向死者的块，结束后换回自己的。

## 7. 栈会移动

C++ 里几乎处处是指针：`this`、引用、lambda 捕获、返回值缓冲。它们都按已有的两条规则处理，没有 C++ 专用的机制：

- 地址没有离开 goc 能看到的范围（寄存器、溢出槽、本函数和已知函数体的被调方的局部变量）：对象留在 goroutine 栈上，搬栈时栈图和修复代码改正这些指针。
- 地址可能存到别处：对象放影子栈，地址不变（[shadow-stack.md](shadow-stack.md) §4）。

C++ 让几处原来碰不到的地方变得常见：

- **返回对象的隐藏指针。** C 里它只是 ABI 细节，被调方可以在别处构造再拷贝。C++ 的对象看得见自己的地址（构造函数可以保存 `this`，返回值直接构造在调用方的变量里），所以 C++ 链接的函数的结果缓冲是普通指针参数：被调方让它逃逸时，调用方的变量放影子栈。
- **装着指针的小类**（引用包装、迭代器、`span`）在 arm64 上以 `[2 x i64]` 传递，在局部变量之间用 `memcpy` 拷贝。分类要跟着地址穿过这些形式；`goc-stackmap` 只把「本函数自己帧的地址被拷到未知位置」当作错误，形参和调用结果不算。
- **虚函数调用和成员函数指针**是间接调用，按外部函数处理：传进去的局部地址一律上影子栈。

## 8. 限制

- **没有尾调用。** `[[clang::musttail]]` 和协程的对称转移是普通调用，栈随转移次数增长，回到调用 `resume` 的地方才释放。Go 的表无法描述函数中途消失的帧。
- **协程**可以用，但没有 `<coroutine>` 头文件（C++ 标准库是 [v8.md](v8.md) 的 M3）。
- **Go panic 穿过正在初始化的函数内 `static`**：panic 不运行 C++ 清理代码，guard 停在「正在初始化」。同一个 goroutine 再用它会 fatal error，别的会一直等。穿过一般 C++ 帧的 panic 同样不运行析构函数。
- **带 `gptr` 成员的类**不能让对象地址逃逸，和 C 结构体相同；对这种对象调用虚函数或别的文件里的成员函数就算逃逸。编译器靠看见 `gptr` 被存进或读出对象来认出它。如果整个文件里都没有这样的读写（对象全由别的文件里的构造函数填），就认不出，也不报错：对象放在影子栈上，里面的 `gptr` 不是 GC 根。C 里由外部函数填充的结构体有同样的问题，不是 C++ 带来的。
- 全局析构不运行（§4），`thread_local` 析构时间不定（§6.2）。

## 9. 测试

| 用例 | 内容 |
|---|---|
| `test/lit/Cxx/`、`test/lit/ShadowStack/08_struct_values.c` | `goc-cxx` 的每种改写、弱函数的分类规则、结构体值里的地址 |
| `test/e2e/cxx` | 语言特性，16 个 goroutine，栈不断增长 |
| `cxxinit` `cxxguard` `cxxtls` `cxxnew` | §4、§5、§6 |
| `cxxodr` | §3，两个包，C 和 C++ 混合 |
| `cxxcoro` | 协程，包括换 goroutine 恢复 |
| `cxxerr` | 该报错的都报错，不崩溃 |
| `cxxbuild` | 不用 `goc go`，手工构建 |

`test/e2e/cxx_cases.sh` 在本机以 `-O0`、`-O1`、`-O3` 运行；有 elfuse（环境变量 `ELFUSE` 或在 `PATH` 里）时再跑 linux/amd64 和 linux/arm64。elfuse 经 Rosetta 运行 amd64 程序，多个 CPU 时不保证 x86 的内存次序，所以给它一个 CPU。
