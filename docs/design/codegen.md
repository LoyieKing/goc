# 代码生成：goc-llc 与机器 pass

[← 前端与 IR pass](frontend-ir.md) · [ARCHITECTURE](../../ARCHITECTURE.md) · [目标文件与链接 →](objects-link.md)

## 1. 为什么要自己的 llc

IR pass 可以用插件加载，但 **LLVM 19 的 `llc` 不能从插件往代码生成管线里插 MachineFunction pass**。
goc 需要的几件事只有在机器指令层面才做得对：

- 栈检查必须看到**最终帧大小**（寄存器分配和 PEI 之后才知道），而且不能放在 IR 里——IR 里的检查会被内联复制到调用者，看到错的 SP。
- 帧地址修复必须在寄存器分配之后：只有那时才知道哪个值被放进了被调用者保存寄存器。
- `.goc.*` 表要引用最终指令位置。

所以 `llvm/tools/goc-llc/goc_llc.cpp` 复刻了 `LLVMTargetMachine::addPassesToEmitFile`（同样的 `TargetPassConfig`、`cl::opt`、`TargetOptions`），在末尾多加几个 pass。
它链接的是 `third_party/llvm-19.1.7-clang-build` 里的 libLLVM（`llvm/CMakeLists.txt`，`scripts/build-passes.sh`）。

## 2. pass 顺序（`goc_llc.cpp` 的 `main`）

```
addISelPasses()
[arm64] GocA64CallFrame              createA64CallFramePass()        lib/Target/AArch64/GocAArch64Frame.cpp
addMachinePasses()                   ← LLVM 自己的 RA、PEI、BranchFolding…
  [arm64] GocA64SaveOrder            createA64SaveOrderPass()        插在 RA 和 PEI 之间（insertPass）
[arm64] GocA64AdrpPair               createA64AdrpPairPass()          lib/Target/AArch64/GocAArch64AdrpPair.cpp
[arm64] GocA64FrameAddrFix           createA64FrameAddrFixPass()
[arm64] GocA64SaveLR                 createA64SaveLRPass()
GocStackmapPlacement                 createGocStackmapPlacementPass() lib/CodeGen/GocStackmapPlacement.cpp
[x86_64] GocX86FrameAddrFix          createGocX86FrameAddrFixPass()   lib/Target/X86/GocX86FrameAddrFix.cpp
GocStackCheck(+ X86/AArch64 钩子)    createGocStackCheckPass(SO, createX86StackCheckTarget() | createAArch64StackCheckTarget())
GocObjTables（有 -goc-tables 时）    createGocObjTablesPass(path, profile, symABI)  lib/Object/GocObjTables.cpp
AsmPrinter
```

goc-llc 自己的选项：

| 选项 | 默认 | 含义 |
|---|---|---|
| `-goc-tables FILE` | 空 | 把 `.goc.*` 段以汇编文本写到 FILE（`internal/pipeline` 写 `body.goc.s`） |
| `-goc-profile NAME` | `goabi1-amd64`；arm64 目标且未指定时自动 `goabi1-arm64`（`internal/pipeline` 总是传入转换器给出的 profile） | ABI profile（`AbiProfiles.def`），名字的架构必须和目标一致 |
| `-goc-sym-abi 0\|1` | 0 | 表里 C 函数的 Go 符号 ABI：0 = ABI0（有 thunk 包着，或纯 C 对象），1 = ABIInternal |
| `-goc-no-stack-check` | off | 不发栈检查（仅测试） |

另外 goc-llc 在用户没给时自动追加 `-enable-tail-merge=false`。

`internal/pipeline` 传给 goc-llc 的参数（amd64，`llcArgs`；三元组和保留寄存器来自 `internal/target` 的目标表）：
`-O<n> -mtriple=x86_64-unknown-linux-gnu -relocation-model=pic -frame-pointer=all -enable-shrink-wrap=false -disable-tail-calls -no-x86-call-frame-opt -enable-tail-merge=false -tail-dup-pred-size=1000 -tail-dup-succ-size=1000 -function-sections -goc-sym-abi=N -goc-tables body.goc.s -filetype=asm`。
每一项都有理由（注释在 `internal/pipeline/pipeline.go`）：

