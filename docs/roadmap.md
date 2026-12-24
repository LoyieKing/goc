# Roadmap

已经完成的事不在这里：当前行为见 [ARCHITECTURE.md](../ARCHITECTURE.md) 和 [design/](design/)，已知缺口见 [contributing.md](contributing.md) §7。

## 待办一览（2026-12-24）

按建议的先后排列，细节在后面各节。功能优先于性能。

| # | 待办 | 状态 | 细节 |
|---|---|---|---|
| 1 | 性能：栈检查、根槽读写、影子帧的剩余开销 | 持续 | 「性能：缩小和原生 QuickJS 的差距」 |
| 2 | stub 里少存 callee-saved 寄存器 | 长期、低优先级，不主动推进 | 「goc 调用 Go」 |
| 3 | V8 移植：linux/amd64 可用，还缺 arm64（先要 arm64 的 ports/libc） | 优先级低 | [design/v8.md](design/v8.md) |
| 4 | goc LSP（诊断、悬停显示指针色、跳转、补全） | 未开始，优先级低 | 「LSP」 |

已解决（2026-12-22）：偶发的 arm64 C → Go 切片指针损坏（12-10 CI、12-13 本地各一次）。用持续搬栈的 runtime（[design/runtime.md](design/runtime.md) §8）必现后查明：返回结构体的函数在序言里搬栈时，x8 里的结果缓冲区地址没有修正，结果写进旧栈。同一压测还查出按值传的结构体、`ptrtoint`、循环外提的 `p + c` 等几处漏修，以及小整数指针让 Go 报 fatal 的问题，一并修了。QuickJS 在同一 runtime 上又查出四处：外部函数在调用期间把 C 局部的地址存进内存（`vsnprintf`）、结果缓冲区地址从被调方逃出（NRVO）、带写回的 `ldp` 之后溢出的栈内指针（`rqsort`）、`-O0` 下影子帧分配之前没落槽的参数。

最后还有一类 arm64 上“同一个字被修两次”的问题：32 KiB 以上的栈在一次调用里搬两次以上时，新栈可能和最初的旧栈部分重叠，已经修好的地址又落进旧区间（保存的 x29、entry SP − 8 上的 x19，[design/codegen.md](design/codegen.md) §6）。`cfunc` 也有同样的问题：C 从栈上传来的指针 Go 已经修过，适配代码又修了一次；现在只修寄存器里到达的参数。`cfunc.VaList` 的状态曾被内联到 Go 栈上，地址却按整数保存，搬栈后失效，现在固定放在堆上。

已完成（2026-12-22）：Go 直接调用参数或返回值里有结构体的 C 函数，大小不限于寄存器；写错的 Go 声明在 `goc go` 时报错（[language.md](language.md) §8.2）。以前返回大结构体的函数一调用就段错误，`{int, int}` 这类小结构体则悄悄传错值。

已完成（2026-12-22）：裸 `T *` 收到 Go 栈地址又存进堆，用 `--check-stack-stores` 在运行时查（[language.md](language.md) §8.5）。

## 影子栈

原来的待办是“`sptr` / `uptr` 带上所属 goroutine”（两字表示）。它被影子栈取代：地址会逃出本帧的 C 局部放在每个 goroutine 一条、不随搬栈移动的内存里，地址是普通 `cptr`，持有它的 context（QuickJS 的 `JSContext`）可以交给别的 goroutine。设计、数据和进度见 [design/shadow-stack.md](design/shadow-stack.md)。

阶段 2 已完成：开关和隐式 uptr 路径已删除，前后跑分见 [benchmark](benchmark/README.md)「影子栈前后」（V8 总分 −0.4%）。已合并进主线（2026-12-22）。QuickJS 的 runtime 现在可以并行，一个 context 也可以在 goroutine 之间传递（[ports/quickjs/README.md](../ports/quickjs/README.md)「Goroutines」）。

## LSP

现在没有语言服务。编辑器只能把 `.c` 当普通 C，看不见指针色，也看不见着色之后裸 `T *` 收成了什么。

下一版加一个 goc LSP。它消费同一套着色结果，不另写一套分析：

