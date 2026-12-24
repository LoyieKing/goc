# goc 语言（v0.3.0）

> 指针存储规则是 v0.3.0（影子栈），`alloca` 合同是 v0.2.3。v0.2.2 / v0.2.4 的隐式 uptr 规则和 `--no-shadow-stack` 开关已删除。头文件是 `include/goc.h`、`include/goc_uptr.h`，术语速查在第 12 节。

**定位：** goc = 面向 Go 运行时的 C 方言：在 goroutine 用户栈上跑，遵守 Go 的 stackmap / morestack /（对 `gptr` 的）写屏障，同时保留接近 C 的代码形态。  
**非目标：** 完整 ISO C；任意 libc 语义；通用「加速所有 cgo」。

本文只描述**语法与类型合同**。  
相对 v0.1：**删除 `dsptr` 语言表面**；引入显式 `sptr` / `uptr` / `auto_ptr`；`JSValue` 改为显式 struct（不再 NaN-box 整盒 scalar）。v0.2.2 窄化修订：`sptr` 赋给已染色为 `cptr` 的非栈 `T *` 存储时，编译器隐式用 `uptr` 表示该存储，不再报 sptr-escape 错误；源代码仍可保留 `T *`。v0.2.3：`alloca(n)` 降为函数作用域的 `cptr` 分配（§7.2），不再列为禁止，也不恢复成 `sptr` 变长栈帧。v0.2.4：`sptr` 与 `uptr`（MSB=1）严格绑定所属 goroutine（§3.2、§8.3）。持有它们的 context 只能在那一条 goroutine 上调用；换 goroutine 会把 offset 加到错误的 `stack.hi` 上。v0.3.0：影子栈（默认）。地址会逃出本帧的 C 局部放在每个 goroutine 一条、不会移动的影子栈上，地址是普通 `cptr`：可以存进堆和全局，可以交给别的 goroutine，帧返回前一直有效，和 C 相同（§3.6、§8.3，[design/shadow-stack.md](design/shadow-stack.md)）。编译器不再隐式插入 `uptr` 编码。

---

## 1. 语言轮廓

| 项 | 约定 |
|---|---|
| 基线 | C11 子集（控制流、表达式、struct、固定数组、`_Alignas`、内联等）；C++20，不含异常和 RTTI（§9.1） |
| 表面扩展 | 指针色类型（`cptr` / `sptr` / `uptr` / `auto_ptr` / `gptr`）、方言内建/属性、与 Go 的导入导出声明 |
| 禁止/推迟 | 含指针的 union；用户级 tagged pointer；随意指针↔整数；跨 Go 帧的 `setjmp`/`longjmp`；在 goc 里起 OS 线程再回调 Go；跨 goroutine 使用 `sptr` / `uptr` 或持有它们的 context（§8.3）；**`dsptr`（已移出语言表面，由 `uptr` 覆盖）** |

源文件扩展名：C 用 `.c`，C++ 用 `.cc` / `.cpp` / `.cxx`；一个包里可以混用。`goc go` 按扩展名选语言。

---

## 2. 类型总览

### 2.1 标量（scalar）

与 C 相同的整数、浮点、枚举、`_Bool` 等。  
**严格合同：指针与标量不得混淆。** 不得把指针位型当整数运算后再当指针用（除非走 §5 内建，且结果色有明确规定）。

`JSValue` **不是** NaN-box / 整盒 scalar；必须是带独立 `pointer` 字段的显式 struct（见 §6）。禁止用 `union { ptr; double; int }` 对 `JSValue` 做位叠合。

### 2.2 指针色（核心）

| 写法 | 含义 | 典型指向 / 存储 |
|---|---|---|
| `cptr<T>` | 非栈对象指针 | C 堆 / 全局 / arena 等；**不是** Go 堆。指针*字*可在栈、寄存器或堆。直接寻址。 |
| `sptr<T>` | 当前 g 栈对象指针 | 被指物在栈上。指针字只许在栈槽/寄存器；存进堆或全局是编译错误（§3.2）。直接寻址。跨 morestack：原始值须 spill 到 stackmap 跟踪的槽。 |
| `uptr<T>` | `cptr\|sptr` 编码并集 | 可存任意处（含堆字段）。**不可直接解引用**；须先 decode。 |
| `auto_ptr<T>` | 推断色；`T *` ≡ `auto_ptr<T>` | 逃逸敏感：收成 `cptr` 或 `sptr`（§3.4）。地址会逃出本帧的局部在影子栈上，指针是 `cptr`。 |
| `gptr<T>` / `gptr<?>` | Go 内存指针（独立轨） | 与 `cptr`/`sptr`/`uptr`/`auto_ptr` **无隐式转换**。C 帧里进栈图 + 写屏障。只允许对象内的内部指针算术。 |
| `void *` | ≡ `auto_ptr<void>`（再按位置精化） | 同 `T *` 规则 |

色关键字**已表示一层指针**，不要写 `gptr<T> *` 表示「Go 指针」——那是指向 `gptr` 的 `cptr`/`auto_ptr`。需要时用 typedef。带颜色的 typedef 名和在声明处写色宏等价：用它声明的变量、形参、字段、全局和返回值都带这个颜色，经多层 typedef 和 `const` 等限定也一样（`typedef gptr(T) g_t; g_t p;`、`typedef sptr(int) sint; sint s;`，`gofunc` 同理）。`goc.h` 里的 `goc_cptr` / `goc_sptr` / `goc_uptr` / `goc_auto_ptr` / `goc_gptr` 也是这样：`goc_uptr u` 形参在函数里就是已编码的 `uptr`。只包含 `goc_uptr.h`、没包含 `goc.h` 时，这几个名字是不带颜色的 `void *`。声明处自己写的色宏优先于 typedef 的颜色。lit：`test/lit/Sema/08_typedef_colors.c`、`test/lit/ColorEscape/18_typedef_colors.c`。

> **无 `dsptr`：** 堆上需要挂「栈对象引用」时，直接存普通指针：C 局部的地址一旦这样用，它就在影子栈上（§3.6）。语言表面不再提供 `dsptr`。

### 2.3 聚合

- `struct` / 定长数组：允许；字段可含任意色指针，但须满足逃逸与写屏障规则。  
- **`union` 内禁止出现指针色字段**（含 `cptr`/`sptr`/`uptr`/`gptr`/`T *`）。带 tag 的值用旁路布局 `{ cptr|NULL, aux }` 或显式 struct（如 `JSValue`）。  
- 函数指针：单独一类（建议当 scalar 或显式 `fptr`）；`gptr(F)` / `gofunc(F)` 是 Go func 值（§8.8）；**虚表 / 导出 ABI 禁止 `auto_ptr` / 裸 `T *`**，须钉死 `cptr` / `sptr` / `uptr` / `gptr`。

---

## 3. 指针色合同

### 3.1 `cptr<T>`

**值域：** `NULL`，或指向非栈对象：C 堆（`malloc` / 方言分配器 / QJS arena 等）、全局 / 数据段、其它非栈 arena，以及影子栈上的 C 局部（地址会逃出本帧的局部，§3.6）。

**不变量：**

- `cptr` **不指向 Go 堆**（Go 堆只用 `gptr`）。  
- `cptr` **不指向当前 g 栈上的对象**（栈被指物用 `sptr`；若编码进可堆存位置则用 `uptr`）。

**操作：**

- `cptr<T>` ↔ `cptr<U>`：允许（任意互相转换，含经 `void *` / `auto_ptr` 精化路径）。  
- `cptr` ↔ 整数 / 浮点 / `gptr` / `sptr`：默认禁止。`sptr` 赋给非栈 `cptr<T>` / 已染色为 `cptr` 的 `T *` 左值：影子栈下，这样的 `sptr` 只可能是 Go 调用方的栈地址（C 局部的地址一旦存进去就已经在影子栈上，是 `cptr`），是编译错误（§3.6）。
- 解引用、算术：允许（结果仍为 `cptr`；越界 UB，同 C）。  
- **stackmap：** 指针槽可进 map；搬栈时若值落在旧栈 `[lo,hi)` 才 `+delta`——但按合同合法 `cptr` 不应落在栈上，故通常不动。  
- **写屏障：** 不走 Go 写屏障。

**指针字存放：** 栈槽、寄存器、堆字段、全局均可。

### 3.2 `sptr<T>`

**值域：** `NULL`，或指向**所属 goroutine** 用户栈上的 `T`：地址不逃出本帧的 C 局部，以及 Go 调用方经 `//go:noescape` 传来的栈地址。当前表示是一个机器字，不携带 goroutine 指针。解引用和搬栈修正都相对这条 goroutine。换一条 goroutine 再使用，地址不再指向原来的栈对象。地址会逃出本帧的 C 局部不在这里：它们在影子栈上，是 `cptr`（§3.6）。

**操作：**

- 解引用、算术：允许（结果仍为 `sptr`；越界 UB）。  
- **stackmap：** 进 map；搬栈时对落在旧栈的值 `+delta`。  
- **写屏障：** 无。  
- 与 `cptr` / `gptr`：无直接隐式转换。

**指针字存放（硬规则）：**

> 原始绝对 `sptr` 指针*字*只许出现在**栈槽与寄存器**。  
> 存进堆、全局或其它非栈存储是编译错误：`sptr escape: a goroutine stack address cannot be kept in heap or global memory`。C 局部碰不到这条：它的地址一旦会存进非栈存储，这个局部就在影子栈上。碰到的是 Go 调用方的栈地址（§8.5）。  
> 跨 morestack：仍以原始 `sptr` 形式活跃的值**必须** spill 到 stackmap 跟踪的栈槽，再由运行时搬栈修正。

### 3.3 `uptr<T>`

影子栈下编译器不再自动产生 `uptr`：`JSStackFrame` 挂在 runtime 上这类场景，帧在影子栈上，存的是普通地址。`uptr` 只剩显式 API（`goc_uptr_from_sptr` 等，已废弃，见下）。显式 `uptr<T>` 值仍不可直接解引用。