| 参数 | 为什么 |
|---|---|
| `-frame-pointer=all` | 每次调用时 RBP 有效，栈图用 RBP 偏移 |
| `-enable-shrink-wrap=false` | 序言必须在入口，栈检查在序言之前 |
| `-disable-tail-calls` | 尾调用会让帧在 Go 看不到的地方消失。它管不到 `musttail`，那个由 `goc-cxx` 改成普通调用（[cxx.md](cxx.md) §8） |
| `-no-x86-call-frame-opt` | 否则保留的出参区会变成调用前后的 PUSH/POP，SP 不再是 pcsp 声称的常量，回溯器会把 g 当返回地址读 |
| `-enable-tail-merge=false` | 尾合并会把两个块共享的 CALL 提到公共尾部，stackmap 记录留在 JMP 前，挂到另一条路径的 CALL 上 |
| `-tail-dup-*-size=1000` | 打开尾复制（QuickJS 分派块，性能） |
| `-function-sections` | 每个函数一个段，函数间引用全部带 ELF 重定位，转换器不用修补机器码 |

arm64 换成：`-mtriple=aarch64-unknown-linux-gnu -mattr=+reserve-x28 -relocation-model=static -aarch64-enable-compress-jump-tables=false -aarch64-tbz-offset-bits=12 -aarch64-cbz-offset-bits=17 -aarch64-bcc-offset-bits=17 … -goc-profile=goabi1-arm64`（没有 `-no-x86-call-frame-opt`）。darwin/arm64 的 `-mattr` 是 `+reserve-x28,+reserve-x18`。

### 目标表（`internal/target`）

| 目标 | 代码生成三元组 | 保留寄存器（clang `-ffixed-*` = llc `+reserve-*`） |
|---|---|---|
| linux/amd64 | `x86_64-unknown-linux-gnu` | 无（g 在 TLS `%fs:-8`） |
| linux/arm64 | `aarch64-unknown-linux-gnu` | x28（g） |
| darwin/arm64 | `aarch64-unknown-linux-gnu` | x28（g）、x18（平台寄存器） |

三元组总是 linux ELF：ELF 只是 llvm-mc 到转换器之间的中转格式，最终的 ELF 或 Mach-O 由 Go 链接器按目标 GOOS 写出。目标默认是本机（和 `go build` 一样），`--goos`/`--arch` 换目标；darwin/amd64 不是目标（amd64 代码从 linux 的 TLS 槽读 g）。三个 `offset-bits` 让分支松弛按真实范围的四分之一算：松弛在 goc-llc 插入代码之前跑，函数之后还会变长（Bellard 的 `JS_CallInternal` 里一条 TBNZ 曾因此越界）。

## 3. `GocStackmapPlacement`（lib/CodeGen）

- **输入**：机器码里的 `STACKMAP` 伪指令。
- **规则**：每个 `STACKMAP` 后面、同一个机器块里必须有 CALL；没有就删掉。
- **为什么**：`GocObjTables` 把记录挂到布局顺序上的下一个 CALL。被当成 safepoint 但被 ISel 展开成指令的 intrinsic（如 `llvm.umul.with.overflow`）后面没有 CALL，记录会挂到别的路径上，那里根槽可能还没初始化。
- 调试：`-goc-stackmap-placement-trace`。

## 4. 栈检查：共享策略 + 架构钩子

接口在 `llvm/include/Goc/StackCheck.h`，两层：

| 层 | 文件 | 负责 |
|---|---|---|
| 共享（决策） | `llvm/lib/CodeGen/GocStackCheck.cpp` | 哪些函数要检查、选档位、建检查块和冷块、记录表要用的信息（`FuncStackInfo`：`BodyStart`、`StubStart`、`SPChanges`、`BodySP`、`MorestackCall`、`StubSlots`、`NoSplit`） |
| 钩子（发指令） | `GocX86StackCheck.cpp`、`GocAArch64StackCheck.cpp`，实现 `StackCheckTarget` | `emitCheck`、`emitStub`、`stubSlots`、`emitTrap` |

函数体的 SP 表（`traceSP`，amd64）：沿控制流算出每条指令处的 SP 偏移（`spAdjust`：`push`、`pop`、加减 RSP 的 `add`/`sub`/`lea`），最终布局里偏移一变就放一个 `.Lgoc_sp*` 标签，写进 `SP_DELTA`。Go 回溯一帧只靠这张表。C 代码不会被异步抢占，所以 GC 和搬栈只在调用处看它；但 `SIGPROF` 可以停在序言和尾声的中间。2026-12-24 以前整个函数体都写成满帧，停在那里的样本读错返回地址，丢掉调用者（一个全是小函数的程序，28 种栈里有 12 种回不到 `main.main`），偶尔读到一个落在 Go 函数里的假地址，runtime 就以 `invalid runtime symbol table` 退出。遇到别的改 RSP 的指令，或者两条路到同一块时偏移不同，就退回“整个函数体是满帧”。用例：`test/e2e/cpuprof`、`test/lit/CodeGen/x86-sp-table.ll`。
arm64 还是满帧：那里返回地址先在 x30 里，偏移不为 0 而 x30 还没存进栈底时，Go 没有办法找到它，要连序言的指令顺序一起改。

