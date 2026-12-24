# 影子栈：工作计划

状态：阶段 1A–1C、阶段 2 全部完成，已合并进主线。影子栈是 goc 唯一的路径：`--shadow-stack` / `--no-shadow-stack` 开关和隐式 uptr 编码/解码已删除，§9 的错误已加，显式 sptr API 已标废弃，前后跑分在 [benchmark](../benchmark/README.md)「影子栈前后」。完成的部分已搬进 [runtime.md](runtime.md) / [language.md](../language.md)，进度见第 12 节的勾选。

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
| 1B | 影子栈分段增长、总量上限、备用段缓存、RSS 回收；带 scope 的函数可以内联 | 不需要（池本身，`--shadow-stack-max` 调上限） | 不变（表项 32 → 64 字节） |
| 1C | 性能：按 QuickJS 的数据决定。结果是影子帧下沉到使用点；隐藏参数（第 8 节）不做 | 同上 | 不变 |
| 2 | 默认打开；删除 uptr 隐式编码/解码；修订语言合同；跨 goroutine 用例转为必须通过；性能对比 | 删除开关 | — |

## 3. 语义（阶段 2 之后的合同）

- C 局部的地址可以存进堆和全局，可以交给别的 goroutine，可以作为指针参数传给 Go。在拥有它的 C 帧返回之前一直有效。这和 C 的规则相同。
- 帧返回之后再用是 C 里的悬垂指针，属于未定义行为。影子栈内存不会解除映射，所以不会 SIGSEGV，读到的是旧值或新帧的数据。
- panic / `Goexit` 穿过 C 帧时，这些帧的影子区域被丢弃，之后由同一个 g 的下一次分配回收（§6.4）。
- 仍然禁止：
  - 含 `gptr` 的局部（结构体字段或数组元素是 gptr），地址逃出本帧。GC 不扫描影子栈，§9 把它定为编译错误。
  - 指向 Go 内存的指针照旧走 gptr 规则。
  - Go 调用方栈上的地址（Go 传给 C 的 `&local`，C 侧是 `sptr(T)` 形参）只能在这次调用里用，存进堆或全局是编译错误（§9）。影子栈只搬 C 局部，Go 栈上的对象它管不到。

阶段 1 不改语言合同：`sptr` / `uptr` 的规则照旧，开关打开时危险局部变成 `cptr`，于是原本要编码的存储不再需要编码（§7）。

## 4. 分类：危险与安全

以函数为单位，对每个静态 `alloca` 判断它的地址会不会逃出本帧。实现在 `CEShadowClassify.cpp`。它跑在 `goc-color-escape` 的**最后**，输入仍是 clang `-O0` 形状的 IR。放在最后有两个原因：

- 颜色分析已经完成，能知道哪些槽装着 gptr（§4.4）；
- 已插入的隐式 uptr 编码会自动退化成运行时的空操作（§7）。

### 4.1 危险的用法

alloca 的地址，或由它派生出的指针（GEP、bitcast、phi、select、`addrspacecast`），出现在下面任一位置时，这个 alloca 是危险的：

1. **被存进内存**，而且存的目标不是“安全的局部槽”（见 4.2）。这包括存进堆、全局、其他危险局部、`sret` / 参数指向的内存。
2. 被**返回**。
3. 进了内联汇编。`ptrtoint` 得到的整数**继续按指针跟踪**：它经过算术、比较，或存进局部槽都不算逃逸；存进非局部内存、传给可能捕获的被调方、返回才算。C 里常有拿地址做比较或哈希的写法，`test/e2e/go_extern_gc` 就是一例。
4. 作为参数传给 **`__go_extern` / gofunc 桩**，也就是交给 Go。实际上要按 clang 写在注解里的 C 签名描述符（`internal/lower/go_extern_plan.go` 用的同一份），把 IR 实参对回 C 形参：
   - C 标量形参，或按值结构体被拆开后的片段：值交给了 Go，是危险的；
   - 按值结构体经指针传的副本（x86-64 `byval`，AAPCS64 大于 16 字节的间接传递）：只有内容交给了 Go，记为 Contents；
   - sret 结果缓冲：Go 只往里写，不算逃逸。但结果里有指针时，缓冲要钉在 Go 栈上，因为里面装的可能是 Go 指针，GC 必须能看到。
   对不上的签名一律按危险处理。
5. 作为参数传给一个**可能把它写进内存的被调方**：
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
- 分析对每个局部分三层记录：地址本身逃逸（危险）、存在它里面的指针逃逸（Contents）、从它里面读出的指针所指的内容逃逸（DerefContents）。更深的逃逸记到第三层上，宁可多搬：A 变成危险以后，存进 A 的局部也跟着危险，一层层传下去。以前从 load 往上汇报时丢了第三层，`x`、`p = &x`、`c.pp = &p`、被调方从 spill 槽读回 `&c` 再沿 `c->pp` 把 `x` 的地址存走，这样的 `x` 留在了 Go 栈上，存走的那份搬栈后指着旧栈。libc++ 的 `std::format` 就这样传参数（`char buf[]; std::format("{}", (char *)buf)`）。lit：`test/lit/ShadowStack/09_deep_contents.c`。

### 4.3 模块内的过程间捕获分析