- 诊断：`sptr` 逃逸、跨色赋值、合同里已经是错误的用法。和 `goc build` 的报错一致。
- 悬停：函数形参、返回值、变量、字段上的指针色；经 `gofunc` 的调用标出走的是 Go func 值桩。裸 `T *` 显示收成的 `cptr` / `sptr` / `uptr`，以及来源。这和 `--color-report` 是同一份数据。
- 跳转：`sptr` / `cptr` / `uptr` / `gptr` / `gofunc` 宏和 `goc.h` 里的运行时声明。
- 补全：色宏和已有的 `goc_*` 声明。不发明新语法。
- 悬停里标出放在影子栈上的局部（地址逃逸的局部，`cptr`）。

## goc 调用 Go

已落地 `__go_extern("pkg.Func")`（`include/goc.h`）：C 侧声明驱动 goc 生成 SysV→ABIInternal stub（按签名预留溢出区、装 `g`、清 `xmm15`、保存 SysV callee-saved、带 pcsp）。宿主写普通 C 调用；Go 被调方不必 nosplit。金测 `test/e2e/go_extern/`；QuickJS 宿主已去掉手写 `.goabi` 汇编。非 `main` 包里的 C 已能链入：`goc go` 编译 main 包导入的、主模块里所有带 `*.c` 的包，C 可以跨包调用，符号约定见 [design/objects-link.md](design/objects-link.md) §5，金测 `test/e2e/multipkg/`。其它模块里的 goc 包也能用：带 `*.c`、又没有文件 `import "C"` 的包按 goc 包编译，写给 cgo 的 `.c` 不碰（[design/objects-link.md](design/objects-link.md) §5，金测 `test/e2e/extmod/`）。`test/e2e/go_extern_gc/` 测调用中触发 GC：Go 被调方分配、`runtime.GC()`、把栈撑大再让 GC 缩回去，下面的 C 帧拿着指向自己栈数组和调用方 Go 栈数组的指针，8 个 goroutine 同时跑。每次运行观察到约 500 次 C 帧存活时的搬栈；`GODEBUG=gcshrinkstackoff=1` 时只剩 8 次（每个 goroutine 第一次长栈），其余都是 GC 缩栈后再长回来。单次调用的开销见 [benchmark/README.md](benchmark/README.md)「Go 与 goc 互相调用的开销」。

`string`、切片、接口和按值传的 C 结构体（含 sret、byval、AAPCS64 间接传参、Go 栈参数和栈结果）也已落地。打过补丁的 clang 把参数布局写进 `__go_extern` 的 annotate，stub 按它把 C ABI 还原成 ABIInternal，并解码参数里的 `uptr`。类型对应和 GC 合同见 [language.md](language.md) §8.4，金测 `test/e2e/go_extern_abi/`。

指针过边的合同见 [language.md](language.md) §8.5。panic 和 `runtime.Goexit` 可以穿过 C 帧，由外层 Go 帧 `recover`；C 帧被直接丢弃，不做任何清理（§8.6，金测 `test/e2e/panic/`）。

还没做的：

- （长期、低优先级：现在的单次调用开销已经可以接受，不作为待办推进。）**stub 里保存 callee-saved 寄存器仍是单次调用开销的主要部分。** arm64 要存 17 个（136 字节），成对用 `stp` / `ldp` 之后，单次调用 3.7 ns 里还有约 2.4 ns 是它——实测少存 d8–d15 就降到 1.8 ns，接近 C 调 C 的 1.30 ns 底线。要再降只能让调用方只保存自己活着的寄存器，两条路都不便宜：(1) 给 LLVM 打补丁（arm64 的 `preserve_none` 在 19 里被忽略，x86 的会改参数寄存器），(2) 每个 stub 多生成一份"不保存浮点"的变体，由 goc-llc 的机器 pass 按调用点上 v8–v15 的活跃性改写 `bl`。两者都要动搬栈最敏感的那条路径。

## 两边交互

函数指针已经落地（[language.md](language.md) §8.7–8.8，金测 `test/e2e/callback/`、`test/e2e/gofunc/`）：

