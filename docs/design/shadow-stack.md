# 影子栈：工作计划

状态：进行中，分支 `shadow-stack`。本文是计划，不是现状说明；完成的部分在落地时搬进 [runtime.md](runtime.md) / [language.md](../language.md)，并在这里打勾。

## 1. 问题

goc 的 C 帧放在 goroutine 栈上。Go 搬栈时，指向栈的绝对地址会变。现在的办法：

- 寄存器和 stackmap 跟踪的栈槽里的 `sptr`：搬栈时运行时按 stackmap 修正。
- 存进堆或全局的栈地址：编码成 `uptr`（相对 `stack.hi` 的偏移，带所属 g 的标签），读出时解码（[runtime.md](runtime.md) §4）。

这套机制有两个根本限制：

1. **跨 goroutine 用不了。** `uptr` 是“相对某条栈”的偏移，只能用所属 goroutine 的 `stack.hi` 解码。把持有栈地址的上下文（QuickJS 的 `JSContext` / `JSRuntime`，`rt->current_stack_frame = &sf`）交给别的 goroutine，第一次解码就 FATAL（`test/e2e/crossg`）。这一点在 C 里是合法的：只要那个帧还活着，别的线程就可以用它的地址。
2. **代价分散在每次访问上。** 每次存地址要编码，每次读都要解码和比对标签。大数组在每次搬栈时都会被整体复制。

讨论过、被否掉的替代方案：两字表示（g 指针 + 偏移），以及单字加 owner 表。两者都要求每次解引用都查表或改表示，而且解决不了“地址值本身要稳定”这一点。

## 2. 方案

**把“危险”的 C 局部变量从 goroutine 栈挪到每个 goroutine 一条的、不会移动的影子栈上。** 这和 LLVM SafeStack 的思路相同：地址会逃出本帧的局部放进不动的内存，地址不逃逸的局部继续留在 Go 栈上，照旧由 stackmap 修正。

影子栈上的地址是普通绝对地址（`cptr`）：

- 搬栈不影响它；
- 存进堆、全局、交给别的 goroutine 都直接可用；
- 帧活着就有效，帧返回后失效，和 C 的生命期规则完全一致。

### 2.1 关键事实：基础设施已经在了

`goc_dynalloc` 池（[runtime.md](runtime.md) §5，`SMDynAlloc.cpp` / `SMDynHeap.cpp` / `SMDynTable.cpp`）本身就是“每个 goroutine 一条 C 帧影子栈”，已经具备：

- 用 g 指针做键、DUPOK 的全局表 `goc.alloca.tab`：跨对象、跨包只有一份，goroutine 数量没有上限。
- 内联的指针碰撞分配，16 字节对齐。函数第一次分配时压一个帧头，返回时弹出。
- panic / `Goexit` 跳过的 C 帧由下一次分配回收（`frameDead`），垃圾以栈深为上界。
- 不依赖运行时库：函数体由 `goc-uptr-inline` 给出，`-O0` 下同样有效。
- 两种实现：池（`--fast-stack-alloca`）和 malloc 链（`--no-fast-stack-alloca`）。

所以第一步不需要新的运行时：只要把危险的静态 `alloca` 改成一次 `goc_dynalloc`，正确性就有了，C ABI 一点不变。隐藏参数（第 8 节）退为性能优化，在 QuickJS 的数据出来之后再决定做不做。

### 2.2 阶段

| 阶段 | 内容 | 开关 | ABI |
|---|---|---|---|
| 1A | 危险/安全分类；危险的静态 alloca 合成一帧，用 `goc_dynalloc` 分配；与 uptr 共存 | `--shadow-stack`（默认关） | 不变 |
| 1B | 影子栈分段增长、总量上限、备用段缓存、RSS 回收 | 同上 | 不变 |
| 1C | 性能：隐藏参数传表项指针，省掉每帧一次查表（第 8 节）。由 QuickJS 的数据决定做不做 | 同上 | 变（可接受） |
| 2 | 默认打开；删除 uptr 隐式编码/解码；修订语言合同；跨 goroutine 用例转为必须通过；性能对比 | 删除开关 | — |

## 3. 语义（阶段 2 之后的合同）

- C 局部的地址可以存进堆和全局，可以交给别的 goroutine，可以作为指针参数传给 Go。在拥有它的 C 帧返回之前一直有效。这和 C 的规则相同。
- 帧返回之后再用是 C 里的悬垂指针，属于未定义行为。影子栈内存不会解除映射，所以不会 SIGSEGV，读到的是旧值或新帧的数据。
- panic / `Goexit` 穿过 C 帧时，这些帧的影子区域被丢弃，之后由同一个 g 的下一次分配回收（§6.4）。
- 仍然禁止：
  - 含 `gptr` 的局部（结构体字段或数组元素是 gptr），地址逃出本帧。GC 不扫描影子栈，§9 把它定为编译错误。
  - 指向 Go 内存的指针照旧走 gptr 规则。