对模块内每个定义的每个指针形参，计算“是否可能捕获”。用的是同一套 4.1 / 4.2 规则：形参的 spill 槽按局部槽跟踪；传给另一个形参时，看那个形参的结论。

- 递归和互递归在调用图上做乐观不动点：初值“不捕获”，发现捕获就传播。
- 外部可见的定义也能用这个结论。它们的调用方可能在别的翻译单元，但结论只描述这个函数体，函数体不变，结论就成立。前提是运行时真的是这个函数体：弱定义（`weak`、显式实例化）可能被别的文件里的替换，不能用；`linkonce_odr` 各处的定义相同，可以用。弱函数自己也有多份，留哪一份由链接器定，所以在弱函数里只相信到处都有的函数体（`bodyDecides`，[cxx.md](cxx.md) §3.3）。
- 跨翻译单元调用的是声明，按白名单处理。

外部声明的判断标准是「指针只待在寄存器和溢出槽里」，不是「返回后不留」。被调方在调用期间把指针写进内存（例如 `vsnprintf` 把 `buf` 存进一个结构体），而那个结构体在影子栈或堆上时，搬栈不会修正它，后面的写入就落到旧栈上。所以：

- 编译器内建放行：`llvm.memcpy` / `memmove` / `memset` / `lifetime.*` / `dbg.*`。
- libc 只放行一份名单（`keepsPointerInRegisters`）：`mem*`、`str*` 里只遍历内存的函数，以及 `frexp`、`modf`、`remquo`、`sincos` 这类只写一个标量出参的函数。`strchr` 等的返回值派生自实参，按“返回派生”处理：结果继续跟踪，不当作捕获。
- 其余一律按捕获处理，包括 `printf` / `scanf` / `strtol` 系列、`read` / `write`。`nocapture` 属性不算数：LLVM 会按函数名给 libc 声明自动加上它，它只保证返回后不留。`__attribute__((noescape))` 生成的也是 `nocapture`，同样不算。

**结果缓冲（sret）。** clang 把 `T f() { T r; g(&r); return r; }` 的 `r` 直接建在调用方给的结果缓冲里，而缓冲通常在调用方的 Go 栈上，调用方看不出 `f` 会把它的地址交出去。所以由被调方处理：sret 形参也按局部分类（存进去的指针一律算逃逸），地址逃逸时函数改用一个影子栈上的局部，每个返回点之前拷回结果缓冲。它不算捕获调用方的缓冲。装着 Go 指针时和别的局部一样报错。C++ 链接的函数例外：对象看得见自己的地址，换地方构造再拷贝是错的，所以它的结果缓冲按普通指针形参处理，逃逸时由调用方把变量放到影子栈（`copiedResult`，[cxx.md](cxx.md) §7）。

**结构体里的地址。** 地址可以装在结构体值里走：`struct { T *p; long n; }` 按值传参和返回时是一个 `[2 x i64]` 或 `{ptr, i64}`，两个局部之间赋值是 `memcpy`，大结构体传的是副本的地址（`byval`）。分类跟着地址穿过这些形式（`holdsAddress`、`copied`）：从局部 A `memcpy` 到局部 B，等于把 A 里的地址都存进 B；拷到局部以外的内存就是逃逸。lit：`test/lit/ShadowStack/08_struct_values.c`。

**va_list 的副本。** AAPCS64 按值传 `va_list` 时传的是调用方一份副本的地址，这份副本没有经过任何 `va_*` 内建。按类型（`__va_list` / `__va_list_tag`）认出来，和 `va_list` 一样钉在 Go 栈上。

### 4.4 必须留在 Go 栈上的 alloca（“钉住”）

| 情况 | 阶段 1 | 阶段 2 |
|---|---|---|
| 类型含 gptr 槽（stackmap 要扫描的） | 留在 Go 栈，危险用法照旧走 uptr | 危险用法报编译错误（§9） |
| 地址流到显式 sptr API（`goc_uptr_from_sptr*`、`goc_uptr_as_sptr*` 的比较）| 留在 Go 栈 | API 废弃，改成编译错误或直接接受 cptr |
| 存进了显式 API 解出的 Go 栈地址（`goc_uptr_as_sptr*` 的结果） | 留在 Go 栈 | 同上 |
| 作为 `__go_extern` 的 sret 缓冲，且结果含指针 | 留在 Go 栈 | 同左 |
| 动态 alloca 的 scope 槽（`!goc.dynscope`） | 留在 Go 栈（它的 depth 就是相对 `stack.hi` 的偏移） | 同左 |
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

分两步，都在 `CEShadow.cpp` 里，总是运行（阶段 1A 时由 `-goc-shadow-stack` 控制，阶段 2 删除）：

1. **标记**：`goc-color-escape` 的颜色分析之后调用 `promoteShadowAllocas(M, S)`。分类照旧（§4），每个要搬的局部先换成一次 `goc.shadow.local()` 调用，代表它将来在帧里的槽。颜色分析把这个调用的结果当作池内存（cptr），在换过的 IR 上重新做一遍，之后的检查（§9）和真正搬过一样。按值传的参数（byval）在这里复制进它的槽，这条 memcpy 带 `!goc.shadow.copy`。`goc-color-escape` 最后由 `restoreShadowLocals` 把这些调用原地换回 alloca，标上 `!goc.shadow`。
2. **成帧**：`goc-shadow-frames` 把还在的标记 alloca 合成影子帧（下面的步骤）。`-O0` 下它紧跟在 `goc-color-escape` 后面。`-O1` 到 `-O3` 它在 On **之后**、goc-stackmap 之前运行，接着补上池的函数体（`goc-uptr-inline`、`always-inline`），再做一次清理。

