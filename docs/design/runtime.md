# 运行时模型

[← 目标文件与链接](objects-link.md) · [ARCHITECTURE](../../ARCHITECTURE.md) · [Go 版本 →](go-versions.md)

goc **没有自己的调度器或 GC**，用的就是 Go 运行时。生成的代码只需要遵守 Go 运行时的几条约定。本篇说明每条约定由谁保证。

## 1. 栈增长：morestack

| 约定 | 谁保证 |
|---|---|
| 入口比较 SP 和 `g.stackguard0`，不够就调用 `runtime.morestack_noctxt` | `GocStackCheck` + 架构钩子（[codegen.md](codegen.md) §4） |
| morestack 调用时 g 在 G 寄存器（amd64 R14；arm64 X28） | x86 冷块 `movq %fs:-8, %r14`；arm64 X28 全程保留 |
| morestack 返回后重新执行检查 | 冷块最后跳回检查块 |
| 不在函数中间改变 SP（pcsp 必须精确） | `no-realign-stack`、`-no-x86-call-frame-opt`、动态 alloca 改成 `goc_dynalloc` 池 |
| 检查区和冷块不可抢占 | `UNSAFE_POINT` = −2（`GocObjTablesWriter.cpp`）；带 `"goc-nopreempt"` 的函数（gptr 写屏障辅助函数，§3）整个函数都是 −2 |
| 小叶子函数可以不检查 | `NoSplit`：链接器的 nosplit 预算计账 |

为什么不用 Go 的 `NOSPLIT` 帧 + 切栈：那就是 cgo 的做法，每次调用都要 `entersyscall` 级别的开销。goc 的 C 帧就是 goroutine 栈上的普通帧。

## 2. 搬栈：stackmap 与指针修正

Go 搬栈（`copystack`）时：
- 新栈 = 旧栈原样复制；
- 遍历每个帧，按该 pc 的 **locals/args 位图**，把落在旧栈范围 `[old.lo, old.hi)` 内的字加上 `delta`（`adjustpointer`）；
- 保存的帧指针链也会被调整。

所以 goc 必须保证：**跨调用存活的栈地址，要么在位图标记的槽里，要么能在调用后重新算出来。** 分工：