| | 规则 |
|---|---|
| 表示 | MSB=0：绝对 `cptr` 地址，直接当地址用；MSB=1：相对 `g.stack.hi` 的 **int64 二进制补码 offset**，`abs = stack.hi + stored` |
| 可存堆 | **允许**（Go 堆 / C 堆 / 全局字段） |
| 解引用 | **禁止直接 `*`**；须先 decode 成临时 `cptr` 或 `sptr` |
| 搬栈 | 堆上 MSB=1 的 offset **不变**；MSB=0 的绝对 `cptr` 通常不在栈上故不动 |
| 寿命 | **不延长**栈对象寿命；帧返回前必须 unlink / 清空 |
| 解码 | 仅用 **所属 goroutine** 的 `stack.hi`。跨 goroutine 解码是合同错误，靠字里的所属标签查出来，报 FATAL（§8.3）。 |

```c
// 示意内建（名称待定）
uptr<T>  goc_uptr_from_cptr(cptr<T> p);          // MSB=0
uptr<T>  goc_uptr_from_sptr(sptr<T> p);          // MSB=1，相对当前 g.stack.hi
cptr<T>  goc_uptr_as_cptr(uptr<T> u);            // 要求 MSB=0，否则错误
sptr<T>  goc_uptr_as_sptr(uptr<T> u);            // 要求 MSB=1，用 owner g 解码
```

`goc_uptr_from_sptr*` / `goc_uptr_as_sptr*` 在 `goc_uptr.h` 里标为 `deprecated`（clang 警告；定义 `GOC_UPTR_NO_DEPRECATE` 关掉）：影子栈下用普通指针即可。交给它们的局部留在 goroutine 栈上（[design/shadow-stack.md](design/shadow-stack.md) §4.4）。

> **重要：** `uptr` 的 MSB 协议是**独立机器字上的编码**，不得塞进 NaN-box / 标量标签字。`JSValue.pointer` 等字段用普通色指针（通常 `cptr`），由 stackmap 按字段跟踪。

### 3.4 `auto_ptr<T>` 与 `T *`

`T *` 是 `auto_ptr<T>` 的别名。编译器按逃逸 / 来源做**色精化**（在赋值/入库之前一次定色，**不是**先当 `sptr` 再逃逸升格）：

1. 能证明只指向非栈对象 → `cptr<T>`  
2. 能证明只指向当前栈对象，且指针字**永不**入库 → `sptr<T>`  
3. 指向的局部地址会逃出本帧（进堆字段、全局、交给可能留着它的被调方或 Go）→ 那个局部在影子栈上，指针是 `cptr`。  
4. **实例敏感：** 若某 struct 类型在别处有堆用法、字段类型写的是 `auto_ptr`，但**本函数内该实例只活在栈上**，仍可收成 `cptr`/`sptr`，**不要**盲目整类型升成 `uptr`。  
5. 仍是 `sptr` 的值（Go 调用方的栈地址）赋给非栈存储、作为返回值逃出 → **报错**。不做类型范围的盲目升格。

形参上的 `T *` 允许接收已精化的同族色（见 §4）；**不接收 `gptr`**。

### 3.5 `gptr<T>` / `gptr<?>`

**值域：** `NULL`，或指向 Go 内存的地址：Go 堆对象（含内部指针）、Go 的全局变量（data/bss）。Go 堆不移动，所以 `gptr` 是普通的绝对地址。

**从哪里来：** Go 调 C 时的指针形参（Go 侧的 `*T`、`unsafe.Pointer`、切片底层数组）、`__go_extern` 返回的指针、从 Go 内存里读出来的指针（`p->next`），以及对它们取字段地址、下标、做加减后的结果。

**不得**与 `cptr` / `sptr` / `uptr` / `auto_ptr` / 整数做隐式转换。例外：没写颜色的局部变量（TU 默认色）被赋了 `gptr`，就当作 `gptr` 槽。

**GC 根（帧图）：** C 帧里活着的 `gptr` 都进栈图：形参、局部变量、局部结构体里的 `gptr` 字段、从 Go 内存整块拷到栈上的结构体里的指针字、跨调用活着的 SSA 值（溢出槽）。所以 Go 调用方不必再对传进来的指针写 `runtime.KeepAlive`；C 手里的对象在 C 返回前不会被回收。

**写屏障：** 往 Go 内存写东西时编译器自动处理，不需要手写：

- 写指针（`p->next = q`、`elems[i] = q`）：走 Go 的写屏障（GC 标记期间经 `sync/atomic.StorePointer`，否则是普通存储）。
- `memcpy` / `memmove` / 结构体赋值写进 Go 内存：按字拷贝，标记期间对目标区间做删除屏障 + 插入屏障（运行时按目标自己的指针位图判断哪些字是指针）。
- `memset` 写进 Go 内存：标记期间先对旧值做删除屏障。

**写进 Go 内存的值只能是 `gptr`、`cptr` 或 `NULL`。** 栈指针、`uptr` 存进 Go 内存是编译错误：Go 的 GC 和搬栈都不认识它们。原子地更新 Go 内存里的指针（`__atomic_store_n` 等）也报错，用普通赋值。

**算术：** 允许下标、字段地址、加减偏移，得到的是内部指针。结果必须仍在同一个对象内（不能指向对象尾后一个字节以外：Go 会把它当成下一个对象）。

**C 内存里的 `gptr`：** C 堆、C 全局里的 `gptr` 字段不是 GC 根，对象要由 Go 侧保持可达或用 `runtime.Pinner` 固定（§8.5）。

`gptr<?>`：Go 类型未知或句柄式擦除；仍是 `gptr` 合同（扫描、屏障），不是 `cptr`。

### 3.6 取地址与逃逸

```c
T x;
auto_ptr<T> p = &x;   // 地址不逃出本帧：sptr<T>
T y;
rt->top = &y;         // 地址逃出本帧：y 在影子栈上，&y 是 cptr<T>
```

- `&局部`：地址不逃出本帧 → `sptr`（经 `auto_ptr` 精化）；会逃出 → 这个局部放在影子栈上，`cptr`。逃逸的判定是模块内的过程间分析（[design/shadow-stack.md](design/shadow-stack.md) §4）。  
- `&堆对象` / 分配器返回 → `cptr`（非栈）或 `gptr`（若来自 Go）。  
- `&全局` → `cptr`（数据段）。

**逃逸与存储规则：**

> 地址会逃出本帧的 C 局部放在影子栈上。它的地址可以存进堆、全局，可以交给别的 goroutine 和 Go，在拥有它的帧返回前一直有效。帧返回之后再用是悬垂指针，和 C 一样是未定义行为（影子栈内存不解除映射，读到旧值或新帧的数据）。QuickJS 等 C 源码保留原有写法，不需要改。  
> 仍是编译错误的：  
> - 含 `gptr` 字段或元素的局部，地址逃出本帧（影子栈不被 GC 扫描）：`address of local 'x' (file:line) escapes, but it holds Go pointers`。改成堆分配。  
> - goroutine 栈地址（`sptr`，即 Go 调用方的栈地址）存进非栈存储或返回（§3.2、§8.5）。  
> - 返回本帧局部的地址（C 里同样是悬垂指针）。  

---

## 4. `T *` / `auto_ptr` 与 ABI

### 4.1 含义随位置变化

| 位置 | `T *` / `auto_ptr<T>` |
|---|---|
| **函数形参**（goc TU 内） | 色模板 / 推断：可接收 `cptr` 或 `sptr`（推荐同色联锁）；**不接收 `gptr`** |
| 返回值 / 局部 / 结构体字段 / 全局 | 按逃逸精化；堆字段和全局里是 `cptr`。把 `sptr` 存进去、或者返回 `sptr`，都报错。 |

```c
void foo(int *out);           // 形参 auto_ptr：可吃 &local（sptr）或堆缓冲（cptr）
int *p;                       // 局部：推断
struct S { int *q; };         // 若 S 实例可能进堆：q 不得收 sptr
```

### 4.2 形参模板体规则（推荐）

- 同色联锁：一函数内多个 `T *`/`U *` 形参默认同一精化色，避免 `2^n` 爆炸。  
- 写穿 `*p`、读、再传入其它 `U *` 形参：同色实例均允许。  
- **仅非栈源（`cptr`）的实例允许：** 把指针字自身存进堆字段 / 全局 / 返回。实参是地址会这样逃逸的 C 局部时，那个局部在影子栈上，本来就是 `cptr`。  
- 形参写明 `sptr` 时，存进非栈存储是编译错误。形参是裸 `T *`、Go 却传来 goroutine 栈地址时，编译器看不出来：用 `--check-stack-stores` 在运行时查（§8.5）。  
- `JSContext *` 等「永不为栈源」的接收者可由实现钉死为单一 `cptr`，不参与模板。

### 4.3 函数指针、导出、虚表

```c
// 禁止：auto_ptr / 裸 T* 进 ABI
typedef void (*cb)(int *);

// 要求钉死色
typedef void (*cb)(cptr<int>);
// 或 sptr / uptr / gptr，按真实合同选一
```

Go 导出入口同理：禁止 `auto_ptr` / 裸 `T *`；钉 `cptr`、`sptr`、`uptr` 或 `gptr`。

---

## 5. 转换总表

| 从 \ 到 | scalar | `cptr` | `sptr` | `uptr` | `gptr` |
|---|---|---|---|---|---|
| scalar | C 规则 | 禁止（除内建） | 禁止 | 禁止（除内建） | 禁止 |
| `cptr` | 禁止 | 允许（任意 `T`） | 禁止 | `goc_uptr_from_cptr` | 禁止 |
| `sptr` | 禁止 | 禁止（存进非栈存储报 `sptr escape`） | 允许 | `goc_uptr_from_sptr` | 禁止 |
| `uptr` | 禁止直接当标量玩 MSB | `as_cptr`（MSB=0） | `as_sptr`（MSB=1，owner g） | 允许 | 禁止 |
| `gptr` | 禁止 | 禁止 | 禁止 | 禁止 | 允许（含内部指针，§3.5） |
| `auto_ptr` | — | 精化后 | 精化后 | 精化后 | 禁止 |

内建示例（名称待定）：