推迟到 On 之后的原因：分类看的是 `-O0` 形状的 IR，局部的地址交给一个还没内联的被调函数，就只能算逃逸。C++ 里这种情况到处都是：llvm-libc 的多字算术把进位 `&carry_out` 交给函数指针参数，模板实例化之后才知道它就是 `add_with_carry`，内联之后只剩直接的读写。原来在 On 之前就把这样的局部搬进影子帧，内联之后它仍然留在池里，每次进位都走内存，每次调用都压一次帧头。现在标记 alloca 照常经过 On：地址不再逃逸的局部被 SROA 提升成寄存器，标记跟着消失；内联进来的被调函数的标记局部被内联器挪到调用方的入口块，和调用方的局部合成一帧，一次调用只压一次帧。V8 的 `json-parser.cc` 里，压帧点从 323 个减到 72 个（`JsonParser::ParseJsonObject` 一个函数里原来内联了 53 个）。

On 的变换不会凭空造出逃逸：SROA 只拆、只提升地址不逃逸的 alloca，内联器复制 alloca 时带着元数据。所以 On 之后还在、但没有标记的 alloca，地址仍然不逃逸，留在 Go 栈上是安全的。

**入口和 scope 的选择**：影子帧调用 `goc_shadowalloc` / `goc_shadowrelease`，`goc-uptr-inline` 无论 `--fast-stack-alloca` 怎么设，都把它们换成池版本的函数体，原因是 `goc go` 的程序没有自己的 malloc。影子帧总是建一个自己的 scope 槽 `goc.shadow.head`。On 之后，一个函数里可能有好几个内联进来的 VLA scope，每个在它原来的函数结束处释放，所以不能加入其中任何一个。同一机器帧里有几个 scope 是 1B 已经支持的情况（见下面“内联”）。

对每个至少有一个标记 alloca 的函数：

1. 把危险 alloca 按对齐从大到小排进一个匿名结构体（**帧**），算出大小 S 和对齐 A。只分配一次，用来降低每个 alloca 一次分配的开销。
2. 插入 `%shadow = goc_shadowalloc(S', &scope)`：
   - A ≤ 16 时 S' = S；
   - A > 16 时 S' = S + A − 16，结果向上取整。这和 VLA 的现有处理一样。
   - **位置**：入口块的静态 alloca 先全部挪到块首（On 可能在它们之间放了别的代码），帧放在它们**之后**。这是一个调用，也就是安全点，可能搬栈；而 goc-stackmap 在每个 alloca 之后才把指针槽清零。插在前面的话，搬栈时运行时会读到没初始化的槽，报 `bad pointer in frame`。VLA 也用池（`--fast-stack-alloca`）时，VLA 的 save/restore 区间可能把在它里面压的帧截短，所以函数里有 VLA 的 scope 时帧不下沉，留在入口，压在所有 VLA 下面。
   - **下沉**（`-goc-shadow-sink`，默认开）：放在帧里所有局部的所有使用点的最近公共支配块（PHI 的使用按来边的块算）。如果支配树上它下面的几个子树各自打开，加起来的执行频率（`BlockFrequencyInfo`）比在它这里打开低，就分开放（`sinkPoints`，最多 8 处，每处都是一份分配代码）；每个使用点用支配它的那一处的地址。V8 的解析器里常见：`ParsePrimaryExpression` 的三个影子局部分别属于箭头函数和 `async` 这些少见的情况，它们的公共支配块却是入口，原来每个标识符、每个数字都压一次帧，占这个函数约四成的时间。走不到那里的调用不压帧，返回时的 `goc_shadowrelease` 看到 scope 为空就什么都不做。那个块可能在循环里（包括 computed goto 形成的不可归约环），所以生成的是“scope 为空才分配，否则帧就在 mark 那个帧头之后（`mark + 32`）”：scope 只属于这个帧，帧体紧跟在帧头后面。所以不管从哪一处、第几次走到，一次调用里只分配一次，局部的值在各轮之间保持；按值传的参数（byval）的那条带 `!goc.shadow.copy` 的 memcpy 不算使用点，每一处分配的那条路上各放一份，一次调用只复制一次。调试信息（`dbg.declare` 或 debug record）挪到槽的 GEP 之后。
3. 每个危险 alloca 换成 `gep %shadow, offset_i`。
4. 每个 `ret` 前插入 `goc_shadowrelease(&scope)`，在 VLA 的 `goc_dynrelease` 之后。
5. 调试信息：先用 RAUW，让 `dbg.declare` 指到影子槽的 GEP。精确的位置描述（`DW_OP_plus_uconst`）留到阶段 2。
6. `lifetime.start/end`：删掉。影子帧以函数为作用域，与 clang 对静态 alloca 的布局语义一致。
7. 重新着色：从影子槽派生的值，颜色从 `sptr` 改成 `cptr`。派生关系沿 GEP、cast、phi、select 传递；一个指针变量的槽，如果存进去的全是影子指针，从它读出的值也算。否则 goc-stackmap 会把它们当栈根 spill，并把存这些值的字当作栈指针；这种字一旦被复制到 C 内存，stackmap 会直接报错。

