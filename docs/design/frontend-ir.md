# 前端与 IR pass

[← 走一遍](walkthrough.md) · [ARCHITECTURE](../../ARCHITECTURE.md) · [代码生成 →](codegen.md)

## 1. 前端：颜色怎么进 IR

### 1.1 语法表面：`include/goc.h`

```c
#define cptr(T) T *GOC_ANN_CPTR
#define sptr(T) T *GOC_ANN_SPTR
#define uptr(T) T *GOC_ANN_UPTR
#define auto_ptr(T) T *GOC_ANN_AUTO
#define gptr(T) T *GOC_ANN_GPTR
```

`GOC_ANN_*` 只有一种展开：打过补丁的 clang 认识的原生属性 `__attribute__((goc_cptr))` 等。别的编译器不认识这些属性，`goc.h` 只给 goc 的 clang 用。

没写颜色的裸 `T *` 等于 `auto_ptr`，由 IR pass 推断；`--default-ptr-color` 给推断不出来的指针一个默认色（产品默认 `cptr`）。

### 1.2 打补丁的 Clang 19.1.7（`clang/`）

`scripts/build-clang.sh` 下载 LLVM 19.1.7、打补丁，产物在 `third_party/llvm-19.1.7-clang-build`：

| 补丁 / 文件 | 改了什么 |
|---|---|
| `clang/patches/0001-Attr.td-goc-colors.patch` | `Attr.td` 加 `GocCPtr/SPtr/UPtr/AutoPtr/GPtr` 五个属性 |
| `clang/sema/SemaGocColors.cpp` | 复制到 `lib/Sema/`：(1) 把 `Goc*Attr` 镜像成 `AnnotateAttr("goc.color.*")`，CodeGen 因此产出 `llvm.var.annotation` / `llvm.global.annotations`；(2) 翻译单元结束时做 AST 级逃逸检查；(3) 给 `__go_extern` 的 annotate 追加返回值和每个参数的布局描述（`|i64`、`|p`、`|{40,8,!:i32@0,…}`，`!` 表示含长度大于 1 的数组），`internal/lower` 靠它还原 IR 里看不出的间接结构体；(4) Go func 值（`gofunc(F)`，gptr 函数指针）：检查签名是 `__go_extern` 能描述的类型、不是变参，并把 C 布局写在颜色注解后面（`goc.color.gptr|<结果>|<参数>…`，`parseColorToken` 只看 `|` 之前），供 `CEGoFunc.cpp` 规划桩；同样的描述以 `goc.abi|…` 加在签名里有结构体的普通 C 函数上，供 Go → C thunk 使用；(5) 声明本身没写颜色、类型经 typedef 链带颜色时（`typedef gofunc(F) f_go;`、`typedef sptr(int) sint;`、`goc.h` 的 `goc_uptr` 等），把这个颜色补到声明上（变量、形参、字段、全局、函数返回值） |
| `clang/patches/0002-mirror-goc-colors-before-codegen.patch` | `ParseAST.cpp`：在 `HandleTopLevelDecl` 前镜像（CodeGen 是增量的，等到 TU 结束就晚了） |
| `clang/patches/0003-wire-sema-goc-colors.patch` | `CMakeLists.txt`、`Sema.h`、`Sema.cpp` 的接线 |

所以 **颜色进 IR 的载体是 annotate**（[walkthrough.md](walkthrough.md) §5 有真实输出），之后 `goc-color-escape` 把它们读出来变成 metadata。

## 2. `libGocPasses.so`：注册了什么

`llvm/lib/Plugin/GocPasses.cpp` 在 `registerPipelineParsingCallback` 里注册：