```c
cptr<T>     goc_cptr_from_bits(...);       // 高度受限
uptr<T>     goc_uptr_from_sptr(sptr<T>);
uptr<T>     goc_uptr_from_cptr(cptr<T>);
sptr<T>     goc_uptr_as_sptr(uptr<T>);     // 临时，禁把 abs 再存堆
cptr<T>     goc_uptr_as_cptr(uptr<T>);
```

---

## 6. `JSValue` 形态（语法层）

**不再**使用 NaN-box 整盒 scalar，也**禁止** `union { ptr; double; int }` 位叠合。

推荐形状（示意）：

```c
typedef struct JSObject JSObject;

typedef struct JSValue {
    int tagged_value;              /* tag 判别；也可用 int32/int64，ABI 钉死即可 */
    /* payload：真实头文件须写具体色；void* 仅作说明 */
    cptr<JSObject> pointer;        /* 推荐：对象载荷用 cptr / 可空 cptr；立即数忽略 pointer */
} JSValue;
```

要点：

- `pointer` 是**普通色指针字段**（典型 `cptr<JSObject>` 或 API 层 `auto_ptr` 再钉死）；活在栈上时由 **stackmap 按字段**跟踪。  
- **禁止**把 `uptr` 的 MSB 协议嵌进 NaN-box / 同一标量字。  
- 立即数：只看 `tagged_value`；`pointer` 可忽略或置空。  
- 若将来对象改走 Go 堆，载荷应改为 `gptr`，与 `cptr` 轨仍无隐式转换——那是引擎策略变更，不是把 tag 塞进指针字。

```c
JSValue js_from_obj(cptr<JSObject> p, int tag) {
    JSValue v;
    v.tagged_value = tag;
    v.pointer = p;
    return v;
}

cptr<JSObject> js_get_obj(JSValue v) {
    /* 按 tag 判别后再用 v.pointer */
    return v.pointer;
}
```

---

## 7. 栈与分配相关语法/API

### 7.1 方言栈 API（替代 C builtin）

禁止依赖 `__builtin_frame_address` 或创建时记下的绝对栈顶。栈界用下面两个函数，读的是当前 `g`。`goc_stack_check` 仍是占位，不代替 morestack。

```c
uintptr_t goc_stack_hi(void);
uintptr_t goc_stack_lo(void);
bool      goc_stack_check(size_t need);   // 占位，不代替 morestack
const void *goc_shadow_block(const void *after, size_t *size);
```

`goc_shadow_block` 给保守式 GC 用：地址会逃逸的局部（以及 `--fast-stack-alloca` 下的 `alloca` 和 VLA）不在 goroutine 栈上，而在影子栈的若干块里。`goc_shadow_block(0, &size)` 是当前 goroutine 最新的一块，`goc_shadow_block(block, &size)` 是它前面的一块，返回 0 表示没有了。C 帧的其余部分在 SP 和 `goc_stack_hi()` 之间；被调用的函数可能搬栈，所以扫描时应该记离 `goc_stack_hi()` 的距离，不要记地址（`test/e2e/shadowstack` 的 `ss_walk`）。

### 7.2 `alloca`

源码仍写 `alloca(n)` 或 VLA。着色前，编译器把动态 `alloca` 换成 `goc_dynalloc` / `goc_dynrelease`。结果是 `cptr`，不在 goroutine 栈上，也不是 `sptr`。Go 的 pcsp 描述不了帧中间改 SP，所以没有变长栈帧。

寿命与 C 相同：`alloca` 活到函数返回，同一函数里多次分配都留到每个 `return` 前一次释放；VLA 活到所在作用域结束（循环里每一轮结束时释放），作用域里的 `alloca` 随它一起释放。VLA 作用域是 clang 的 `stacksave` / `stackrestore`，编译器把它们换成 `goc_dynsave` / `goc_dynrestore`。

接受的形状：

- 任意定长元素类型（`char buf[n]`、`int a[n]`、`struct S s[n]`），字节数 = 元素数 × 元素大小，溢出时 FATAL
- 任意 2 的幂对齐（`_Alignas(64)` 的元素、`__attribute__((aligned(4096)))` 的 VLA、`__builtin_alloca_with_align`）
- 元素数是不超过 64 位的整数

`goc_dynalloc` 按 16 字节对齐；对齐更大时，编译器多要 `对齐 - 16` 字节，再把结果向上取整（`test/e2e/vla` 的 `vla_aligned`）。不满足下面这条则编译失败，不静默改写：

- 同一函数里的异常、`invoke`，以及其它非局部退出

降级 API 声明在 `include/goc.h`。用户写 `alloca`；编译器插入调用。手写调用同样得到 `cptr`，不会变成 `sptr`。手写时由调用方持有 `scope`，编译器只给 `alloca` 插释放。

```c
goc_cptr goc_dynalloc(size_t bytes, void **scope);
void     goc_dynrelease(void **scope);
goc_cptr goc_dynsave(void **scope);                    // VLA 作用域开始
void     goc_dynrestore(void **scope, goc_cptr mark);  // VLA 作用域结束
```

`scope` 是水位。函数入口置 `NULL`。这次执行里第一次分配记下水位；池地址永非 `NULL`，所以后面的 `alloca` 不改它。返回时水位以上全部丢掉，再把 `*scope` 清掉。`goc_dynsave` 返回当前位置（池游标或 `malloc` 链表头），`goc_dynrestore` 退回到那里。失败不返回 `NULL`，直接 FATAL（stderr 一行 `goc FATAL uptr: …`，然后 trap）：`scope` 为空、尺寸溢出、池耗尽、`malloc` 返回 `NULL`。pool 路径上，释放或 restore 时水位不在池内也是致命错误；`malloc` 路径上，restore 的位置不在链上也是。

没有运行时库，两套实现都由编译器内联（`goc-uptr-inline`），签名和颜色相同：

| 构建 | 行为 |
|---|---|
| `--fast-stack-alloca` | 每个 goroutine 一个 bump pool（第一次用时 mmap 16 MiB 地址空间的首段，按需分段增长到 `--shadow-stack-max`，默认 1 GiB），指针碰撞内联进调用点。多个 goroutine 可以同时调用，个数不限（表满了会再挂一块）。不清零，与 C `alloca` 一致。 |
| `--no-fast-stack-alloca` | 每次 `malloc` / `free`（可用 `--ir-renames` 改名），每个 goroutine 的块串成一条链。不清零。指针仍是 `cptr`。 |

用到它们的每个对象都带一份表的 `linkonce` 定义，链接后只剩一份。细节见 [design/runtime.md](design/runtime.md) §5。

引擎自己的栈预算不是本条。`alloca` 不再消耗 goroutine 栈之后，用绝对 SP 减去 `alloca_size` 去比一个创建时记下的栈顶，是那个引擎的事。编译器不改那些函数。

### 7.3 分配器

C 堆：`malloc`/`free` 或 `goc_alloc` 族 → `cptr`。  
`alloca` 的降级（§7.2）也是 `cptr`，但是函数作用域，不是一般的 `malloc`。  
Go 堆：仅能通过 Go/绑定 API → `gptr`。

---

## 8. 与 Go 的互操作（语法）

### 8.1 非对称

| 方向 | 规则 |
|---|---|
| **C/goc → Go 指针** | 必须使用 **`gptr`**，经严格 API；大力约束 |
| **Go → C 内存** | 可较随意（Go 侧持有 `cptr` 或等价句柄，不要求把 C 指针升成 `gptr`） |

### 8.2 Go 调 C

Go 侧写一个同名、没有函数体的声明，直接调用：

```c
typedef struct { float x; int32_t y; } pt;
typedef struct { pt at; int64_t *owner; char name[24]; } node;
node make_node(pt at, int64_t *owner);
```

```go
type pt struct{ x float32; y int32 }
type node struct{ at pt; owner *int64; name [24]byte }
func make_node(at pt, owner *int64) node
```

- **类型对应**和 §8.4 的表相同：标量同宽，指针对任意指针，结构体按顺序写相同的字段。C 的 `int` 是 `int32`，不是 `int`。结构体大小不限于寄存器放得下的：大结构体参数和返回值都能按值传。
- **`goc go` 核对声明。** 每个没有函数体的 Go 声明都和 C 函数比较：Go 编译器按 Go 类型算出的每个参数和结果的位置（哪个寄存器、栈上哪个偏移、多宽），要和 C 函数需要的一致。不一致就是编译错误，给出 `文件:行:列`、哪个参数或结果不对，以及用 Go 类型写出的 C 签名。允许的差别：传比 C 读的更宽的整数、用 `uintptr` 代替指针、用数组代替字段全同的结构体、不接收寄存器里的返回值。返回值不能比 C 写的更宽（C 的 `int` 声明成 Go 的 `int`，高 32 位是垃圾）。
- 声明里直接用到别的包的类型（如 `time.Duration`、别的 goc 包的结构体）时，这一个声明不核对；藏在指针后面的不影响。`//go:linkname` 的函数不核对。
- **联合体和位域**没有对应的 Go 类型。含有它们的结构体仍能传，但按 C ABI 拆成的整数来声明（QuickJS 的 `JSValue` 是两个 64 位字，Go 写 `struct{ u uint64; tag int64 }`）。
- **上限**：thunk 没有栈检查，它的帧最多 512 字节。amd64 上按值传的大结构体要在里面复制一份，Go 的结果在寄存器里而 C 走 sret 时也要一个缓冲区；超过时 `goc go` 报错，改传指针。直接写到 Go 栈上的大结构体结果不占这个空间。Go 的参数和结果合计最多 32 KiB。
- **不支持**变参函数。
- C++ 里只有 `extern "C"` 的函数能从 Go 调用（§9.1）。
- 金测：`test/e2e/gostruct/`（随机签名，每次 240 个函数，逐字段核对，期间搬栈和 GC）、`test/e2e/godecl/`（错误的声明）。

### 8.2.1 导入 / 导出（草案，未实现）

```c
__attribute__((goc_goimport("pkg", "Log")))
void host_Log(goc_go_string msg);

__attribute__((goc_goexport("Eval")))
int qjs_eval(cptr<JSContext> ctx, goc_go_string src);
```

