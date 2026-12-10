# Roadmap

已经完成的事不在这里：当前行为见 [ARCHITECTURE.md](../ARCHITECTURE.md) 和 [design/](design/)，已知缺口见 [contributing.md](contributing.md) §7。

## `sptr` / `uptr` 带上所属 goroutine

当前 `sptr` 和 `uptr`（MSB=1）是一个机器字，相对所属 goroutine 的 `stack.hi`。表示里没有 goroutine 指针，解码用的是当前 `g`。所以持有它们的 context（例如 QuickJS 的 `JSContext`）只能在同一条 goroutine 上调用，否则 offset 加到错误的 `stack.hi` 上。这是 v0.2.4 的合同，见 [language.md](language.md) §8.3。

下一版不替换默认表示。默认仍是现在的单机器字，§8.3 继续有效。开发者用开关自己决定要不要带上所属 goroutine：

- 开关是一个 `goc build` / `goc go` 参数（名字待定），默认关。goc 不读环境变量。
- 打开后，`sptr` 和 `uptr` 从单机器字改成两个 64 位。一个是 offset，一个是所属 goroutine 指针。
- 打开后，解码用结构里的 goroutine 的 `stack.hi`，不再默默用当前 `g`。
- 调用约定、stackmap、着色和 Go ABI thunk 只在开关打开时改。两个字不再塞进一个寄存器。
- 开和关的对象不能混链。指针字宽度不一样。
- 开关关掉时，行为和现在相同：跨 goroutine 调用仍是合同错误。

## LSP

现在没有语言服务。编辑器只能把 `.c` 当普通 C，看不见指针色，也看不见着色之后裸 `T *` 收成了什么。

下一版加一个 goc LSP。它消费同一套着色结果，不另写一套分析：

- 诊断：`sptr` 逃逸、跨色赋值、合同里已经是错误的用法。和 `goc build` 的报错一致。
- 悬停：函数形参、返回值、变量、字段上的指针色。裸 `T *` 显示收成的 `cptr` / `sptr` / `uptr`，以及来源。这和 `--color-report` 是同一份数据。
- 跳转：`sptr` / `cptr` / `uptr` / `gptr` 宏和 `goc.h` 里的运行时声明。
- 补全：色宏和已有的 `goc_*` 声明。不发明新语法。
- 两字 sptr 表示未落地之前，不要在悬停里假装它已经生效。

## goc 调用 Go

已落地 `__go_extern("pkg.Func")`（`include/goc.h`）：C 侧声明驱动 goc 生成 SysV→ABIInternal stub（按签名预留溢出区、装 `g`、清 `xmm15`、保存 SysV callee-saved、带 pcsp）。宿主写普通 C 调用；Go 被调方不必 nosplit。金测 `test/e2e/go_extern/`；QuickJS 宿主已去掉手写 `.goabi` 汇编。非 `main` 包里的 C 已能链入：`goc go` 编译 main 包导入的、主模块里所有带 `*.c` 的包，C 可以跨包调用，符号约定见 [design/objects-link.md](design/objects-link.md) §5，金测 `test/e2e/multipkg/`。其它模块里的 goc 包还不支持（`goc go` 只看主模块，避免把写给 cgo 的 `.c` 当成 goc 源码）。`test/e2e/go_extern_gc/` 测调用中触发 GC：Go 被调方分配、`runtime.GC()`、把栈撑大再让 GC 缩回去，下面的 C 帧拿着指向自己栈数组和调用方 Go 栈数组的指针，8 个 goroutine 同时跑。每次运行观察到约 500 次 C 帧存活时的搬栈；`GODEBUG=gcshrinkstackoff=1` 时只剩 8 次（每个 goroutine 第一次长栈），其余都是 GC 缩栈后再长回来。单次调用的开销见 [benchmark/README.md](benchmark/README.md)「Go 与 goc 互相调用的开销」。