- Go 调 C 函数指针：写一个普通的 C 函数，让它接收函数指针并调用，Go 把指针当 `uintptr` 传进去。
- C 函数指针指向 Go 函数或闭包：用 `cfunc` 包（仓库的 `cfunc/` 目录，独立模块）。`cfunc.New(fn)` 交出普通的 C 函数指针，个数没有上限，goc 编译器和 C 代码都不知道闭包这回事。跳板代码从可执行文件映射，不在运行时生成可执行内存；调用不走反射，支持按值结构体、`string` / 切片 / 接口、多返回值和变参（`cfunc.VaList`）（2026-12-12，[language.md](language.md) §8.7）。
- Go func 值直接交给 C：`gofunc(F)`（[language.md](language.md) §8.8，金测 `test/e2e/gofunc/`）。C 像调函数指针一样调它，goc 生成按签名的桩，把 func 值放进闭包上下文寄存器（amd64 DX，arm64 R26）后间接调用，不走反射也不需要跳板。参数和返回值的类型和 `__go_extern` 相同，含按值结构体和 `goc_string` / `goc_slice` / `goc_iface`：Sema 把 C 布局写在颜色注解后面，CEGoFunc 从被调值追到声明处取回（2026-12-11）。QuickJS 暂时不用它。

之前的做法是编译期固定个数的跳板（`include/goc_callback.h` 的 `GOC_CALLBACKS`，每张表 16 / 256 / 4096 个）。它有上限，宏也复杂，已经删除。

Go 闭包现在可以直接交给 C：给 goc 写的 C 用 `gofunc(F)`，现成的 C API 用 `cfunc`。其它跨边的 Go 值（接口、channel 等）仍按句柄做：Go 侧登记进表，C 只拿整数；或者按 `gptr` / `goc_iface` 传，C 不解释其内容。

## 性能：缩小和原生 QuickJS 的差距

2026-10-09 的五引擎对照里，goc-ng 的 V8 分数是 native ng 的 0.92，goc-bellard 是 gcc Bellard 的 0.90（[benchmark/README.md](benchmark/README.md)）。[research/perf-gap.md](research/perf-gap.md) 第 8 节的改进项（回溯栈不解码、每个函数只读一次 `g`、根在调用之间留在寄存器、尾部复制、libm、vDSO 时钟、`memcmp`/`memcpy`、栈槽共享、小叶子免栈检查）都已进默认构建。还开着的：

- `-inline-threshold`：2026-10-21 已经测过，没有收益，不再列为待办。goc 现在的默认值就等于 225（用 `-inline-threshold=225` 构建出的目标文件和默认构建逐字节相同）。把它改成 250 或 300 以后，V8 总分的变化都在噪声范围内（大约 ±2%），所以保持默认值。之前看到 RegExp 在两个 flavor 上往相反方向变化，原因不是内联：`lre_exec` 的机器码完全没变，只是前面的代码大小变了，让它的起点地址对 64 取模在 0 和 32 之间来回变化。Go 链接器只保证函数起点按 32 字节对齐，所以 RegExp 单项会因为这种位置变化跳动大约 ±10%。
- RegExp（2026-12-22 重测，固定工作量，goc 和原生用同一个 clang 19，原生是 `-O2 -DNDEBUG`）。正则匹配循环本身已经接近原生；多出来的主要是每次 `exec` 外围的 C 函数调用，V8 的用例又以短匹配为主。

  | goc / 原生 | 耗时 | 指令数 |
  |---|---:|---:|
  | ng，amd64（EPYC 9V74，callgrind） | 1.07 | 1.21 |
  | Bellard，amd64 | 1.04 | 1.15 |
  | ng，arm64（M4 Pro，硬件计数器） | 1.15 | 1.18 |
  | Bellard，arm64 | 1.15 | 1.14 |

  - arm64 上长匹配（一次扫 2 万个字符）的指令数只多 1%–6%（带捕获组的多 13%）；一次很短的 `/a/.exec("abcdef")` 从 1666 条变成 2164 条（+30%），`test` +42%，`split` +60%。
  - 上表是 2026-12-22 的数字。当时多出来的最大单项是影子帧：`exec` 一路上的 `js_call_c_function`、`JS_RegExpExec`、`js_regexp_exec`、`lre_exec` 都有。之后做了下面两条，arm64 上 ng 降到周期数 1.08、指令数 1.14（amd64 没有重测）。
  - gstack 补丁里 `libregexp.c` 的部分（计数器单独存放、恢复宏）是隐式 uptr 时期留下的，已删除（2026-12-23）：指令数 −1.3%，周期 −1.5%（Bellard）/ −3%（ng）；test262 的 `built-ins/RegExp` 1410 个用例和带补丁的构建逐个一致，在持续搬栈的 runtime 上也一致。