阶段 1 里，原本为“sptr 存进 cptr 槽”插入的 `goc_uptr_from_ptr` 和解码仍然在。它们在运行时遇到影子地址时原样通过（§7），所以只是多了几条指令；阶段 2 会把它们删掉。

goc-stackmap 的 `stackAddresses` 原本把“收到过栈地址的调用的返回值”当作栈地址。dynalloc 系列 helper 收的是 scope 槽、返回的是池内存，现在加了例外。不加的话，`-O0` 下影子帧本身会被当成栈地址。同理，下沉的帧在循环里是从 scope 槽读出 mark 再找回的；scope 槽的地址交给了 helper，`outFieldPointers` 原本会把从这种槽读出的值当作可能的栈地址（`test/e2e/callback` 的 `lib_slice` 因此报 `untracked destination`）。带 `!goc.dynscope` 的槽里只有池里的帧头或 malloc 块，所以也加了例外。

**内联**：被内联进来的函数会带着自己的 scope 槽进入调用方的帧。之后它第一次分配时，调用方的帧头 depth 可能不小于它自己的（两个槽在同一帧里，位置先后不定），原来的 `frameDead` 会把这个仍然活着的帧头当作死帧弹掉，调用方返回时报 `alloca pool watermark corrupt`。QuickJS 的 `test_worker.js` 撞上了这个问题，`test/e2e/shadowstack` 的 `ss_nested` 是它的回归用例（-O2 下内层函数确实被内联进来）。VLA 本来也有这个隐患，只是很少碰到。

阶段 1A 的临时处理是给带 scope 槽的函数一律加 `noinline`。1B 改成让池认出同一个机器帧：帧头的 depth 字低 32 位是 scope 槽的 depth，高 32 位是压头时的 `g.stack.hi - SP`（goc 的帧大小固定，SP 在整个函数体里不变；两者都小于 2^32，帧头不变大）。`frameDead` 只对来自别的机器帧、depth 不小于自己的帧头直接判死。同一机器帧里的帧头只看它的 scope 槽里是否还是它的 mark：外层的槽里存着自己的 mark，所以判为活。同一个函数 panic 后在同一位置再次进入时，槽在入口被清零，旧帧头照样判死。另一个函数恰好在同一 SP 位置、而旧槽位置上的字没被覆盖时，旧帧头会被暂时保留，到下一个不同 SP 的帧扫描时再回收，不会累积。最初计划的“O3 之后把内层 scope 合并成 save/restore”不再需要。

**性能**（QuickJS-ng V8 bench，本机 darwin/arm64，开/关交替各 3 轮，取中位数）：

| 版本 | 总分差距 | 说明 |
|---|---|---|
| 1A（帧在入口，`noinline`） | 约 −7% | |
| 去掉 `noinline` | 约 −4%～−6% | Crypto −12%、EarleyBoyer −11%、Splay −9% |
| 帧在入口的最近公共支配块，但不进环 | 约 −4% | 151 个帧里 94 个下沉 |
| 下沉进环（scope 为空才分配） | −2%～+2%（两次测量） | EarleyBoyer −6.5%、Crypto −4%，其余 −3%～0 |
| 阶段 2：不再插隐式 uptr 编码/解码（§7），与 `--no-shadow-stack` 比 | −1.1% | EarleyBoyer −4.8%、Crypto −4.4%、RegExp −3.1%；DeltaBlue +2.4%、Splay +2.1% |
| 删除开关后（`4dc17e9`），与 `a0130c2 --no-shadow-stack` 比，5 轮 | −0.4% | EarleyBoyer −4.0%、Crypto −4.0%、RegExp −1.7%；DeltaBlue +2.9%、Richards +1.1%（[benchmark](../benchmark/README.md)「影子栈前后」） |

`sample` 采样显示，差距几乎全在 `JS_GetPropertyInternal`（活跃样本的约 3%）和 `JS_SetPropertyInternal2`（约 2%）。它们的 `JSPropertyDescriptor desc` 只在原型链循环里、遇到异质对象时才交给间接调用，但帧原来在每次属性读写的入口都压一次。

## 6. 运行时（阶段 1B）

### 6.1 背景

阶段 1A 之前每个表项一个 16 MiB 的池，满了就 FATAL。影子帧进来之后，QuickJS 的 `wasi-stack-limit.js` 在 QuickJS 自己的栈检查生效之前就把池用完了，1A 先把池的地址空间预留统一提到 256 MiB。Go 栈本身可以长到 1 GiB，一个固定大小的池总会有不够的时候，而且每个 goroutine 都预留 256 MiB 地址空间太浪费，所以 1B 改成分段增长。分段对所有 `--fast-stack-alloca` 池生效，不只是 `--shadow-stack`：VLA 和影子帧共用一个池。

### 6.2 分段（已实现，`SMDynSeg.cpp`）