`string`、切片、接口和按值传的 C 结构体（含 sret、byval、AAPCS64 间接传参、Go 栈参数和栈结果）也已落地。打过补丁的 clang 把参数布局写进 `__go_extern` 的 annotate，stub 按它把 C ABI 还原成 ABIInternal，并解码参数里的 `uptr`。类型对应和 GC 合同见 [language.md](language.md) §8.4，金测 `test/e2e/go_extern_abi/`。

指针过边的合同见 [language.md](language.md) §8.5。panic 和 `runtime.Goexit` 可以穿过 C 帧，由外层 Go 帧 `recover`；C 帧被直接丢弃，不做任何清理（§8.6，金测 `test/e2e/panic/`）。

还没做的：

- **stub 里保存 callee-saved 寄存器仍是单次调用开销的主要部分。** arm64 要存 17 个（136 字节），成对用 `stp` / `ldp` 之后，单次调用 3.7 ns 里还有约 2.4 ns 是它——实测少存 d8–d15 就降到 1.8 ns，接近 C 调 C 的 1.30 ns 底线。要再降只能让调用方只保存自己活着的寄存器，两条路都不便宜：(1) 给 LLVM 打补丁（arm64 的 `preserve_none` 在 19 里被忽略，x86 的会改参数寄存器），(2) 每个 stub 多生成一份"不保存浮点"的变体，由 goc-llc 的机器 pass 按调用点上 v8–v15 的活跃性改写 `bl`。两者都要动搬栈最敏感的那条路径。
- 被丢弃的 C 帧里的动态 `alloca`：`--fast-stack-alloca` 下池游标不会退回，反复 panic 最后会把池用完。
- C 里的硬件异常（空指针等）现在有时变成可以 recover 的 panic，有时直接 fatal（arm64 叶函数）。合同上它们都是致命错误。
- 被调方把栈指针写进调用方栈上结构体的字段（sret 字段、`fill(&t, &x)`）时，搬栈不修正这个字段。O0 和 O2 都是这样。指针型局部当 out 参数没问题。
- C 帧里的 `gptr` 不是 GC 根。

## 两边交互

接下来先讨论方案，不在这里定实现。现在 Go 和 goc 没有函数指针互转：Go 走 ABIInternal thunk，C 的函数指针走 SysV `.impl`，C 调 Go 走 `__go_extern` 生成的 stub。`JS_NewCFunction2` 这类回调、闭包、以及其它跨边的值该怎么过，都留到这次讨论。

## QuickJS 直接使用 Go 的 GC

现在 QuickJS 的对象由它自己的分配器分配，靠引用计数加环检测回收，Go 的 GC 不管它们。goc 只保证 C 帧里持有的 Go 对象（`gptr`）不会被 GC 漏扫。设想是让 JS 对象直接分配在 Go 堆上，交给 Go 的 GC 回收。先讨论清楚这几件事，再定实现：

- 引用计数和环回收怎么处理：全部去掉，完全交给 Go GC；还是保留引用计数做及时释放，只把环回收交给 Go GC。
- 对象布局怎么告诉 Go GC：`JSObject`、`JSString`、`JSShape` 等结构里哪些字段是指针，要生成对应的指针位图（Go 的类型元数据），`JSValue` 这种标签加联合体的值怎么扫。
- 写屏障覆盖范围：改成 Go 堆对象后，所有往对象里写指针的地方都要带写屏障，数量和性能开销要先估出来。
- 析构的对应关系：`JS_FreeValue`、finalizer（`JSClassFinalizer`）、`FinalizationRegistry` / `WeakRef` 和 Go 的 `runtime.AddCleanup` / 弱指针怎么对应，释放时机的语义会不会变。
- 和指针色的关系：堆上 JS 对象里的指针应当都是 `gptr`，要确认颜色分析能自动推断，不需要大规模手改 QuickJS 源码。
- 收益要量化：内存占用、GC 停顿、V8-v7 分数，和现在的方案对比。