决策（`GocStackCheck.cpp`）：
- 帧大小 ≤ 0，或「C 入口 + 帧 ≤ StackSmall + 不发出调用」→ **nosplit**，不检查（由调用者的 guard 余量覆盖，链接器的 nosplit 检查计账）。
- 否则按帧大小选档：`Small`（≤ StackSmall=128）、`Big`（≤ StackBig=4096）、`Huge`。常量来自 `AbiProfiles.def`。
- 「调用」包括内联汇编里写的 `call`（goc 的 shim 用这种方式调 Go 和 libc 帮助函数）。

x86-64 钩子发的指令（文件头注释原文的整理）：

```
check（SysV C 入口，R10/R11 可用）：
    movq %fs:-8, %r11              # g
  small: cmpq 16(%r11), %rsp
  big:   leaq -(frame-128)(%rsp), %r10 ; cmpq 16(%r11), %r10
  huge:  movq %rsp, %r10 ; subq $(frame-128), %r10 ; jb stub ; cmpq 16(%r11), %r10
    jbe stub
冷块：先存帧指针（运行时在 varp 看到保存的 BP），再存 RAX 和 6 个 C 参数寄存器，
      再存 RBX R12 R13 R15 R14 和 XMM0–7；g 装进 R14；call runtime.morestack_noctxt；
      全部恢复；跳回 check。
```

为什么冷块要存这么多：morestack 会破坏 Go 不当成被调用者保存的所有寄存器，而 C 代码期望 RBX/R12–R15 跨调用不变。
冷块里保存的参数寄存器有自己的指针位图（`stubSlots`），所以搬栈时实参里的栈指针也会被修正（[walkthrough.md](walkthrough.md) §3.4 的 `pc=133 locals=20`）。

AArch64 钩子：

```
check（X16/X17 是过程内临时寄存器；g 在 X28，全 TU 保留）：
    ldr x16, [x28, #16]            # g.stackguard0
  small: cmp sp, x16
  big:   sub x17, sp, #(frame-128) ; cmp x17, x16
  huge:  movz/movk x17 ; subs x17, sp, x17 ; b.lo stub ; cmp x17, x16
    b.ls stub
冷块：STP 成对存 X0–X9，留 128 字节存 Q0–Q7，返回地址放 X3 交给 morestack（和 Go 自己的 arm64 序言一样），
      BL runtime.morestack_noctxt，恢复，B 回 check。
```

AArch64 钩子按名字在目标自己的表里查 opcode 和寄存器，不需要 AArch64 私有头文件或 `.inc`，只要 goc-llc 链接的 libLLVM 含 AArch64 后端。

## 5. x86 帧地址修复：`GocX86FrameAddrFix`

文件：`GocX86FrameAddrFix.cpp`（修复）、`GocX86FrameAddrLattice.cpp`（数据流格）、`GocX86FrameAddrFix.h`。post-RA，AsmPrinter 之前。

**问题**：一个局部变量的地址 `RBP+c`，寄存器分配器可能把它放在被调用者保存寄存器（RBX、R12–R15）或溢出槽里跨过一次调用。
调用里如果搬了栈，morestack 冷块和被调用者尾声会**原样**恢复这些寄存器；Go 的搬栈只改栈图标记过的字。于是调用后寄存器里还是旧栈地址。

**它维护的不变量**（源码原文）：

> After every call, no callee-saved register and no spill slot that is live holds a frame address computed before the call.

做法（源码注释的整理）：
1. 前向数据流：每个寄存器单元和溢出槽的状态是
   `FA(base,c)`（确定是 RBP/RSP + 常量）、`D1`（随栈移动但偏移未知，如 `&a[i]`）、`MS`（可能是栈地址）。