- 表项从 32 字节扩成 64 字节：`{g, base, cur, top, end, spare, total, first}`。`base` / `end` 是当前段，`cur` 是游标，`top` 是栈顶头的末尾，`spare` 是备用段，`total` 是链上各段大小之和，`first` 是首段（malloc 表里写 1，0 表示从没用过）。表是 DUPOK linkonce，所有对象必须由同一个版本的 goc 编译；这一点本来就要求（§10）。
- 游标、`top`、帧头的“上一个头”都改成绝对地址，比较只在同一段内做。
- 每段开头 32 字节段头 `{上一段, 大小, 切段时上一段的游标}`。
- 首段 16 MiB，表项第一次被占时 mmap，之后一直留在表项上。
- 压头或碰撞放不下时，冷函数 `goc.alloca.grow` 换一段：
  - 备用段够大、又不超上限时直接用；
  - 否则 mmap 一段，大小是当前段的两倍（最多 256 MiB），且不小于这次需要的量。
  - 旧段剩下的尾巴不再用。一个帧的区域可以跨段：头留在原段，后面的 VLA 进新段。
- 游标要退到当前段以下时（返回、`frameDead` 弹死帧、VLA 作用域结束），冷函数 `goc.alloca.unwind` 沿段链找到目标地址所在的段，先弹掉中间各段里的头，再弹段。弹出的段成为唯一的备用段，旧的备用段 munmap。所以在段边界上反复进出的调用链只在第一次 mmap。`goc_dynrestore` 的水位如果不在链上（它所在的段已经弹掉），说明它在游标之上，保持不动。
- 热路径（内联）只多一次“地址在不在当前段”的比较，段操作全在冷函数里。

### 6.3 上限与 RSS（已实现）

- 链上各段的总大小默认不超过 1 GiB，和 Go 的 `maxstacksize` 一致，超过就 FATAL `goc FATAL uptr: alloca pool exhausted (over -goc-shadow-stack-max, N MiB)`。`goc --shadow-stack-max SIZE`（K/M/G 后缀）调整，作为 `goc-uptr-inline -goc-shadow-stack-max` 写进各模块的冷函数里。上限小于 16 MiB 时首段也随之变小。
- 池空、归还表项时，如果长过段（当前段不是首段，或者有备用段），冷函数 `goc.alloca.trim` 弹回首段、munmap 备用段，并对首段 1 MiB 以上的部分 `madvise`（linux `MADV_DONTNEED`，darwin `MADV_FREE`），都是原始系统调用。没长过段的普通调用不做系统调用。代价是：一个循环如果每次 Go→C 调用都长过首段，每次都会 mmap 和 munmap。
- 和原计划的差别：段回到备用状态时不 madvise。备用段在 goroutine 一直待在 C 里时最多占 256 MiB 的 RSS，等池空时再归还，以免在段边界上反复进出时每次都做系统调用。

### 6.4 panic / Goexit

完全复用 `frameDead`（内联路径用分支做同样的判断，判死就转 `goc.alloca.push`）：

- depth 不小于自己的帧头，一定是死帧；
- depth 更浅、但 `hi - depth` 处的字不等于 mark 的帧头，也是死帧。

弹死帧时用 `setCursor`：帧头不在当前段就走 `goc.alloca.unwind`，弹掉上面的段和段里的头。`test/e2e/poolseg` 覆盖这些情况：

- 40 轮 × 41 MiB 的 panic；
- 活帧跨段保住自己的块，同时 Go 在它下面反复 recover 深层 panic；
- 20 个 goroutine 带着 31 MiB 的死帧 `Goexit`。

### 6.5 malloc 模式

`--no-fast-stack-alloca` 下 VLA 的块来自 malloc，本来就没有大小上限，不需要分段。但影子帧在 malloc 模式下也走池（§5），所以分段对它同样有用。
## 7. 与 uptr 的关系

阶段 2 起，`goc-color-escape` 的顺序是：

1. 颜色分析（种子、传播、gptr 槽收养）；
2. `promoteShadowAllocas`：分类（§4），钉住且逃逸的局部报错（§9），危险局部换成代表影子槽的 `goc.shadow.local()` 调用（§5）；
3. 在换过的 IR 上**重新做一遍**颜色分析。`isGocAlloc` 认 `goc.shadow.local()` 的结果为 cptr；
4. `recolorStackSlots`：收到直接指名栈的值的默认色槽改成 sptr（以前由编码函数顺带做）。隐式 uptr 编码/解码（`encodeEscapingSptrStores` / `decodeAutoUptrLoads` / `foldReencodedDecodes` / `guardDynamicUptrReturns`）已删除；
5. `checkEscapesAndMix` 的“sptr 存进堆”检查只在被存的值**直接指名**仍在 Go 栈上的局部（`mayDirectlyNameStack`，或从只收栈地址的形参经本函数 -O0 槽传来）时报错。颜色流跟不住的“可能是栈”的值（从 va_list 读出的指针、经栈形参读出的堆指针）不报：逃逸分析是 `CEShadowClassify.cpp`，凡是地址会逃逸的局部都已经搬走了。

`--no-shadow-stack` 和旧路径在阶段 2 删除。

显式 uptr API 和手写的 uptr 代码（如 QuickJS 补丁里的 `goc_uptr_decode`）遇到影子地址时：