| 层级 | 名字 | 实现 |
|---|---|---|
| module | `goc-cxx` | `llvm/lib/Transforms/Cxx/`：comdat、`thread_local`、全局构造、别名、`musttail`；C 也跑（[cxx.md](cxx.md) §1.1） |
| module | `goc-color-escape` | `GocColorEscapePass` → `goc::runColorEscape(M, nullptr)`，有错误则 `report_fatal_error` |
| module | `print<goc-color>` | `GocColorPrinterPass`：在**克隆的模块**上跑 `runColorEscape(*Clone, &errs())`，只打印、不改 IR |
| function | `goc-stackmap` `goc-reanchor` `goc-name-blocks` `goc-uptr-inline` | `goc::parseStackMapPass`（`llvm/lib/Transforms/StackMap/GocStackMap.cpp`） |

`internal/pipeline` 的调用顺序（`-O>0`）：

```
coro-early,cgscc(coro-split),coro-cleanup   （只有 C++）
goc-cxx
goc-color-escape            （--color-report 时：print<goc-color>,goc-color-escape）
goc-uptr-inline
default<O3> 的文本管线去掉 ,argpromotion 和 ,globalopt  +  function(goc-name-blocks)
goc-stackmap
goc-reanchor
```


## 3. 颜色与 metadata 约定

| metadata | 挂在哪 | 含义 | 谁写 / 谁读 |
|---|---|---|---|
| `!goc.color !{!"sptr"\|"cptr"\|"uptr"…}` | 指令、alloca | 这个值的颜色 | color-escape 写；stackmap 读（`isSptrColored`、`isGptrColored`） |
| `!goc.prov !{!"stack"\|"cheap"…}` | 同上 | 来源 | color-escape 写 |
| `!goc.uptr_encoded` | 显式 uptr API 的结果 | 这是编码过的字 | color-escape |
| `!goc.dynscope` | scope 槽（VLA、影子帧） | 函数的动态分配 scope | color-escape 写；stackmap 读（不当根槽） |
| 形参属性 `"goc.gptr"` | 函数形参 | 这个形参是 Go 指针 | color-escape 写；stackmap 读（选 GC 根） |
| 函数属性 `"goc-nopreempt"` | 写屏障辅助函数 | 整个函数不可异步抢占 | color-escape（`CEGptr.cpp`）写；goc-llc 读 |
| `!goc.root !{!"spill"\|"anchor"\|"arganchor"\|"oldfp"}` | pass 新建的 alloca | 槽的角色 | stackmap / reanchor 写，goc-llc 读 |
| `!goc.slot !{i64 N}` + 函数上的 `!goc.nextslot` | alloca | 函数内唯一槽号 | 同上 |
| `!goc.frame.words !{!"goc.frame.words", i64 N, i64 off…}` | 写入指令或 alloca | 槽 N 在这些偏移上的 8 字节字是指针（栈指针或 gptr） | reanchor / stackmap 写；goc-llc 的 `GocObjTables` 读成 `sptr_slots` |

`llvm/include/Goc/SlotMD.h` 的原则：**pass 之间靠 metadata 认槽，不靠 IR 值名**，因为 Release 版 clang 会丢弃值名。

## 4. `goc-color-escape`（module pass）

位置：`llvm/lib/Transforms/ColorEscape/GocColorEscape.cpp`（入口）、`CECheck.cpp`、`CERewrite.cpp`；分析在 `llvm/lib/Analysis/GocColor/ColorAnalysis.cpp`。
入口 `goc::runColorEscape` 的步骤就是代码顺序：