Go 结构平行头由绑定生成器生成；手写 Go 布局属违规。  
`string` / `slice` 头：ptr 字为 `gptr`，len/cap 为 scalar（拆开标色）。

### 8.3 跨 goroutine

**C 局部（影子栈，默认）。** 地址会逃出本帧的 C 局部在影子栈上（§3.6）。影子栈每个 goroutine 一条，不随搬栈移动，地址是普通 `cptr`。所以：

- 带 context 的 API 可以交给别的 goroutine 调用。QuickJS 的 `JSContext` / `JSRuntime` 里挂着的栈帧链（`rt->current_stack_frame = &sf`）指向影子栈，另一条 goroutine 读到的就是那个帧。这和 C 里“帧活着，别的线程就能用它的地址”相同。
- 同时调用仍要由程序自己同步，和 C 的多线程一样。帧返回后再用是悬垂指针。
- 金测 `test/e2e/crossg/`（另一条 goroutine 读到持有者帧里的值）、`test/e2e/shadowstack/`。

**`sptr`（goroutine 栈地址）。** 还在 goroutine 栈上的只有两类：地址不逃出本帧的 C 局部（只在本帧里用，碰不到别的 goroutine），以及 Go 调用方经 `//go:noescape` 传来的栈地址（只在这次调用、这条 goroutine 上有效，§8.5）。两者都不能交给别的 goroutine。

**显式 uptr API（已废弃）。** `goc_uptr_from_sptr` 把栈地址编码成 `uptr`（MSB=1：相对所属 goroutine `stack.hi` 的 offset，加 30 位标签，[design/runtime.md](design/runtime.md) §4.1）。任何 goc 调用，只要参数、返回值，或被调用对象里活着 `sptr` / `uptr`，就必须落在创建这些指针的同一条 goroutine 上；在别的 goroutine 上解码会 FATAL（`goc FATAL uptr: stack pointer used on a goroutine other than its owner`）。显式 `_hi` API 编出的字不带标签，不检查；标签相撞（约 2^-30）或 g 被复用时会漏检。

### 8.4 C 调 Go：`__go_extern`

这一节是已经实现的部分。§8.2 是设想，还没有实现。

C 侧写一个声明，goc 按它生成 stub：

```c
#include "goc.h"
__go_extern("main.Lookup") goc_string lookup(goc_slice keys, int64_t i);
```

```go
func Lookup(keys []string, i int64) string
```

**类型对应。** C 声明和 Go 签名要按位置一一对上。goc 不读 Go 源码，所以对不上的地方它查不出来。

| Go | C |
|---|---|
| `int8`…`int64`、`uint8`…`uint64`、`int`、`uintptr`、`bool` | 同宽的整型、`bool` |
| `float32`、`float64` | `float`、`double` |
| `*T`、`unsafe.Pointer` | 任意指针 |
| `string` | `goc_string { const char *ptr; intptr_t len; }` |
| `[]T` | `goc_slice { void *ptr; intptr_t len, cap; }` |
| `any`、非空接口 | `goc_iface { void *type; void *data; }`。非空接口的 `type` 是 itab |
| 结构体 | 字段按顺序一一对应、偏移相同的 C 结构体。可以嵌套结构体和数组 |
| `[N]T` | C 结构体里的 `T x[N]` |
| 多返回值 | 写成一个 C 结构体，按 Go 的结果顺序排字段。整组结果必须放得进结果寄存器（amd64 最多 9 个整型字、15 个浮点，arm64 各 16 个）；放不下时 Go 会把一部分结果放到栈上，和单个结构体的排法不同，这时 Go 侧也要改成返回一个结构体 |

不支持的有：变参、联合体、位域、柔性数组成员、零长数组、`long double`、C++ 基类和虚类。遇到这些，`goc` 编译时报错并指出是第几个参数。

**ABI 怎么过。** C 那边按 SysV 或 AAPCS64 传参，可能拆成 eightbyte、走 byval，或传一个间接指针；>16 字节的结果走 sret。stub 把这些都还原成 Go ABIInternal 的样子：

- 每个参数要么整个放进寄存器，要么整个放到栈上。长度大于 1 的数组永远不进寄存器。
- 溢出区按参数类型布局。
- 放不下寄存器的结果跟在栈参数后面。

C 编进 IR 后，间接传递的结构体只剩一个 `ptr`，看不出布局。所以布局由 goc 打过补丁的 clang 写进 annotate，stub 依据这份描述生成。

**指针。** 参数里的指针（`goc_string.ptr` 这类字段也算）如果是 `uptr`（MSB=1），stub 先解成绝对地址再交给 Go。Go 拿到的总是普通指针。

**GC 合同**（和 cgo 的方向相反，规则相近）：

- 参数可以指向 C 内存，也可以指向本 goroutine 的栈（C 局部、调用方 Go 帧）。调用期间栈搬动了，Go 侧会跟着修正。Go 被调方返回以后不能再留着这些指针：不能存进全局、堆、channel，也不能交给别的 goroutine。
- 结果里的指针不能指向 Go 堆，除非这块内存一直能从 Go 访问到。可以是全局变量、被 Go 侧引用住的对象，或者用 `runtime.Pinner` 固定的对象。C 帧里只有 `gptr` 是 GC 根（§3.5，[design/runtime.md](design/runtime.md) §3）：结果声明成 `gptr(T)` 时，C 持有它期间对象不会被回收。
- 结果里不要放指向 goroutine 栈的指针，原样回传一个指针实参也不行。
- 被调方（C 或 Go 都算）可以把指向 goroutine 栈的指针写进调用方栈上结构体的字段，例如 sret 结果的字段、`fill(&t, &x)` 里的 `t.p`、局部结构体数组的元素。地址传给过调用的栈上结构体，它的指针型字段整个函数都在栈图里，搬栈时会被修正；从这些字段读出来、或者按寄存器返回的小结构体里的指针，跨调用时也会进根。被调方通过指针形参读出调用方栈上的指针（`int *p = *pp;`）同样会被修正。字段必须声明成指针类型：放在结构体的整数字段或 union 里的栈地址不会被修正（`uintptr_t` 局部变量见 §8.5）。金测 `test/e2e/outfield/`。
- Go 被调方 panic 时，会穿过 C 帧传到外层的 Go 帧，C 帧被直接丢弃（§8.6）。

用例：`test/e2e/go_extern/`（标量）、`test/e2e/go_extern_abi/`（string、切片、接口、结构体、sret、栈参数和栈结果；调用期间有 GC，也会搬栈）、`test/e2e/go_extern_gc/`。

### 8.5 指针过边的合同

这一节说明指针在 Go 和 C 之间传递时，现在的实现保证什么。上面 §3 的色规则只管 C 内部；Go 那边没有颜色，只有 Go 堆、goroutine 栈和「别的内存」三种。

**先记住两件事实：**

1. **C 帧里的 `gptr` 是 GC 根，C 内存里的不是。** goc 的栈图记录 C 帧里的栈指针（搬栈时修正）和 `gptr`（GC 扫描）。C 堆、C 全局里的 Go 指针不会被扫到（[design/runtime.md](design/runtime.md) §3）。没有染成 `gptr` 的 Go 指针（例如 `--default-ptr-color cptr` 下的裸 `T *` 形参）也不进栈图。
2. **C 执行期间 GC 可以发生。** 只要 C 调回 Go，或者某个 C 函数的序言触发了栈增长，这个 goroutine 就会停在安全点，GC 会扫描它的栈、也可能搬栈。其它 goroutine 也随时可以发起 GC。

**Go 调 C（thunk）：**

| Go 传过去的 | 要求 |
|---|---|
| Go 堆指针（`*T`、`unsafe.Pointer`、切片底层数组） | C 形参写成 `gptr(T)`：C 帧持有它期间对象不会被回收，往里写指针自动带写屏障（§3.5），Go 调用方不用 `KeepAlive`。形参写成裸 `T *`（默认推成 `cptr`）时 goc 不知道它是 Go 指针：Go 调用方要在调用后写 `runtime.KeepAlive(p)` 或用 `runtime.Pinner` 固定，C 也不能往里写 Go 指针（没有写屏障）。不管哪种，C 返回后还想留着它，都必须一直固定住。Go 堆对象不会移动，所以只要可达，地址就有效 |
| goroutine 栈指针（Go 声明加 `//go:noescape`，变量就留在栈上） | 只在这次调用期间、只在这条 goroutine 上有效。留在 C 帧里（局部变量、寄存器、溢出槽、传给下一层 C）时，搬栈会自动修正。形参写成 `sptr(T)` 时，存进 C 堆或全局是编译错误（`sptr escape: a goroutine stack address cannot be kept in heap or global memory`）：影子栈只搬 C 局部，Go 栈上的对象搬栈时没人修正那份副本。要留着就复制对象，或者让 Go 传堆内存。按 `cptr` 推出来的裸 `T *` 编译器看不出是栈地址，会原样存进去，搬栈后就失效了。金测 `test/e2e/sptrstore/`（要求这个编译错误） |
| C 内存的地址（以前从 C 拿到的） | 没有限制。Go 侧可以放在 `unsafe.Pointer` 或 `uintptr` 里。Go 的 GC 会忽略不指向 Go 堆的指针 |
| C 局部的地址（影子栈上的） | 是 `cptr`：帧返回前有效，Go 侧可以放在 `unsafe.Pointer` 或 `uintptr` 里，可以在别的 goroutine 上交回 C |
| `uptr` 编码值（MSB=1，显式 API，已废弃） | Go 侧只能放在 `uintptr` 里，当成不透明值，并且只能交回给同一条 goroutine 上的 C 去解码（§8.3） |

**查裸 `T *` 的错误：`--check-stack-stores`。** 形参写成裸 `T *` 时，编译器看不出传进来的是不是 Go 栈地址，存进堆不报错，搬栈后才出现偶发的坏指针。怀疑时用这个调试开关重编（`goc build` 和 `goc go` 都认）：C 每次往「不是自己局部变量」的地址写指针，都在运行时查一下，值在当前 goroutine 的栈里而目的地不在，就打印并 trap：

```
goc FATAL stack store: list.c:42:12: the address of a Go stack variable is stored in memory that does not move with the stack
```

