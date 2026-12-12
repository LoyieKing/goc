# Roadmap

已经完成的事不在这里：当前行为见 [ARCHITECTURE.md](../ARCHITECTURE.md) 和 [design/](design/)，已知缺口见 [contributing.md](contributing.md) §7。

## 待办一览（2026-12-11）

按建议的先后排列，细节在后面各节。功能优先于性能。

| # | 待办 | 状态 | 细节 |
|---|---|---|---|
| 1 | `sptr` / `uptr` 带上所属 goroutine（两字表示，开关默认关） | 设计已定，未开始 | 「`sptr` / `uptr` 带上所属 goroutine」 |
| 2 | goc LSP（诊断、悬停显示指针色、跳转、补全） | 未开始 | 「LSP」 |
| 3 | QuickJS 对象改由 Go 的 GC 管理 | 讨论阶段，先回答那几个问题再定实现 | 「QuickJS 直接使用 Go 的 GC」 |
| 4 | `cfunc`：不走反射的快路径、按值结构体、不需要可写后可执行内存的跳板 | 可选改进 | 「两边交互」 |
| 5 | `cptr` / `sptr` / `uptr` / `auto_ptr` 的 typedef 也把颜色带到声明上（现在只有 `gptr` 的会） | 未开始。要先定 `goc.h` 里 `goc_uptr` 这类 typedef 用作变量和返回类型时的语义，再看 QuickJS 的着色结果有没有变 | [language.md](language.md) §2 |
| 6 | 性能：重测 RegExp 子项的指令数；栈检查、uptr 编解码、根槽读写的剩余开销 | 持续 | 「性能：缩小和原生 QuickJS 的差距」 |
| 7 | stub 里少存 callee-saved 寄存器 | 长期、低优先级，不主动推进 | 「goc 调用 Go」 |

已知但只在复现时才处理：2026-12-10 CI（run 48564507182，go1.26，`arm64-go_extern_abi`）出现过一次 C 传给 Go 的切片数据指针变成 0（`csr_probe` 里的 `goc_x_sum`），重跑和本地多次运行都没有再现。可能和同一天修掉的 arm64 Go → C thunk 覆盖调用方帧指针的问题有关，未证实。再出现时先保存日志和提交再查。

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
- 悬停：函数形参、返回值、变量、字段上的指针色；经 `gofunc` 的调用标出走的是 Go func 值桩。裸 `T *` 显示收成的 `cptr` / `sptr` / `uptr`，以及来源。这和 `--color-report` 是同一份数据。
- 跳转：`sptr` / `cptr` / `uptr` / `gptr` / `gofunc` 宏和 `goc.h` 里的运行时声明。
- 补全：色宏和已有的 `goc_*` 声明。不发明新语法。
- 两字 sptr 表示未落地之前，不要在悬停里假装它已经生效。

## goc 调用 Go

已落地 `__go_extern("pkg.Func")`（`include/goc.h`）：C 侧声明驱动 goc 生成 SysV→ABIInternal stub（按签名预留溢出区、装 `g`、清 `xmm15`、保存 SysV callee-saved、带 pcsp）。宿主写普通 C 调用；Go 被调方不必 nosplit。金测 `test/e2e/go_extern/`；QuickJS 宿主已去掉手写 `.goabi` 汇编。非 `main` 包里的 C 已能链入：`goc go` 编译 main 包导入的、主模块里所有带 `*.c` 的包，C 可以跨包调用，符号约定见 [design/objects-link.md](design/objects-link.md) §5，金测 `test/e2e/multipkg/`。其它模块里的 goc 包也能用：带 `*.c`、又没有文件 `import "C"` 的包按 goc 包编译，写给 cgo 的 `.c` 不碰（[design/objects-link.md](design/objects-link.md) §5，金测 `test/e2e/extmod/`）。`test/e2e/go_extern_gc/` 测调用中触发 GC：Go 被调方分配、`runtime.GC()`、把栈撑大再让 GC 缩回去，下面的 C 帧拿着指向自己栈数组和调用方 Go 栈数组的指针，8 个 goroutine 同时跑。每次运行观察到约 500 次 C 帧存活时的搬栈；`GODEBUG=gcshrinkstackoff=1` 时只剩 8 次（每个 goroutine 第一次长栈），其余都是 GC 缩栈后再长回来。单次调用的开销见 [benchmark/README.md](benchmark/README.md)「Go 与 goc 互相调用的开销」。