1. 预先注册 metadata kind（`goc.color` `goc.prov` `goc.uptr_encoded` `goc.dynscope`），保证输出 IR 确定。
2. `lowerDynamicAllocas`：动态 `alloca` → `goc_dynalloc` / `goc_dynrelease`（Go 的 pcsp 表不能描述函数中间 SP 变化）。`--fast-stack-alloca` 时之后由 `goc-uptr-inline` 内联池分配。
3. 播种：`seedAnnotations`（读 annotate）、`seedProducers`（alloca → sptr 等）、`proveStackOnlyFormals`、`applyDefaultPtrColor`。
4. 每个函数 `propagate`；`adoptGptrDefaultSlots`（收到 gptr 的默认色局部变量改成 gptr 槽）直到不动点，每轮重新 `propagate`。
5. `promoteShadowAllocas`（`CEShadow.cpp`）：逃逸分类（`CEShadowClassify.cpp`），钉住且逃逸的局部、返回局部地址报错，其余地址逃逸的局部先换成代表影子槽的 `goc.shadow.local()` 调用（[shadow-stack.md](shadow-stack.md) §4–§5）。然后在换过的 IR 上重新做 3–4 步。
6. `recolorStackSlots`（`CERewrite.cpp`）：收到直接指名栈的值的默认色槽改成 sptr，再 `propagate`。
7. `checkEscapesAndMix`：报错，例如 `gptr` 混入 `cptr/sptr/uptr`、Go 栈地址存进堆或全局、raw `sptr` 返回值（`CECheck.cpp`）。
8. `attachMetadata`（gptr 形参加 `"goc.gptr"` 属性）；`lowerGoFuncCalls`（`CEGoFunc.cpp`：经 `gofunc(F)` 的间接调用改成调用按签名声明的 `__go_extern("goc.funcval")` 桩，见 [language.md](../language.md) §8.8）；`lowerGoMemoryWrites`（`CEGptr.cpp`：写进 Go 内存的指针存储、memcpy/memmove/memset 改成带写屏障的辅助函数，见 [runtime.md](runtime.md) §3）；有 `Report` 时 `emitColorReport`（`ColorPrinter.cpp`）。
9. `restoreShadowLocals`：`goc.shadow.local()` 原地换回 alloca，标上 `!goc.shadow`。由 `goc-shadow-frames` 在 On 之后（`-O0` 下紧接着）搬进影子帧。

- **输入**：clang 的未优化 IR（必须在 SROA / 内联之前）。
- **报错格式**：`文件:行:列: error: 消息`（和 clang 一样，编辑器能跳转），下面两行是出错的 IR 指令和所在函数；没有源码位置时退回 `goc-color-escape: error: 消息`。平时的 IR 只有行表（`-gline-tables-only`），说不出是哪个局部；着色失败时 `goc build` 用 `-g` 重跑一次前端和这个 pass，打印的是那一次的报错（`internal/pipeline` 的 `colorEscape`）。
- **输出**：带 `!goc.color` 的 IR，要搬进影子帧的局部带 `!goc.shadow`；stderr 一行 `goc-color-escape: summary: N error(s), …`。
- **不变量**：错误数 > 0 时编译失败；`print<goc-color>` 不改变着色结果；输出 IR 字节确定（CI 有 `test/e2e/repro`）。
- **flag**：`-default-ptr-color=cptr|sptr|uptr|gptr`。

## 5. `goc-uptr-inline`（function pass，O3 前）

`SMUptrInline.cpp`。goc 没有运行时库：`goc_stack_hi` / `goc_stack_lo`、`goc_uptr_*`（含 `_hi` 变体）和 `goc_dynalloc` / `goc_dynrelease` 的实现都在这里。
这个 pass（`rewriteUptrCall`）把对它们的调用改成调用模块内新建的 `goc.inline.*` 帮助函数（`inlineStackBound`、`inlineUptrDecode`、`inlineUptrFromPtr`、`inlineUptrRequireCptr`、`inlineUptrConv`、`inlineDynAlloc*`），带 `alwaysinline` 函数体，O3 再内联掉；`-O0` 下也跑，留下的是模块内的 internal 函数。错 tag 调 `goc.uptr.fatal`（`write(2)` 一行消息再 trap）。见 [runtime.md](runtime.md) §4。读 `g` 用 `tlsGWord`：amd64 是 `movq %fs:-8`，arm64 是 `mov x28`，标成 `readnone` 以便后面合并；
`stack.lo` / `stack.hi` 的加载保持 `volatile`（它们只在调用里变，但 O3 证明为 readonly 的调用里也可能搬栈）。
`--fast-stack-alloca`（pass 参数 `-goc-fast-stack-alloca`）时 alloca 走每个 goroutine 一个的分段池（内联指针碰撞，经 BSS 里的 `goc.alloca.tab` 按 g 找到）；否则每次 `malloc` / `free`，每个 goroutine 一条块链（`goc.alloca.htab`）。见 [runtime.md](runtime.md) §5。