| 情况 | 处理 | 位置 |
|---|---|---|
| SSA 栈指针跨调用存活 | 调用前存进 `goc.spill.root` 槽，记 stackmap，调用后用到时 volatile 读回；`基址 + 常量` 只给基址建槽 | `goc-stackmap` |
| 指针实参（可能指向调用者帧） | amd64，以及 arm64 上不在 x0–x7 里的实参：`goc.arganchor` 槽，同上。arm64 上 x0–x7 里的指针实参不建槽：从入口起当作可能的帧地址，跨调用时放在 CSR 或溢出槽里，调用后按 `delta` 平移 | `goc-reanchor`；arm64 `GocA64FrameAddrFix` |
| 局部槽里存着栈地址（`int *q = &x` 没被优化掉、`&s->token`） | `!goc.frame.words` 标记 → `.goc.funcs.sptr_slots` + gcmaps 位 | `goc-reanchor` / `goc-stackmap` → `GocObjTables` |
| 局部变量地址 `RBP+c` 被放在 CSR / 溢出槽 | 调用后 `LEA` 重新计算或按 `delta` 平移；做过未知运算的（`p - x`）平移后落在新栈里才改 | `GocX86FrameAddrFix`；arm64 `GocA64FrameAddrFix` |
| 地址传给过调用（实参、sret、存进内存）的栈上结构体 | 被调方可能往指针型字段里写栈地址：这些字段整个函数都标 `!goc.frame.words`（入口清零）；同样处理收到「来历不明」指针（调用结果、形参、内存读出的值）写入或 `memcpy` 的结构体。这些「软」字也可能放着 C 指针或 NULL：`adjustpointer` 只改旧栈范围内的值，GC 忽略不在 Go 堆里的指针，所以无害；拷贝出去时不像普通栈图字那样要求目标可追踪 | `goc-stackmap` |
| 从上面这类字段读出的指针、按寄存器返回的结构体里的指针成员、通过指针形参读出的指针（形参可能指向调用方栈上的结构体，调用方也可能是 Go），以及再经这些指针读出的指针（lambda 按引用捕获 lambda，隔几层、中间经过局部变量都算） | 当作可能的栈指针，跨调用时进 `goc.spill.root` | `goc-stackmap`（`outFieldPointers`） |
| 从内存里传进来的指针：按值结构体的字段（amd64 `byval`、arm64 >16 字节或含 `?` 的结构体按指针传）、栈上传的实参 | 读出的值当作可能的帧地址：放在 CSR / 溢出槽里跨调用时按旧栈区间平移（`isCallerArgMemory`；arm64 上序言保存 x30 之后，寄存器分配器把它当普通寄存器用，经 x30 溢出的值也算）；读出后在 IR 里跨调用的，进 `goc.spill.root` | `Goc/CallerMemory.h` → `GocX86FrameAddrFix`、`GocA64FrameAddrFix`；`goc-stackmap` |
| 后端为运算生成的库函数调用（i128 的除法和与浮点互转、`fmod`、没有 SSE4.1 时的 `floor`、fp128 和 half 运算等） | 先在 IR 里写成显式调用，和别的调用一样是安全点、有栈图；还漏掉的 goc-llc 打警告 | `goc-stackmap`（`SMLibcalls.cpp`）、`GocObjTables` |
| -O0 下非 gptr 的指针形参（默认颜色 cptr 也算） | 入口溢出槽整个函数标进帧图 | `goc-stackmap`（`stackFormalSlots`） |
| 指针向量（-O2 起 SLP 把同一指针存进几个字段，`<N x ptr>` 跨调用） | 帧图和寄存器修正都不看向量：调用后的用处改用按标量元素重建的向量，元素各自进 `goc.spill.root` | `goc-stackmap`（`splitPointerVectors`） |
| 冷块里保存的参数寄存器 | morestack 调用点自己的位图（`stubSlots`） | `GocStackCheck` |
| 栈地址以整数存在 `uintptr_t` 局部变量 / 小数组里 | 地址没传出去、每次写入都是 0 或地址本身（± 小常数、低位标记、向下对齐）：整个槽标 `!goc.frame.words`（入口清零） | `goc-stackmap`（`addressIntSlots`） |
| morestack 桩保存的参数寄存器（arm64） | 指针实参和 x8（sret 缓冲区）进桩的栈图；小结构体按 `i64` / `[2 x i64]` 传，里面可能藏着指针，也可能是小整数，不进栈图，由桩自己按旧栈区间平移 | `goc::a64EntryRegs`、`GocAArch64StackCheck` |
| 按值传、落在出参区的结构体 | 指针字段记进调用点的栈图，union 字段除外。clang 把小结构体写成整数（amd64 上只装一个指针的结构体，寄存器用完后是 `i64`；arm64 是 `i64`、`[2 x i64]`），所以 `goc-color-escape` 一开始就按 clang 的 IR 给实参和形参标 `goc.ptrwords="偏移,…"`；没有标记时从取值来源或被调方反查。amd64 上带标记的 `i64` 形参到了寄存器里也当指针 | `markAddressWords`、`outgoingPointerWords`（`ArgumentWords.cpp`） |
| 指针以 `ptrtoint` 的整数形式跨调用 | 在使用处重新算，跨调用活着的是指针 | `sinkPointerIntegers` |
| 由指针实参、根槽或栈图字算出的地址（`p + 8` 被提到循环外；arm64 上 `ldp …, [x8, #-24]!` 写回的基址） | 当作“可能是栈地址”，按旧栈区间平移 | `GocX86FrameAddrFix`、`GocA64FrameAddrFix` |
| 指针类型的字里放着小整数（`(void *)2`） | Go 默认在搬栈时对它报 fatal；`goc toolexec` 在链接时把 `GODEBUG` 默认值设成 `invalidptr=0` 关掉这个检查（go1.21 起；`//go:debug` 和环境变量优先） | `cmd/goc/toolexec.go` |
| 栈上存的是整数（小常数） | **不能**标记：Go 遇到 `0 < p < 4096` 的「指针」会报 `bad pointer in frame`（go1.21 之前关不掉）；所以上一行要求每次写入都不是小整数 | `goc-stackmap` 只报指针类型和上一行 |

例如一个在两次调用之间把 `&buf[i&7]` 留在局部槽里的 `walk()`，`goc tool objdump dump` 显示的槽标记：

```
func walk.impl size=255 frame=64 … flags=0x49 … sptr=[16]
  gcmaps args=0 locals=7
    pc=70 args= locals=20
    pc=81 args= locals=20
```

`sptr=[16]` = `BP-16` 处的槽存着 `&buf[i&7]`，两次调用的返回地址处 locals 位图都标了它。

## 3. GC：goc 帧里的 Go 指针

**Go 内存指针在 C 里叫 `gptr`**（合同见 [language.md](../language.md) §3.5）。Go 的堆不移动，所以 `gptr` 不需要搬栈修正，只需要两件事：C 帧持有它时它是 GC 根，往 Go 内存写的时候走写屏障。

**颜色（`ColorAnalysis.cpp`、`CECheck.cpp`）。** `gptr` 的来源：带 `gptr` 注解的形参（入口块里 `store %arg → gptr 槽` 把形参本身染成 gptr；别的颜色的形参同样把颜色带给形参本身，例如 `goc_uptr` 形参是已编码的 uptr）、返回 `gptr` 的被调函数、从 Go 内存里读出的指针（`goHeapAddress`：地址由 gptr 值经 GEP 派生），以及 gptr 字段注解。没写颜色的局部变量收到 gptr 时被「收养」为 gptr 槽（`adoptGptrDefaultSlots`）。`CECheck` 禁止把栈指针、`uptr` 写进 Go 内存，禁止对 Go 内存里的指针做原子更新。gptr 形参带上 `"goc.gptr"` 属性，交给栈图 pass。

