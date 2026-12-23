# 目标文件、转换与 Go 链接

[← 代码生成](codegen.md) · [ARCHITECTURE](../../ARCHITECTURE.md) · [运行时 →](runtime.md)

## 1. 为什么要有 `.gocobj` 这一层

Go 链接器只吃 goobj。goobj 的编码随 Go 版本变，而 LLVM 只会写 ELF。goc 的分工是：

- **LLVM 一侧**（goc-llc + llvm-mc）产出所有和机器相关的东西：指令、重定位、pc 表（SP_DELTA、UNSAFE_POINT）、栈图。写成一个 ELF 加若干 `.goc.*` 段，即 `.gocobj`。**除了 header 里的 ABI profile 名，`.gocobj` 与 Go 版本无关。**
- **Go 一侧**（`internal/convert`）只做查表翻译：不解码也不生成任何指令，只决定每个名字在 Go 里叫什么、是什么 ABI，以及 ELF 重定位对应哪个 Go 重定位类型。

权威格式：[gocobj-format.md](gocobj-format.md)（当前 1.4）。读写库：`internal/gocobj/`。查看：`goc tool objdump dump|verify FILE`。金样：`test/gocobj/v1.0/`。

## 2. 格式摘要

编码规则：小端；`uleb`/`sleb` 是 LEB128；`strref` 是 `.goc.strtab` 的字节偏移；**符号按名字引用**（MC 写文件时才分配 ELF 符号号）；
除 header 和 strtab 外每个段都是 `uleb length + 内容` 的记录列表，读者可以跳过不认识的尾部字段（minor 版本可以追加字段）。

| 段 | 每条记录 | 要点 |
|---|---|---|
| `.goc.header` | 定长 28 字节 | magic `GOCOBJ\0\0`、major=1、minor、arch（1 amd64 / 2 arm64）、flags bit0 `stack_checks_in_code`、ABI profile、producer |
| `.goc.strtab` | 字符串池 | 不是记录列表 |
| `.goc.files` | 一个源文件 | 记录 0 是本 TU；1.4 起包含行表和内联用到的头文件 |
| `.goc.funcs` | 一个 Go 可见函数 | `text_size`、`frame_size`、`arg_size`、`abi`（0 ABI0 / 1 ABIInternal）、`kind`（1 = ABI wrapper）、`flags`（bit0 needs_stack_check、1 leaf、2 nosplit、3 has_frame_pointer、4 unsafe_entry、5 internal、6 有 sptr、7 sysv_ptr_regs 未建模）、`file`、`start_line`、指向 pcvalue/gcmaps/inltree 记录的偏移、`sysv_ptr_regs`、`sptr_slots`（`BP - off` 的槽偏移） |
| `.goc.relocs` | 一个函数内重定位 | kind：1 CALL、2 CALL_INDIRECT_MARK、3 PCREL、4 ADDR_ABS、5 FUNC_ADDR、6 DATA_ADDR、7 TLS_G、8 GOT_PCREL、9 JMP_TAILCALL、10 ARM64_ADRP_ADD、11 ARM64_CALL26；flags bit0 safepoint_call |
| `.goc.stackmaps` | 一个 LLVM STACKMAP | `.llvm_stackmaps` v3 的位置编码（1 Register、2 Direct、3 Indirect、4 Constant；`reg` 是 DWARF 号）。转换器用 gcmaps，这里留给 verify 和调试 |
| `.goc.gcmaps` | 一个函数 | `nargs_bits`、`nlocals_bits`，每个 safepoint：返回地址 pc、args 位图、locals 位图 |
| `.goc.pcvalue` | 一个函数 | 若干表，kind：1 SP_DELTA、2 FILE、3 LINE、4 UNSAFE_POINT、5 INL_INDEX、6 STACKMAP_INDEX；存原值，Go 的差分编码由转换器做 |
| `.goc.inltree` | 一个函数的内联树 | `parent`、调用点 file/line、被内联函数名、`parent_pc`、`start_line` |
| `.goc.wrappers` | 一个 ABI wrapper | `from_abi`/`to_abi`（0 ABI0、1 ABIInternal、2 C）、morestack 路径上寄存器参数溢出到哪、栈上指针参数偏移 |
| `.goc.data` | 一个数据符号 | 大小、对齐、flags（rodata/noptr/local/dupok）、指针位图 |

ELF 自带的重定位仍然有效，只作交叉检查。[walkthrough.md](walkthrough.md) §2.5 / §3.4 有 `goc tool objdump dump` 的真实输出。

## 3. 转换器：`internal/convert`（`goc tool convert`）