## 6. O3 + `goc-name-blocks`

`internal/pipeline` 用 `opt -passes=default<O3> -print-pipeline-passes` 取出文本管线，再删掉 `,argpromotion` 和 `,globalopt`：
这两个会把内部函数改成 fastcc、减少参数，栈图按 SysV 出参区建模，改了就对不上。
`goc-name-blocks` 给所有没名字的、被取地址的基本块命名：LLVM 19 的 `.ll` 读取器会把同一张表里一个编号块和一个命名块合并（QuickJS 的 computed goto 表会触发）。
`--opt-extra` 追加 opt 参数（文本管线不带 `default<O3>` 的内联阈值 250，见 [research/perf-gap.md](../research/perf-gap.md)）。

**关键约束**：内联必须发生在栈图之前。栈图记录在合并后的帧上；栈图之后再内联，调用者没法重定位被调用者已经发出的帧偏移和 stackmap ID。

## 7. `goc-stackmap`（function pass）

`SMStackMap.cpp`，共享帮助在 `SMRoots.cpp` 和 `llvm/lib/Analysis/StackMap/SafepointAnalysis.cpp`。

做什么：
0. `explicitLibcalls`（`SMLibcalls.cpp`）：后端会把一些运算变成库函数调用：i128 的除法和与浮点的互转（`__divti3`、`__floattidf`）、`frem`（`fmod`）、没有 SSE4.1 时的 `floor` 等、fp128 运算（arm64 的 `long double`）、没有硬件支持的 half / bfloat、超越函数。这些调用里一样可能搬栈，但 IR 里看不见：跨它们存活的指针没有根，那里没有栈图，而且这些节点大多没有 chain，调度器还可能把调用排到别的调用的 STACKMAP 和那个调用之间。所以先在 IR 里把它们写成显式调用（标 `nobuiltin`，免得后端又认出 `floor()` 变回节点），向量按元素拆开；half / bfloat 的运算按 LLVM 的做法提升到 float 上算。哪些是调用按目标和 `target-features` 定，表照 LLVM 19 的 x86-64 和 arm64；-O2 下 i128 除以合适的常数后端会就地展开，保留不动。还漏掉的（16 字节原子操作、x86 -O0 下 bfloat 参数的转换），goc-llc 在 `GocObjTables` 里按调用打警告。
1. `localizeTlsG`：O3 把 `g` 的读取合并成入口一次，结果要跨调用占一个 callee-saved 寄存器；这里改成在用到的地方就近重读，同一个基本块里两次安全点之间只读一次。
2. `stackAddresses`：找出栈派生的值（alloca、alloca 的 GEP、从存着这些地址的槽里 load 出来的值），以及「调用者传进来的实参是 alloca」的形参。
3. 只看**指针类型**的非 alloca 值：带 sptr 颜色、或栈派生。整型不报（槽里放的小整数会让运行时报 `bad pointer in frame`）。
4. 对跨 safepoint 存活的这种值（`CrossCallLiveness`：后向传播，不能只看支配关系），建 `goc.spill.root` 槽，每个 safepoint 前插 `llvm.experimental.stackmap(ID, 0, 槽地址…)`，值 volatile 存进槽、在 safepoint 之后 volatile 读回（存和读放在哪见下）。生命期不重叠的值共用一个槽（`shareRootSlots`：SSA 里两个值冲突，当且仅当一个在另一个定义处活着）。槽只在它某个值跨越的 safepoint 进栈图，那时装的就是这个值；机器层的帧地址修复在槽被写入时丢掉“寄存器和槽同值”的记录，所以共用是安全的。V8 的解析器把状态放在栈上，经 `this` 读出、跨调用的指针都要根，一值一槽时帧大了 18%，深层嵌套的函数字面量因此栈溢出；共用后 `parser.cc` 的帧总量比那时小 18%。
   `基址 + 常量` 不建根（`sinkConstantOffsets`）：O3 把常用字段的地址在函数开头算一次，V8 的 `JsonParser::ParseJsonObject` 的 97 个根里有 69 个是这样来的。基址自己有根（或者是指针实参）时，在 safepoint 之后的用处重新加一次常量，一般折进寻址方式，不花指令。
   存和读的位置（`SMReload.cpp`，`goc-reanchor` 也用它）：槽里的值在两次 safepoint 之间总是对的，所以可以晚读、晚存。
   - 读：默认在用到的基本块里、第一次使用之前读一次；循环里没有 safepoint 时提到循环之前。另一种放法是在每个 safepoint 之后马上读、再用 PHI 把各条路上的值合起来：它一路占着寄存器，但 safepoint 都在热循环的冷路径上时读得更少。按块频率（`BlockFrequencyInfo`）比较两种放法存和读的次数，取少的。没有人用的读要当场删掉：它是 volatile，后端不会删。
   - 存：默认在定义处。如果第一批 safepoint 比定义处执行得少（只在冷路径上有调用的函数、热循环里的 PHI），改在这些 safepoint 之前存，快路径上就没有存。前提是它们以及所有读槽的块都不会既从“经过了 safepoint”的路径、又从“没有经过”的路径到达，否则还是在定义处存。栈图里写了这个槽的调用之前，槽必须已经写过。