阶段 1 不改语言合同：`sptr` / `uptr` 的规则照旧，开关打开时危险局部变成 `cptr`，于是原本要编码的存储不再需要编码（§7）。

## 4. 分类：危险与安全

以函数为单位，对每个静态 `alloca`（clang `-O0` 的 IR，`goc-color-escape` 开头，`lowerDynamicAllocas` 之前）判断它的地址会不会逃出本帧。

### 4.1 危险的用法

alloca 的地址，或由它派生出的指针（GEP、bitcast、phi、select、`addrspacecast`），出现在下面任一位置时，这个 alloca 是危险的：

1. **被存进内存**，而且存的目标不是“安全的局部槽”（见 4.2）。这包括存进堆、全局、其他危险局部、`sret` / 参数指向的内存。
2. 被**返回**。
3. 被 `ptrtoint` 转换，或者进了内联汇编。
4. 作为参数传给 **`__go_extern` / gofunc 桩**，也就是交给 Go。
5. 作为参数传给一个**可能捕获它的被调方**：
   - 间接调用；
   - 外部声明，不在白名单里；
   - 模块内的定义，但这个形参被 4.3 判定为捕获。
6. 作为变参实参传入（`va_arg` 拿到的指针无法跟踪）。
7. 进了 `cmpxchg` / `atomicrmw` 的值操作数。

### 4.2 `-O0` 下局部槽的跟踪

clang `-O0` 把每个指针变量也放进 alloca（`int *p = &x;` 会生成 `store %x, %p.addr`）。如果把这种存储一律当作逃逸，几乎所有取地址的局部都会被判为危险。

分析把“存进另一个局部槽 A”当作数据流：`&x` 流到 A 的每个 load 结果上，再沿着这些 load 继续检查。规则：

- 如果 A 本身是危险的（最后会在影子栈上），A 里的 `&x` 不在 stackmap 的视野里，搬栈时不会被修正，所以 x 也必须是危险的。
- 这是一个不动点：A 变成危险时，所有流进 A 的局部重新检查。
- A 的地址只要被当成值使用，而不仅仅是 load/store 的指针操作数，A 就按 4.1 处理。

### 4.3 模块内的过程间捕获分析

对模块内每个定义的每个指针形参，计算“是否可能捕获”。用的是同一套 4.1 / 4.2 规则：形参的 spill 槽按局部槽跟踪；传给另一个形参时，看那个形参的结论。

- 递归和互递归在调用图上做乐观不动点：初值“不捕获”，发现捕获就传播。
- 外部可见的定义也能用这个结论。它们的调用方可能在别的翻译单元，但结论只描述这个函数体，函数体不变，结论就成立。
- 跨翻译单元调用的是声明，按白名单处理。

声明白名单（不捕获指针实参）：

- 编译器内建：`llvm.memcpy` / `memmove` / `memset` / `lifetime.*` / `dbg.*`。
- 常用 libc：`memcpy`、`memmove`、`memset`、`memcmp`、`strlen`、`strcmp`、`strncmp`、`strcpy`、`strncpy`、`strchr` 的指针实参。注意 `strchr` 的返回值派生自实参，按“返回派生”处理：结果继续跟踪，不当作捕获。
- 带 `nocapture` 属性的形参（clang 对部分内建会加）。
- `__attribute__((noescape))` 标注的形参。

### 4.4 必须留在 Go 栈上的 alloca（“钉住”）

| 情况 | 阶段 1 | 阶段 2 |
|---|---|---|
| 类型含 gptr 槽（stackmap 要扫描的） | 留在 Go 栈，危险用法照旧走 uptr | 危险用法报编译错误（§9） |
| 地址流到显式 sptr API（`goc_uptr_from_sptr*`、`goc_uptr_as_sptr*` 的比较）| 留在 Go 栈 | API 废弃，改成编译错误或直接接受 cptr |
| `sptr(T)` 显式标注的槽，或声明为 `goc_stack` 的变量 | 留在 Go 栈 | 再议 |
| 函数含 `invoke`、异常（`lowerDynamicAllocas` 已拒绝） | 留在 Go 栈 | 同左 |

### 4.5 示例