```
goc tool convert -in foo.gocobj -o foo.goobj [-p main] [-symabis foo.symabis] [-goarch arm64]
goc tool convert -print-profile -goarch arm64     # 这个 Go 对应的 ABI profile
goc tool convert -version                          # 写出的对象头里的 Go 版本
```

**一个转换器覆盖所有支持的 Go 版本**：它按 `go env GOVERSION`（或 `-goversion`、`-go-meta file.json`）选用 `internal/gometa` 里该版本的事实，用自己的 writer `internal/goobj` 写对象；文件头一行向同一个 Go 的 `go tool asm` 探测并缓存。`goc build` 在进程内调用它，没有单独的二进制。设计和版本差异见 [go-versions.md](go-versions.md)。

`main.go` 的流程：
1. `gocobj.Open` + `gocobj.Verify`，有错就停。
2. header 里的 profile 必须与这个 Go 的 profile **事实相同**（`gocobj.SameFacts`；`go1.24-amd64` 是 `goabi1-amd64` 的旧名）。
3. header 的 `stack_checks_in_code` 必须为 1（后端必须已经发出栈检查）。没有函数的文件（只有数据）不查。
4. `newConverter` → `write`；`-symabis` 时写出 `def <pkg>.<name> ABI0|ABIInternal` 行。

分文件：

| 文件 | 内容 |
|---|---|
| `convert.go` | 名字解析：`tuTag`（内部 C 名加 TU 标签）、`resolveCName`（`.impl` / `.goabi` / `@plt` 约定）、`resolveTarget`（ELF 重定位 → Go 符号 + 偏移；PC 相对形式去掉 −4，因为 Go 的 `R_PCREL`/`R_CALL` 自己减字段宽度）、`gotSlot`、`-libcall-impl`（`goc build --libcall-impl`）、`textSecs`/`sortedKeys`（按段号排序遍历，保证输出确定） |
| `data.go` | 数据段 → 数据符号；`setAlign`：Go 链接器只按大小对齐，最多 32 字节，要求更高的（`alignas(64)`）写进符号的对齐字段 |
| `weak.go` | 弱定义和弱引用：`goc.weak.*` 符号、`DUPOK`、`-extern-pkg` 的三种取值（[cxx.md](cxx.md) §3） |
| `pctab.go` | pcvalue → Go 的 pctab 编码；gcmaps → `gclocals.*` 符号和 `PCDATA_StackMapIndex` |
| `write.go` | 用 `internal/goobj` 写 goobj；为每个 `.goc.files` 建文件表 |
| `header.go` | `go env` 与对象头探测（`go tool asm` 汇编空文件，按 `go env` 输出缓存） |
| `arm64.go` | arm64 重定位：ADRP+低 12 位配对；GOT 引用改成读转换器自己建的一个字（Go 的 `R_ARM64_GOTPCREL` 只接受动态库符号） |
| `relocmap.go` | ELF → Go 重定位映射（下节），与版本无关 |

## 4. `relocmap.go`：按名字引用的映射

| 字段 | 值（都是 `objabi`/`abi` 的常量名，数字来自 `internal/gometa` 中该版本的 `relocs`/`abi`） |
|---|---|
| `X86Text` | `R_X86_64_PC32`/`PLT32` → `R_PCREL`，`R_X86_64_32`/`32S` → `R_ADDR` |
| `X86Call` | `R_CALL`（`.goc.relocs` 标为调用的 PC 相对字段） |
| `X86Data` | `R_X86_64_64` → `{R_ADDR, 8}` 等 |
| `A64Call` / `A64Page` / `A64PagePair` / `A64Lo12` / `A64Data` | `R_CALLARM64`、`R_ARM64_PCREL`、`R_ADDRARM64`、`R_ARM64_PCREL_LDST{8,16,32,64}`、`R_ARM64_LDST*`… |
| `FuncdataArgs` / `FuncdataLocals` / `PcdataStackMapIndex` | `abi.FUNCDATA_ArgsPointerMaps`、`abi.FUNCDATA_LocalsPointerMaps`、`abi.PCDATA_StackMapIndex` |

profile 由 `profileFor` 用该版本的 `abi`/`arch` 事实匹配 `gocobj.Profiles()` 得出（优先 `goabi*` 名）。各版本 writer 行为的差异（内容哈希、Linkname 标志、对齐、DWARF5 addrx）由事实文件的 `writer`/`dwarf` 字段驱动，见 [go-versions.md](go-versions.md) §12。

## 5. 接进 `go build`：`goc toolexec`