2. 每次调用后：活着的 `FA` 寄存器 / 槽用 `LEA` 重新算（槽借死掉的 R11 再存回）。
3. `D1` / `MS` / tainted 用 `delta = RBP_after - RBP_before` 平移，`MS` 和 tainted 只在平移后落在新栈 `[g.stack.lo, g.stack.hi)` 里时才改（见第 5 条）。`RBP_before` 在调用前存进 `goc.oldfp`（`goc-reanchor` 建的槽，不在栈图里，搬栈时原样复制）。平移放在冷块里，只在 `delta != 0` 时进入，热路径每个调用一次存储一次比较。
4. 从根槽（`goc.arganchor`、`goc.anchor`、`goc.spill.root`）复制到 CSR 的值：调用后从槽重读（Go 已经改过槽）。
5. 系数未知的派生值是 tainted：`p - x`、`p ^ k`，或者两条路径在寄存器、溢出槽里汇合出来的这类值。它可能是地址，也可能是偏移或普通数据，所以按区间判断：加上 `delta` 后落在新栈 `[g.stack.lo, g.stack.hi)` 里才改，也就是旧值在旧栈（扩栈时是整个旧栈）里。这和 Go 的 `adjustpointer` 对标记字的判断一样。下界取 `stack.lo` 而不是 RSP，因为后端会把 `p - x` 重结合成 `(p' - x) + c`，寄存器里的中间值可能在 RSP 以下。两个帧地址之差（libregexp 的 `sp - stack_buf` 这类偏移）是小整数，不会落进区间，保持原样。冷块里 `g` 取自 `%fs:-8`（只支持 linux/amd64，和栈检查一样），多占一个死掉的调用者保存寄存器放 `stack.lo`。残余风险有两种：一个恰好等于旧栈地址的非地址值（比如一个 double 的位模式，约 4e-312 量级的非规格数）会被误平移；`p - x` 落在旧栈之外时不会被平移。只有存进溢出槽时不足 8 字节的 tainted 值（地址的低半截，存不下完整地址）仍算无法修复，计数后打印 note；`-goc-frameaddr-taint=warn` 列出，`=fatal` 让编译失败。`-goc-frameaddr-stats` 的 `taint=` 是按区间平移的 tainted 位置数。QuickJS-ng 里以前报不可修复的 12 个值（`lre_exec` 11 个，`set_date_field` 1 个）现在都走这条路。
6. 溢出槽的宽度和里面的值无关：槽着色（`StackSlotColoring`）让生存期不重叠的寄存器共用一个槽，不管宽度，所以存指针的槽可能有 12 字节（别处溢出 `long double`）或 16 字节（别处溢出 XMM）。溢出总是把整个寄存器存到槽的开头，因此槽的状态只看最后一次从开头写入的是什么，之前的值算死掉。宽槽里的 tainted 值（一个 XMM 可能装着两个地址）按 8 字节逐字做区间判断。这条规则以前是“槽不是 8 字节就算无法修复”，`printf` 里的指针因此在搬栈后失效（`test/e2e/taint` 的 `wide*`）。
7. 非调用指令写 RSP（动态 alloca）或 RBP，会让基于它的 FA 状态变成 tainted。

调试选项：`-goc-frameaddr-trace=<函数>`、`-goc-frameaddr-stats`、`-goc-frameaddr-debug`（经 `--llc-extra` 传给 goc-llc）。这个 pass 总是加上，没有关掉的开关。
`goc` 只用本树的 goc-llc——普通 `llc-19` 会把 GEP CSE 到寄存器里并跨调用保留。

## 6. arm64 专属：`GocAArch64Frame.cpp`、`GocAArch64FrameAddr.cpp`

Go 的 arm64 回溯从每个帧的 `0(RSP)` 读返回地址（每个帧把自己的 LR 存在底部）；LLVM 把 LR 存在帧顶的 frame record 里。三个 pass（`llvm/include/Goc/AArch64Frame.h`）：