**GC 根（`SMStackMap.cpp`）。** 复用 sptr 的帧图机制：`goPointers(F)` 从 gptr 形参和 gptr 色指令出发，沿 GEP / cast / phi / select / 从 Go 内存的 load 求闭包。

- 跨调用活着的这些 SSA 值和 sptr 一样走溢出根（`goc.spill.root` + stackmap）。
- 跨安全点的 gptr 形参在入口存进 `%goc.gptr.arg` 槽并打 `!goc.frame.words`。
- gptr 色的 alloca、存了 Go 指针的局部结构体字段、从 Go 内存 `memcpy` 到栈上结构体的指针字，也打 `!goc.frame.words`。
- `GocObjTables.cpp` 对所有带 `!goc.frame.words` 的函数生成帧位图（以前只看 sptr 函数，-O2 下会丢 gptr 槽）。

Go 的 GC 扫描 locals 位图时同时看到栈指针和 Go 指针：前者在栈范围内，搬栈时修正；后者指向堆，被标记。

**写屏障（`CEGptr.cpp`）。** Go 1.23 起链接器检查 `linkname`，`runtime.bulkBarrierPreWrite`、`gcWriteBarrier` 都不能引用。只用运行时公开推送过的三个符号：

- `runtime.writeBarrier`：首字节是 `enabled`，各版本一致。
- `sync/atomic.StorePointer`：在运行时里实现，自带单字写屏障。
- `runtime.memclrHasPointers(ptr, n)`：对目标区间做 `bulkBarrierPreWrite(nil 类型)`（按目标自己的堆位图或 data/bss 位图找指针字，shade 旧值），然后清零。

`lowerGoMemoryWrites` 把写进 Go 内存的操作改成调用本 TU 生成的三个内部辅助函数：

| 操作 | 辅助函数 | 标记期间（`writeBarrier.enabled`） | 否则 |
|---|---|---|---|
| 指针存储 | `goc.gptr.store` | 对齐时调 `StorePointer` | 普通存储 |
| `memcpy` / `memmove` / 结构体拷贝 | `goc.gptr.memmove` | 按 512 字节分块经栈缓冲：清零（shade 旧值）→ 写入 → 再清零（shade 新值，只 shade 真正的指针字）→ 再写入；方向按 memmove 语义 | 按字拷贝 |
| `memset` | `goc.gptr.memset` | 先 `memclrHasPointers` 对齐区间，再填充 | 直接填充 |

所有对齐字都用一次对齐的字存储写入，GC 不会看到撕裂的指针。辅助函数带 `"goc-nopreempt"`：goc-llc 把整个函数的 `PCDATA_UnsafePoint` 记成 -2，异步抢占不会停在「已 shade、未写入」之间（C 函数体的表里是可抢占的 -1，但见下）。外部符号通过每个 TU 一份的 `dso_local` stub（`goc_wb_store_<hash>` / `goc_wb_clear_<hash>`）调用，stub 的 Go 调用约定由 `__go_extern` 机制生成。

**C 代码实际上从不被异步抢占。** goobj 里的 C 函数带 `FuncFlagAsm`（`internal/goobj/link.go`，和汇编器写出的一样），runtime 的 `isAsyncSafePoint` 遇到它就放弃。C 只在函数入口的栈检查处让出。所以不调用函数的循环（自旋锁）会一直占着 P：这样的 goroutine 达到 `GOMAXPROCS` 个时，别的 goroutine 和定时器都不运行，GC 的 STW 也要等它。去掉这个标志后循环能被抢占（2026-12-23 试过，go1.25/amd64），但 `asyncPreempt` 不保存 x87 状态和 YMM 高半部分，而 C 会用它们，所以没有改。

**验证。** `test/e2e/gptr/` 在持续 GC 的 goroutine 和 `GODEBUG=gccheckmark=1` 下运行（gccheckmark 会在 STW 时重新标记一遍，发现并发标记漏掉的对象就直接 fatal）。去掉写屏障、只去掉 memmove 屏障、或去掉 gptr 根，这个用例都会稳定失败。

**仍然不是根的：** C 堆、C 全局里的 Go 指针；没被染成 `gptr` 的 Go 指针（例如默认 `cptr` 下的裸 `T *` 形参）。

## 4. uptr：可以放进堆里的栈指针

问题：栈地址存进**堆或全局**（Go 搬栈看不到的地方），搬栈后就失效。uptr 是这种地址的编码。合同见 [language.md](../language.md) §3.3，API 声明在 [`include/goc_uptr.h`](../../include/goc_uptr.h)。

goc 默认的影子栈（[shadow-stack.md](shadow-stack.md)）把地址会逃逸的 C 局部挪出 goroutine 栈，编译器不再自动插 uptr 编码/解码。这一节描述的是显式 API（sptr 部分已废弃）的行为。

goc 没有运行时库。下面每个 helper 的实现都由编译器给出：`goc-uptr-inline`（`llvm/lib/Transforms/StackMap/SMUptrInline.cpp`）把对它们的调用换成模块内的 `internal alwaysinline` 函数体，`goc build` 在 `-O0` 下也会跑这个 pass。所以 goc 生成的对象不引用任何外部 uptr 符号，也不需要额外链接一个 C 文件。amd64 和 arm64 都一样。

