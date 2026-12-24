# 贡献指南：测试与扩展

[ARCHITECTURE](../ARCHITECTURE.md) · [roadmap](roadmap.md)

改动的原则见根目录 [CONTRIBUTING.md](../CONTRIBUTING.md)。这篇讲测试怎么跑、改哪里。

## 1. 测试

所有测试在 `test/`（目录说明见 [test/README.md](../test/README.md)）；Go 单元测试按 Go 的要求放在包旁边；构建输出在 `build/test/`。QuickJS 在 `ports/quickjs/`（CI 只跑 QuickJS-ng 的冒烟，见下），跑分在 `bench/`，不在 CI 里。

| 目录 | 测什么 | 入口 |
|---|---|---|
| `test/lit/Sema/` | 打过补丁的 clang 的颜色规则（Sema 报错与通过的用例） | `test/lit/run.sh`（需要 `lit`；CI 固定 `lit==23.1.3`） |
| `test/lit/ColorEscape/` | `goc-color-escape`：C 和 IR 输入的期望颜色、报错、uptr 往返可执行文件（含 5 种错 tag 的 SIGILL）、颜色报表 | 同上 |
| `test/lit/Cxx/` | `goc-cxx`：弱链接、全局构造、`thread_local`、异常报错、`musttail`；弱函数的影子栈分类 | 同上 |
| `test/lit/StackMap/`、`test/lit/CodeGen/` | `goc-name-blocks`、`goc-stackmap` 的重算；goc-llc 的 x86 栈检查和 arm64 帧 | 同上 |
| `test/gocobj/` | `.gocobj` 格式金样（`v1.0/valid.gocobj` + `bad-*`），`gen/` 重新生成 | `go test ./internal/gocobj/` |
| `test/e2e/` | C 经 `bin/goc` 进 Go 程序再运行：`realbody` `repro` `goabi` `go_extern` `go_extern_abi` `go_extern_gc` `callback` `gofunc` `sret` `gostruct` `stalearg` `godecl` `memops` `sptrstore` `stackstore` `stackmove` `crossg` `shadowstack` `gptr` `outfield` `taint` `fault` `panic` `extmod` `multipkg` `alias` `stress` `retptr` `stackptr` `dynpool` `poolpanic` `poolgo` `poolseg` `vla` `varargs` `manyfuncs` `lines` `cpuprof`，C++ 的 `cxx` `cxxinit` `cxxguard` `cxxtls` `cxxnew` `cxxodr` `cxxcoro` `cxxerr` `cxxbuild`（`test/e2e/cxx_cases.sh`；设了 `ELFUSE` 时还在 macOS 上跑 linux/amd64 和 linux/arm64），以及 qemu 下的 `arm64` `arm64-stress` `arm64-retptr` `arm64-stackargs` `arm64-go_extern` `arm64-go_extern_abi` `arm64-go_extern_gc` `arm64-callback` `arm64-gofunc` `arm64-sret` `arm64-gostruct` `arm64-stalearg` `arm64-memops` `arm64-sptrstore` `arm64-crossg` `arm64-gptr` `arm64-outfield` `arm64-taint` `arm64-fault` `arm64-panic` `arm64-extmod` `arm64-multipkg` `arm64-stackptr` `arm64-dynpool` `arm64-poolpanic` `arm64-poolgo` `arm64-poolseg` `arm64-vla` | `test/e2e/run.sh [用例...]`（`ARM64_REQUIRE_QEMU=1` 时缺 qemu 算失败） |

`scripts/ci-test.sh` 按顺序跑：

```
file sizes      ./scripts/check-file-size.sh          # cmd internal llvm clang scripts ports bench examples include 下单文件 800 行，无例外（testdata/ 不查）
goc check       bin/goc check
lit             ./test/lit/run.sh
e2e             ./test/e2e/run.sh
go unit tests   go test ./internal/... ./cmd/...
gocobj goldens  bin/goc tool objdump verify test/gocobj/v1.0/valid.gocobj
```

GitHub Actions：