| pass | 时机 | 做什么 |
|---|---|---|
| `GocA64CallFrame` | PEI 之前 | 每个调用帧多 16 字节，出栈参数整体上移 16，使 `[sp, sp+16)` 在每次调用时空着；读入栈参数时也偏 16。没有调用的函数（叶函数）插一对空的调用帧伪指令并置 `AdjustsStack`，同样保留这 16 字节：`-frame-pointer=all` 下叶函数也有帧，空指针 fault 时 Go 的 `sigpanic` 从 `0(RSP)` 读它的返回地址 |
| `GocA64SaveLR` | PEI 之后 | 序言建好帧后 `str x30, [sp]`（所有有帧的函数，含叶函数） |
| `GocA64FrameAddrFix` | PEI 之后 | 调用前把旧 SP 存到 `8(RSP)`（LR 区的填充字）；调用后算 `delta = SP - oldSP`，为 0（栈没搬）就直接往下执行；否则 `b.ne` 到冷块，冷块对本函数保存过（即用过）的每个活 CSR 和可能存着帧派生值的溢出槽做和 copystack `adjustpointer` 相同的修正（没保存的 CSR 里是调用方的值，由调用方在它自己的调用之后修正）：`old.lo <= v < old.hi ? v + delta : v`，`old.hi = g.stack.hi - delta`。CSR 不只看 SP/FP 派生值：从内存读出的指针（调用方传进来的栈地址、`s->stack_buf`、回溯栈里存的指针）同样可能指向旧栈，Bellard 的 `lre_exec_backtrack` 就把这样一个指针留在 CSR 里跨过调用；不是栈地址的值不在区间里，不会被改。另外按 x86 版的第 7 条跟踪根槽（`goc.arganchor`、`goc.anchor`、`goc.spill.root`）：在每条路径上都等于 `*slot + c` 的活 CSR（`mov` 复制、`add/sub #imm`、前/后变址写回都保持这个关系）在调用后从槽重新装入再加 `c`，因为搬栈时 Go 改写的是槽，morestack 恢复的 CSR 仍是旧值。可能写到根槽的存储（任意宽度、或没有内存操作数）结束这个关系。有冷块的调用点，这些重装也放在冷块里：栈没搬时槽没变，CSR 仍等于 `*slot + c`；没有冷块的调用点照旧在调用后无条件重装。溢出槽里的“帧派生值”按数据流跟踪：入口处 x0–x7 里的指针实参（goc-reanchor 不给它们建 `goc.arganchor`，规则是共用的 `goc::a64ArgXReg`）和 SP/FP 是源头，经算术、复制和 8 字节溢出/重载传播；合并成 STP/LDP 的两个槽都算（另一个槽里不是旧栈地址的值不会被改）；其它宽度的写入结束这个槽的跟踪；x19–x28 的保存槽不修（里面是调用方的值），帧记录里保存的 FP 也不修（`GocObjTables` 把它标进栈图，由 Go 修）。**同一个字只能修一次**：区间判断只对还是旧值的字成立，而新旧两块栈可能部分重叠（32 KiB 以上的栈直接从页堆切，常见），已经修好的地址也会落在旧区间里，再修就多加一个 `delta`。Go 从 1.21 起对每个 arm64 帧都会修 entry SP − 8 那个字（它自己在那里存 x29）。LLVM 的 Linux 顺序把调用方的 x19 存在那里，个数为奇数时那里还可能是空洞、被 PEI 填进别的局部，于是 x19 会被 Go 和调用方各修一次。`GocA64SaveOrder` 在 RA 之后、PEI 之前把保存顺序改成 x30、x29 在最上面（和 Darwin 的 ABI 一样），那个字就总是返回地址；`GocA64FrameAddrFix` 会核对，不符就报错。冷块放在函数体末尾（GocStackCheck 之后追加的 morestack 桩之前，所以仍在 pcsp 的函数体区间内，帧大小正确），修复完 `b` 回调用之后；热路径因此连续，不夹着修复代码。B.cond 只能跳 ±1MiB，函数估计超过 1MiB − 64KiB 时退回就地布局（`b.eq` 跳过紧跟着的冷块） |
| `GocA64AdrpPair` | 机器 pass 之后、帧地址修复之前 | 每个 `:lo12:` 引用前面紧跟它的 ADRP（需要时再插一条同目标的 ADRP，基址寄存器里本来就是这一页，值不变）；128 位 `ldr/str q` 改成 ADRP + ADD + `[base]`；没有读者的原 ADRP 删掉（沿 CFG 向前找读者，不信寄存器分配留下的块活跃集）。原 ADRP 仍有读者、后面又不是它自己的低 12 位用户时（`-O0` 下快速寄存器分配器把页地址溢出到栈上，之后每次用前再读回来），在它后面补一条 `add :lo12:`，让它存的是完整地址。这时每个低 12 位用户都已经有自己的 ADRP，没有谁再把这个值当页地址用。最后重算块活跃集。转换器于是总能写出 Go 的配对重定位，外部链接（darwin + cgo）时地址也对；darwin 目标上转换器遇到落单的 ADRP 或低 12 位重定位直接报错 |