## 性能：缩小和原生 QuickJS 的差距

2026-10-09 的五引擎对照里，goc-ng 的 V8 分数是 native ng 的 0.92，goc-bellard 是 gcc Bellard 的 0.90（[benchmark/README.md](benchmark/README.md)）。[research/perf-gap.md](research/perf-gap.md) 第 8 节的改进项（回溯栈不解码、每个函数只读一次 `g`、根在调用之间留在寄存器、尾部复制、libm、vDSO 时钟、`memcmp`/`memcpy`、栈槽共享、小叶子免栈检查）都已进默认构建。还开着的：

- `-inline-threshold`：2026-10-21 已经测过，没有收益，不再列为待办。goc 现在的默认值就等于 225（用 `-inline-threshold=225` 构建出的目标文件和默认构建逐字节相同）。把它改成 250 或 300 以后，V8 总分的变化都在噪声范围内（大约 ±2%），所以保持默认值。之前看到 RegExp 在两个 flavor 上往相反方向变化，原因不是内联：`lre_exec` 的机器码完全没变，只是前面的代码大小变了，让它的起点地址对 64 取模在 0 和 32 之间来回变化。Go 链接器只保证函数起点按 32 字节对齐，所以 RegExp 单项会因为这种位置变化跳动大约 ±10%。
- RegExp 仍是 V8 里差距最大的子项（2026-10-09：goc-ng/ng 0.90，goc-bellard/Bellard 0.94），合入改进之后没有重测指令数。
- 剩下的开销主要是栈检查、uptr 编解码和栈图根槽的读写（perf-gap 第 4 节）。
- arm64 调用后的帧地址修复（2026-12-10，Apple M4 Pro）：把修复代码整个去掉（栈预先长到 64MiB、关掉缩栈）测出来的上限是 V8 总分 +2.1%（EarleyBoyer +6.5%，RayTrace +4.3%）；`JS_CallInternal` 的 3.6 万条指令里有 2.1 万条是修复代码。现在修复块放到了函数末尾，热路径不再夹着它（[design/codegen.md](design/codegen.md) §6）。和改动前交替跑 4 轮、取中位数：goc-ng 总分 +1.0%（8 个子项都变快 0.4%–1.8%），goc-bellard +0.2%（在噪声内）。剩下的是每次调用固定多出来的 6 条指令（存旧 SP，调用后读回、比较、分支）。曾考虑只在函数入口存一次 SP，但这样做不安全：中间那些不需要修复的调用如果搬了栈，存下的 SP 就过时了，后面的修复会漏掉。
- arm64 的指针实参不再建 `goc.arganchor`（2026-12-10）。剖析 EarleyBoyer 时看到，热函数在每次调用后都要从槽里把 `rt`、`p` 这类实参重新读一遍，原生构建里它们一直在寄存器里。先做上限实验：不建锚点（栈预先长大、关缩栈，保证不搬栈），ng 的 V8 总分 +3.3%（EarleyBoyer +6.2%，RayTrace +6.4%）。正式做法是：x0–x7 里没被证明是帧地址的指针实参不建槽，goc-llc 把这些寄存器从入口起当作可能的帧地址，跨调用时在 CSR 或溢出槽里，搬栈后由冷块平移（[design/codegen.md](design/codegen.md) §6）。和上一版交替跑 4 轮、取中位数：goc-ng 总分 +2.0%，goc-bellard +4.1%（EarleyBoyer +9.8%，Splay +7.1%，RayTrace +6.5%）。代价是冷块变多，QuickJS 可执行文件大约增加 6%。`test/e2e/stackptr` 新加的 `argkeep_*` 把 Go 栈上数组的地址传进 C，在指针留在 CSR 或溢出槽里时搬栈；去掉入口处的污点，这个用例就会失败。同一轮还把“根派生 CSR 的重装”挪进了冷块，单独测量对总分没有影响（ng +0.1%，bellard +0.3%）。