### 4.1 字的布局（amd64 / arm64 用户态地址）

| 位 | 含义 |
|----|------|
| 63 = 0 | 绝对的 `cptr` 地址，直接当指针用 |
| 63 = 1 | 栈编码：相对所属 g 的 `stack.hi` 的偏移 |

栈编码字的其余位：

| 位 | 含义 |
|----|------|
| 62 | 0：带所属 goroutine 的标签；1：不带标签（显式 `_hi` API 编出的字，32–62 位全是 1，和旧格式一样） |
| 32–61 | 标签：所属 g 地址的 30 位哈希（`((g >> 4) × 0x9E3779B97F4A7C15) >> 34`） |
| 0–31 | 偏移，`int32` 补码。Go 栈最大 1 GiB，所以放得下；放不下时编码 FATAL |

解码一律是 `abs = hi + (int64_t)(int32_t)stored`。带标签的字在解码前比对当前 g 的标签，不一致就 FATAL：`goc FATAL uptr: stack pointer used on a goroutine other than its owner`。这样把 `JSContext` 这类持有 uptr 的 context 交给别的 goroutine，就会在第一次解码时停下来，而不是把偏移加到错误的 `stack.hi` 上、读写别的栈。编码时取当前 g 的标签；g 地址在 goroutine 生命期内不变（搬栈只改 `stack.lo/hi`），所以搬栈不影响标签。

检查的覆盖面和局限：
- 检查发生在每次解码（当前 g 的 `goc_uptr_as_sptr`）。
- 显式 `_hi` API（`goc_uptr_from_sptr_hi` / `goc_uptr_as_sptr_hi`）由调用方指定栈，编出的字不带标签，解码时也不检查。
- 没存进内存、以绝对地址形式出现的 `sptr`（寄存器、栈槽里的 C 局部）不经过编码，不检查。它离开这条 goroutine 只能经过 Go 侧（`uintptr` 之类），那是 Go 代码自己的事。
- 漏检：两个 g 的标签相撞（约 2^-30）；goroutine 已经退出、它的 g 被运行时复用给新 goroutine 时，旧字的标签和新 goroutine 相同。
- Go 侧的 `__go_extern` stub 把 MSB=1 的指针参数按 `hi + sext32` 解码，不查标签：这些字是本 goroutine 的 C 刚传过来的。

### 4.2 怎么读 g

| 架构 | g | `stack.lo` | `stack.hi` |
|------|---|-----------|-----------|
| linux/amd64 | `movq %fs:-8, reg`（和 morestack 序言同一个 TLS 槽） | `g+0` | `g+8` |
| linux/arm64、darwin/arm64 | `x28`（llc `+reserve-x28`，clang `-ffixed-x28`） | `g+0` | `g+8` |

darwin/arm64 另外保留 x18（平台寄存器，内核随时可能改写）：clang `-ffixed-x18`、llc `+reserve-x18`。darwin/amd64 不是目标：amd64 代码从 linux 的 TLS 槽 `%fs:-8` 读 g，而 darwin/amd64 的 Go 把 g 放在别处，`goc` 直接拒绝。

g 的读取是 `readnone`（g 在 goroutine 生命期内不变），O3 会合并它；`goc-stackmap` 里的 `localizeTlsG` 再把它放回各个使用点旁边（同一个基本块里两次安全点之间读一次），因为重读（arm64 一条 `mov`，amd64 一次 `%fs:-8` 的 load）不比从栈上取回贵，跨调用保留却要占一个寄存器。`stack.lo` / `stack.hi` 的读取是 `volatile`：它们只会在调用里改变，但 morestack 序言是在这层 IR 之后才插入的，O3 证明为 readonly 的调用照样可能搬栈。

### 4.3 helper 一览

| 函数 | 行为 |
|------|------|
| `goc_stack_hi()` / `goc_stack_lo()` | 当前 g 的 `stack.hi` / `stack.lo` |
| `goc_shadow_block(after, &size)` | 从新到旧列出当前 goroutine 的影子栈的块（第 5 节的段，去掉段头，到游标为止），给保守式 GC 扫描 |
| `goc_uptr_from_cptr(p)` / `_hi(p, hi)` | 原样存；MSB 已经是 1 就 **FATAL** |
| `goc_uptr_from_sptr(p)` / `_hi(p, hi)` | `off = abs - hi`；MSB 不是 1（地址不在 hi 之下）就 **FATAL** |
| `goc_uptr_as_cptr(u)` / `_hi(u, hi)` | 要求 MSB=0，否则 **FATAL** |
| `goc_uptr_as_sptr(u)` / `_hi(u, hi)` | 要求 MSB=1，`abs = hi + off`，否则 **FATAL** |
| `goc_uptr_from_ptr(p)` | `p` 落在 `[stack.lo, stack.hi)` 就按 sptr 编码，否则原样 |
| `goc_uptr_decode(u)` | 按 MSB 解码，不检查；MSB=0 的普通地址原样返回 |
| `goc_uptr_require_cptr(p)` | `p` 落在当前栈上就 **FATAL** |
| `goc_dynalloc` / `goc_dynrelease` | 动态 `alloca` 的降级，见第 5 节 |