后面跟着 Go 的调用栈。写进调用方栈上的结构体是合法的，不报。结构体整体拷贝时检查它的指针字段（IR 里看得出类型时），原子交换也查；union 成员、转成整数再存的指针不查。拷贝一个没初始化的指针字段，里面恰好是旧的栈地址时也会报。默认关闭，不开时没有任何代码。金测 `test/e2e/stackstore/`。

**C 返回给 Go（thunk 的结果）：** thunk 不解码。C 返回的 `T *` 已经是绝对地址，Sema 也禁止返回 `sptr`。显式的 `uptr(T)` 结果在 Go 侧声明成 `uintptr`。如果把 Go 传来的栈指针原样返回，就违反了 `noescape`，不能这样做。

**C 调 Go（`__go_extern`）：** 见 §8.4。和上表的方向相反：参数指向的内存，在调用期间由 C 这一侧负责保持有效；Go 被调方不能留着它们。结果里的 Go 堆指针要由 Go 侧保持可达。

**Go 堆指针存进 C 内存：** GC 不扫 C 内存，所以存之前对象必须被固定（`runtime.Pinner`），或者 Go 侧另有引用一直指着它。

**C 往 Go 内存里写：** 通过 `gptr` 写，写屏障自动插入（§3.5）。金测 `test/e2e/gptr/`：在持续 GC 和 `GODEBUG=gccheckmark=1` 下，C 建链表、交换指针、整块拷贝含指针的结构体、写 Go 全局和 `[]*T` 的内部指针，并在只有 C 帧持有对象时触发 GC 和搬栈。

**整数形式的栈地址**（C 内部，不过边）：

- 寄存器和溢出槽里的值，编译器按“帧地址 + 常量 / 随栈移动 / 可能是栈地址 / 做过未知运算”跟踪（[design/codegen.md](design/codegen.md) §5）。做过未知运算的（`p - x`、`p ^ k`）在搬栈后只要还落在栈里就平移，和 Go 修正栈图标记字的判断一样；两个栈地址之差这类小整数不动。只有地址的低半截（`(uint32_t)(uintptr_t)p`）没法修正：拿它做哈希、算对齐没有问题（搬栈不改变对齐），但不要跨调用留着它再和另一个低半截相减。编译时的提示 `not rebased` 说的就是这种值；V8 的 1235 个文件里有两处，都是普通整数，不受影响。
- 存在内存里的：`uintptr_t` 局部变量或不超过 64 个元素的 `uintptr_t` 数组，地址没有传出去（没取地址交给调用、没 `memcpy`），并且每次写入都是 0 或者栈地址本身（可以加减不超过 4096 的常数、低位或上标记、向下对齐），就整个放进栈图，搬栈时由 Go 修正。限制这么严，是因为栈图里的字不能放小整数（Go 遇到 `0 < p < 4096` 会报 `invalid pointer found on stack`），也不能放 Go 堆地址（GC 会去追）。
- 其它情况不修：异或、和未知数相减之后存进内存的值（`-O0` 下所有局部变量都在内存里，所以主要是 `-O0`），结构体的整数字段，union。

金测 `test/e2e/taint/`（`GOC_TAINT_OPT` 按 `-O` 级别跳过只在更高级别成立的用例）。

**任何方向都不行的：**

- 跨 goroutine 使用 `sptr`（goroutine 栈地址）或 `uptr`（§8.3）。C 局部的地址不在此列：它们在影子栈上。
- 把栈指针放进结构体的整数字段或 union（§8.4）。
- 指望 C 帧在 panic 时做清理（§8.6）。

### 8.6 panic 穿过 C 帧

C 通过 `__go_extern` 调用的 Go 代码里发生的 panic，以及 `runtime.Goexit`，都按 Go 的规则沿栈往上走，中间可以经过任意多层 C 帧：

- 外层 Go 帧里的 `defer` 照常执行，`recover` 照常生效。恢复以后，程序从那个 Go 帧继续运行。
- 中间的 C 帧会被直接丢弃，效果和 `longjmp` 跳过它们一样：调用点之后的代码不会再执行，也没有任何清理。
- 执行 defer 时，被丢弃的 C 帧还在栈上。defer 函数把栈撑大的话，这些帧会跟着搬，所以栈图必须一直正确。stub 和 C 帧在调用点都有栈图，这一点已经满足。
- 没有被恢复的 panic 和纯 Go 程序一样：进程退出码为 2，traceback 里能看到 C 函数和它的 `.c` 文件、行号。thunk 和 stub 帧没有自己的行表，显示为所在的 `.c` 文件，行号取它包装的 C 函数的起始行（stub 是第 1 行）。

既然 C 帧会被丢弃，写 C 时就要注意：

- 可能 panic 的 Go 调用之前，不要持有需要释放的东西：锁、`malloc` 来的内存、打开的文件、做到一半的全局状态修改。如果做不到，就在 Go 被调方里 `recover`，再用返回值把错误交给 C。
- 动态 `alloca` / VLA：被丢弃帧的分配由同一 goroutine 之后的第一次分配收回：池模式退回池里的空间，`--no-fast-stack-alloca` 模式 `free` 掉那些块（每个 goroutine 按栈深度记录每个函数的区域，见 [design/runtime.md](design/runtime.md) §5）。反复 panic 不会把池用完，也不会让 `malloc` 的块越积越多（金测 `test/e2e/poolpanic/`）。goroutine 在 panic 之后直接退出时，留下的分配挂在它的 g 上，等运行时把 g 复用给新的 goroutine 时收回。
- QuickJS 这类引擎的 C 代码不是按「随时可能被丢弃」写的。宿主的 Go 回调应该自己 `recover`，把错误转换成 JS 异常再返回。

**C 里的硬件异常和 Go 代码里的一样处理。** C 里的空指针访问（读或写地址 0 附近）会变成 Go 的 `runtime error: invalid memory address or nil pointer dereference` panic，不管出错的是哪种 C 函数（叶函数、有局部变量的叶函数、调用过别的函数的函数、多层 C 帧中的任何一层）。它和 Go 被调方里的 panic 一样沿栈往上走：外层 Go 帧可以 `recover`，中间的 C 帧被丢弃，上面那几条注意事项同样适用；没有被恢复时进程退出码为 2，traceback 里有出错的 C 函数和 `.c` 行号。访问其它非法地址（不在 0 附近）和 Go 一样是致命错误：`unexpected fault address`，进程直接退出，不能 `recover`。amd64 上 C 可以随意使用 `R14` 和 `X15`：Go 注入的 `sigpanic0` 会先从 TLS 重新装入 g、清零 `X15`。arm64 上每个 C 帧（叶函数也是）都把 LR 副本放在 `0(RSP)`，Go 的回溯在那里读返回地址（[design/codegen.md](design/codegen.md) §6）。金测 `test/e2e/fault/`。

金测：`test/e2e/panic/`。覆盖一层和两层 C 帧、主 goroutine 和 16 个 goroutine 同时跑、defer 里撑大栈、`runtime.Goexit`、未恢复 panic 的 traceback 和退出码。

### 8.7 函数指针和回调

C 的函数指针在 goc 里就是 C 函数的地址。C 里取地址、存起来、经它调用，都和普通 C 一样。本节的 `cfunc` 不需要 goc 编译器参与：C 侧只看到普通函数指针，Go 侧用 `uintptr` 或 `cfunc.Func` 声明它。为 goc 写的 C 也可以直接接收 Go 的 func 值，见 §8.8。

**Go 调 C 函数指针。** 写一个普通的 C 函数，让它接收函数指针并调用它，Go 按普通 C 函数声明这个函数：

```c
typedef int64_t (*binop_fn)(int64_t, int64_t);
int64_t call_binop(binop_fn f, int64_t a, int64_t b) { return f(a, b); }
```

```go
func call_binop(f uintptr, a, b int64) int64
```

**C 函数指针指向 Go 函数或闭包：`cfunc` 包。** 模块 `github.com/LoyieKing/goc/cfunc`（仓库的 `cfunc/` 目录）在运行时为每个 Go 函数生成一个跳板，交出的就是普通 C 函数指针：

```go
k := int64(10)
add := cfunc.New(func(a, b int64) int64 { return a + b*k })
defer add.Free()
lib_fold(add, 4) // C: int64_t lib_fold(int64_t (*fn)(int64_t, int64_t), int64_t n)
```