`string`、切片、接口和按值传的 C 结构体（含 sret、byval、AAPCS64 间接传参、Go 栈参数和栈结果）也已落地。打过补丁的 clang 把参数布局写进 `__go_extern` 的 annotate，stub 按它把 C ABI 还原成 ABIInternal，并解码参数里的 `uptr`。类型对应和 GC 合同见 [language.md](language.md) §8.4，金测 `test/e2e/go_extern_abi/`。

指针过边的合同见 [language.md](language.md) §8.5。panic 和 `runtime.Goexit` 可以穿过 C 帧，由外层 Go 帧 `recover`；C 帧被直接丢弃，不做任何清理（§8.6，金测 `test/e2e/panic/`）。

还没做的：

- （长期、低优先级：现在的单次调用开销已经可以接受，不作为待办推进。）**stub 里保存 callee-saved 寄存器仍是单次调用开销的主要部分。** arm64 要存 17 个（136 字节），成对用 `stp` / `ldp` 之后，单次调用 3.7 ns 里还有约 2.4 ns 是它——实测少存 d8–d15 就降到 1.8 ns，接近 C 调 C 的 1.30 ns 底线。要再降只能让调用方只保存自己活着的寄存器，两条路都不便宜：(1) 给 LLVM 打补丁（arm64 的 `preserve_none` 在 19 里被忽略，x86 的会改参数寄存器），(2) 每个 stub 多生成一份"不保存浮点"的变体，由 goc-llc 的机器 pass 按调用点上 v8–v15 的活跃性改写 `bl`。两者都要动搬栈最敏感的那条路径。

## 两边交互

函数指针已经落地（[language.md](language.md) §8.7–8.8，金测 `test/e2e/callback/`、`test/e2e/gofunc/`）：

- Go 调 C 函数指针：写一个普通的 C 函数，让它接收函数指针并调用，Go 把指针当 `uintptr` 传进去。
- C 函数指针指向 Go 函数或闭包：用 `cfunc` 包（仓库的 `cfunc/` 目录，独立模块）。`cfunc.New(fn)` 在运行时为每个函数生成一个跳板（mmap 页，写完代码后改成只读可执行），交出普通的 C 函数指针，个数没有上限。goc 编译器和 C 代码都不知道闭包这回事。
- Go func 值直接交给 C：`gofunc(F)`（[language.md](language.md) §8.8，金测 `test/e2e/gofunc/`）。C 像调函数指针一样调它，goc 生成按签名的桩，把 func 值放进闭包上下文寄存器（amd64 DX，arm64 R26）后间接调用，不走反射也不需要跳板。参数和返回值的类型和 `__go_extern` 相同，含按值结构体和 `goc_string` / `goc_slice` / `goc_iface`：Sema 把 C 布局写在颜色注解后面，CEGoFunc 从被调值追到声明处取回（2026-12-11）。QuickJS 暂时不用它。

之前的做法是编译期固定个数的跳板（`include/goc_callback.h` 的 `GOC_CALLBACKS`，每张表 16 / 256 / 4096 个）。它有上限，宏也复杂，已经删除。

`cfunc` 的已知限制和后续可以做的：

1. **反射调用的开销。** 每次调用都走 `reflect.Value.Call`。可以按常见签名生成不走反射的快路径，或者给 `cfunc.New` 加泛型的类型化版本。
2. **不支持按值结构体、变参和多返回值。** 按值结构体要按 ABI 规则拆进寄存器（amd64 的 eightbyte 分类、arm64 的 HFA），可以照搬 goabi 的规则。
3. **要求可写后可执行的内存。** SELinux `deny_execmem` 或 hardened runtime 下不能用。到时可以换成 libffi 的 static trampolines：二进制里放一页预先编好的跳板模板，用 `mremap` / `vm_remap` 复制，旁边配数据页。这样不需要把新页改成可执行。

Go 闭包现在可以直接交给 C：给 goc 写的 C 用 `gofunc(F)`，现成的 C API 用 `cfunc`。其它跨边的 Go 值（接口、channel 等）仍按句柄做：Go 侧登记进表，C 只拿整数；或者按 `gptr` / `goc_iface` 传，C 不解释其内容。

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