- `goc_uptr_from_ptr(p)` 按地址是否落在 `[stack.lo, stack.hi)` 决定是否编码。影子地址不在这个范围里，原样存储，MSB=0。
- `goc_uptr_decode` 遇到 MSB=0 就原样返回。
- `goc_uptr_require_cptr` 只拒绝当前栈上的地址，影子地址可以通过。
- `__go_extern` 桩只解码 MSB=1 的参数。影子地址是绝对地址，原样交给 Go。
- 显式 sptr API 照旧可用（§4.4 钉住），留到 §9 第二条。

## 8. 隐藏参数（阶段 1C，按数据决定）

**结论：不做。** 帧下沉之后，开关打开时 V8 bench 与关闭时的差距约 2%（§5 末尾的表），查表本身不显著。下面是原来的设计，留作记录。

1A 里每个带影子帧的函数在入口做一次查表：

- 读 g；
- 计算哈希槽；
- 读一次、比较一次；
- 命中后压帧头。

正常情况大约十几条指令，不涉及系统调用。如果 QuickJS 的数据显示这部分可观，再做隐藏参数：

- C 函数多一个首参数：表项指针（null 表示还没查）。只给“调用树里有影子帧”的函数加。模块内 internal、地址未被取的函数用 DeadArgElim 的思路删掉不需要的参数；外部可见或地址被取的函数一律带上，因为它们可能被别的翻译单元或函数指针调用。
- Go → C thunk（`internal/lower/goabi*.go`）传 null，第一次分配时查表。
- C → Go 桩（`go_extern*.go`、gofunc 桩）跳过这个参数。Go 再调回 C 时，thunk 又传 null，嵌套正确，因为表项按 g 查，是唯一的事实来源。
- `cfunc` 适配器：C 函数指针的签名由用户声明，不含隐藏参数。经函数指针调用的 goc 函数是“地址被取”的，带参数。所以 goc 内部经函数指针调用时同样传参，而 C 侧（外部库）调用 goc 函数指针的情况需要一个不带参数的入口。结论：地址被取的函数生成两个入口，即带参数的本体和不带参数的包装（包装传 null），函数指针一律取包装。这一项是 1C 最大的工作量。
- 这会打破“goc 对象之间的 C ABI 和标准 SysV/AAPCS 相同”，对象需要用同一版本重编。用户已确认可以接受。

**后续（2026-12-23）：把内联路径做短，仍然不加隐藏参数。** RegExp 重测发现，短小的 C 函数上一个影子帧的开销很显眼。改动（[runtime.md](runtime.md) §5）：

- 内联的压头 / 弹头只留常见情形，其余交给冷函数 `goc.alloca.push` / `goc.alloca.pop`。以前弹死帧的循环、换段、占表项各自内联，让好几个值跨冷调用存活，基准里的函数因此要存 7 个 callee-saved 寄存器，现在存 1 个。
- 判断栈顶的头是否活着，由无分支的一串改成逐个比较：先比 32 位的 slot depth，再看 scope 槽里是不是头的地址。头里不再另存 mark，弹头时也不再复查它。
- 归还空池时属主字写 `g|1`，同一个 g 再来时一次 CAS 取回，不走探测。
- 哈希改成 32 位乘法（arm64 少两条 `movk`）。
- `goc-stackmap` 不再把 g 提到入口（`localizeTlsG`），影子帧两头各读一次 g。

| 一个影子帧多出的开销（arm64，M4 Pro，`bench/shadowframe/run.sh`） | 之前 | 之后 |
|---|---:|---:|
| 外层已有影子帧（C 程序里的多数调用） | 91 条指令，11.2 周期 | 67 条，8.0 周期 |
| 最外层（池每次清空） | 145 条，24.6 周期 | 75 条，15–17 周期 |

剩下的周期主要是串行的 store → load 转发（游标、scope 槽），不是指令数。QuickJS 的数据在 [roadmap.md](../roadmap.md)「性能」。

## 9. 新的编译期错误（阶段 2）

| 错误 | 检查位置 | 说明 |
|---|---|---|
| `address of local 'x' (file:line) escapes, but it holds Go pointers` | `promoteShadowAllocas`（`rejectPinnedEscapes`） | 含 gptr 的局部地址按 §4.1 是危险的。影子栈不被 GC 扫描，所以拒绝。接收 Go 指针结果的 sret 缓冲同理（`... receives pointers from a Go call`）。va_list 不报错（见 §12） |
| `explicit sptr API is obsolete under the shadow stack` | Sema / CECheck | `goc_uptr_from_sptr*` / `as_sptr*`：不再需要，改用普通指针 |
| `sptr escape: a goroutine stack address cannot be kept in heap or global memory` | `checkEscapesAndMix` | Go 调用方栈上的地址（`sptr(T)` 形参收到的 `&arr[0]`），或经显式 API 解出的栈地址，存进堆或全局。影子栈只搬 C 局部，这类地址搬栈时没人修正，所以拒绝：复制对象，或让 Go 传堆内存。金测 `test/e2e/sptrstore`（`--no-shadow-stack` 下仍是 uptr 用例） |

## 10. 缺点与风险（已向用户说明）