- `toolchain.yml`（可复用）：编打补丁的 clang（`scripts/build-clang.sh --slim`）和 goc 的 pass，分两个缓存键。clang 的键只看 `clang/patches`、`clang/sema` 和 `build-clang.sh`，不中时借 ccache 重编（冷编约 1.5 小时）；pass 的键再加上 `llvm/**` 和 `build-passes.sh`。
- `ci.yml`：每次推送和 PR。先调 `toolchain.yml`；再在 10 个 Go 版本（1.18–1.27）上跑 `ARM64_REQUIRE_QEMU=1 GOC_REQUIRE_LIT=1 ./scripts/ci-test.sh`（装 `qemu-user`、arm64 交叉头文件、`llvm-19-tools`），每个 job 还检查 `cmd/goc-gometa` 从该 GOROOT 读出的事实与 `internal/gometa/data` 一致；`qjs-smoke` 下载 QuickJS-ng 0.17.0（校验 sha256），跑 `ports/quickjs/build.sh`（含搬栈冒烟）和 `cli_tests.py`；`qjs-smoke-arm64` 在同一台 amd64 runner 上用缓存的工具链交叉编译 linux/arm64（`GOARCH=arm64`，cgo 链接用 `aarch64-linux-gnu-gcc`），在 qemu-aarch64 下跑同样两步。所有 job 固定在 `ubuntu-24.04`：26.04 没有 LLVM 19 的软件包。
  - 持续搬栈的 runtime（`GOC_STACK_MOVE=1`）另跑一遍 e2e：amd64 用例在 go1.25 的 job 里；`arm64-*` 用例在单独的 `stackmove-arm64` job 里，交叉编译后用 qemu 运行。
- `release.yml`：打 `v*` tag 时调同一个 `toolchain.yml`，跑 `ci-test.sh`，打包，解开压缩包跑 `goc check`，再发布。手动触发（workflow_dispatch）是演练：同样构建、测试、打包和检查，压缩包留作 artifact，不发布。

### 本地常用

```bash
./scripts/build-passes.sh                       # 已构建就跳过；GOC_REBUILD_PASSES=1 强制
(cd build/llvm && ninja)                        # 改了 llvm/ 下的 C++ 后增量重编
go build -o bin/goc ./cmd/goc                   # 改了 Go 代码（test/lib.sh 也会重编）
./test/lit/run.sh                               # 改 pass 后最快的反馈
./test/e2e/run.sh goabi stress                  # 只跑几个 e2e 用例
./test/e2e/run.sh -j 8                          # 全部 e2e，8 组并行（X 和 arm64-X 同组串行）
bin/goc build x.c -o out/x.goobj -O3 --keep-tmp=/tmp/k   # 看每一步 IR
bin/goc tool objdump dump out/x.gocobj          # 看表
bin/goc tool objdump diff a.goobj b.goobj       # 改转换器前后对比
./scripts/ci-test.sh                            # 提交前
```

## 2. 改了编译路径之后：QuickJS

改 pass、goc-llc、`internal/lower` 或转换器之后，除了 CI（只有 ng 的冒烟），还要在 QuickJS 上完整核对（引擎源码按 [third_party/README.md](../third_party/README.md) 放好）：

```bash
ports/quickjs/build.sh && ports/quickjs/build.sh --flavor bellard
ports/quickjs/tests/test262.py --test262 DIR --engine "goc-ng=build/qjs/qjscli --script" --engine goc-bellard=build/qjs-bellard/qjscli
ports/quickjs/tests/official.py --tests BELLARD/tests --engine goc-ng=build/qjs/qjscli
ports/quickjs/tests/cli_tests.py
```

期望值：test262 抽样 goc-ng 1502/1526、goc-bellard 1501/1526；官方测试 73/77、77/77；cli_tests 116/116，失败清单与改动前相同。性能用 `bench/all.sh` 的 V8 套件（见 [benchmark/README.md](benchmark/README.md)）。

## 3. 加一个新 Go 版本（例：go1.28）

详见 [design/go-versions.md](design/go-versions.md) §8。通常只需要：

1. 用新 Go 运行 `GOTOOLCHAIN=local go run ./cmd/goc-gometa -o internal/gometa/data/go1.28.json`，在 CI 矩阵里加上新版本，本地跑 `./scripts/ci-test.sh`。
2. 如果转换器报 “has ABI facts no goc profile states”：说明 ABI 事实变了，在 `llvm/include/Goc/AbiProfiles.def` 和 `internal/gocobj/abi.go` 加 `goabi2-*`，并修改用到它的后端代码。
3. 如果 `goc-gometa` 报某个函数的指纹未登记（Go 的 writer 行为可能变了）：读懂改动，必要时改 `internal/goobj` 并在 schema 里加字段，用 `goc tool objdump diff` 和链接测试核对后，把指纹加进 `cmd/goc-gometa/reviewed.go`。
4. 检查 thunk（`internal/lower/goabi_x86.go`、`goabi_a64.go`）和 `goc toolexec` 是否仍然适用。
5. 在 [design/go-versions.md](design/go-versions.md) §11 里补上新版本的差异。

## 4. 加一个新 IR pass