- `cfunc.New(fn)` 返回 `cfunc.Func`（底层是 `uintptr`），它在 `Free` 之前一直有效。C 可以把它存起来以后再调（像 `JS_NewCFunction`），也可以在任何 goroutine 上调。`Free` 之后 C 不能再调它：跳板会交给后来的 `New`。在被复用之前调到它，Go 侧会 panic；被复用之后，调到的就是新的函数。
- **个数没有上限。** 跳板每个 16 字节，成块分配。每块是一段代码页加紧挨着的同样大小的数据页（amd64 各 4 KiB，arm64 各 64 KiB）。每个槽的指令都一样：按自己的地址加上块大小找到数据页里自己的条目（编号和 adapter 地址），再跳过去。代码里没有地址，也从不改动。
- **不在运行时生成可执行内存。** 二进制里有一段由完全相同的槽组成的模板（`cfunc/template_<arch>.s`），长度超过两页，所以其中一定有一整页恰好都是槽。代码页直接从可执行文件映射这一页：linux 从 `/proc/self/maps` 查出它在 `/proc/self/exe` 里的偏移，darwin 往低地址找到 `__TEXT` 开头的 Mach-O 头，算出文件偏移。映射前先核对文件里的这页和内存里的模板逐字节相同。整个过程没有内存先可写、后可执行，SELinux 的 `deny_execmem`、hardened runtime 这类策略下也能用。映射不了时（可执行文件读不到；或 arm64 上 64 KiB 的页，模板只覆盖 4 KiB 和 16 KiB 的页），退回到匿名页：写好槽代码，arm64 上刷指令缓存，再 `mprotect` 成只读可执行。`cfunc.StaticTrampolines()` 报告用的是哪一种。
- 跳板不建帧，Go 的回溯和搬栈看不到它。adapter 保存 C 的参数寄存器（arm64 还有存放大结果的 x8）和被调方保存寄存器，记下 C 调用方栈参数的位置，再调 Go 的 `dispatch`。
- **不走反射。** `New` 按函数的 Go 类型一次算好两边的位置：C 侧按 SysV（amd64 的 eightbyte 分类；超过 16 字节的结构体在栈上，结果走 rdi 传来的缓冲区）和 AAPCS64（HFA 每个成员一个浮点寄存器；超过 16 字节的非 HFA 结构体传指针，结果写到 x8 指的缓冲区），寄存器不够时整个值放到栈上；Go 侧按 ABIInternal（整个值放得进寄存器才放，含两个以上元素的数组的值一律在栈上，栈参数之后是栈结果和溢出区）。结果是一张逐个标量的搬运表。每次调用 `dispatch` 只照表搬运，再由汇编 `callGo` 把寄存器和栈参数区装好，按 ABIInternal 直接调用闭包（上下文寄存器 amd64 DX、arm64 R26）。单次调用约 34 ns（Apple M 系列，darwin/arm64；以前走 `reflect.Value.Call` 约 175 ns）。
- 参数和返回值支持：
  - 各种宽度的有符号和无符号整数、`bool`、`uintptr`、`float32`、`float64`：同宽度的 C 标量；
  - 指针和 `unsafe.Pointer`：任意 C 指针；
  - 由这些组成的结构体（字段可以是数组）：字段相同的 C 结构体，按值传入和返回；
  - `string`、切片、接口：`goc_string`、`goc_slice`、`goc_iface`；
  - 最后一个参数是 `cfunc.VaList`：变参 C 函数的 `...` 部分。按 C 的 `va_arg` 规则逐个读（`Int`、`Int32`、`Uint`、`Uint32`、`Float`、`Pointer`），类型要按默认提升之后的写（`char` / `short` 读成 `int`，`float` 读成 `double`）。它只在本次调用内有效，返回之后再用会 panic。
  - 两个以上的返回值：按顺序组成一个 C 结构体返回（`func() (int32, float64)` 对应 `struct { int32_t a; double b; }`）。
- 指针参数（含结构体字段、字符串和切片的数据指针、`VaList.Pointer`）是 uptr 编码（最高位置 1）时会先解码；指向 C 调用方栈的，按进入时的栈范围判断，`callGo` 在自己的序言之后把它挪到当前的栈上，之后再搬栈由 Go 自己修正，和普通 Go 指针一样。经指针传入的大结构体和 sret 缓冲区也按同样的规则找。它们都只在本次调用内有效。
- 不支持：union、位域、`long double`、packed 结构体（Go 写不出这些类型）、Go 的变参函数（`...T`，改用 `VaList`）、通道、map、函数类型的参数，以及 Go 栈参数区超过 32 KiB 的签名。这些写法 `New` 会 panic，并说明原因。返回值不能指向 Go 堆，除非 Go 自己保持那块内存可达；传进来的指针在被调方拿到之前，GC 看不到它是 Go 指针，所以不要把只由 C 持有的 Go 堆指针传进来。
- 闭包里可以再调 C（重入），也可以 panic：panic 按 §8.6 穿过 adapter 和 C 帧，外层 Go 可以 `recover`。
- 平台：linux/amd64、linux/arm64、darwin/arm64。darwin/arm64 的 C 按 linux 三元组编译，栈参数也是 8 字节一格。

金测：`test/e2e/callback/`。`callback.c` 的前半部分是纯 C，后半部分只为 `goc_string` / `goc_slice` 包含 `goc.h`。覆盖：闭包捕获变量（改变量后 C 看到新值）、Go → C → Go、Go 调 C 自己的函数指针、浮点参数、指向 C 栈缓冲区的指针参数（闭包里搬栈）、10 个整数加 10 个浮点参数（溢出到栈上）、8/16 位整数和 `bool` / `float32` 参数、先登记后调用、嵌套（闭包里再调 C，C 再调另一个闭包）、闭包 panic 穿过 C 被 `recover`、5000 个闭包同时活着再全部释放并复用、64 个 goroutine 同时调用；按值结构体：放进一个整数寄存器的 `{int32, int32}`、`{double, double}`（SSE / HFA）、`{int64, double}`、32 字节的结构体（栈上 / 经指针传，结果走 sret，闭包里搬栈）、四个 `float` 的 HFA、含 5 个元素数组的结构体（Go 侧在栈上）、`{uint8, int16, float}`、指向 C 栈的指针字段（闭包里搬栈）；两个和三个返回值（后者走 sret）；16 个整数加三个结构体（两边都有栈参数）；`string` 参数和返回值、指向 C 栈的切片（闭包里搬栈）；变参：12 个整数，以及整数、浮点、指向 C 栈的指针各 10 个左右（都溢出到栈上，闭包里搬栈），调用返回后再用 `VaList` 会 panic。单元测试：`cfunc/cfunc_test.go`（从可执行文件映射的跳板、退回的写入式跳板、多块、`New` 的报错、调到已释放的 Func；e2e 的 `cfunc` / `arm64-cfunc` 用例运行它们）。

---

### 8.8 Go func 值：`gofunc(F)`

`gofunc(F)` 是 goc 里能直接调用的 Go func 值，`F` 是函数类型。它和 `gptr(F)` 是同一个东西：值就是 Go 的 func 值，即指向 Go funcval 的指针（第一个字是代码地址，后面是闭包捕获的变量）。Go 的闭包、方法值（`obj.Method`）和普通函数都可以传进来，C 像调普通函数指针一样调它：

```c
typedef int64_t binop(int64_t, int64_t);

int64_t lib_fold(gofunc(binop) f, int64_t n) {
  int64_t acc = 1;
  for (int64_t i = 1; i <= n; i++)
    acc = f(acc, i);
  return acc;
}
```

```go
func lib_fold(f func(a, b int64) int64, n int64) int64

k := int64(10)
lib_fold(func(a, b int64) int64 { return a + b*k }, 4)
```

- **调用方式。** goc-color-escape 把经 `gofunc` 的每个调用改成调用一个按签名生成的桩：`goc_gofunc_<签名哈希>_<TU 哈希>(f, 参数…)`，桩声明为 `__go_extern("goc.funcval")`。func 值是桩的第一个参数（结果按 sret 返回时排在 sret 指针后面）。lower 生成桩的方式和普通 `__go_extern` 一样，只有两点不同：func 值放进 Go 的闭包上下文寄存器（amd64 是 DX，arm64 是 R26），以及经 funcval 的代码字间接调用。所以它和 `__go_extern` 一样快，不走反射，也不需要跳板。
- **从哪里来。** Go 调 C 时按 `func(...)` 类型传入；`__go_extern` 的结果声明为 `gofunc(F)`；或者从 Go 内存里声明为 `gofunc(F)` 的字段读出来。
- **只认声明。** 只有声明为 `gofunc(F)` / `gptr(F)` 的存储（变量、形参、字段、全局）和声明返回它的函数，读出来的值才按 Go func 值调用。经 typedef 声明的也算（`typedef gofunc(binop) binop_go; binop_go f;`）。没写颜色的局部变量，如果每次赋值都是 Go func 值，也按 Go func 值处理。Go 内存里结构体的普通 `F *` 字段仍然是 C 函数指针。以下情况是编译错误：同一个函数指针在一些路径上是 Go func 值、另一些路径上是 C 函数；把 Go func 值传给本 TU 里形参不是 `gofunc` 的 C 函数（它会把 funcval 当代码执行）；把 C 函数赋给 `gofunc` 变量（颜色规则，gptr 和 cptr 之间不能隐式转换）。
- **签名。** 和 `__go_extern` 相同（§8.4）：标量、指针、按值结构体（含 sret 返回、byval、AAPCS64 间接传参），以及 `goc_string` / `goc_slice` / `goc_iface`（Go 侧是 `string`、`[]T`、接口）。不能是 union、位域、柔性数组成员，也不能是变参，Sema 在声明处报错（`error: goc: a Go func value (gptr function pointer) ...`）。IR 里的结构体已经被强制转换成整数或拆开，所以 Sema 把 C 布局（`__go_extern` 的描述符语法）写在颜色注解后面：`goc.color.gptr|<结果>|<参数 0>|…`，goc-color-escape 从被调值追到声明处取回，按它规划桩。字符串、切片里的指针和 `__go_extern` 一样，可以指向 C 内存或本 goroutine 的栈，被调的 Go 代码不能留着。
- **GC 和生命周期。** 它是 `gptr`，§3.5 的规则都适用：C 帧里持有的 func 值进栈图，调用期间（包括被调的 Go 代码触发 GC、搬栈时）闭包不会被回收。存进 C 内存（C 堆、C 全局）的不是 GC 根，要由 Go 侧保持可达。Go 把闭包传给没有函数体的声明时，逃逸分析会把它放到堆上。
- 被调的 Go 代码可以再调 C（重入），可以 panic（按 §8.6 穿过桩和 C 帧），可以在任何 goroutine 上运行。

**和 `cfunc` 怎么选。** `gofunc` 要求 C 代码知道自己拿的是 Go func 值（参数写成 `gofunc(F)`），适合为 goc 写的 C。现成的 C API 只接收普通函数指针（`qsort`、`JS_NewCFunction` 等），就用 §8.7 的 `cfunc`。

金测：`test/e2e/gofunc/`。覆盖：闭包捕获变量（改变量后 C 看到新值）、普通函数和方法值、浮点参数和返回值、10 个整数加 10 个浮点参数（两边都有栈参数）、8/16 位整数和 `bool` / `float` 参数、`bool` 返回值、指向 C 栈缓冲区的指针参数（被调方搬栈）、C 持有 func 值跨过 `runtime.GC`、Go 内存结构体里的 `gofunc` 字段、`__go_extern` 返回的 func 值、经 typedef 声明的 gofunc、按值结构体（被强制转换成一个整数的 `{int32, int32}`、浮点对 / HFA、24 字节的 sret 和 byval / 间接传参、带填充的混合结构体）、`string` 和指向 C 栈的切片（被调方搬栈）、`string` 返回值、接口参数和返回值、重入（Go → C → Go → C → Go）、panic 穿过 C 被 `recover`、64 个 goroutine 同时调用。lit：`test/lit/Sema/06_gofunc_signature.c`、`07_gofunc_layout.c`、`test/lit/ColorEscape/15_gofunc_calls.c`、`16_err_gofunc.c`、`17_gofunc_structs.c`。