不带 `_hi` 的版本读当前 g；`_hi` 版本用调用者给的 `stack_hi`。`goc_uptr_is_stack_encoded` / `goc_uptr_is_cptr_encoded` 是头文件里的 `static inline`。

`goc_uptr_from_ptr` / `goc_uptr_decode` / `goc_uptr_require_cptr` 以前由 `goc-color-escape` 自动插入（v0.2.2 的隐式 uptr），影子栈之后编译器不再插，函数体留给手写代码用。

### 4.4 FATAL

错 tag 不返回。helper 调用模块内的 `goc.uptr.fatal`（`internal`、`noinline`、`cold`），它用裸系统调用 `write(2, …)`（Linux amd64 `syscall` 1、Linux arm64 `svc #0` 64、darwin arm64 `svc #0x80` 4；所有目标都用 Linux 三元组，驱动用 `-goc-goos` 告诉 pass 目标 OS）打印一行 `goc FATAL uptr: <原因>`，然后执行 `llvm.trap`（amd64 `ud2`，arm64 `brk`）。不用 libc；Go traceback 认不出这个 trap 时，消息还在 stderr 上。宿主测试里进程以 SIGILL 退出（rc 132）。

### 4.5 搬栈不变式

堆上 MSB=1 的字在栈复制下不变：运行时把活的绝对指针加上 `delta`、把 `hi` 改成 `hi' = hi + delta` 之后，同一个编码字仍然满足 `hi' + enc == abs'`。

用不属于自己的 g 的 `stack.hi` 解码 MSB=1 的字是逻辑错误（算出错的地址）。这和 tag 不符的 FATAL 是两回事；所属关系由引擎保证（一个 JS runtime 对应一个 g）。

消费者（`goc-color-uptr-encoded`）要把这个字当作带 MSB 标记的不透明值：不能当绝对指针放进 Go 指针图，不能套 gptr 写屏障，解码只用所属 g 的 `stack.hi`。

### 4.6 限制

表示里没有 goroutine 指针，解码用当前 g。持有显式 uptr 的对象只能在所属 goroutine 上用（[language.md](../language.md) §8.3）。影子栈上的 C 局部没有这个限制：地址是普通绝对地址。

## 5. 动态 alloca：`goc_dynalloc` 池

Go 的 pcsp 表描述不了函数中间的 SP 变化，所以 VLA / `alloca` 不能真的移动 SP。
`goc-color-escape` 的 `lowerDynamicAllocas` 把动态 `alloca`（`alloca(n)` 和任意元素类型的 VLA）换成 `goc_dynalloc(count × sizeof(T), &scope)`（乘法溢出按 `~0` 传入，由 `goc_dynalloc` 报 FATAL；对齐超过 16 时多要 `对齐 - 16` 字节，结果向上取整），返回前插入 `goc_dynrelease(&scope)`。结果是 `cptr`，不在 goroutine 栈上。clang 给每个 VLA 作用域生成的 `stacksave` / `stackrestore` 换成同一个 scope 上的 `goc_dynsave(&scope)` / `goc_dynrestore(&scope, mark)`：作用域结束（循环里是每一轮）时退回到进入时的位置，和原生 C 一样，作用域里的 `alloca` 也一并释放。`goc-uptr-inline` 按 `--fast-stack-alloca` 给出两种函数体：

| 模式 | 实现 |
|------|------|
| `--fast-stack-alloca`（`goc go` 和 QuickJS 默认） | 每个 goroutine 一个分段的池（地址空间，`MAP_NORESERVE`，只有碰到的页占内存；分段见下文），内联指针碰撞，16 字节对齐，不清零。项第一次被占时用原始系统调用 mmap 16 MiB 的首段，之后一直留给下一个占它的 goroutine。函数第一次分配时压一个 32 字节的头 `{上一个头, depth, 表项, 未用}`，scope 槽记下头的地址作水位（mark），同一函数后面的分配和返回经头里的表项指针找到池，不再查表。最外层分配过的 C 帧返回、池里不再有头时归还表项。VLA 的 `goc_dynsave` 在函数还没有头时先压一个（0 字节的第一次分配），返回当前游标地址；`goc_dynrestore` 检查它在本函数的池内，不退到本函数的头以下，水位高于游标（中间被收回过）时保持游标 |
| `--no-fast-stack-alloca` | 每次 `malloc(32 + bytes)`。每个块带 32 字节的头 `{上一块, depth, 表项, 本帧的 mark}`，一个 goroutine 的所有块串成一条链（新的在前），链头存在它在 `goc.alloca.htab` 里的表项上。函数的 scope 槽存它的第一块（mark），返回时从链头一路 `free` 到 mark（含）；链空时归还表项。`goc_dynsave` 在函数还没有块时先分配一个 0 字节的块，返回链头；`goc_dynrestore` 从链头往下 `free`，到这个头或本函数的第一块为止。`malloc` / `free` 可以用 `--ir-renames` 换成别的分配器；`goc go` 不链 libc，要由程序自己提供（`test/e2e/vla/heap.c`、`test/e2e/poolgo/gomalloc.c`） |