- **阶段 1 变慢**：危险局部多了一次查表和压帧头。成帧推迟到 On 之后（§5）以前，内联之后不再逃逸的局部也进不了寄存器。
- **RSS**：每个用过影子帧的 g 保留至少一段地址空间。备用段和 madvise 能缓解，但不能完全消除。
- **panic 回收**更复杂：跨段弹出。
- **失去标签检查的安全网**：跨 goroutine 用栈地址从 FATAL 变成合法；帧返回后的悬垂使用不再被发现。和 C 一样。
- **新限制**：§9。
- **ABI**：C 调用约定不变（隐藏参数没做）。表布局变化（§6.2）要求所有 goc 对象用同一版本重编，不能和旧版本混链。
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
| lit | `test/lit/ShadowStack/`：01 分类（安全的下标数组、`-O0` 下的指针变量、helper 不捕获、递归不动点、间接调用、`ptrtoint`、变参、返回、存进全局）；02 帧布局与对齐（`_Alignas(64)`）；03 与 VLA 共用 scope；04 钉住（gptr 字段、显式 sptr API）；06 帧布局和 `#dbg_declare`；05 不插 uptr（`ColorEscape/03`、`14`、`return-sptr.ll` 覆盖新的错误）。用 `goc-color-escape` 加 FileCheck |
| e2e 新增 | `shadowstack`：跨 goroutine 访问（把 `crossg` 的场景改成必须成功）、深递归加大局部（超过池大小，验证分段）、搬栈后影子地址不变、panic 穿过影子帧之后回收（复用 poolpanic 的计数方式）、上限 FATAL |
| e2e 矩阵 | 阶段 1 时 `run.sh` 支持 `GOC_SHADOW=1`，CI 加一列；阶段 2 删除开关后只剩默认一列 |
| QuickJS | `ports/quickjs` 在开关开/关下跑测试集。`docs/benchmark` 记录 V8 bench 套件的对比；跨 goroutine 用一个 `JSRuntime` 的端到端用例 |
| 回归 | `go_extern*`、`gofunc`、`callback`（cfunc）、`stackptr`、`sptrstore`、`retptr`、`vla`、`dynpool`、`poolgo`、`poolpanic` 在开关打开时必须全部通过 |

## 12. 逐文件任务清单

### 阶段 1A

- [x] `cmd/goc/flags.go`、`internal/pipeline/pipeline.go`：`--shadow-stack` / `--no-shadow-stack`，`Options.ShadowStack`，把 `-goc-shadow-stack` 传给 `goc-color-escape`。`goc go` 的默认值暂时不变。
- [x] `llvm/lib/Transforms/ColorEscape/CEShadowClassify.cpp`（新）：§4 的分类（局部槽数据流、过程间捕获不动点、白名单、`__go_extern` 描述符、钉住）；`CEShadow.cpp`（新）：§5 的降级和重新着色；`-goc-shadow-debug` 打印每个局部的分类。
- [x] `CECheck.cpp`：`lowerDynamicAllocas` 给 scope 槽打 `!goc.dynscope`，供影子帧找到并共用。`SMUptrInline.cpp`：`goc_shadowalloc` / `goc_shadowrelease` 一律用池版本。`SafepointAnalysis.cpp`：dynalloc helper 的返回值不算栈地址。
- [x] `GocColorEscape.cpp`：调用顺序，summary 里加 `shadow allocas=N in M functions`。
- [x] `llvm/include/Goc/Internal/ColorEscape.h`（或对应头文件）：声明。
- [x] lit：`test/lit/ShadowStack/01_classify.c`（分类、对齐、默认关闭）。
- [x] lit：`test/lit/ShadowStack/02_pinned_scope.c`（与 VLA 共用 scope、显式 sptr API；钉住的 gptr 字段在阶段 2 移到 `04_err_pinned.c`）。
- [x] lit：`test/lit/ShadowStack/06_layout_dbg.c`（按对齐降序排布、超过 16 字节的对齐、byval 形参拷贝；`#dbg_declare` 跟着槽走，且不早于槽的定义。写用例时发现帧在入口分配时第一个局部的声明早于槽，已修）。
- [x] e2e：`test/e2e/shadowstack`（跨 goroutine 读写、搬栈前后地址不变、panic 穿过 1 MiB 影子帧 1200 轮、经 Go 的 40 层递归、比首段大的 24 MiB 影子帧），`run.sh` 的 `GOC_SHADOW=1` 矩阵（`crossg` 在矩阵里改为要求跨 goroutine 读到正确值）。
- [x] CI：`ci.yml` 的 `shadow` 任务，`GOC_SHADOW=1` 跑全部 e2e（amd64 和 qemu arm64）。

### 阶段 1B

- [x] 带 scope 的函数可以内联（§5）：帧头的 depth 字带上机器帧的 `hi - SP`，`frameDead` 认出同一帧；删除阶段 1A 的 `noinline`。
- [x] `SMDynTable.{h,cpp}`：表项 64 字节（`{g, base, cur, top, end, spare, total, first}`），首段在 claim 时映射。
- [x] `SMDynSeg.cpp`（新）：`goc.alloca.grow` / `goc.alloca.unwind` / `goc.alloca.trim`，备用段，上限，madvise；`SMDynAlloc.cpp` 改成绝对地址、跨段弹出。
- [x] `-goc-shadow-stack-max`（`SMDynSeg.cpp`），`goc --shadow-stack-max SIZE`。
- [x] e2e：`test/e2e/poolseg`（400 MiB 深递归、段边界上 2000 次进出、一帧三个 12 MiB 的 VLA、400 轮 4 MiB 的 VLA 作用域、跨段 panic / Goexit、1 GiB 和 64 MiB 上限 FATAL、linux 上的 RSS 回落）；`vla` 的耗尽用例改为 1536 MiB；lit `ColorEscape/dynamic-alloca.ll` 检查新表布局和冷函数。
- [x] `docs/design/runtime.md` §5 更新。