## 9. 属性与限定符（草案）

```c
__goc(nosplit)     // 小帧、不调会分裂的函数
__goc(safepoint)   // 提示可插入 safepoint（可选；非语言必做）
__goc(nowb)        // 明确无需写屏障的存储（仅限证明安全时）
__goc(goimport)
__goc(goexport)
```

写屏障：对 `gptr` 目标（Go 内存）的存储、`memcpy` / `memmove` / `memset` 默认自动插入，无需手写（§3.5）。

## 9.1 C++

`.cc` / `.cpp` / `.cxx` 按 C++ 编译，默认 `-std=gnu++20`，可以在 `--` 之后用 `-std=` 改。指针色、影子栈、`gptr` 的规则和 C 完全相同；`this` 和引用就是指针。C 和 C++ 都预定义宏 `__GOC__`（值为 1），用来区分 goc 和别的编译器。实现见 [design/cxx.md](design/cxx.md)。

**可以用：** 类、虚函数、多重和虚继承、成员函数指针、模板、lambda、`constexpr`、概念、右值引用和移动、全局构造函数、函数内 `static`、`thread_local`、`new` / `delete`、协程的语言部分。

**没有：** 异常和 RTTI。goc 本身也不带 C++ 标准库和它的头文件（包括 `<new>`、`<coroutine>`）：linux/amd64 上可以用 [ports/libcxx](../ports/libcxx/README.md)（LLVM 的 libc++），否则自己声明要用的部分。`throw`、`try`、`dynamic_cast`、`typeid`、`-fexceptions`、`-frtti` 都是编译错误。

**和 Go 互调。** Go 只能调用 `extern "C"` 的函数。Go 声明了一个只有 C++ 链接的同名函数时，`goc go` 报错。C++ 里的 `__go_extern` 声明也写在 `extern "C"` 里。

```cpp
#include "goc.h"
template <class T> T twice(T x) { return x + x; }
extern "C" long twice_long(long x) { return twice(x); }
```

```go
func twice_long(x int64) int64
```

**全局构造函数**在它所在 Go 包初始化的最开头运行，早于这个包的任何 Go 包变量初始化和 `init`，晚于它导入的包的全部初始化。一个包里先按 `init_priority` / `constructor(N)` 的优先级，优先级相同按文件名，一个文件里按定义顺序。

**全局析构函数不运行。** 函数内 `static` 的析构、`atexit`、`__attribute__((destructor))` 也不运行。Go 程序结束时不等其它 goroutine，它们可能还在用这些对象。退出前必须做的事由 Go 代码显式调用。

**函数内 `static`** 只初始化一次。别的 goroutine 要用时等初始化完成；等待时挂起的是 goroutine，不占线程。初始化过程中又用到自己是 fatal error。

**`thread_local`（和 C 的 `_Thread_local` / `__thread`）是每个 goroutine 一份。** 地址在这个 goroutine 结束前不变，可以存进堆，可以交给别的 goroutine。新 goroutine 总是从初值开始，看不到以前的 goroutine 留下的值。析构函数在 goroutine 结束**之后的某个时候**、在**另一个** goroutine 上运行，程序结束时可能还没轮到。需要确定的时间时，用 `goc.h` 里的两个函数：

- `goc_tls_finish()`：立刻在当前 goroutine 上析构它自己的全部 `thread_local`（后构造的先析构），然后让它们回到初值，下次使用时重新构造。地址不变。放在 goroutine 的最后调用（Go 里用 `defer`），就得到标准 C++ 线程退出时的行为。
- `goc_tls_reap()`：立刻析构已经结束的 goroutine 留下的 `thread_local`，在当前 goroutine 上运行。别的 goroutine 已经开始运行的析构函数，返回时可能还没做完。

两个都没有 Go 声明，在自己的 `extern "C"` 函数里调用。

**`operator new` / `delete`** 的所有标准形式都有默认实现，纯虚函数桩也有。用户自己定义的优先，对整个程序生效。没有异常，所以普通形式的 `new` 分配失败时程序以 fatal error 结束，`nothrow` 形式返回空指针。

**弱定义和强定义。** 内联函数、模板实例、虚表、inline 变量和 `__attribute__((weak))` 是弱定义，全程序（跨 Go 包）只有一份，地址唯一。

- 有强定义时用强定义，不管它在哪个包，也不管链接顺序。
- 两个包都有强定义，而别的包要用这个名字：编译错误。
- 弱引用没有任何定义：地址是 0。

和 C++ 一样，同一个内联函数在各文件里的定义必须相同，goc 不检查。

### 9.1.1 和标准 C++ 的行为差异

这张表是完整的清单：goc 有意改变、或者做不到的 C++ 行为都在这里。改动 C++ 行为的提交必须同时更新它。「标准」一栏包括 Itanium C++ ABI 和 ELF 平台上的通行做法。

**生命周期**

| 标准 | goc |
|---|---|
| `thread_local` 每个线程一份 | 每个 goroutine 一份。C 的 `_Thread_local` / `__thread` 也一样 |
| `thread_local` 在线程退出时、在该线程上析构 | goroutine 结束之后某时，在另一个 goroutine 上析构；析构期间看到的 `thread_local` 是已结束的那个 goroutine 的。立即析构：`goc_tls_finish()`、`goc_tls_reap()` |
| 主线程的 `thread_local` 在程序退出时析构 | 不析构。程序退出时还没清理的都不析构 |
| 全局对象、函数内 `static` 在程序退出时析构 | 不析构。`__cxa_atexit` 登记的函数、`__attribute__((destructor))` 也不运行；`atexit` 登记的函数只在 C 库移植的 `exit` 里运行 |
| 不同文件的全局构造没有约定顺序 | 有约定：先是被导入的包；一个包里先按优先级，再按文件名 |
| `__attribute__((constructor))` 函数可以收到 `argc, argv, envp`（glibc） | 不传，声明了这些形参时读到的是无意义的值 |
| 函数内 `static` 在初始化时递归用到自己：未定义行为 | fatal error |
| 局部对象总在离开作用域时析构 | Go panic 穿过 C++ 帧时不析构。穿过正在初始化的函数内 `static` 时，它停在「正在初始化」：同一个 goroutine 再用是 fatal error，别的 goroutine 一直等 |

**没有的语言功能**

| 标准 | goc |
|---|---|
| 异常 | 没有。`throw`、`try`、`-fexceptions` 是编译错误 |
| RTTI | 没有。`dynamic_cast`、`typeid`、`-frtti` 是编译错误 |
| `new` 失败抛 `std::bad_alloc`，先调用 `new_handler` | 以 fatal error 结束程序。程序有 `std::get_new_handler` 时（[ports/libcxx](../ports/libcxx/README.md)）先调用它，否则没有 `new_handler`。`nothrow` 形式返回空指针 |
| `main` 是程序入口 | 入口是 Go 的 `main`。`package main` 里不能再定义 C++ 的 `main`（重复定义），改个名字由 Go 调用 |
| 语言版本由编译器决定（clang 19 是 `gnu++17`） | 默认 `gnu++20`，可以用 `-std=` 改 |

**链接**

| 标准 | goc |
|---|---|
| 一个程序里只能有一个同名的强定义，否则链接错误 | 每个 Go 包可以各有一个，各用各的。只有第三个包要用这个名字、或者有它的弱定义时才报错。同一个包里重复仍是错误 |
| 弱定义由链接器挑选 | 由 `goc go` 挑选，结果相同：强的优先，否则全程序一份。手工用 `goc build` 构建时要自己运行 `goc resolve`，漏了会报错 |
| 别名（`__attribute__((alias))`）和原函数地址相同 | 函数别名是另一个函数，地址不同，多一次调用。变量和变参函数的别名和标准一样 |
| `__attribute__((section("x")))` 把定义放进段 `x`，链接器提供 `__start_x` / `__stop_x` | 属性不起作用，没有这两个符号。用段收集对象的写法要改成全局构造函数登记 |
| `visibility` 控制符号是否导出 | 不起作用。没有动态库，别的 Go 包里的 C / C++ 总能引用 |
| `extern thread_local` 的弱引用可以判断是否存在 | 不能，必须有定义 |

**代码生成**

| 标准 | goc |
|---|---|
| `[[clang::musttail]]`、协程的对称转移不增加栈 | 是普通调用，链太长会用完 goroutine 栈 |
| `preserve_most`、`preserve_all`、`preserve_none` 调用约定 | 能编译，按普通 C 约定调用，只影响速度。`ms_abi`、`vectorcall` 等别的约定是编译错误 |
| 局部对象按它的类型对齐 | 地址逃出函数的局部对象如此（它在影子栈上）。地址不逃逸时，amd64 只保证 8 字节，goc 把要求对齐的向量指令换成不要求对齐的；内联汇编不要对这种局部变量用 `movaps` 一类指令 |
| `-fstack-protector`、`-fstack-clash-protection`、`-fomit-frame-pointer`、`-mred-zone` 等改变栈帧的编译参数（C 也一样） | 接受但不起作用：帧的样子由 goroutine 栈决定，溢出由 Go 的栈检查处理 |
| 线程随时可以被抢占（C 也一样） | C 代码只在函数入口让出。不调用函数的循环一直占着处理器；这样的 goroutine 达到 `GOMAXPROCS` 个时，别的 goroutine 不运行，GC 也要等。自旋等待要在循环里调用 `sched_yield` 之类的函数 |
| 协程在挂起前后可以在不同线程上恢复 | 可以在不同 goroutine 上恢复，恢复后看到的是当前 goroutine 的 `thread_local` |

**和指针色有关**（C 也一样）