5. 帧地址（alloca + 常量偏移）不进根槽，而是在 safepoint 之后 `rematFrameAddress` 重新计算成 GEP（最后由 goc-llc 的帧地址修复兜底，见 [codegen.md](codegen.md)）。

- **输入**：O3 之后的 IR。
- **输出**：根槽 + stackmap 调用；stackmap ID 高 32 位是 `GocStackMapTag = 0x474f430000000000`（ASCII "GOC"）。
- **不变量**：stackmap 操作数是**槽地址**（LLVM Direct location），不是 SSA 值——Go 的搬栈只能改内存里的字，改不了寄存器；死值不报（复用的溢出槽此时可能放着整数）；之后不允许再内联。
- safepoint：`isSafepoint`；会被 ISel 展开成指令的 intrinsic（如 `llvm.umul.with.overflow`）也可能被当 safepoint，多余的记录由 goc-llc 的 `GocStackmapPlacement` 删掉。

## 8. `goc-reanchor`（function pass）

`SMReanchor.cpp`。处理 `goc-stackmap` 没覆盖的栈地址：

- **指针实参**：建 `goc.arganchor`，存进槽、stackmap 记、safepoint 后读回（[walkthrough.md](walkthrough.md) §3.2 的例子）。存和读的位置同 §7 第 4 条：入口就是定义处，调用只在冷路径上时改在调用之前存。即使本 TU 证明不了实参是栈地址也照做——调用者可能传自己帧里的地址（例如 goroutine 栈上的 Go slice）。堆指针放在被标记的槽里没关系：Go 只改落在旧栈范围内的值。
  arm64 例外：没被证明是帧地址、并且按 AAPCS 落在 x0–x7 的指针实参（`goc::a64ArgXReg`，`include/Goc/SlotMD.h`；sret、栈上传的、排在聚合/byval/i128 之后的都不算）不建槽。goc-llc 的 `GocA64FrameAddrFix` 用同一条规则，把这些寄存器从入口起当作可能的帧地址：值跨调用时在 CSR 或溢出槽里，搬栈后在冷块里平移（[codegen.md](codegen.md) §6）。每个 safepoint 之后的槽重读在 V8 上占 2%–4%。
- **存着 `&s->token` 这类地址的局部槽**：打 `!goc.frame.words` 标签（`goc.anchor`），让搬栈改写槽里存的指针。
- **`goc.oldfp`**（`!goc.root !{!"oldfp"}`）：给每个函数建一个 i64 槽，goc-llc 的 `GocX86FrameAddrFix` 在调用前把 RBP 存进去，调用后用 `RBP - goc.oldfp` 算搬动距离。它不在任何栈图里，所以搬栈时原样复制。
- `unmergeReportedAllocas`、`addOldFramePointerSlot` 总是运行（`asm` 帧地址模式已删除）。
- 根槽的 lifetime 标记被去掉，避免 `StackColoring` 把根槽和标量槽合并。