`goc go` 用 `go build -a -toolexec "goc toolexec -pkg P a.goobj b.goobj [-pkg Q c.goobj …] --"`（`cmd/goc/toolexec.go`）。Go 每调用一个工具都先经过它：

| 工具 | 做什么 |
|---|---|
| `asm`（带 `-gensymabis`，且 `-p` 是我们的包） | 先跑原工具，再往输出的 symabis 文件追加每个对象旁边的 `foo.symabis`。asm 只扫描 `.s` 文件，不知道 goobj 里有哪些 TEXT |
| `compile`（`-p` 是我们的包） | 有全局构造函数时先写 `goc_cxx_hooks.go`，放在其它 `.go` 文件前面（`cmd/goc/hooks.go`，[cxx.md](cxx.md) §4）；再跑原工具，再用 `pack r` 把每个 `.goobj` 追加进包归档 `_pkg_.a`。成员名改成 `.o`：Go 链接器只加载名字以 `.o` 或 `.syso` 结尾的成员 |
| 其它 | 原样 `exec` |

「我们的包」是某个 `-pkg` 组（`goc go` 传 `main` 或导入路径），其它包不碰。每个 `-pkg` 开始一组，后面跟这个包的对象；第一个 `-pkg` 之前的对象属于 `main`。

`goc go DIR` 不只编译 DIR：`go list -deps` 列出 DIR 和它导入的包（标准库除外），其中的 goc 包都用自己的导入路径编译，各自打进自己的归档。主模块里带 C 或 C++ 文件（`*.c`、`*.cc`、`*.cpp`、`*.cxx`）的包都是 goc 包；其它模块里的包要带这样的文件、而且没有任何 `.go` 文件（不论构建约束）`import "C"` 才算——和 cgo 文件放在一起的 `.c` 是写给 cgo 的（`goc go` 用 `CGO_ENABLED=0` 构建，走它的纯 Go 版本），而没有 cgo 的包带 `.c` 时普通 `go build` 会拒绝，这样的包只能由 goc 构建。模块缓存是只读的，`goc go` 没法在里面写 `goc_marker_<arch>.s`，所以作为模块发布的 goc 包要自带每个目标架构的汇编文件（内容同 `goc_marker_<arch>.s`；名字可以不同，`.gitignore` 常把 `goc_marker_*.s` 排除掉），缺了就报错并给出要补的文件名（`test/e2e/extmod`：依赖模块经 `replace` 引入，测试时设成只读）。C 只有一个全局命名空间，goc 的符号却带包前缀：第一遍编译后，goc 从各包的 `.gocobj`（ELF）读出定义的全局符号和用到但没定义的符号；某个包用到的 C 符号如果由另一个包定义，就带上 `-extern-pkg name=包` 把这个对象重新转换一遍（`pipeline.Resolve`，只跑转换器，不重新编译；参数记在 `foo.convert`，结果记在 `foo.resolved`），转换器把这些名字解析到定义它的包。弱定义也在这一步决定归谁（[cxx.md](cxx.md) §3）。被用到的符号有两个包定义时报错，和 C 链接时的重复定义一样。各包自己定义、只在本包里用的同名符号互不影响（`test/e2e/multipkg`）。

两遍之后，如果某个包的 C 用到 `memcpy`、`memmove`、`memset`、`memcmp`、`bcmp`，而没有包定义它，`goc go` 把 `cmd/goc/memops/memops.c`（嵌在 goc 里）中对应的函数编进这个包。clang 会自己生成这些调用（几百字节以上的结构体赋值和初始化），所以没有 libc 的 C 也得有它们（`test/e2e/memops`）。

第一遍编译每个包之后，`lower.CheckGoDecls`（`internal/lower/godecl.go`）核对包里没有函数体的 Go 声明：用 `go/types` 求出类型（不加载别的包，用到它们的声明跳过），按 ABIInternal 算出位置，和 thunk 的 Go 侧（`foo.goabi.json`，`pipeline.Options.GoABI`）比较。不核对的话，写错的声明能链接，运行时传的是垃圾。规则见 [language.md](../language.md) §8.2，用例 `test/e2e/godecl`。直接用 `goc build` 加 `go build -toolexec` 时没有这两步。跨包符号、弱定义和 C++ 运行时要自己运行 `goc resolve -pkg P a.goobj … [-pkg Q …]`，它就地改写对象；漏了时 `goc toolexec` 报错（`test/e2e/cxx_cases.sh` 的 `case_cxxbuild`）。