1. 代码：只读分析放 `llvm/lib/Analysis/<家族>/`，改写放 `llvm/lib/Transforms/<家族>/`；家族内共享状态放 `llvm/include/Goc/Internal/`，对外入口放 `llvm/include/Goc/`。单文件不超过 800 行。
2. 构建：把 `.cpp` 加进 `llvm/CMakeLists.txt` 的 `GocCore`（`OBJECT` 库，链进 `GocPasses` 模块）。
3. 注册：函数级 pass 加到 `GocStackMap.cpp` 的 `goc::parseStackMapPass`（或仿照它写一个新的回调）；模块级加到 `llvm/lib/Plugin/GocPasses.cpp` 的 `registerPipelineParsingCallback`。需要在 `-O0` 也跑的 pass 写 `static bool isRequired() { return true; }`。
4. 接进流水线：在 `internal/pipeline/pipeline.go` 的 `frontend` 里加一步 `b.opt("你的pass", …)`（注意相对 O3 / `goc-stackmap` 的位置：会内联或改调用约定的必须在栈图之前，记录栈图的之后不能再内联）。`-O0` 也要跑的，看 `backend` 里补跑 `goc-stackmap` 的分支。
5. 跨 pass 传递槽身份用 metadata（`llvm/include/Goc/SlotMD.h`），不要用值名。新 metadata kind 要在 pass 开头先 `getMDKindID` 注册，保证输出 IR 确定（参见 `runColorEscape`）。
6. 测试：`test/lit/<家族>/x.ll`，`; RUN: %opt-goc -passes=你的pass -S %s -o - | FileCheck %s`（替换在 `test/lit/lit.cfg.py`：`%opt-goc`、`%goc-color-escape`、`%goc-llc`）。端到端行为加到对应 `test/e2e/*`。
7. `(cd build/llvm && ninja)`，`./test/lit/run.sh`，`./scripts/ci-test.sh`；涉及代码生成的改动还应该跑 `test/e2e/run.sh repro`、`GOC_STACK_MOVE=1 test/e2e/run.sh -j 6` 和 QuickJS（第 2 节）。

## 5. 加一个新机器 pass

1. 架构无关放 `llvm/lib/CodeGen/`，架构相关放 `llvm/lib/Target/<Arch>/`，表相关放 `llvm/lib/Object/`。
2. 在 `llvm/include/Goc/MachinePasses.h` 声明工厂函数（`llvm::MachineFunctionPass *createXxxPass();`）。
3. 把 `.cpp` 加进 `llvm/CMakeLists.txt` 的 `goc-llc` 可执行目标。
4. 在 `llvm/tools/goc-llc/goc_llc.cpp` 的 `main` 里 `PM.add(...)`，位置决定它看到什么：`addMachinePasses()` 之前（PEI 前）、之后（post-RA），`GocObjTables` 必须保持最后。
5. 如果它改变指令位置或 SP，记得同步 `FuncStackInfo` / 表输出，否则 pcsp 会错。
6. lit 测试放 `test/lit/CodeGen/`，用 `%goc-llc`。

## 6. 加一个新架构

现有两个架构的差别都集中在下面这些点上。新架构（例：riscv64）要逐项补：

| # | 位置 | 要做什么 |
|---|---|---|
| 1 | `AbiProfiles.def` + `internal/gocobj/abi.go` | 新 profile（g 寄存器、偏移、morestack、参数寄存器） |
| 2 | `llvm/lib/Target/<Arch>/Goc<Arch>StackCheck.cpp` | 实现 `StackCheckTarget`（`emitCheck`、`emitStub`、`stubSlots`、`emitTrap`），在 `StackCheck.h` 加工厂；AArch64 版约 200 行，按名字查 opcode，不依赖私有头文件 |
| 3 | `goc_llc.cpp` | 按 `Triple` 选钩子和 profile；帧地址修复（x86 和 arm64 各有一份） |
| 4 | Go 帧布局 | 返回地址在哪、帧指针链怎么存（arm64 需要 `GocA64CallFrame`/`GocA64SaveLR`） |
| 5 | `GocObjTables` | 调用重定位记在哪、addend 是多少 |
| 6 | `.gocobj` header | arch 编号（现在 1 amd64、2 arm64），`internal/gocobj/format.go` 和 [design/gocobj-format.md](design/gocobj-format.md) |
| 7 | `internal/convert` | 加该架构的重定位映射（参照 `arm64.go`） |
| 8 | `internal/lower/goabi_<arch>.go` | Go ABIInternal → C 调用约定的 thunk |
| 9 | `SMUptrInline.cpp` `tlsGWord`、`uptrFatal` | 怎么读 g、FATAL 的系统调用 |
| 10 | `cmd/goc/flags.go`、`internal/pipeline` | `--arch` 的取值、clang 目标参数、llc 参数（`llcArgs`）、`llvm-mc` triple |
| 11 | `cfunc/template_<arch>.s`、`cfunc/adapter_<arch>.s`、`cfunc/callgo_<arch>.s`、`cfunc/abi_<arch>.go`、`cfunc/tramp_<arch>.go` | 跳板槽的机器码和块大小、adapter 保存的参数寄存器和 callee-saved 寄存器、C 调用约定的分类（`classifyC`）、Go ABIInternal 的寄存器（`callGo`、`goIntRegs`） |
| 12 | `internal/lower/go_extern.go` | `__go_extern` stub 的寄存器搬运和 callee-saved 保存；`gofunc` 桩用的闭包上下文寄存器（amd64 DX、arm64 R26）和一个不是参数的临时寄存器 |
| 13 | `test/e2e/<arch>*` + CI | qemu 运行 |