- 影子帧的单次开销（2026-12-23，[design/shadow-stack.md](design/shadow-stack.md) §8）：内联代码只留常见情形，其余进冷函数；空池归还后同一个 g 用一次 CAS 取回；g 不再跨调用占寄存器。一帧从 +91 条指令、11.2 周期降到 +67 条、8 周期（外层已有影子帧）；最外层的帧从 +145 条、25 周期降到 +75 条、16 周期（`bench/shadowframe/run.sh`）。V8 固定工作量 8 项几何平均：ng 指令数 −2.7%、周期 −1.3%，Bellard −2.6%、−3.0%；RegExp 周期 −3%（ng）/ −5%（Bellard）。热函数里进影子栈的局部逐个看过，地址都确实逃逸（`JSStackFrame` 挂在 `rt->current_stack_frame` 上，参数数组传给函数指针），分类上没有可省的。
- 剩下的开销主要是栈检查、影子帧分配和栈图根槽的读写（隐式 uptr 编解码已随影子栈删除）（perf-gap 第 4 节）。
- arm64 调用后的帧地址修复（2026-12-10，Apple M4 Pro）：把修复代码整个去掉（栈预先长到 64MiB、关掉缩栈）测出来的上限是 V8 总分 +2.1%（EarleyBoyer +6.5%，RayTrace +4.3%）；`JS_CallInternal` 的 3.6 万条指令里有 2.1 万条是修复代码。现在修复块放到了函数末尾，热路径不再夹着它（[design/codegen.md](design/codegen.md) §6）。和改动前交替跑 4 轮、取中位数：goc-ng 总分 +1.0%（8 个子项都变快 0.4%–1.8%），goc-bellard +0.2%（在噪声内）。剩下的是每次调用固定多出来的 6 条指令（存旧 SP，调用后读回、比较、分支）。曾考虑只在函数入口存一次 SP，但这样做不安全：中间那些不需要修复的调用如果搬了栈，存下的 SP 就过时了，后面的修复会漏掉。
- arm64 的指针实参不再建 `goc.arganchor`（2026-12-10）。剖析 EarleyBoyer 时看到，热函数在每次调用后都要从槽里把 `rt`、`p` 这类实参重新读一遍，原生构建里它们一直在寄存器里。先做上限实验：不建锚点（栈预先长大、关缩栈，保证不搬栈），ng 的 V8 总分 +3.3%（EarleyBoyer +6.2%，RayTrace +6.4%）。正式做法是：x0–x7 里没被证明是帧地址的指针实参不建槽，goc-llc 把这些寄存器从入口起当作可能的帧地址，跨调用时在 CSR 或溢出槽里，搬栈后由冷块平移（[design/codegen.md](design/codegen.md) §6）。和上一版交替跑 4 轮、取中位数：goc-ng 总分 +2.0%，goc-bellard +4.1%（EarleyBoyer +9.8%，Splay +7.1%，RayTrace +6.5%）。代价是冷块变多，QuickJS 可执行文件大约增加 6%。`test/e2e/stackptr` 新加的 `argkeep_*` 把 Go 栈上数组的地址传进 C，在指针留在 CSR 或溢出槽里时搬栈；去掉入口处的污点，这个用例就会失败。同一轮还把“根派生 CSR 的重装”挪进了冷块，单独测量对总分没有影响（ng +0.1%，bellard +0.3%）。