池模式的压头和弹头内联在每个用到它的函数里，只处理常见情形：

- 压头：表项在哈希槽上（属主是 g，或能用 CAS 取回自己的 `g|1`），栈顶的头还活着，当前段放得下。
- 弹头：头里的表项属于当前 g，头在当前段里；弹空时池没有长过段。

别的情形各调一次冷函数，由它做完整个操作：`goc.alloca.push(字节数, depth 字)`（找或占表项、弹死帧、换段、压头）和 `goc.alloca.pop(头)`（查水位、跨段弹出、trim、归还）。调用方没有别的值要跨过这次调用。属于某个 g 的表项上总有至少一个头（占和压在同一次 `push` 里，弹掉最后一个头就归还），所以内联的压头不用判断空池。

两种模式都是每个 goroutine 一个 C 帧的影子栈，经 BSS 里的表按 g 指针找到。地址会逃逸的 C 局部也合成一帧放在这里（`goc_shadowalloc` / `goc_shadowrelease`，与 VLA 共用 scope，在局部第一次用到的位置分配，[shadow-stack.md](shadow-stack.md) §5）：池模式用 `goc.alloca.tab`，malloc 模式用 `goc.alloca.htab`，布局相同。表是一块 16384 项（每项 64 字节 `{g, base, cur, top, end, spare, total, first}`，后五个只有池模式用）加一个“下一块”指针的结构：

- 先看 g 的哈希槽，命中只要一次比较；否则走冷函数 `goc.alloca.claim` / `goc.alloca.hclaim`，沿探测序列找自己的项，到第一个从没用过的槽（`g = 0, first = 0`）为止，没有就用 CAS 占下路上第一个空槽。
- 归还表项时属主字写成 `g|1`：谁都可以占，但记着原来是谁的。哈希槽上还是自己的 `g|1`，说明归还后没人占过，自己在别处也没有项（占别处的前提是哈希槽被别人拿走，那样这个字就变了），用一次 CAS 直接取回，不用探测。探测序列是第一块里从哈希槽绕一圈，再到后面每一块里同样的下标绕一圈。
- 一块的所有槽都被用过、又没有空槽时，用原始系统调用 mmap 一块新的，CAS 挂到最后一块的“下一块”指针上。所以同时处在这类 C 代码里的 goroutine 数没有上限（`test/e2e/poolgo` 在 malloc 模式下让 17000 个 goroutine 同时停在 C 里）。池模式下每个池的首段要 16 MiB 地址空间，实际上限取决于地址空间和内核的映射数限制。
- 探测和增长依赖这几条：槽只会从“没用过”变成“用过”，块只会追加，goroutine 只在前面没有空槽时才往后占，所以自己的项一定在第一个没用过的槽之前，一个 g 最多一项。池模式的 `first` 是首段地址，malloc 模式占过的项把 `first` 写成 1。
- 头和块里的表项指针用于返回和 VLA 操作；它们检查表项的属主是当前 g，不是就 FATAL（scope 被写坏，或者在别的 goroutine 上用了这个帧的 scope）。

`depth = g.stack.hi - &scope`，随调用深度增长，搬栈不变；头里的 depth 字高 32 位另记压头时的 `g.stack.hi - SP`，用来认出同一个机器帧（goc 的帧大小固定，函数体里 SP 不变）。panic / `Goexit` 丢弃的 C 帧不会退回，goroutine 继续持有表项。之后函数第一次分配时，先弹掉（malloc 模式下是 `free`）栈顶上已经死掉的帧的头：

- `depth` 不小于自己的、且来自别的机器帧：那些帧不可能还活着（活着的只有祖先，比自己浅）。同一个机器帧里的头是内联进来的函数的 scope（两个槽在同一帧里，先后不定），按下一条看 mark。
- 其余的头，`g.stack.hi - depth` 处（在调用方活着的栈里，或本帧里）的字不等于头里记的 mark 的：活着的帧在返回前一直把 mark 存在自己的 scope 槽里，槽随栈搬动、depth 不变，所以字不同说明那个帧已经死了，槽被别的帧用了。字相同可能只是没被覆盖的旧值，这时保留。这一条让新的 goroutine 复用 g 时收回前一个 goroutine 留下的块。

剩下的垃圾不超过栈深，反复 panic 也不增长。goroutine 带着表项退出时，表项留给这个 g；运行时把 g 复用给新的 goroutine 时由它继承，处理方式相同。所以留下的总量以 g 的个数为上界，而不是 panic 的次数（`test/e2e/poolpanic`、`test/e2e/poolgo` 在两种模式下都检查：malloc 模式下 `poolgo` 第 3 阶段丢弃 3200 个块，最后剩约 300 个）。