```c
int f(int n) {
  int a[64];           // 只做下标读写：安全，留在 Go 栈
  int x = n;
  helper(&x);          // static void helper(int *p) { (*p)++; }：helper 不捕获，x 安全
  struct frame sf;
  rt->top = &sf;       // 存进堆：sf 危险，进影子栈
  int *p = &a[3];      // p 是安全槽，a 仍然安全
  return a[0] + x + *p;
}
```

## 5. 降级（阶段 1A）

在 `goc-color-escape` 里新增 `promoteShadowAllocas(M)`，放在 `lowerDynamicAllocas` 之前，和它共用每个函数的 scope 槽（`goc.dynalloc.head`）。只在 `-goc-shadow-stack` 打开时运行。

对每个至少有一个危险 alloca 的函数：

1. 把危险 alloca 按对齐从大到小排进一个匿名结构体（**帧**），算出大小 S 和对齐 A。只分配一次，用来降低每个 alloca 一次分配的开销。
2. 在入口块插入 `%shadow = goc_dynalloc(S', &scope)`：
   - A ≤ 16 时 S' = S；
   - A > 16 时 S' = S + A − 16，结果向上取整。这和 VLA 的现有处理一样。
3. 每个危险 alloca 换成 `gep %shadow, offset_i`。
4. 每个 `ret` 前插入 `goc_dynrelease(&scope)`。如果函数也有 VLA，就和 `lowerDynamicAllocas` 共用同一组 release。
5. 调试信息：`dbg.declare(%alloca, var, expr)` 改成 `dbg.declare(%shadow, var, expr + DW_OP_plus_uconst offset_i)`，另外存一份 `%shadow` 到 entry 的槽里，让 `-O0` 下的位置描述可用。`-O3` 下允许丢失，和 VLA 现在一样。
6. `lifetime.start/end`：删掉。影子帧以函数为作用域，与 clang 对静态 alloca 的布局语义一致。

之后的 `goc-color-escape` 分析看到的是 `goc_dynalloc` 的结果，它是 cptr，于是：

- 原本因为“sptr 存进 cptr 槽”而插入的 `goc_uptr_from_ptr` 不再插入；
- 从这些槽读出时，原来插入的解码也随之消失；
- stackmap 不再记录这些槽。

**内联**：`goc_dynalloc` 在 O3 之前被 `goc-uptr-inline` 换成内联函数体。O3 内联用户函数时，被内联的函数带着自己的 scope 槽和帧头一起进来。这是 VLA 现在已经走通的路径（`test/e2e/vla`、`dynpool`）。

## 6. 运行时（阶段 1B）

### 6.1 现状

每个表项一个 16 MiB 的池，满了就 FATAL。对 VLA 够用；静态的危险局部进来之后，深递归加大局部会更快碰到这个上限，而 Go 栈本身可以长到 1 GiB。

### 6.2 分段

- 池满时，从表项挂的段链里取下一段：
  - 优先用缓存的备用段；
  - 否则 mmap 一段，大小取 max(16 MiB, 需求 + 帧头)。
- 帧头记录自己所在的段。帧弹出后回到上一段时，当前段变成备用段。只留一个备用段，用来防止在段边界上反复映射和解除映射。
- 表项字段 `{g, base, off, top}` 扩成 `{g, base, off, top, limit, spare, total}`，`EntryBytes` 从 32 变成 64。表的布局跟着改。表是 DUPOK linkonce，所有对象必须由同一个版本的 goc 编译；这一点本来就要求（§10）。

### 6.3 上限与 RSS

- 总量上限默认 1 GiB，和 Go 的 `maxstacksize` 一致，超过就 FATAL `goc FATAL shadow stack: exceeds limit`。可以由 `--shadow-stack-max` 调整，写进生成的常量里。
- 段回到备用状态，或者表项被归还时，超过 1 MiB 的部分 `madvise(MADV_DONTNEED)`（darwin 用 `MADV_FREE`），原始系统调用。这样一次深递归不会让 RSS 永久留在峰值。

### 6.4 panic / Goexit

完全复用 `frameDead`：

- depth 不小于自己的帧头，一定是死帧；
- depth 更浅、但 `hi - depth` 处的字不等于 mark 的帧头，也是死帧。

分段之后，弹出死帧要跨段：弹到某段为空时，把它降为备用段（已有备用段时解除映射）。`test/e2e/poolpanic` 和 `poolgo` 加上危险局部再跑一遍。

### 6.5 malloc 模式

`--no-fast-stack-alloca` 下帧是 malloc 块，本来就没有大小上限，不需要分段。性能差，只作为对照。