### 阶段 1C（视数据）

- [x] 正确性：QuickJS-ng 在 `--shadow-stack` 下通过 smoke（`QJS_GOC_FLAGS=--shadow-stack QJS_OUT=build/qjs-shadow ports/quickjs/build.sh`）和 tests.conf 套件（`QJS_CLI=build/qjs-shadow/qjscli ports/quickjs/tests/cli_tests.py`）。`quickjs.c` 有 206 个局部、分布在 151 个函数里进了影子栈。
- [x] 测量：QuickJS V8 bench 在开关开/关下的对比和 `sample` 采样（§5 末尾）。差距来自热函数在入口压帧，不是查表。
- [x] 影子帧下沉到使用点的最近公共支配块，在环里时 scope 为空才分配（`-goc-shadow-sink`；lit `ShadowStack/03_sink.c`，e2e `shadowstack` 的 `ss_loop_frame`）。
- [x] 隐藏参数：按数据不做（§8）。

### 阶段 2

- [x] 默认打开：`goc` 的 `--shadow-stack` 默认开，`--no-shadow-stack` 留着旧的 uptr 路径；`run.sh` 的矩阵改为 `GOC_SHADOW=0`（加 `--no-shadow-stack`），CI 的 `shadow` 任务跑它；`crossg` 默认要求跨 goroutine 读到正确值。
- [x] 删除开关（随 uptr 路径一起删）：`--shadow-stack` / `--no-shadow-stack`、`Options.ShadowStack`、`-goc-shadow-stack`、`run.sh` 的 `GOC_SHADOW`、CI 的 `shadow` 任务。
- [x] `goc-color-escape`：影子栈下先搬局部、再重做颜色分析，不跑隐式 uptr 编码/解码（§7）；“sptr 存进堆”只对直接指名栈局部的值报错。lit `ShadowStack/05_no_uptr.c`。
- [x] `goc-stackmap`：不超过 256 字节的定长 `llvm.memcpy` / `llvm.memset` 改成 `.inline` 形式，不再依赖 llc 是否就地展开（AArch64 FastISel 在 -O0 会对 40 字节调用 `memcpy`，goc 对象里没有 libc）；`.inline` 不算安全点。
- [x] 删除旧路径的代码：上面四个函数（`CERewrite.cpp` 只留 `recolorStackSlots` 和几个判定）、`ColorEscapeState` 的 AutoUptr 状态。uptr 标签留给显式 API。
- [x] §9 第一条：钉住且地址逃逸的局部报错（含 gptr；接收 Go 指针结果的 sret 缓冲）。va_list 例外：它的“逃逸”是传给同一 goroutine 上的 v 函数，指针走参数，照旧留在 Go 栈。lit `ShadowStack/04_err_pinned.c`。
- [x] §9 第三条：Go 栈地址存进堆/全局报错（`sptrstore` 改为要求这个错误）。
- [x] §9 第二条：`goc_uptr.h` 里 `goc_uptr_from_sptr*` / `goc_uptr_as_sptr*` 标 `deprecated`（`GOC_UPTR_NO_DEPRECATE` 关掉警告）。
- [x] 返回局部的地址（经指针变量）报错：`address of local 'x' is returned`。以前由颜色检查拒绝；局部搬上影子栈后颜色变成 cptr，改由分类（`ReturnedLocals`）报。只在返回值每条路径上都是局部地址时报错（跟 GEP、phi、select 和指针变量，变量要求存进去的全是局部地址）；分类本身算的是“可能”，把结构体当一个值看，拿它报错会拒绝合法程序：libc++ 的 `std::format` 从 `{输入末尾, 输出迭代器}` 里返回后一半，而输入是局部数组。只是可能返回的，局部照样搬上影子栈。lit `04_err_pinned.c`。
- [x] 文档：`language.md` 改为 v0.3.0（§3.1–3.6、§8.3、§8.5、§11、§12），`runtime.md` §4–§5、`roadmap.md` 第 1 项、`ARCHITECTURE.md`、`quickstart.md`、`contributing.md` §7。
- [x] `test/e2e/crossg` 默认要求跨 goroutine 读到正确值。
- [x] lit：删除只测旧路径的 `ColorEscape/09`、`10`、`12`、`implicit-uptr-store.ll`；`03` 改成 `03_err_explicit_sptr_store.c`（无标注的局部地址可以存进 cptr 字段，显式 sptr 报错）；`14`、`17`、`return-sptr.ll`、`color_report.c`、`ShadowStack/01`、`05` 按新行为更新。
- [x] `docs/benchmark`：阶段 2 前后的 QuickJS 数据（「影子栈前后」一节）。