[walkthrough.md](walkthrough.md) §4 有实际生成的 arm64 汇编。arm64 的其它差别：g 在 X28（clang `-ffixed-x28`、llc `+reserve-x28`），没有 TLS 读取；
`-relocation-model=static` + clang `-fno-pic`，外部数据用 ADRP+ADD/LDR，不经过 GOT；跳转表不压缩（goc-llc 在压缩之后插代码，会把表项撑大）；不跑 `AlignASM`（没有 SSE，SP 本来就 16 字节对齐）。

## 7. `GocObjTables`（lib/Object）

最后一个机器 pass。`GocObjTables.cpp` 逐函数收集：在每个调用后、每个函数尾放标签（`.Lgoc_call*`、`.Lgoc_ret*`、`.Lgoc_end*`、`.Lgoc_sm*`、`.Lgoc_ln*`…），
收集 STACKMAP、重定位、行号、内联树、指针槽（`!goc.frame.words` 指到的 (alloca, offset)，以及直接存入 sptr 值的 alloca；栈指针和 gptr 共用这张位图）、`"goc-nopreempt"` 属性（整个函数的 UNSAFE_POINT 记成 −2）。
模块结束时 `GocObjTablesWriter.cpp` 把这些段**以汇编指令写出**（`.uleb128 .Lgoc_ret0-bump.impl` 这种标签差），
`internal/pipeline` 把它接在函数汇编后面，由 `llvm-mc` 算出所有偏移——于是一个 ELF 就是 `.gocobj`。

写出的段：`.goc.header` `.goc.strtab` `.goc.files` `.goc.funcs` `.goc.relocs` `.goc.stackmaps` `.goc.gcmaps` `.goc.pcvalue` `.goc.inltree` `.goc.data`。
thunk 的表（`.goc.funcs` `.goc.wrappers` 等）由 `internal/lower/goabi.go` 写进 `thunks.goc.s`。格式见 [gocobj-format.md](gocobj-format.md)。

架构差别只在这里一点点：x86 的调用重定位记在返回地址前 4 字节（CALL，addend −4）；AArch64 的 BL 记在指令本身（ARM64_CALL26，addend 0）。

## 8. 之后：汇编 → `.gocobj`

`internal/pipeline` 的 `backend`：
1. amd64：`lower.AlignASM(body.s)` 把 LLVM 仍选出的对齐 SSE 访存（`movaps` 等）改成非对齐（没有栈重对齐，帧只有 8 字节对齐）。
   相关的 IR 侧处理在 `lower.FixIR`：给每个定义的函数加 `no-realign-stack`，x86 再加 `override-stack-alignment=8`（日志里的 `realbody: override-stack-alignment=8`）。x86 上还把向量 `load` / `store` 上大于 8 的对齐降到 8：向量化器按局部数组的 `align 16` 生成向量加载，后端会把它折进要求 16 字节对齐的 SSE 运算操作数（`paddq m128` 等），而 Go 栈上的数组只保证 8 字节对齐，`AlignASM` 也改不了这类指令（只能报 FATAL）。降到 8 之后后端用 `movdqu` 单独加载（`test/e2e/callback` 的 `lib_fill_sum` 在 `-O2` / `-O3` 下覆盖）。goc-llc 还把数据布局里的自然栈对齐从 `S128` 改成 `S64`：展开 `memset` / `memcpy` 时 LLVM 按它抬高局部对象的对齐，不理会 `override-stack-alignment`（`test/lit/CodeGen/x86-stack-align.ll`）。

   变参里 16 字节对齐的实参（`long double`、含它的结构体）要双方一起改：x86-64 ABI 让调用方按"离 SP 的偏移"对齐，`va_arg` 却按绝对地址向上取整，SP 不是 16 的倍数时两边差 8 字节。`goc-cxx` 让这类实参在调用方和 `va_arg` 里都占下一个 8 字节槽（`CxxVarArgs.cpp`，`test/e2e/varargs`）；变参函数和调用它的代码都由 goc 编译，不影响别人。没有覆盖的是 SSE 寄存器用完之后仍以变参传递的向量。
2. `cat body.s thunks.s body.goc.s thunks.goc.s > body.thunks.s`。
3. `llvm-mc -filetype=obj -triple=x86_64-unknown-linux-gnu`（或 aarch64）→ `body.llc.o`，复制为 `foo.gocobj`。不调用 `ld`。