## 9. `-O0` 路径的差别

`-O0` 时前端（`internal/pipeline` 的 `frontend`）跑 `goc-color-escape` 和 `goc-uptr-inline`，**不跑** O3 / goc-stackmap / goc-reanchor；
后端（`backend`）看到栈图还没做，在 Go ABI 改写之后补跑一次 `goc-stackmap -goc-arg-slots`（不跑 `goc-reanchor`）。`goc build` 的默认就是 `-O0`。

`-goc-arg-slots`（`anchorDirectPointerArgs`）补上 goc-reanchor 在 O0 缺的那部分：每个按值传入的指针形参（不含 byval），只要除了入口那次存进自己的 alloca 之外还有别的用处（例如 sret 指针直接被 GEP、被 `memcpy` 用），就建一个 `goc.argslot` 槽，入口存进去，记进栈图，原来的每个使用改成在使用点从槽里 load。这样 sret 缓冲区在调用期间搬走后，后面的写入会落到新地址。

## 10. 想看一个 pass 的效果

```bash
opt -load-pass-plugin=build/llvm/libGocPasses.so -passes=goc-color-escape -S in.ll -o out.ll
opt -load-pass-plugin=build/llvm/libGocPasses.so -passes='print<goc-color>' -disable-output in.ll   # 需要 -g 的 IR
bin/goc build foo.c -o out/foo.goobj -O3 --keep-tmp=/tmp/k   # 保留 /tmp/k/a.*.ll 每一步
bin/goc build foo.c -o out/foo.goobj --color-report           # 打印颜色报表
```

## 11. 颜色在 IR 里的表示（速查）

| 源码 | 机制 |
|---|---|
| `cptr(T)` / `sptr(T)` / `uptr(T)` / `auto_ptr(T)` / `gptr(T)` | `T *` + 原生属性，Sema 镜像成 `annotate("goc.color.<名字>")` |
| 裸 `T *` | 等于 `auto_ptr`（没有 annotate，pass 推断） |
| `goc_uptr_from_sptr` / `from_cptr` / `as_*` | pass 认识的具名 builtin（`include/goc_uptr.h`） |

Clang 19 产出：

- 局部变量：`call void @llvm.var.annotation(..., "goc.color.sptr", ...)`
- 结构体字段（在 GEP 上）：`call ptr @llvm.ptr.annotation(..., "goc.color.uptr", ...)`
- 全局变量：`@llvm.global.annotations` 的条目

`goc-color-escape` 之后：指令上的 `!goc.color !{!"sptr"}`（以及 `cptr`/`uptr`/`gptr`/`auto`），可选的 `!goc.prov !{!"stack"|"cheap"|"goheap"}`，来自 `goc_uptr_from_*` 的值带 `!goc.uptr_encoded`。

强制的逃逸规则（`CECheck.cpp`）：

1. `sptr` / 原始栈来源存进非栈位置：报错（隐式 `T *` 槽除外，改成 uptr 编码）。
2. 返回栈指针：报错。
3. 往 `uptr` 字段存未编码的值：报错。
4. `gptr` 与 `cptr`/`sptr`/`uptr`/`auto` 互存：报错。
4a. 往 Go 内存（gptr 目标）存栈指针或 `uptr`、原子更新 Go 内存里的指针：报错。
5. 只在栈上用的 `auto_ptr` 字段 / 局部变量收成 `sptr`，不强制 uptr。

产品路径在这个 pass 之后只有 `goc-stackmap` 还读 `!goc.color` 的 gptr（选 GC 根）：`libGocPasses.so` 在调用点记录活的 sptr / gptr 槽，goc-llc 把这些记录写成 `.goc.gcmaps` 位图，最后成为 Go 的栈图。