## 7. 与 uptr 共存（阶段 1）

开关打开时，原机制大部分情况下自动退场，不需要改：

- `goc_uptr_from_ptr(p)` 按地址是否落在 `[stack.lo, stack.hi)` 决定是否编码。影子地址不在这个范围里，原样存储，MSB=0。
- `goc_uptr_decode` 遇到 MSB=0 就原样返回。
- `goc_uptr_require_cptr` 只拒绝当前栈上的地址，影子地址可以通过。
- `__go_extern` 桩只解码 MSB=1 的参数。影子地址是绝对地址，原样交给 Go。
- 被钉住的 alloca（§4.4）照旧走 uptr。

需要验证的点：

- `foldReencodedDecodes` 和 `guardDynamicUptrReturns` 在帧指针换成 cptr 之后不误报；
- 颜色分析里 `sptr` 种子来自 alloca，换成 `goc_dynalloc` 之后种子消失。Sema 阶段的 sptr 报错（如果有基于取地址的静态规则）在阶段 1 照旧。

## 8. 隐藏参数（阶段 1C，按数据决定）

1A 里每个带影子帧的函数在入口做一次查表：

- 读 g（已被 `hoistTlsG` 提到入口）；
- 计算哈希槽；
- 读一次、比较一次；
- 命中后压帧头。

正常情况大约十几条指令，不涉及系统调用。如果 QuickJS 的数据显示这部分可观，再做隐藏参数：

- C 函数多一个首参数：表项指针（null 表示还没查）。只给“调用树里有影子帧”的函数加。模块内 internal、地址未被取的函数用 DeadArgElim 的思路删掉不需要的参数；外部可见或地址被取的函数一律带上，因为它们可能被别的翻译单元或函数指针调用。
- Go → C thunk（`internal/lower/goabi*.go`）传 null，第一次分配时查表。
- C → Go 桩（`go_extern*.go`、gofunc 桩）跳过这个参数。Go 再调回 C 时，thunk 又传 null，嵌套正确，因为表项按 g 查，是唯一的事实来源。
- `cfunc` 适配器：C 函数指针的签名由用户声明，不含隐藏参数。经函数指针调用的 goc 函数是“地址被取”的，带参数。所以 goc 内部经函数指针调用时同样传参，而 C 侧（外部库）调用 goc 函数指针的情况需要一个不带参数的入口。结论：地址被取的函数生成两个入口，即带参数的本体和不带参数的包装（包装传 null），函数指针一律取包装。这一项是 1C 最大的工作量。
- 这会打破“goc 对象之间的 C ABI 和标准 SysV/AAPCS 相同”，对象需要用同一版本重编。用户已确认可以接受。

## 9. 新的编译期错误（阶段 2）

| 错误 | 检查位置 | 说明 |
|---|---|---|
| `address of a local containing gptr escapes` | `promoteShadowAllocas` | 含 gptr 的局部地址按 §4.1 是危险的。影子栈不被 GC 扫描，所以拒绝 |
| `explicit sptr API is obsolete under the shadow stack` | Sema / CECheck | `goc_uptr_from_sptr*` / `as_sptr*`：不再需要，改用普通指针 |
| Go 栈指针经 `//go:noescape` 传进 C 后被保存 | `internal/lower` | Go 侧传 `&local` 给 C，C 把它存进全局。C 侧本来看不见这种 Go 栈地址的移动。先查现有 gptr 规则是否已经覆盖；没有覆盖就加诊断 |

## 10. 缺点与风险（已向用户说明）

- **阶段 1 变慢**：危险局部多了一次查表和压帧头，O3 也不能再把它们拆成寄存器。好在逃逸的局部本来就不能放进寄存器。
- **RSS**：每个用过影子帧的 g 保留至少一段地址空间。备用段和 madvise 能缓解，但不能完全消除。
- **panic 回收**更复杂：跨段弹出。
- **失去标签检查的安全网**：跨 goroutine 用栈地址从 FATAL 变成合法；帧返回后的悬垂使用不再被发现。和 C 一样。
- **新限制**：§9。
- **ABI**（仅 1C）：goc 对象之间不能和旧版本混链。表布局变化（§6.2）同样要求全部用新版本重编。
- **DWARF**：影子局部的位置描述要更新（§5 第 5 步）。
- **工作量与测试矩阵翻倍**：阶段 1 期间每个 e2e 用例要在开关开、关两种情况下各跑一遍。

收益：

- 跨 goroutine 合法；
- 大数组不再随搬栈复制；
- 类似 SafeStack 的安全性：危险局部和返回地址分离；
- 阶段 2 之后 stackmap 和 color-escape 都更简单。