表只有一份：用到它的每个模块都定义 `linkonce hidden` 的 `goc.alloca.tab` / `goc.alloca.htab`；转换器把 weak 的 `goc.*` 数据符号保留原名（不加包前缀）并标 `DUPOK`，Go 链接器跨对象、跨包只留一份，同一个 goroutine 在不同对象里的分配落在同一个池里（`test/e2e/dynpool`）。多个 goroutine 同时分配、短命 goroutine 归还和复用表项、panic 后带着表项退出，见 `test/e2e/poolgo`。普通 C 的 weak 数据不这样处理：遇到 `DUPOK` Go 链接器留先读到的那份，不是 ELF 选的强定义。

**分段**（`SMDynSeg.cpp`）。池是一串段，每段开头 32 字节 `{上一段, 大小, 切段时上一段的游标}`。游标、`top` 和头里的“上一个头”都是绝对地址。压头或碰撞放不下时，冷函数 `goc.alloca.grow` 换一段：备用段够大就用它，否则 mmap 一段，大小是当前段的两倍（最多 256 MiB），且不小于这次需要的量。旧段剩下的尾巴不再用。一个帧的区域可以跨段：头留在原段，后面的分配进新段。游标退到当前段以下时（返回、弹死帧、VLA 作用域结束），`goc.alloca.unwind` 先弹掉这些段里的头，再弹段，弹出的段成为唯一的备用段（旧的备用段 munmap）。所以在段边界上反复进出的调用链只在第一次 mmap。热路径只多一次“在不在当前段”的比较。

**上限和 RSS**。链上各段的总大小不能超过 `--shadow-stack-max`（默认 1 GiB，和 Go 的最大栈一样），超过就 FATAL `alloca pool exhausted (over -goc-shadow-stack-max, N MiB)`。池空、归还表项时，如果长过段（当前段不是首段，或有备用段），冷函数 `goc.alloca.trim` 弹回首段、munmap 备用段、对首段 1 MiB 以上的部分 `madvise`（linux `MADV_DONTNEED`，darwin `MADV_FREE`）。没长过段的普通调用不做系统调用。一次深递归之后，RSS 回到首段 1 MiB 以内（`test/e2e/poolseg` 在 linux 上检查）。

超过上限、mmap 失败、scope 为空、大小溢出（超过 2^48）、水位不在池内、头的表项不属于当前 g、`malloc` 返回 `NULL` 都会 FATAL。池可以比 goc CLI 的 `--stack-size 16384`（16 MiB）大：池里有 VLA 和影子帧，两者加起来可能超过 Go 栈的用量（QuickJS 的 `wasi-stack-limit.js` 用 16 MiB 的池会先耗尽）。池能长，QuickJS 自己的栈检查就会先报错。

## 6. Go 与 C 之间的调用

| 方向 | 机制 |
|---|---|
| Go → C | Go 调 `pkg.F`（thunk，ABIInternal）→ 搬寄存器 → `call F.impl`（SysV / AAPCS）→ 返回前清零 X15。thunk 帧 = 栈参数（向上取整到 16）+ 保存的帧指针。arm64 的 thunk 帧 32 字节：`0(RSP)` 是给 Go 回溯用的 LR 副本，`+8` 是 x29/x30 帧记录，最顶上一个字（入口 SP − 8）不碰——Go 调用方把自己保存的帧指针放在那里（Go 在 arm64 上把 R29 存在自己 SP 下方 8 字节），C → Go → C 嵌套时上层 go_extern stub 要靠它恢复 SP（`test/e2e/go_extern` 的嵌套用例） |
| Go → C，签名里有结构体 | clang 在 IR 里把结构体换成了整数、byval 或指针（`{float, int}` 是一个 `i64`），看不出 Go 会怎么放它。所以 goc 的 clang 给每个对外可见、有原型、不是变参、签名里有结构体的 C 函数（定义和声明都给）加注解 `goc.abi\|<结果>\|<参数>…`，语法同 `__go_extern` 的布局描述。`internal/lower/thunk_plan.go` 按它逐字段搬运；`cabi.go` 是两个方向共用的 C ABI 分类。要点：Go 的结果在栈上时，C 的 sret 指针就是 Go 的结果槽，不复制；结果缓冲区里的指针字先清零再进栈图；arm64 上大结构体参数的指针直接指向 Go 的参数区；拆装用的临时字有填充时先清零，否则填充里残留的旧栈地址可能被 C 序言当成地址平移。描述里有 `?`（联合体、位域）时退回按 IR 的类型搬。帧上限 512 字节（thunk 是 nosplit），超过就没有 thunk，由 `goc go` 在 Go 声明处报错。见 [language.md](../language.md) §8.2、`test/e2e/gostruct/` |
| C → C | 直接 `call F.impl` |
| C → Go | `__go_extern("pkg.Func")` 声明 → `internal/lower` 生成 stub。stub 按 clang 写下的布局描述把 SysV / AAPCS64 参数（寄存器、byval、间接、sret）搬成 ABIInternal，解码参数里的 `uptr`，再处理溢出区、g、xmm15、callee-saved 和 pcsp。arm64 的 17 个 callee-saved 寄存器成对用 `stp` / `ldp` 存取（偏移超过配对形式的 504 字节上限时退回 `str` / `ldr`）；这部分存取是单次调用开销的主要部分，见 [benchmark/README.md](../benchmark/README.md)。sret 指针存在 stub 帧里一个记入栈图的槽中，搬栈时会被修正。见 [language.md](../language.md) §8.4、`test/e2e/go_extern/`、`test/e2e/go_extern_abi/` |
| C → Go func 值 | 经 `gofunc(F)`（gptr 函数指针）的调用：goc-color-escape（`CEGoFunc.cpp`）改成调用按签名声明的 `__go_extern("goc.funcval")` 桩，func 值作第一个参数。stub 和上一行相同，只是把 func 值放进闭包上下文寄存器（amd64 经 r15 转到 DX，arm64 是 R26），再经 funcval 的代码字间接调用（`call *(%rdx)` / `blr x17`），没有调用重定位和 wrapper 记录。见 [language.md](../language.md) §8.8、`test/e2e/gofunc/` |
| C 函数指针 → Go | `cfunc` 模块（不经编译器）：跳板的代码页从可执行文件映射（二进制里的模板由相同的槽组成，每个槽按自己的地址找到数据页里的编号），映射不了时退回写入后再 `mprotect` 的匿名页。adapter 保存参数寄存器和 callee-saved 寄存器后调 Go 的 `dispatch`；`New` 已按 SysV / AAPCS64 和 ABIInternal 算好逐个标量的搬运表（含按值结构体、sret、变参），`dispatch` 照表搬运后由汇编 `callGo` 直接调用闭包，不走反射，指向 C 栈的指针在 `callGo` 的序言之后修正。arm64 的 adapter 拆成两层、每层帧不超过 0xF0 字节：更大的帧，Go 汇编器的序言会拿 R20（老版本是 R27）当临时寄存器，在保存之前就把 C 的 callee-saved 寄存器毁掉。见 [language.md](../language.md) §8.7、`test/e2e/callback/` |

