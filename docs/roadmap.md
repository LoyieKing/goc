# Roadmap

已经完成的事不在这里：当前行为见 [ARCHITECTURE.md](../ARCHITECTURE.md) 和 [design/](design/)，已知缺口见 [contributing.md](contributing.md) §7。

## `sptr` / `uptr` 带上所属 goroutine

当前 `sptr` 和 `uptr`（MSB=1）是一个机器字，相对所属 goroutine 的 `stack.hi`。`uptr` 带所属 goroutine 的 30 位标签，在别的 goroutine 上解码会 FATAL（[design/runtime.md](design/runtime.md) §4.1），但表示里没有 goroutine 指针，解码用的仍是当前 `g`。所以持有它们的 context（例如 QuickJS 的 `JSContext`）只能在同一条 goroutine 上调用。这是 v0.2.4 的合同，见 [language.md](language.md) §8.3。

下一版不替换默认表示。默认仍是现在的单机器字，§8.3 继续有效。开发者用开关自己决定要不要带上所属 goroutine：

- 开关是一个 `goc build` / `goc go` 参数（名字待定），默认关。goc 不读环境变量。
- 打开后，`sptr` 和 `uptr` 从单机器字改成两个 64 位。一个是 offset，一个是所属 goroutine 指针。
- 打开后，解码用结构里的 goroutine 的 `stack.hi`，不再默默用当前 `g`。
- 调用约定、stackmap、着色和 Go ABI thunk 只在开关打开时改。两个字不再塞进一个寄存器。
- 开和关的对象不能混链。指针字宽度不一样。
- 开关关掉时，行为和现在相同：跨 goroutine 调用仍是合同错误，解码时按标签 FATAL。

## LSP

现在没有语言服务。编辑器只能把 `.c` 当普通 C，看不见指针色，也看不见着色之后裸 `T *` 收成了什么。

下一版加一个 goc LSP。它消费同一套着色结果，不另写一套分析：

- 诊断：`sptr` 逃逸、跨色赋值、合同里已经是错误的用法。和 `goc build` 的报错一致。
- 悬停：函数形参、返回值、变量、字段上的指针色。裸 `T *` 显示收成的 `cptr` / `sptr` / `uptr`，以及来源。这和 `--color-report` 是同一份数据。
- 跳转：`sptr` / `cptr` / `uptr` / `gptr` 宏和 `goc.h` 里的运行时声明。
- 补全：色宏和已有的 `goc_*` 声明。不发明新语法。
- 两字 sptr 表示未落地之前，不要在悬停里假装它已经生效。

## goc 调用 Go

已落地 `__go_extern("pkg.Func")`（`include/goc.h`）：C 侧声明驱动 goc 生成 SysV→ABIInternal stub（按签名预留溢出区、装 `g`、清 `xmm15`、保存 SysV callee-saved、带 pcsp）。宿主写普通 C 调用；Go 被调方不必 nosplit。金测 `test/e2e/go_extern/`；QuickJS 宿主已去掉手写 `.goabi` 汇编。非 `main` 包里的 C 已能链入：`goc go` 编译 main 包导入的、主模块里所有带 `*.c` 的包，C 可以跨包调用，符号约定见 [design/objects-link.md](design/objects-link.md) §5，金测 `test/e2e/multipkg/`。其它模块里的 goc 包也能用：带 `*.c`、又没有文件 `import "C"` 的包按 goc 包编译，写给 cgo 的 `.c` 不碰（[design/objects-link.md](design/objects-link.md) §5，金测 `test/e2e/extmod/`）。`test/e2e/go_extern_gc/` 测调用中触发 GC：Go 被调方分配、`runtime.GC()`、把栈撑大再让 GC 缩回去，下面的 C 帧拿着指向自己栈数组和调用方 Go 栈数组的指针，8 个 goroutine 同时跑。每次运行观察到约 500 次 C 帧存活时的搬栈；`GODEBUG=gcshrinkstackoff=1` 时只剩 8 次（每个 goroutine 第一次长栈），其余都是 GC 缩栈后再长回来。单次调用的开销见 [benchmark/README.md](benchmark/README.md)「Go 与 goc 互相调用的开销」。