注意 `goc-llc` 编 x86 部分时用到 LLVM X86 的私有头文件（`llvm/CMakeLists.txt` 的 `GOC_X86_SRC`/`GOC_X86_BUILD`），新架构尽量走 AArch64 钩子的「按名字查表」方式。

## 7. 已知缺口

来自代码和 [roadmap.md](roadmap.md)：

1. **goroutine 栈地址不能留着，也不能跨 goroutine**：C 局部的地址不受限（影子栈，[design/shadow-stack.md](design/shadow-stack.md)）；Go 调用方传来的栈地址（`sptr`）只在这次调用里有效，存进堆或全局是编译错误。含 `gptr` 的局部地址不能逃逸（影子栈不被 GC 扫描）。按 `cptr` 推出来的裸 `T *` 收到 Go 栈地址时编译器看不出来，调试时用 `--check-stack-stores` 在运行时查（[language.md](language.md) §8.5）。显式 `_hi` uptr API（已废弃）的字不检查所属 goroutine（[design/runtime.md](design/runtime.md) §4.1）。
2. **C 调 Go**：`__go_extern` stub（标量、string、切片、接口、按值结构体、sret）和非 main 包里的 C（含跨包调用）已落地。指针过边合同与 panic 语义见 [language.md](language.md) §8.5–8.6；剩余问题见 roadmap。
3. **做过任意整数运算的栈地址**：寄存器和溢出槽里的 tainted 值（`p - x`、`p ^ k`）按区间平移（[design/codegen.md](design/codegen.md) §5），只在旧栈内的才改；以整数存在内存里的栈地址，只有 `uintptr_t` 局部变量 / 小数组、且每次写入都是地址本身（加减小常数、低位打标记、向下对齐）时才进栈图（[language.md](language.md) §8.5）。异或、和未知数相减之后再存进内存的不修，主要出现在 `-O0`（`test/e2e/taint` 按 `-O` 级别跳过这些用例）。
4. **函数指针和闭包**：`gofunc(F)` 不能带 union、位域和变参（Sema 报错）；它按声明识别，把 Go func 值传给别的 TU 里形参不是 `gofunc` 的 C 函数时查不出来。`cfunc` 不支持 union、位域、`long double`、packed 结构体和 Go 栈参数区超过 32 KiB 的签名；`VaList` 只读整数、浮点和指针；arm64 上 64 KiB 的页会退回写入式跳板（[language.md](language.md) §8.7–8.8）。
5. 不支持：完整 ISO C 和宿主 libc、Go 可调用路径上的 AVX / x87 / EH、变参的 ABIInternal（[design/runtime.md](design/runtime.md) §7）。Go 声明和 C 函数不一致时 `goc go` 报错；声明里直接用到别的包的类型时不核对，用 `goc build` 自己链接时也不核对（[language.md](language.md) §8.2）。
6. **外部函数填的 `gptr`**：局部结构体或对象的 `gptr` 字段如果在这个文件里从不读写，只由别的文件里的函数或构造函数填，编译器认不出它含 Go 指针：地址逃逸时不报错，字段不是 GC 根（[design/cxx.md](design/cxx.md) §8）。
7. **C++**（[design/cxx.md](design/cxx.md) §8）：
   - 没有异常和 RTTI。标准库是单独的移植（[ports/libcxx](../ports/libcxx/README.md)），只有 linux/amd64。
   - 没有尾调用：`musttail` 和协程对称转移是普通调用，链长时栈会一直长。
   - 全局析构不运行；`thread_local` 的析构在 goroutine 结束后不确定的时候、在另一个 goroutine 上运行。
   - Go panic 不运行经过的 C++ 帧的析构函数；穿过正在初始化的函数内 `static` 后，这个 `static` 一直处在「正在初始化」。
   - amd64 的 C++ 用例在 macOS 上经 elfuse 和 Rosetta 运行，只给一个 CPU（多 CPU 时不保证 x86 内存次序）。一个 CPU 时持续搬栈的 runtime 不搬栈，所以 amd64 的并发和搬栈要在 x86-64 真机或 CI 上测。