Go 被调方里的 panic 和 `runtime.Goexit` 会穿过 C 帧，由外层 Go 帧恢复。被跳过的 C 帧不做任何清理，见 [language.md](../language.md) §8.6、`test/e2e/panic/`。

## 7. 不支持

- 完整的 ISO C 或宿主 libc。例外是 clang 自己会调用的 `memcpy`、`memmove`、`memset`、`memcmp`、`bcmp`：`goc go` 在 C 没有定义它们时补上（`cmd/goc/memops/`）。
- Go 可调用入口上的 AVX、x87 和异常。
- 含动态 `alloca` 或 `stacksave` 的函数里的异常和 `invoke`。
- 变参函数的 Go ABIInternal 入口；thunk 帧超过 512 字节的按值结构体（[language.md](../language.md) §8.2）。
- 在所属 goroutine 之外使用 `sptr` / `uptr` 或持有它们的上下文（第 4.6 节）。

## 8. 测试

- **持续搬栈的 runtime**（`test/stackmove.sh`）：平时栈只在增长或 GC 收缩时搬，漏标一个字几千次才错一次。这个脚本用 `go build -overlay` 链接一个改过的 runtime，几乎每个函数序言都搬一次栈，旧栈填 `0xfc`；32 KiB 以上的栈放在两倍大的 span 里的不同页上，让前后几块栈经常部分重叠。`test/e2e/run.sh stackmove` 总是用它；`GOC_STACK_MOVE=1 test/e2e/run.sh` 让全部用例都用它（CI 在一个 Go 版本上跑：amd64 原生，arm64 用例在 qemu 下）。QuickJS：把脚本输出的目录放到 `PATH` 最前面再跑 `ports/quickjs/build.sh`。改栈图、帧地址修正或调用约定后都应该跑。
- **标记时查已释放对象的 runtime**（`test/freecheck.py DIR`）：帧里报给 GC 的字若是一个已释放的 Go 对象的地址，原版 runtime 要到清扫那个 span 时才发现（`found pointer to free object`），早已看不出是谁读的。这个 runtime 标记每个对象前都查它是不是已释放，是就立刻报出指针所在的地址；指针在栈对象（取了地址的局部）里时，还列出栈上哪些槽指向了这个对象，配合 `GOTRACEBACK=crash` 的 sp/fp 就能认出帧。V8 的保守栈扫描把 goroutine 栈上的旧字读进指针变量，就是这样找到的（[language.md](../language.md) §9.1.1）。
- `test/lit/ColorEscape/11_uptr_explicit_tags.c`：宿主程序经 color-escape + `goc-uptr-inline` 后直接链接，不带运行时。`test/lit/ColorEscape/fake_g.h` 让可执行文件唯一的 TLS 变量正好落在 `%fs:-8`，指向一个假 g，测试就能移动 `stack.lo/hi`，跑的是编译器自己的 helper 函数体。覆盖全部显式转换和五种错 tag（检查消息和 SIGILL）。
- `test/e2e/run.sh arm64`：arm64 下 helper 读 `x28`、没有外部引用，在 qemu 里的 goroutine 栈上跑通。
- QuickJS：`js_check_stack_overflow` 用 `goc_stack_hi()`。

没有 `dsptr`。不会把 `sptr` 悄悄提升成 `uptr`（前端仍然报错）。