**第二个名字。** 变量和变参函数的别名（`__attribute__((alias))`）在 ELF 里是同一地址的两个符号，Go 对象做不到，所以所有引用都改成指向第一个名字：定义别名的对象由转换器改（`internal/convert/alias.go`），别的对象由 `goc resolve` 改（`-extern-pkg NAME=包#第一个名字`）。弱别名遇到另一个对象里的强定义时让位（`test/e2e/alias`）。其它函数别名由 `goc-cxx` 变成调用原函数的函数。

**很多对象。** `ports/` 里的库有上千个对象，给许多程序共用：`goc resolve --out DIR` 不改输入，把改写过的对象写进 DIR（没改的是符号链接），并写一份 `DIR/objects`；`-objects FILE` 在 `goc resolve` 和 `goc toolexec` 里代表 FILE 中的全部参数，因为一个 `-toolexec` 参数最长 128 KiB（Linux），而 Go 不接受 `@FILE`。编译按内容缓存在 `ports/tools/gocbuild.py`；测试套件里几千个小程序共用一次编好的 Go 包，在 `ports/tools/session.py`。

`goc go` 还写 `goc_marker_<arch>.s`：Go 只有在包里有汇编文件时才接受无函数体的 Go 声明；声明本身由 symabis 里的 ABIInternal 定义满足，所以不生成 ABI 包装。

## 6. Go 版本耦合点（升级 Go 时要看的地方）

| # | 位置 | 内容 |
|---|---|---|
| 1 | `llvm/include/Goc/AbiProfiles.def` | g 寄存器、`stackguard0` 偏移、StackSmall/StackBig、morestack 名、ABIInternal 整数 / 浮点参数寄存器 |
| 2 | `internal/gocobj/abi.go` | 上表的 Go 副本，`TestProfilesMatchDef` 保证两者一致 |
| 3 | `cmd/goc-gometa` | 从 GOROOT 读出事实；其 `reviewed.go` 登记 `internal/goobj` 复刻的 Go 函数指纹，未登记的指纹会报错 |
| 4 | `internal/gometa/data/go1.X.json`、`internal/goobj/` | 各版本事实（CI 检查与解析器输出一致）与据此写对象的 writer |
| 5 | `internal/lower/goabi_x86.go`、`goabi_a64.go` | thunk 按 Go 1.24 ABIInternal 生成（生成文件的首行就写着 `Go 1.24 ABIInternal -> SysV entry thunks`）：参数寄存器分配、X15 清零、溢出区 |
| 6 | `llvm/lib/Target/X86/GocX86StackCheck.cpp`、`GocAArch64StackCheck.cpp` | g 的取法（`FS:-8` / X28）、morestack 的寄存器约定（R14 装 g、X3 装返回地址） |
| 7 | `SMUptrInline.cpp`（`tlsGWord`） | `g.stack.lo` 在 `g+0`、`g.stack.hi` 在 `g+8` |
| 8 | `llvm/lib/Target/AArch64/GocAArch64Frame.cpp` | Go arm64 帧布局：LR 在 `0(RSP)` |
| 9 | `UNSAFE_POINT` 的取值 | −1 safe / −2 unsafe（Go 的 `abi.UnsafePointSafe`/`Unsafe`），在 GocObjTables 里产生 |
| 10 | `cmd/goc/toolexec.go` | 依赖 `go build -toolexec` 调 `asm -gensymabis` / `compile` 的参数形状；`pack` 不在 GOTOOLDIR 时（1.25+）用 `go tool pack` |
| 11 | `.github/workflows/ci.yml` | 矩阵：go 1.18.x–1.27.x 共 10 个版本，全部必过 |

## 7. 符号命名约定（从产物里观察到的）

以 `call.c`、`-p main` 为例（`go tool nm`）：

| 符号 | 是什么 |
|---|---|
| `main.bump` | Go ABIInternal 入口（thunk，`kind=1`），symabis `def main.bump ABIInternal` |
| `main.bump.impl` | C 本体（SysV），symabis `def main.bump.impl ABI0` |
| `gclocals.goc.main.bump.impl.args` / `.locals` | 栈图位图（R 只读数据） |
| `main.bump.impl.arginfo0` 等（U） | 引用了但这个对象没定义的辅助符号 |
| `main._ZN1A3getEv` | C++ 链接的函数：没有 `.impl` 和 thunk |
| `goc.weak.NAME`、`goc.weak.NAME.impl` | 弱定义，`DUPOK`，全程序一份（[cxx.md](cxx.md) §3） |
| `gclocals.goc.sha256.…` | 弱函数的栈图，按内容命名 |
| `goc.data.<包>.<文件>…`、`goc.got.<包>.<文件>…` | 数据段副本、转换器建的 GOT 字 |

C 对 C 的调用直接 `call fill.impl`（SysV 到 SysV），不经过 thunk。