- 指向局部变量的指针放在 union 里（IR 里那个位置不是指针类型时）、结构体的整数字段里，或者转成整数做过异或、和未知数相减再存进内存，goroutine 栈搬动时不被修正，之后经它读写的是旧栈（§8.4、§8.5）。`std::variant`、`std::optional` 这类 union 里，指针所在的位置在 IR 里通常就是指针类型，会被修正；`long double`、`__int128` 和指针共用的 union 不会。libc++ 的 `std::format` 参数原来就是这样，ports/libcxx 改成了分开的成员。
- 不能把读不准的字放进指针类型的变量：保守地扫描栈（V8 的 cppgc、Boehm GC 这类）时读到的字，要先放在整数（`uintptr_t`）里，确认指向自己的堆之后再转成指针。指针类型的值跨调用活着时，编译器会把它报给 Go 的 GC（它可能是栈指针或 Go 指针），而 goroutine 栈上已经死掉的字可能是一个早已释放的 Go 对象的地址，也可能指向 Go 帧里已经死掉的栈对象；Go 的 GC 见到这样的值会以 `found pointer to free object` 之类的错误退出。ports/v8 为此改了 V8 的 `heap::base::StackVisitor`（`VisitWord`，ports/v8/README.md）。
- 带 `gptr` 成员的对象地址不能逃逸（§3.5、§3.6），否则编译错误。调用它的虚函数，或者在别的文件里定义的成员函数、构造函数，都算逃逸。
- 如果一个文件里完全看不到 `gptr` 成员被读写（全由别的文件填），编译器认不出这种对象：不报错，但里面的 `gptr` 不是 GC 根。

标准库、线程和系统接口的差异由提供它们的移植列出：[ports/libc](../ports/libc/README.md#differences-from-standard-c--c)（musl 和 libc++）。

金测：`test/e2e/cxx*`，lit：`test/lit/Cxx/`。

---

## 10. 声明与定义示例

```c
#include <goc.h>

typedef struct JSObject JSObject;
typedef struct JSContext JSContext;
typedef struct JSRuntime JSRuntime;
typedef struct JSStackFrame JSStackFrame;

typedef struct JSValue {
    int tagged_value;
    cptr<JSObject> pointer;
} JSValue;

cptr<JSObject> js_new_object(cptr<JSContext> ctx);

/* out-param：T* = auto_ptr，可吃栈缓冲或堆缓冲 */
void js_to_int32(cptr<JSContext> ctx, int32_t *pres, JSValue v) {
    int32_t n = /* 按 v.tagged_value 解释 ... */;
    *pres = n;
}

/* v0.3.0：地址逃逸的局部在影子栈上，直接挂进堆字段（QuickJS 原写法） */
void implicit(cptr<JSRuntime> rt) {
    JSStackFrame sf_s;
    JSStackFrame *p = &sf_s;                        // sf_s 在影子栈上，p 是 cptr
    rt->current_stack_frame_ptr = p;                // OK：普通地址；帧返回前须摘下
    rt->current_stack_frame_ptr = NULL;
}

/* 非法：返回栈地址 —— 编译错误（函数返回后栈帧已不存在，无法补救） */
JSStackFrame *bad(void) {
    JSStackFrame sf_s;
    return &sf_s;                                   // ERROR：sptr 逃逸（返回栈指针）
}

/* gptr：独轨；写入 Go 内存自动写屏障 */
void use_go(gptr<GoObj> o, gptr<gptr<GoObj>> slot_on_go_heap) {
    *slot_on_go_heap = o;   // 编译器插入写屏障；o 不可与 cptr/sptr/uptr 混转
}
```

---

## 11. 与「完整 C」的差异清单（速查）

1. union 禁止含指针色。  
2. 指针分色：`cptr` / `sptr` / `uptr` / `auto_ptr`（`T *`）/ `gptr`；**无 `dsptr`**。  
3. 禁止指针↔整数等野转换（除内建）。  
4. 地址会逃出本帧的 C 局部放在每个 goroutine 一条的影子栈上，地址是普通 `cptr`，可以存进堆、全局，可以跨 goroutine（v0.3.0，§3.6）。仍是编译错误的：含 `gptr` 的局部地址逃逸、返回局部的地址、goroutine 栈地址（Go 调用方的 `&local`）存进非栈存储。  
5. `sptr` 的原始指针字不进堆字段；跨 morestack 须 spill 到 stackmap 槽。  
6. `gptr` 独轨：C 帧里进栈图（GC 根），写 Go 内存自动带写屏障；与其它色无隐式转换。  
7. 栈探测用方言 API，不用 C builtin。  
8. `alloca(n)` 降为函数作用域的 `cptr`（§7.2），不是栈上变长帧，也不是 `sptr`。  
9. 函数指针 / 导出 / 虚表 ABI 必须钉死色（禁止 `auto_ptr` / 裸 `T *`）。  
10. `JSValue` 为显式 struct（tag + 色指针字段），**不是** NaN-box scalar；禁止 ptr/double/int union 叠字。
11. `sptr` / `uptr` 绑定所属 goroutine（§8.3）。C 局部不受这条限制（影子栈），持有它们地址的 context 可以交给别的 goroutine。
12. 函数指针有两种：普通 `F *` 是 C 函数的地址；`gofunc(F)`（即 `gptr(F)`）是 Go 的 func 值，调用经 goc 生成的桩，参数和返回值的类型和 `__go_extern` 相同（§8.8）。两者不能互相赋值。现成的 C API 要接收 Go 闭包，用 `cfunc` 在运行时生成普通函数指针（§8.7）。
13. `_Thread_local` / `__thread` 是每个 goroutine 一份，不是每个线程（§9.1）。
14. C++：没有异常和 RTTI，标准库是单独的移植（ports/libcxx）；全局析构不运行；没有尾调用。完整清单在 §9.1.1。

## 12. 术语

上面是合同全文；这里是速查，冲突时以上文为准。无 `dsptr`。

### 指针色

#### cptr
指向非栈对象（C 堆、全局、arena、影子栈上的 C 局部）。不是 Go 堆。直接寻址。不走 Go 写屏障。

#### sptr
指向所属 goroutine 栈上的对象：地址不逃出本帧的 C 局部，或 Go 调用方传来的栈地址。当前是一个机器字，不携带 goroutine 指针。原始指针字只许在寄存器或栈槽里，存进非栈存储是编译错误。换一条 goroutine 再使用是合同错误。

#### uptr
`cptr|sptr` 的编码字，可以放进堆。编译器不再自动产生，只剩显式 API（sptr 部分已废弃）。MSB 为 0 是绝对地址；MSB 为 1 是相对所属 goroutine `g.stack.hi` 的 int64 偏移，`abs = stack.hi + stored`。不能直接解引用。只能在所属 goroutine 上解码：栈地址带 30 位的所属标签，在别的 goroutine 上解码会 FATAL（§8.3；`_hi` API 编的字不带标签）。持有它的 context 不能交给另一条 goroutine。

#### auto_ptr
推断色。`T *` 就是它。指向地址不逃逸的局部时收成 `sptr`；指向的局部地址会逃逸时，那个局部在影子栈上，收成 `cptr`。

#### gptr
指向 Go 内存（Go 堆、Go 全局）。与其它色没有隐式转换。C 帧里的活值进栈图（GC 根）；写入 Go 内存走写屏障。允许对象内的内部指针算术。

#### gofunc
`gofunc(F)` = `gptr(F)`，`F` 是函数类型：Go 的 func 值（闭包、方法值、函数）。C 像函数指针一样调用它，goc 改成调用按签名生成的桩，桩把值放进 Go 的闭包上下文寄存器后间接调用。只按声明识别。合同见 §8.8。

### 栈

#### morestack
栈不够或需要抢占时调用的运行时入口。返回后从函数入口重跑 prologue，不是从调用点继续。

#### stack.hi / stack.lo
当前 `g` 的栈界。amd64 上 `g` 在 `FS:-8`，`stack.lo` 在 `g+0`，`stack.hi` 在 `g+8`。

#### safepoint
可能停顿的点（调用、morestack）。此处仍活的栈指针必须能被 stackmap 或帧地址重算找到，否则搬栈会漏改。

#### NOSPLIT
静态栈预算内不触发 morestack。超过预算由链接器拒绝。

#### 影子栈（shadow stack）
每个 goroutine 一条、不随搬栈移动的 C 帧内存，就是 `goc_dynalloc` 的池（[design/runtime.md](design/runtime.md) §5）。地址会逃出本帧的 C 局部放在这里，地址是 `cptr`，帧返回时释放。没有开关，上限用 `--shadow-stack-max` 设。合同见 §3.6、§8.3，设计见 [design/shadow-stack.md](design/shadow-stack.md)。

#### alloca
源码里的 `alloca(n)` 和 VLA。着色前降成 `goc_dynalloc`，结果是 `cptr`；`alloca` 活到函数返回，VLA 活到作用域结束。不是 goroutine 栈上的变长帧。合同见 §7.2。

#### goc_dynalloc / goc_dynrelease / goc_dynsave / goc_dynrestore
`alloca` 和 VLA 的降级 API（后两个是 VLA 作用域）。`scope` 是函数水位。`--fast-stack-alloca` 时每个 goroutine 用自己的分段 bump pool；否则每个 goroutine 一条 `malloc` / `free` 块链（[design/runtime.md](design/runtime.md) §5）。函数体由 `goc-uptr-inline` 给出。失败是 FATAL（`goc FATAL uptr: …` 后 trap），不返回 `NULL`。

### ABI

#### ABIInternal
Go 编译器生成代码的寄存器约定。goc 给每个 Go 能调用的 C 函数生成 thunk（§8.2），函数体仍是 C 的调用约定。

#### ABI0
参数和结果在栈上。C 侧 SysV 入口用这个。

#### SysV
Linux amd64 的 C 调用约定。goc 函数体按这个生成；Go 调用经 thunk 进入。

### 产物

#### goobj
Go 链接器接受的目标文件，带 pclntab、FUNCDATA、PCDATA。转换器（`internal/convert`）从 `.gocobj` 的表生成它。

#### FUNCDATA / PCDATA
函数级指针 bitmap，以及随 PC 变化的 stackmap 索引。搬栈时运行时用它们找活指针。