## 11. 测试计划

| 层 | 用例 |
|---|---|
| lit | `test/lit/ShadowStack/`：01 分类（安全的下标数组、`-O0` 下的指针变量、helper 不捕获、递归不动点、间接调用、`ptrtoint`、变参、返回、存进全局）；02 帧布局与对齐（`_Alignas(64)`）；03 与 VLA 共用 scope；04 钉住（gptr 字段、显式 sptr API）；05 dbg.declare 改写。用 `opt -passes=goc-color-escape -goc-shadow-stack` 加 FileCheck |
| e2e 新增 | `shadowstack`：跨 goroutine 访问（把 `crossg` 的场景改成必须成功）、深递归加大局部（超过 16 MiB，验证分段）、搬栈后影子地址不变、panic 穿过影子帧之后回收（复用 poolpanic 的计数方式）、上限 FATAL |
| e2e 矩阵 | `run.sh` 支持 `GOC_SHADOW=1`，CI 加一列：amd64、arm64、darwin/arm64 各跑全部用例 |
| QuickJS | `ports/quickjs` 在开关开/关下跑测试集。`docs/benchmark` 记录 V8 bench 套件的对比；跨 goroutine 用一个 `JSRuntime` 的端到端用例 |
| 回归 | `go_extern*`、`gofunc`、`callback`（cfunc）、`stackptr`、`sptrstore`、`retptr`、`vla`、`dynpool`、`poolgo`、`poolpanic` 在开关打开时必须全部通过 |

## 12. 逐文件任务清单

### 阶段 1A

- [ ] `cmd/goc/flags.go`、`internal/pipeline/pipeline.go`：`--shadow-stack` / `--no-shadow-stack`，`Options.ShadowStack`，把 `-goc-shadow-stack` 传给 `goc-color-escape`。`goc go` 的默认值暂时不变。
- [ ] `llvm/lib/Transforms/ColorEscape/CEShadow.cpp`（新）：§4 的分类（局部槽数据流、过程间捕获不动点、白名单、钉住）和 §5 的降级。
- [ ] `CECheck.cpp`：`lowerDynamicAllocas` 拆出“取或建 scope 槽 / 插 release”的共用部分。
- [ ] `GocColorEscape.cpp`：调用顺序，summary 里加 `shadow allocas=N in M functions`。
- [ ] `llvm/include/Goc/Internal/ColorEscape.h`（或对应头文件）：声明。
- [ ] lit：`test/lit/ShadowStack/01–05`。
- [ ] e2e：`test/e2e/shadowstack`，`run.sh` 的 `GOC_SHADOW` 矩阵和 `case_shadowstack`。
- [ ] CI：`.github/workflows` 加一列，开关打开时跑 e2e。

### 阶段 1B

- [ ] `SMDynTable.{h,cpp}`：表项 64 字节，加 limit / spare / total 字段。
- [ ] `SMDynAlloc.cpp`：分段、备用段、上限、跨段弹出、madvise。
- [ ] `SMUptrInline.cpp`：`-goc-shadow-stack-max` 常量。
- [ ] e2e：深递归超过 16 MiB、上限 FATAL、RSS 检查（linux 读 `/proc/self/statm`）。
- [ ] `docs/design/runtime.md` §5 更新。

### 阶段 1C（视数据）

- [ ] 测量：QuickJS V8 bench 在开关开/关下的对比，给出查表开销的 perf 采样。
- [ ] 如果要做：`CEShadow.cpp` 加隐藏参数和参数删除；`internal/lower/goabi*.go` 的 thunk 传 null；`go_extern*.go` 跳过参数；地址被取的函数生成双入口。

### 阶段 2

- [ ] 默认打开，删除开关。
- [ ] `goc-color-escape`：删除 `encodeEscapingSptrStores` / `decodeAutoUptrLoads` / `foldReencodedDecodes` / `guardDynamicUptrReturns` 中只为局部地址服务的部分，删除 uptr 标签相关代码。
- [ ] 加上 §9 的错误。
- [ ] `include/goc_uptr.h`：显式 sptr API 标为废弃。
- [ ] 文档：`language.md` §3 / §8.3、`runtime.md` §4–§5、`roadmap.md`（删除第 1 项）、`ARCHITECTURE.md`。
- [ ] `test/e2e/crossg` 改成跨 goroutine 必须成功；`test/lit/ColorEscape/09–11` 改写或删除。
- [ ] `docs/benchmark`：阶段 2 前后的 QuickJS 数据。