`string`、切片、接口和按值传的 C 结构体（含 sret、byval、AAPCS64 间接传参、Go 栈参数和栈结果）也已落地。打过补丁的 clang 把参数布局写进 `__go_extern` 的 annotate，stub 按它把 C ABI 还原成 ABIInternal，并解码参数里的 `uptr`。类型对应和 GC 合同见 [language.md](language.md) §8.4，金测 `test/e2e/go_extern_abi/`。

指针过边的合同见 [language.md](language.md) §8.5。panic 和 `runtime.Goexit` 可以穿过 C 帧，由外层 Go 帧 `recover`；C 帧被直接丢弃，不做任何清理（§8.6，金测 `test/e2e/panic/`）。

还没做的：

- （长期、低优先级：现在的单次调用开销已经可以接受，不作为待办推进。）**stub 里保存 callee-saved 寄存器仍是单次调用开销的主要部分。** arm64 要存 17 个（136 字节），成对用 `stp` / `ldp` 之后，单次调用 3.7 ns 里还有约 2.4 ns 是它——实测少存 d8–d15 就降到 1.8 ns，接近 C 调 C 的 1.30 ns 底线。要再降只能让调用方只保存自己活着的寄存器，两条路都不便宜：(1) 给 LLVM 打补丁（arm64 的 `preserve_none` 在 19 里被忽略，x86 的会改参数寄存器），(2) 每个 stub 多生成一份"不保存浮点"的变体，由 goc-llc 的机器 pass 按调用点上 v8–v15 的活跃性改写 `bl`。两者都要动搬栈最敏感的那条路径。

## 两边交互

函数指针已经落地（[language.md](language.md) §8.7，`include/goc_callback.h`，金测 `test/e2e/callback/`）：

- Go 调 C 函数指针：`GOC_FNPTR_CALLER` 生成按签名的 C 调用器，Go 传入 `uintptr`。
- C 函数指针指向 Go 闭包：`GOC_CALLBACKS` 在编译时生成 16 / 256 / 4096 个跳板，每个带自己的 slot，经 `__go_extern` 调 Go 的分发函数。

**缺陷：跳板个数有上限。** C 函数指针只是代码地址，不带上下文，所以每个同时活着的闭包都要占一个不同的代码地址。goc 现在不在运行时生成代码，跳板只能在编译时按固定个数生成。用满之后，在 slot 被释放之前不能再交出新的闭包。原因细节见 language.md §8.7。

去掉上限的计划，按顺序：

1. **静态模板页 + 重映射（首选）。** 做法同 libffi 的 static trampolines：二进制里放一页预先编好的跳板模板，每个跳板只有几条指令。它按自己的 PC 算出下标，从紧挨着的数据页里读出 `{闭包 slot, 通用 stub 地址}`，然后尾跳到通用 stub。用完时，用 `mremap`（Linux）/ `vm_remap`（Darwin）把模板页再映射一份，旁边配一页新的数据页。这样不需要可写又可执行的内存，也不需要 JIT 权限（Darwin arm64 的 `MAP_JIT`）。跳板只做尾跳、不建帧，所以 Go 的回溯和搬栈从通用 stub 开始，和现在的 `__go_extern` stub 一样，不需要给新页登记 pcsp。要做的：一个按签名生成的通用 stub（多一个 slot 寄存器参数），模板页的生成和对齐，原始系统调用版的 `mremap` / `vm_remap`，以及异步抢占的 PC 落在跳板页上时 Go 能正确地当作非 Go 代码处理（需要验证）。
2. **按需扩表。** 在 1 落地之前，可以让 `GOC_CALLBACKS` 接受任意 `n`，或者允许同一签名声明多张表，由 Go 侧按表串起来。这只是把上限调高，不是去掉上限。
3. **鼓励带用户数据的 API。** 能改 C API 的地方，让回调带一个用户数据参数，一个 C 函数服务所有闭包，没有上限，也没有跳板开销。QuickJS 的 `JS_NewCFunctionData` 就属于这一类。

闭包和其它跨边的值（Go 接口、channel 等）怎么交给 C，仍然按句柄做：Go 侧登记进表，C 只拿整数。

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
