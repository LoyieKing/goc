# 跑分

同一台机器，五个引擎，2026-10-09。另有一节“多引擎 V8-v7 对比（2026-10-22）”在另一台机器上加测了 liustack/quickjs、modernc.org/quickjs（都是 ccgo 翻译的纯 Go QuickJS）、liustack 的 C 补丁和 moejs（一个从头用纯 Go 写的 JavaScript 运行时），共十一个引擎，只比 V8-v7。每节先看图，表是全部数字。原始输出在 [`docs/benchmark/data/raw/`](data/raw/)，汇总在 [`docs/benchmark/data/all.json`](data/all.json)。机器是 AMD Ryzen 9 7900X（24 个逻辑 CPU，Linux 6.8.0-49-generic）。

> 原始数据不在源码分支里，放在单独的本地分支 `docs-data`。用 `git worktree add ../goc-data docs-data` 取出后，下面的路径相对 `../goc-data` 不变；也可以 `git checkout docs-data -- docs/perf-gap/data docs/benchmark/data` 放回原处（这两个目录已加入 .gitignore）。

图里的标题、坐标轴和图例都用英文，正文仍是中文。每张性能图都包含全部五个引擎；Goja 的数字比其他几家大几倍的图用对数轴。

goc 编译两份 QuickJS：QuickJS-ng（goc-ng）和 Fabrice Bellard 的原版 QuickJS（goc-bellard，移植细节见“Bellard QuickJS 移植”一节）。每个 goc 构建都和用同一份源码编译的原生构建对照：goc-ng 对 native ng，goc-bellard 对 native Bellard。

| 引擎 | 二进制 |
|------|--------|
| goc-ng | `build/qjs/qjscli --stack-size 16384 --script`，commit `fb30848` 构建（当时的 QuickJS 构建脚本，现在是 `ports/quickjs/build.sh`），默认 O3 + `-DNDEBUG` |
| goc-bellard | `build/qjs-bellard/qjscli --stack-size 16384 --script`，同一 commit 以 Bellard 版构建（现在是 `ports/quickjs/build.sh --flavor bellard`），源码是 Bellard QuickJS 2026-06-04，O3 + `-DNDEBUG` |
| native ng | QuickJS-ng 0.17.0，`qjs -C --stack-size 16384`（`-C` 是经典脚本），clang-19 `-O2 -DNDEBUG` |
| native Bellard | QuickJS 2026-06-04，上游 Makefile 默认构建（本机 gcc 11.4.0 `-O2`，断言开着），`qjs --stack-size 16M` |
| Goja | `cfe4039cb6d77b297d8b637182f774fa4a54b7d5`，用 [`bench/goja`](../../bench/goja/main.go) 运行 |

native ng 的构建：同一份未打 goc 补丁的 quickjs-ng 0.17.0，CMake `Release`，编译器 `clang-19`（19.1.7），即 `-O2 -DNDEBUG -std=gnu11 -funsigned-char`（外加上游 CMakeLists 的 `-fvisibility=hidden` 和警告开关，宏 `-D_GNU_SOURCE -DQUICKJS_NG_BUILD`）。goc 侧 `ports/quickjs/build.sh` 也用 `-DNDEBUG`，O 级是 `-O3`；它不加 `-funsigned-char`（shim 与 cli host 共用这组宏，改 char 符号会改变它们的语义）。native Bellard 用的是上游 Makefile 的默认参数：gcc 11.4.0 `-O2 -g -funsigned-char -fwrapv`，没有 `-DNDEBUG`。goc-bellard 的前端是 goc 自带的 Clang，所以 goc-bellard 对 native Bellard 的比值里同时含有 goc 本身的开销和 clang 与 gcc 的差别。为了把两者分开，另测了一个用 clang-19 编译的 native Bellard 作参考，见“参考：clang 编译的 native Bellard”一节。

qjscli 现在和 quickjs-ng 一样，用 `JS_DetectModule` 判断文件：能作为模块编译的源码就按模块跑。这些基准都是经典脚本，所以 goc 的命令带 `--script`，和 native ng 的 `-C` 同一作用。native ng 不加 `-C` 时会把这些文件当成模块，松散赋值直接 ReferenceError。

## 怎么测的

整套流程在 `bench/all.sh` 里，可以直接重跑。`bench/report/summarize.py` 把原始输出汇总成 `all.json`，`bench/report/charts.py` 画图，`bench/report/tables.py` 生成本页的表。内存部分由 `bench/mem.sh` 单独测量，结果同样汇总进 `all.json`。

- 计时的套件都用 `taskset -c 3` 固定在同一个核上。每一轮五个引擎各跑一次，下一轮换一个起始引擎，这样五家交替运行、处在同一时段。
- V8-v7：每个引擎 5 轮，总分和每个子项都取中位数。
- SunSpider：每个引擎 3 轮，每项取中位数。
- microbench：每个引擎 3 轮，每项取中位数。
- 微调用（`bench/microcall.sh`）：五个引擎，5 轮，取中位数。
- 内存：峰值 RSS 每个引擎 3 轮取中位数，多实例每个点 3 次取中位数，细节见“内存占用”一节。
- test262 抽样和 QuickJS 官方测试只看对错，不计时。两个脚本的默认进程数等于 `nproc`，这次是 24。官方测试对 `test_builtin.js` 加 `--std`（gojacli 没有这个参数，不加）。
- 几何平均只算五家都跑出结果的项，各列覆盖的是同一批测试。

所有计时套件（V8-v7、SunSpider、microbench、微调用）都在同一个时段一次跑完：2026-10-08 23:19–23:58（CST）。clang 版 Bellard 的参考测量紧接着单独跑（23:59–00:16，已进入 10 月 9 日，`env.txt` 在 `raw/bellard-clang/` 里）。内存从 00:19 测到约 01:02。机器时钟就是 CST，和北京时间一致。V8 总分的五轮极差大约是中位数的 ±2%（goc-ng 1515–1555，native Bellard 1969–2036），每轮的数字都列在各节里。

## 总览

![相对 native ng 的速度](charts/overview-speed.svg)

![正确性](charts/overview-correct.svg)

正确性上，两个 goc 构建都和各自的原生构建完全一致：goc-ng 与 native ng、goc-bellard 与 native Bellard，在 test262 抽样上失败的文件相同，在官方测试上逐函数相同（见下面的“正确性对照”表）。

速度上，goc-ng 的 V8 总分是 native ng 的 0.923 倍，SunSpider 几何平均慢 1.7%，microbench 慢 8.8%，微调用是 0.959 倍。goc-bellard 相对 gcc 版 native Bellard：V8 是 0.896 倍，SunSpider 慢 14%，microbench 慢 13%，微调用是 0.888 倍。同一份 Bellard 源码改用 clang-19 `-O2` 之后，参考时段里 V8 从 2008 降到 1883（0.938 倍），goc-bellard 相对这个 clang 版是 0.952 倍；SunSpider 和 microbench 上相对 clang 版只慢 2.0% 和 8.3%（详见下一节）。

五家横着比：gcc 版 native Bellard 最快。goc-bellard 在 V8、SunSpider、microbench 上都快于 native ng（V8 1781 对 1662，SunSpider 9.39 ms 对 10.99 ms，microbench 35.5 ns 对 42.9 ns），微调用略慢（27772 对 29096）。Goja 的 V8 总分是 goc-ng 的 0.25 倍（goc-ng 约 4.1 倍），SunSpider 慢 5.5 倍，microbench 慢 3.3 倍，微调用是 0.24 倍。

内存上，空载时 goc-ng 8.2 MiB、goc-bellard 8.1 MiB，两份原生构建都是 2.8 MiB，固定多出来约 5.3 到 5.4 MiB。整套 V8 的峰值比值降到 1.06。一个进程里每多一个存活的 runtime，goc-ng 要 224 KiB（native ng 209 KiB），goc-bellard 要 199 KiB（native Bellard 189 KiB）。Goja 空闲 runtime 最省（105 KiB），但跑负载时峰值最高，整套 V8 达到 native ng 的 9.5 倍。

| 套件 | goc-ng | goc-bellard | native ng | native Bellard | Goja | goc-ng/ng | goc-bellard/Bellard | 怎么读 |
|---|---:|---:|---:|---:|---:|---:|---:|---|
| V8-v7 总分（5 轮中位数） | 1534 | 1781 | 1662 | 1988 | 377 | 0.923 | 0.896 | 分数比，越高越快 |
| SunSpider 几何平均 ms（25 项） | 11.18 | 9.39 | 10.99 | 8.24 | 61.49 | 1.017 | 1.139 | 时间比，越低越快 |
| microbench 几何平均 ns（72 项） | 46.7 | 35.5 | 42.9 | 31.4 | 152.1 | 1.088 | 1.129 | 时间比，越低越快 |
| microcall score（calls/ms） | 27907 | 27772 | 29096 | 31277 | 6828 | 0.959 | 0.888 | 分数比，越高越快 |
| test262 通过 | 1502/1526 | 1501/1526 | 1502/1526 | 1501/1526 | 1453/1526 | | | 抽样，不是全量 |
| QuickJS 官方测试 | 73/77 | 77/77 | 73/77 | 77/77 | 58/77 | | | 按函数计 |

表中 goc-ng/ng 一列是 goc-ng 除以 native ng，goc-bellard/Bellard 一列是 goc-bellard 除以 native Bellard。内存那几行放在“内存占用”一节的表里（按负载分列）；这里摘几个数：空载峰值 RSS goc-ng 8.2 / goc-bellard 8.1 / native ng 2.8 / native Bellard 2.8 / Goja 5.6 MiB；整套 V8 峰值 164.4 / 155.8 / 155.6 / 146.9 / 1470.7 MiB；每多一个 runtime 224 / 199 / 209 / 189 / 105 KiB。

### 正确性对照

| goc 构建 | 对照的原生构建 | test262 通过（goc / 原生） | test262 结果不同的文件 | 官方测试通过（goc / 原生） | 官方测试结果不同的函数 |
|---|---|---:|---:|---:|---:|
| goc-ng | native ng | 1502 / 1502 | 0 | 73 / 73 | 0 |
| goc-bellard | native Bellard | 1501 / 1501 | 0 | 77 / 77 | 0 |

上面的官方测试是 Bellard 的 `tests/test_*.js`，按函数拆开跑，`test_builtin.js` 加了 `--std`。goc-ng 和 native ng 都是 73/77，差的 4 个函数相同：`test_unicode_ident`、`test_for_in_proxy`、`test_json`、`test_line_column_numbers`。goc-bellard 和 native Bellard 都是 77/77。ng 自己的 `tests.conf` 套件（`ports/quickjs/tests/cli_tests.py`）是另一套，在这个 commit 上是 116/116，不在这张五引擎表里。

## 参考：clang 编译的 native Bellard

goc-bellard 对 gcc 版 native Bellard 的 V8 比值（0.896）比 goc-ng 对 native ng（0.923）低一截。两组对照有一个不对称的地方：native ng 是 clang-19 编译的，native Bellard 按上游 Makefile 用的是 gcc，而 goc 的前端和后端都是 LLVM。为了看清这部分，用同一份 Bellard 2026-06-04 源码、同一个上游 Makefile，只换成 `make CONFIG_CLANG=y CC=clang-19`（`-O2`，其余参数不变，也没有 `-DNDEBUG`）。然后在主测试之后另跑一个短时段，按同样的方法（`taskset -c 3`、轮换顺序、V8 5 轮、SunSpider 3 轮、microbench 3 轮，取中位数）把 gcc 版、clang 版和 goc-bellard 三家放在一起测。这一时段的原始数据在 `data/raw/bellard-clang/`，数字只在这一节里用，不和上面主时段的表混用。这一节的 gcc 版 V8 中位数是 2008，主时段是 1988，差在时段之间。

| 指标 | native Bellard（gcc -O2） | native Bellard（clang-19 -O2） | clang/gcc | goc-bellard | goc-bellard / clang 版 | 怎么读 |
|---|---:|---:|---:|---:|---:|---|
| V8-v7 总分（5 轮中位数） | 2008 | 1883 | 0.938 | 1793 | 0.952 | 分数比，越高越快 |
| SunSpider 几何平均 ms（25 项） | 8.40 | 9.22 | 1.098 | 9.40 | 1.020 | 时间比，越低越快 |
| microbench 几何平均 ns（72 项） | 31.2 | 33.0 | 1.058 | 35.7 | 1.083 | 时间比，越低越快 |

同一份源码，clang 版的 V8 总分是 gcc 版的 0.938 倍，SunSpider 慢 9.8%，microbench 慢 5.8%。这一时段里 goc-bellard 相对 clang 版是 V8 0.952 倍、SunSpider 1.020 倍、microbench 1.083 倍。两个因子乘起来，V8 是 0.938 × 0.952 = 0.893，和主时段的 0.896 差在时段之间。goc 的默认构建打开了分发块尾复制（`-tail-dup-pred-size=1000 -tail-dup-succ-size=1000`），这一节的 clang 参照没有加这组参数。

## V8-v7

![V8-v7 各子项分数](charts/v8.svg)

`bench-v8` 的 `combined.js` 来自 QuickJS 2026-06-04 的 extras 包（`quickjs-extras-2026-06-04.tar.xz` 里的 `bench/js-v8`，主源码包不含这个目录）。`"use strict"` 仍是第一句，下一句是 `console` 兜底：goc 的 qjscli 没有 `console`，而 `run_harness.js` 用 `console.log`。每个子项取 5 轮中位数，所以子项之间不一定能算回总分。

| 子项 | goc-ng | goc-bellard | native ng | native Bellard | Goja | goc-ng/ng | goc-bellard/Bellard |
|---|---:|---:|---:|---:|---:|---:|---:|
| Richards | 1034 | 1124 | 1088 | 1349 | 364 | 0.95 | 0.83 |
| DeltaBlue | 1022 | 1083 | 1096 | 1268 | 374 | 0.93 | 0.85 |
| Crypto | 987 | 1284 | 1049 | 1420 | 173 | 0.94 | 0.90 |
| RayTrace | 2423 | 2627 | 2776 | 2948 | 385 | 0.87 | 0.89 |
| EarleyBoyer | 2922 | 3059 | 3213 | 3574 | 653 | 0.91 | 0.86 |
| RegExp | 493 | 622 | 548 | 659 | 322 | 0.90 | 0.94 |
| Splay | 4307 | 4860 | 4889 | 5528 | 789 | 0.88 | 0.88 |
| NavierStokes | 1962 | 2646 | 1959 | 2702 | 267 | 1.00 | 0.98 |
| **总分** | **1534** | **1781** | **1662** | **1988** | **377** | **0.923** | **0.896** |

goc-ng 和 native ng 最接近的是 NavierStokes（1.00）和 Richards（0.95），差得最多的是 RayTrace（0.87）和 Splay（0.88）。goc-bellard 对 gcc 版 Bellard 最接近的是 NavierStokes（0.98）和 RegExp（0.94），差得最多的是 Richards（0.83）和 DeltaBlue（0.85）。

各轮总分：

| 引擎 | 各轮总分 | 中位数 | 最小–最大 | 单轮墙钟中位数 |
|---|---|---:|---:|---:|
| goc-ng | 1534 / 1533 / 1515 / 1555 / 1539 | 1534 | 1515–1555 | 34.1 s |
| goc-bellard | 1762 / 1760 / 1798 / 1787 / 1781 | 1781 | 1760–1798 | 30.1 s |
| native ng | 1674 / 1636 / 1694 / 1632 / 1662 | 1662 | 1632–1694 | 33.3 s |
| native Bellard | 1988 / 2010 / 1971 / 1969 / 2036 | 1988 | 1969–2036 | 29.5 s |
| Goja | 371 / 377 / 377 / 382 / 378 | 377 | 371–382 | 88.0 s |

### 微调用

![微调用各用例耗时](charts/microcall.svg)

`bench/microcall.sh`，五个引擎都跑（goc-bellard 通过 `GOC_BELLARD_QJS` 加入，Bellard 用 `--stack-size 16M`，Goja 用 `gojacli`）。每个用例的 ms 取 5 轮中位数，越低越快；score 是调用类用例的 calls/ms 几何平均，越高越快，括号里是最小到最大。`arith` 和 `propget` 是对照组，不计入 score。

| 用例 | goc-ng ms | goc-bellard ms | native ng ms | native Bellard ms | Goja ms | goc-ng/ng | goc-bellard/Bellard |
|---|---:|---:|---:|---:|---:|---:|---:|
| arith | 47 | 52 | 45 | 39 | 420 | 1.04 | 1.33 |
| propget | 62 | 56 | 65 | 53 | 337 | 0.95 | 1.06 |
| empty | 55 | 54 | 48 | 50 | 234 | 1.15 | 1.08 |
| id | 61 | 57 | 52 | 51 | 247 | 1.17 | 1.12 |
| six | 47 | 44 | 47 | 43 | 259 | 1.00 | 1.02 |
| eight | 53 | 53 | 65 | 51 | 315 | 0.82 | 1.04 |
| method | 64 | 59 | 57 | 49 | 192 | 1.12 | 1.20 |
| depth4 | 39 | 44 | 31 | 32 | 128 | 1.26 | 1.38 |
| closure | 31 | 32 | 29 | 28 | 139 | 1.07 | 1.14 |
| mutual | 44 | 46 | 44 | 42 | 192 | 1.00 | 1.10 |
| sched | 115 | 122 | 124 | 98 | 331 | 0.93 | 1.24 |
| **score（calls/ms，越高越快）** | **27907**（27312–27957） | **27772**（26782–27867） | **29096**（28471–29549） | **31277**（31221–31998） | **6828**（6620–6882） | **0.96** | **0.89** |

goc-ng 的调用速度是 native ng 的 0.96 倍。时间比最大的是 `depth4`（1.26）、`id`（1.17）和 `empty`（1.15）；`eight` 是 0.82，`sched` 是 0.93，`mutual` 是 1.00。goc-bellard 对 gcc 版 Bellard 是 0.89 倍。它的对照组 `arith` 是 1.33，调用用例里 `depth4` 是 1.38、`sched` 是 1.24，其余大多在 1.02 到 1.20。gcc 版 Bellard 的 score 是 native ng 的 1.07 倍，Goja 是 0.23 倍；Goja 的 `arith` 是 native ng 的 9.3 倍，差距不只在调用上。

## 多引擎 V8-v7 对比（2026-10-22）

![V8-v7 total score, 11 engines](charts/v8multi-total.svg)

![V8-v7 per sub-benchmark, relative to native Bellard](charts/v8multi-subs.svg)

这一节是 2026-10-22 在另一台机器上单独测的，只跑了 V8-v7 这一套基准。机器和时段都和上面 2026-10-09 的主测试不同，所以这一节的数字只能在这一节内部互相比较，不要拿去和前面的表直接对比。

这次测试想回答的问题是：除了 goc 之外，还有别的办法在 Go 程序里运行 JavaScript，它们的速度和 goc 比怎么样。2026-10-21 已经做过一次十个引擎的对比；这一次加入了第十一个引擎 moejs，并且把十一个引擎放在同一批里重新测了一遍，因为只有同一批测出来的数字才能放在一起比较。这一节里所有的数字都来自 2026-10-22 这一批。上一次十个引擎的原始数据仍然保留在 docs-data 分支的 `docs/benchmark/data/raw/v8multi-2026-10-21/` 里。

### 参加比较的引擎

**goc 的两个构建。** goc-ng 是用 goc 编译的 QuickJS-ng，goc-bellard 是用 goc 编译的 Fabrice Bellard 原版 QuickJS（2026-06-04 版）。这次用的是 main 上 `c51f1d7` 这个提交构建的二进制（`ports/quickjs/build.sh` 默认参数），其中 goc 的 LLVM pass（`libGocPasses.so`）和后端（`goc-llc`）也是用 `scripts/build-passes.sh` 从 `c51f1d7` 的源码重新编译的。和 v0.0.3 相比，这个提交多了两项编译器改动：栈映射里的根槽只在真正跨过 safepoint 之后才重新读取，以及把 uptr 指针“刚解码就重新编码”的操作折叠成一次直接拷贝。运行命令和上面的主测试一样。（这一点要特别说明，是因为这次第一遍计时时，`build/llvm/` 里的 pass 还是 10-17 编译的旧版本，`build.sh` 不会自动重编它们，所以第一遍的 goc 实际上用的是旧 pass。这一节的表和图都没有用第一遍的数据，详见下面“怎么测的”。）

**原生构建。** native ng 是用 clang-19 直接编译的 QuickJS-ng 0.17.0（`-O2 -DNDEBUG`）。native Bellard 是用上游自带的 Makefile 直接编译的 Bellard QuickJS 2026-06-04，分两个版本：一个用 gcc 14.2.0（`-O2`，这是上游的默认做法），一个改用 clang-19（`make CONFIG_CLANG=y CC=clang-19`，同样是 `-O2`）。这些原生构建都是在这台机器上编译的，代表“C 代码直接编译成机器码”能达到的速度。

**modernc.org/quickjs（v0.25.0）。** 这是一个纯 Go 的 QuickJS 库，不需要 cgo。它的做法和 goc 完全不同：作者 Jan Mercl 用自己写的 ccgo 工具，把 Bellard QuickJS 2026-06-04 的 C 源码整个翻译成 Go 源码（这部分是 modernc.org/libquickjs v0.13.1），再在上面包了一层 Go API。C 里的指针运算在翻译后变成了 Go 里的 `uintptr` 加减和 `unsafe` 读写，C 标准库则由 modernc.org/libc（这里是 v1.77.1）用 Go 实现。最后由 Go 编译器把这些 Go 代码编译成机器码。

**liustack/quickjs（[github.com/liustack/quickjs](https://github.com/liustack/quickjs)，commit `e5078bb`，2026-10-21）。** 这是 modernc.org/quickjs 的一个 fork，作者为了自己的项目 tifa（一个在 Go 里做 React 服务端渲染的框架）在维护它。它把 modernc.org/quickjs v0.25.0 和 libquickjs v0.13.1 合并成一个模块，引擎仍然是 ccgo 从 Bellard 2026-06-04 翻译出来的 Go 代码。在这个基础上，它用一个叫 `internal/fixlib` 的工具，对翻译出来的 Go 代码做机械式的改写来提速。改写的内容包括：让解释器主循环少做栈操作、函数调用时不再分配 Go 内存、释放调用帧时不用 `defer`、缓存对象的 shape、正则匹配时直接跳到可能匹配的位置，等等。这些提速改写只存在于 Go 代码里，没有对应的 C 版本。它另外带了一份 C 补丁 `lib/internal/patch/quickjs.diff`，作用是将来从 C 重新翻译时保留它做的行为改动，例如超时和内存耗尽变成脚本无法捕获的异常、错误栈的生成方式等，和速度无关。它的 README 用 tifa 示例商店的 React 页面渲染来衡量速度，说比起点 modernc.org/quickjs 快 1.63 到 1.66 倍，没有公布 V8 跑分。

**liustack C（gcc 和 clang 两个版本）。** 这不是 liustack 发布的东西，是为了参考自己做的：把 liustack 的那份 C 补丁打到 Bellard 2026-06-04 的源码包上，再像 native Bellard 一样用上游 Makefile 分别以 gcc 和 clang `-O2` 编译。它的用处只是看那份 C 补丁本身会不会影响速度。因为 liustack 的提速改写都不在 C 里，这两个构建不能代表 liustack/quickjs 的实际速度。

**moejs（[github.com/Calcium-Ion/moejs](https://github.com/Calcium-Ion/moejs)，v0.1.0-alpha.9，commit `648ef97`，2026-10-21）。** 这是这次新加的引擎。它是一个用纯 Go 从头写的 JavaScript 运行时，目标场景是在 Go 服务里为大量很小的插件各开一个沙箱：它的 README 说，在作者自己的插件测试里，新建一个运行时大约 1.4 微秒，装好最大的插件后每个运行时大约占 81 KiB 内存（这两个数字是 moejs 自己公布的，这里没有复测）。它不是基于 Goja 或 QuickJS 改出来的，解析器、字节码编译器和解释器都是自己写的。README 的致谢里说，它借鉴了别的引擎的设计思路，但代码是独立写的：例如 QuickJS 的 16 字节值布局、atom 和 shape 转换，V8 的隐藏类、内联缓存和 Ignition 寄存器解释器，Lua 的定长寄存器指令编码。按它的文档，解释器执行定长 32 位的寄存器指令，每个运行时有一段连续的寄存器栈，函数调用本身不分配内存；属性访问指令带内联缓存。正则表达式能翻译成 Go 标准库 `regexp`（RE2）的，就交给 RE2 执行，RE2 表达不了的（例如反向引用、环视）才用它自己写的回溯匹配器。除去测试文件，它的 Go 代码一共大约 8.9 万行，其中解释器和内建对象（`engine` 包）大约 5.8 万行，解析器（`syntax`）大约 1.2 万行，编译器（`compiler`）大约 0.7 万行。它只依赖 Go 标准库，要求 Go 1.25 或更新的版本。它支持 ES 模块、class、async/await、Proxy、BigInt 等现代语法；还不支持的特性列在它的 `TODO.md` 里，例如装饰器、`using` 声明、`Intl`、`Temporal`、`ShadowRealm` 和迭代器辅助方法。它的 README 说它在 test262 上“通过了它所运行的全部 79,385 个测试”；按它仓库里的 `bench/test262/RESULTS.md`，这是 93,443 个测试里跳过了 14,058 个（多半是用到了还不支持的特性）之后剩下的部分，并不是 test262 的全部。

**Goja（`cfe4039`）。** 另一个用 Go 从头写的 JavaScript 解释器，和上面的主测试一样，用 `bench/goja` 运行。

### 各引擎的命令行程序

modernc.org/quickjs、liustack/quickjs 和 moejs 都是给 Go 程序调用的库，没有自带能直接运行脚本文件的命令行程序，所以这里各写了一个很小的 CLI。两个 ccgo 版本的 CLI 在 [`bench/ccgo`](../../bench/ccgo/) 里，moejs 的 CLI 在 [`bench/moejs`](../../bench/moejs/) 里。它们各自有单独的 `go.mod`，这样 goc 本身的依赖里不会多出这些库。三个 CLI 做的事情一样：读入整个脚本文件，当作普通脚本（不是模块）执行，并提供 `print` 和 `console.log`（和 qjs 一样，把多个参数转成字符串后用空格连起来输出）。moejs 的 CLI 还和 Goja 的一样提供了 `performance.now`。

moejs 的 CLI 有两处设置需要说明。第一，moejs 默认让所有运行时共享一套“深度冻结”的内建对象，脚本往 `Math`、`Array.prototype` 这类内建对象上赋值会抛出 TypeError；这是它为插件沙箱做的安全设计。而 V8-v7 的 `base.js` 会把 `Math.random` 换成一个固定种子的版本，test262 的测试也会改内建对象，所以 CLI 打开了 `MutableIntrinsics`，让这个运行时拥有一份自己的、可以修改的内建对象。第二，moejs 默认把 `eval` 和 `new Function` 能编译的源码长度限制在 1 MiB 以内，CLI 把这个限制去掉了（`MaxDynamicSource: -1`），和其他引擎的命令行程序保持一致。这两项设置都只是让脚本能照常运行，不会让它变快。

这三个 CLI 都用 Go 1.27.2 的默认参数编译，没有用 PGO。moejs 的仓库根目录里有一个 `default.pgo` 文件，但 Go 只会对“`main` 包所在目录里的 `default.pgo`”自动启用 PGO，`bench/moejs` 里没有这个文件，所以这里的 moejs 没有用到 PGO。

V8-v7 的八个子项 moejs 全都能跑完：8 轮里每一轮都输出了全部八个子项的结果和总分，没有语法错误，没有运行时报错，也没有结果校验失败。V8-v7 的每个子项在跑完之后都会检查自己的计算结果，校验不通过会直接报错，所以“能输出分数”本身就说明结果是对的。基准代码没有为 moejs 做任何修改。

### 怎么测的

整套流程写在 `bench/v8multi.sh` 里，可以直接重跑。它会先编译两个 ccgo CLI、moejs 的 CLI 和两个 liustack C 构建，然后开始计时，最后调用 `bench/report/v8multi.py` 算中位数、生成下面的表和两张图。

| 项目 | 内容 |
|---|---|
| 时段 | 2026-10-22 03:04–03:58（CST），另有 04:05–04:12 的补测（见下面的说明） |
| 机器 | 8 个 vCPU 的 Intel Xeon 虚拟机（`lscpu` 只显示 “Intel(R) Xeon(R) Processor”，没有具体型号），Linux 6.12.94，gcc 14.2.0，clang 19.1.7，Go 1.27.2。和 2026-10-21 那次是同一台机器 |
| goc | main 上 `c51f1d7` 构建的 `build/qjs/qjscli` 和 `build/qjs-bellard/qjscli`，pass 和 `goc-llc` 也是 `c51f1d7` 的 |
| 轮数 | 每个引擎 8 轮，总分和每个子项都取 8 轮的中位数 |
| 固定核 | 开两条 lane，一条固定在 CPU 1 上跑第 1、3、5、7 轮，另一条固定在 CPU 5 上跑第 2、4、6、8 轮，两条 lane 同时在跑 |
| 交替顺序 | 每一轮里十一个引擎一个接一个各跑一次；下一轮换一个引擎打头，这样每个引擎都在差不多的时间段里运行 |

关于机器负载和测量过程，有下面几点需要说明：

- 计时期间，这个任务本身没有在机器上跑别的重任务（moejs 的 test262 抽样在计时开始之前就已经跑完了）。但是机器上一直有一个不属于这个任务的后台进程（一个 node 进程），大约占用一个核的 60% 左右，而且会在各个核之间迁移，有时也会落到 CPU 1 或 CPU 5 上。计时期间每 30 秒记录一次系统的 1 分钟平均负载，范围是 2.13 到 4.28，中位数是 2.75。其中大约 2 来自两条 lane 本身，大约 0.6 来自那个 node 进程。计时开始前的 1 分钟平均负载是 2.78，结束时是 2.68。
- 计时期间这台虚拟机被整个挂起过好几次，每次几分钟（负载记录里能看到空档：03:08 到 03:14、03:21 到 03:28、03:35 到 03:41、03:49 到 03:54）。挂起时正在跑的那次运行，墙钟时间会变长好几倍，分数也就不可信了。判断的办法是：某次运行的墙钟时间超过这个引擎所有运行墙钟中位数的 1.15 倍，就算受了影响。按这个标准一共找出 10 次：goc-bellard 第 8 轮、goc-ng 第 8 轮、modernc.org/quickjs 第 1 轮、moejs 第 2、3、4 轮、Goja 第 4、5、6、7 轮。这 10 次在主流程跑完之后，用同样的命令、在原来的那个核上各重跑了一次（04:05 到 04:12），下面的表用的是重跑的结果。重跑的 10 次墙钟时间都正常。被挂起的那 10 次原文保留在原始数据的 `paused/` 子目录里，补测的脚本是同一目录里的 `rerun.sh`。补测的这 10 次没有参与轮转，这是它们和其他 78 次运行唯一的区别。
- 还有几次运行分数明显偏低，但墙钟时间正常，所以没有重跑：goc-ng 第 7 轮（999，墙钟 38 秒）、goc-bellard 第 2 轮（1358，墙钟 34 秒）和 native ng 第 4 轮（1200，墙钟 38 秒）。它们很可能是被那个 node 进程或别的短时负载挤了一下。因为取的是 8 轮中位数，这几次对结果的影响不大，但它们说明这一批的数字有几个百分点的噪声。
- 这一批之前其实已经完整跑过一遍（01:45 到 02:48）。跑完之后在检查时发现，那一遍里 goc 用的是 10-17 编译的旧 pass，不是 `c51f1d7` 的，所以那一遍的数据不用，改用这一遍。两遍里 goc 的差别见下面“怎么理解这些结果”里的“旧 pass 和新 pass 两遍里 goc 的分数”一段。
- `taskset` 把每个进程限制在一个核上。对 modernc.org/quickjs、liustack/quickjs、moejs 和 Goja 这四个 Go 程序来说，Go 的垃圾回收也只能和 JS 代码挤在同一个核上运行。goc 的两个构建同样是 Go 程序，也受同样的限制。在多核机器上不绑核运行时，Go 的垃圾回收可以用到别的核，这几个引擎的分数可能会更高一些。

### 结果

| 子项 | Bellard gcc | liustack C gcc | Bellard clang | liustack C clang | goc-bellard | native ng | goc-ng | liustack Go | modernc Go | moejs | Goja |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Richards | 1188 | 1138 | 1000 | 974 | 972 | 878 | 833 | 816 | 463 | 486 | 292 |
| DeltaBlue | 1064 | 1034 | 981 | 1044 | 952 | 887 | 824 | 859 | 498 | 652 | 316 |
| Crypto | 1552 | 1338 | 1126 | 860 | 1342 | 961 | 961 | 706 | 409 | 1004 | 136 |
| RayTrace | 2172 | 2178 | 2114 | 2088 | 2038 | 1989 | 1806 | 1274 | 836 | 776 | 271 |
| EarleyBoyer | 2791 | 2852 | 2762 | 2647 | 2558 | 2492 | 2426 | 1750 | 1082 | 1350 | 481 |
| RegExp | 614 | 527 | 495 | 570 | 508 | 455 | 446 | 496 | 278 | 495 | 219 |
| Splay | 3970 | 4018 | 4103 | 4062 | 3755 | 3490 | 3190 | 3242 | 1891 | 1566 | 801 |
| NavierStokes | 3138 | 2484 | 2188 | 1578 | 2891 | 1784 | 1791 | 1706 | 1225 | 1649 | 216 |
| **总分** | **1762** | **1632** | **1526** | **1427** | **1532** | **1338** | **1272** | **1150** | **699** | **900** | **295** |

上表是各引擎的分数，越高越快。每个子项单独取 8 轮中位数，所以子项之间不一定能算回总分。表头里 “liustack Go” 指 liustack/quickjs，“modernc Go” 指 modernc.org/quickjs。

下面是每个数字除以 gcc 版 native Bellard 的同一项，大于 1 表示比它快：

| 子项 | Bellard gcc | liustack C gcc | Bellard clang | liustack C clang | goc-bellard | native ng | goc-ng | liustack Go | modernc Go | moejs | Goja |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Richards | 1.000 | 0.958 | 0.842 | 0.820 | 0.818 | 0.739 | 0.701 | 0.686 | 0.390 | 0.409 | 0.245 |
| DeltaBlue | 1.000 | 0.973 | 0.922 | 0.982 | 0.895 | 0.834 | 0.775 | 0.808 | 0.468 | 0.613 | 0.297 |
| Crypto | 1.000 | 0.862 | 0.725 | 0.554 | 0.865 | 0.619 | 0.619 | 0.454 | 0.263 | 0.646 | 0.088 |
| RayTrace | 1.000 | 1.003 | 0.974 | 0.962 | 0.939 | 0.916 | 0.831 | 0.587 | 0.385 | 0.357 | 0.125 |
| EarleyBoyer | 1.000 | 1.022 | 0.989 | 0.948 | 0.916 | 0.893 | 0.869 | 0.627 | 0.388 | 0.484 | 0.172 |
| RegExp | 1.000 | 0.858 | 0.806 | 0.927 | 0.826 | 0.740 | 0.725 | 0.807 | 0.453 | 0.806 | 0.356 |
| Splay | 1.000 | 1.012 | 1.033 | 1.023 | 0.946 | 0.879 | 0.803 | 0.817 | 0.476 | 0.395 | 0.202 |
| NavierStokes | 1.000 | 0.791 | 0.697 | 0.503 | 0.921 | 0.569 | 0.571 | 0.544 | 0.390 | 0.525 | 0.069 |
| **总分** | 1.000 | 0.926 | 0.866 | 0.810 | 0.870 | 0.760 | 0.722 | 0.653 | 0.397 | 0.511 | 0.167 |

各轮总分（第 1、3、5、7 轮在 CPU 1 上，第 2、4、6、8 轮在 CPU 5 上；上面说的 10 次补测已经替换进来）：

| 引擎 | 各轮总分 | 中位数 | 最小–最大 | 单轮墙钟中位数 |
|---|---|---:|---:|---:|
| native Bellard (gcc) | 1765 / 1758 / 1703 / 1670 / 1752 / 1770 / 1780 / 1776 | 1762 | 1670–1780 | 31.4 s |
| liustack C (gcc) | 1642 / 1644 / 1581 / 1626 / 1582 / 1618 / 1646 / 1638 | 1632 | 1581–1646 | 32.5 s |
| native Bellard (clang) | 1534 / 1520 / 1491 / 1449 / 1535 / 1532 / 1520 / 1540 | 1526 | 1449–1540 | 34.5 s |
| liustack C (clang) | 1444 / 1427 / 1353 / 1378 / 1427 / 1422 / 1459 / 1448 | 1427 | 1353–1459 | 34.5 s |
| goc-bellard | 1593 / 1358 / 1417 / 1515 / 1521 / 1613 / 1624 / 1544 | 1532 | 1358–1624 | 33.2 s |
| native ng (clang) | 1358 / 1336 / 1282 / 1200 / 1354 / 1297 / 1363 / 1341 | 1338 | 1200–1363 | 36.0 s |
| goc-ng | 1171 / 1237 / 1275 / 1268 / 1336 / 1348 / 999 / 1287 | 1272 | 999–1348 | 36.8 s |
| liustack/quickjs (ccgo, Go) | 1156 / 1134 / 1096 / 1082 / 1153 / 1148 / 1180 / 1157 | 1150 | 1082–1180 | 39.0 s |
| modernc.org/quickjs (ccgo, Go) | 680 / 702 / 666 / 678 / 700 / 698 / 712 / 707 | 699 | 666–712 | 52.6 s |
| moejs (Go) | 811 / 864 / 891 / 899 / 900 / 900 / 937 / 922 | 900 | 811–937 | 41.4 s |
| Goja | 302 / 278 / 299 / 290 / 300 / 291 / 267 / 316 | 295 | 267–316 | 111.5 s |

每个引擎各轮总分和自己中位数的偏差，多数在 −6% 到 +7% 之间。偏差最大的是三次：goc-ng 第 7 轮比中位数低 21%，goc-bellard 第 2 轮低 11%，native ng 第 4 轮（1200）低 10%，它们的墙钟时间都正常。因为机器上一直有别的进程在跑，这一批的波动比安静的机器上要大一些，所以相差只有几个百分点的两个引擎，不要读成谁一定更快。

### 怎么理解这些结果

**moejs 大致在什么水平。** moejs 的 V8 总分是 900，是 gcc 版 native Bellard 的 0.51 倍。在四个纯 Go 的库里，它排第二：它比 modernc.org/quickjs（699）快 1.29 倍，是 Goja（295）的 3.05 倍，但比 liustack/quickjs（1150）慢，liustack/quickjs 是它的 1.28 倍。和 goc 比，goc-bellard（1532）是它的 1.70 倍，goc-ng（1272）是它的 1.41 倍。

**moejs 各子项差别很大。** 它的总分在十一个引擎里排第 9 位，但在三个子项上表现明显更好：

- Crypto 是 1004，排第 5，只低于 gcc 版 native Bellard、goc-bellard、liustack C（gcc）和 clang 版 native Bellard，比 native ng（961）、goc-ng（961）和 liustack/quickjs（706）都高，是 modernc.org/quickjs 的 2.45 倍、Goja 的 7.35 倍。
- RegExp 是 495，和 clang 版 native Bellard（495）一样，和 liustack/quickjs（496）、goc-bellard（508）也很接近，比 native ng（455）和 goc-ng（446）都高，是 modernc.org/quickjs 的 1.78 倍。
- NavierStokes 是 1649，和 liustack/quickjs（1706）、native ng（1784）、goc-ng（1791）在同一档，是 Goja 的 7.63 倍。

它最弱的是 Splay 和 RayTrace：Splay 是 1566，RayTrace 是 776，两项都排第 10，比 modernc.org/quickjs（1891 和 836）还低，只比 Goja 高。Richards（486）、EarleyBoyer（1350）和 DeltaBlue（652）居中，在 native Bellard 的 0.41 到 0.61 倍之间，比 modernc.org/quickjs 快，比 liustack/quickjs 慢。

**为什么会这样（推测，没有做 profile 验证）。** 下面的解释只是根据这几个子项各自在做什么、以及 moejs 的设计做出的推测，这次没有用 profiler 去确认：

- Crypto 主要是在数组里做整数运算，NavierStokes 主要是在数组里做浮点运算。moejs 是直接用 Go 写的解释器，数字的加减乘除和数组读写就是普通的 Go 代码。而 modernc.org/quickjs 和 liustack/quickjs 运行的是从 C 机械翻译过来的 Go 代码，每一次内存访问都是 `uintptr` 加减再加 `unsafe` 读写，Go 编译器对这类代码优化得不好（上一节里两个 ccgo 版本恰好在 Crypto 和 NavierStokes 上离原生最远）。这可能是 moejs 在这两项上反而超过两个 ccgo 版本的原因。
- RegExp 子项的大部分时间花在正则匹配上。moejs 会把能翻译的正则交给 Go 标准库的 RE2 引擎执行，这部分是 Go 标准库里经过长期优化的代码，不是在 JS 解释器里一步步执行的，这可能是它在这一项上接近原生的原因。
- Splay 会不停地创建和丢弃大量的小对象（一棵不断插入和删除节点的伸展树），RayTrace 也会创建大量的短命对象（向量、颜色、射线）。moejs 的 JS 对象都是 Go 堆上的对象，回收完全依靠 Go 的垃圾回收器；而 QuickJS 系列（包括两个 ccgo 版本）用引用计数，对象没人用了就立刻释放，内存由自己的分配器管理。在这次 `taskset` 绑定单核的条件下，Go 的垃圾回收只能和 JS 代码挤在同一个核上，这类“分配密集”的子项受影响最大。这可能是 moejs 在 Splay 和 RayTrace 上落后最多的原因。
- 总的来说，moejs 的设计重点是插件场景里“开得快、占内存少、和 Go 互相调用开销低”（它 README 里公布的新建运行时 1.4 微秒、每个运行时约 81 KiB），而 V8-v7 衡量的是长时间运行的计算密集型代码的吞吐量，这两件事并不一样。这一节只测了后者，不能用来评价它在插件场景里的表现。

**liustack/quickjs 和 goc 比。** liustack/quickjs 的 V8 总分是 1150，大约是 gcc 版 native Bellard 的 0.65 倍。goc-bellard 的总分是 1532，是 liustack/quickjs 的 1.33 倍；goc-ng 的总分是 1272，是它的 1.11 倍。也就是说，在这套基准上，goc 编译出来的 QuickJS 比 ccgo 翻译再经过 liustack 改写的版本更快。

**liustack 的改写确实有效。** liustack/quickjs 的总分是 modernc.org/quickjs（699）的 1.65 倍，和它 README 里在 tifa 页面渲染上测出的 1.63 到 1.66 倍基本一致。八个子项全都变快了，提升幅度在 1.39 倍（NavierStokes）到 1.78 倍（RegExp）之间。

**liustack 在哪些子项上接近原生，哪些差得远。** 它最接近原生的是 Splay（0.82 倍）、DeltaBlue（0.81 倍）和 RegExp（0.81 倍，和 goc-bellard 的 0.83 倍差不多，比 native ng 和 goc-ng 还高）。这几项主要是创建对象、读写属性、函数调用和正则匹配，看起来正好是 liustack 重点改写过的地方。它差得最远的是 Crypto（0.45 倍）、NavierStokes（0.54 倍）、RayTrace（0.59 倍）和 EarleyBoyer（0.63 倍），这些子项以整数运算、浮点运算和数组访问为主。在这几项上，goc-bellard 是 liustack 的 1.46 到 1.90 倍。一个可能的原因是：ccgo 把 C 的指针运算翻译成了 `uintptr` 加减和 `unsafe` 内存读写，而 Go 编译器对这类代码的优化远不如 gcc 和 clang 对原始 C 代码的优化；goc 则是把 C 直接交给 LLVM 优化，再输出 Go 的目标文件。这一点只是推测，这次没有做 profile 去验证。

**liustack 的 C 补丁本身会让原生构建变慢一些。** 打了补丁的 gcc 版总分是 1632，是没打补丁的 gcc 版 Bellard 的 0.93 倍；clang 版是 1427，是没打补丁的 clang 版的 0.94 倍。变慢最多的是 NavierStokes（gcc 0.79 倍，clang 0.72 倍）和 Crypto（gcc 0.86 倍，clang 0.76 倍）。补丁在 `JS_CallInternal` 的入口加了一次“是否有未决的不可捕获异常”的检查，在 `get_field` 的快路径里加了一次对 `stack` 属性的判断，还改了几处异常处理路径。这些改动本身都很小，单看代码解释不了这么大的差距；它们落在 QuickJS 那个非常大的解释器函数里，更可能是改变了编译器的寄存器分配和代码布局。这次没有继续往下查。再强调一次，liustack 的提速都在 Go 代码里，这两个 C 构建只是参考，不代表 liustack/quickjs。

**goc 自己的比值。** goc-ng 是 native ng 的 0.95 倍，goc-bellard 是 gcc 版 native Bellard 的 0.87 倍。goc-bellard 和 clang 版 native Bellard 基本持平（1532 对 1526），但在 Crypto（1.19 倍）和 NavierStokes（1.32 倍）上明显更快。原因之一是 goc 的默认构建打开了解释器分发块的尾复制（`-tail-dup-pred-size=1000 -tail-dup-succ-size=1000`），而 clang 版 native Bellard 用的是上游 Makefile 的默认参数，没有这一项。

**Goja。** Goja 的总分是 295，大约是 gcc 版 native Bellard 的 0.17 倍，是这十一个引擎里最慢的。它和 moejs 一样，是用 Go 从头写的引擎（把 JS 编译成自己的字节码再解释执行），不是 QuickJS。在四个纯 Go 的库里比较，liustack/quickjs 大约是 Goja 的 3.9 倍，moejs 大约是 3.0 倍，modernc.org/quickjs 大约是 2.4 倍。同样是从头写的 Go 解释器，moejs 在每个子项上都比 Goja 快，最少快 1.67 倍（Richards），最多快 7.6 倍（NavierStokes）。

**旧 pass 和新 pass 两遍里 goc 的分数。** 上面提到，第一遍计时（01:45 到 02:48）里 goc 用的是旧 pass，第二遍（就是这一节的数据）用的是 `c51f1d7` 的 pass。两遍的结果是：goc-ng 的总分从 1252 变成 1272（+1.6%），goc-bellard 从 1524 变成 1532（+0.6%）。但是同样两遍之间，没有任何变化的原生构建也都变快了：native ng 从 1307 变成 1338（+2.4%），gcc 版 native Bellard 从 1683 变成 1762（+4.7%），其余引擎也都高了 0.8% 到 5.5%。也就是说，第二遍时机器整体快了几个百分点。如果拿“goc 除以对应原生构建”的比值来比，goc-ng 从 0.958 变成 0.950，goc-bellard 从 0.906 变成 0.870，反而低了一点；其中 goc-bellard 第二遍有两轮（1358 和 1417）明显偏低。所以，这两遍跨批次的对比被机器速度的变化和噪声盖住了，既看不出新 pass 的提升，也不能说明新 pass 变慢了。这两项编译器改动在同一批里轮转对照测量的结果（ng 一侧总分高 1.5%，Bellard 一侧高 0.9%），是 2026-10-21 性能排查时测的，那次是同一批里直接对比，比这里跨批次的比较可靠。第一遍的原始数据在 docs-data 分支的 `c7487c0` 提交里，后面的提交用第二遍的数据替换了它。

**正确性。** 为了确认 moejs 跑的是正确的结果，用 `ports/quickjs/tests/test262.py` 对它跑了和下面 test262 一节同一份抽样（1526 个测试，抽样方法见那一节）。moejs 通过了 1502 个，同时对照跑的 gcc 版 native Bellard 通过了 1501 个。两者只有一个文件结果不同：`identifier-resolution/assign-to-global-undefined.js`，moejs 通过，Bellard 不通过。moejs 没通过的 24 个文件，native Bellard 也全都没通过。其中大多数是这份抽样的运行方式造成的，所有引擎都一样：测试源码是通过全局间接 `eval` 执行的，所以全局变量声明的属性会变成可删除的（`global-code/` 下的多数失败），`$262.createRealm` 也没有提供。另外有三个用到了 moejs 在 `TODO.md` 里写明还不支持的语法（`import defer`、装饰器和 `using` 声明），moejs 对它们直接报出语法错误，而不是悄悄算出错误的结果。上一次（2026-10-21）用同一份抽样测过 liustack/quickjs、modernc.org/quickjs 和 liustack C（gcc），三者都是 1501/1526，失败的文件和 native Bellard 一个不差。

原始输出放在 docs-data 分支的 `docs/benchmark/data/raw/v8multi-2026-10-22/` 目录里，包括每个引擎每一轮的原文、`env.txt`（时间、机器、计时前后的平均负载和各二进制的 sha256）、`engines.txt`（各引擎的运行命令）、`load-samples.txt`（计时期间每 30 秒的负载记录）、`v8multi.json`（汇总后的数字）、被挂起的 10 次运行原文（`paused/`）、补测脚本和日志（`rerun.sh`、`rerun.log`），以及 moejs 的 test262 结果（`t262.json`、`t262.txt`）。

## test262

![test262 有失败的目录](charts/test262.svg)

tc39/test262 `7ab7faf` 的 `test/language`，由 `ports/quickjs/tests/test262.py` 抽样。每项一个新进程，`assert.js` + `sta.js`，直接 `eval`。跳过 `import` / `export` / `module-code`，以及 `module` / `async` / `raw` / `CanBlock`，还有 Atomics、SharedArrayBuffer、agent。每目录均匀抽取最多 80 个正例和 40 个反例。合格池 13898 正例 + 4252 反例，实跑 1526。不是官方全量 harness，也没有每项新 realm。

goc-ng 与 native ng 都是 1502/1526，goc-bellard 与 native Bellard 都是 1501/1526，Goja 是 1453/1526。goc-bellard 与 native Bellard 失败的文件逐个相同。

| 目录 | 合格正例 | 合格反例 | 实跑 | goc-ng | goc-bellard | native ng | native Bellard | Goja |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| arguments-object | 200 | 1 | 81 | 81/81 | 81/81 | 81/81 | 81/81 | 81/81 |
| asi | 67 | 35 | 102 | 102/102 | 102/102 | 102/102 | 102/102 | 102/102 |
| block-scope | 43 | 102 | 83 | 83/83 | 83/83 | 83/83 | 83/83 | 83/83 |
| comments | 21 | 8 | 29 | 29/29 | 29/29 | 29/29 | 29/29 | 28/29 |
| computed-property-names | 48 | 0 | 48 | 48/48 | 48/48 | 48/48 | 48/48 | 48/48 |
| destructuring | 19 | 0 | 19 | 18/19 | 19/19 | 18/19 | 19/19 | 16/19 |
| directive-prologue | 51 | 6 | 57 | 57/57 | 57/57 | 57/57 | 57/57 | 57/57 |
| eval-code | 292 | 3 | 83 | 81/83 | 81/83 | 81/83 | 81/83 | 67/83 |
| expressions | 6903 | 2015 | 120 | 117/120 | 117/120 | 117/120 | 117/120 | 112/120 |
| function-code | 217 | 0 | 80 | 80/80 | 80/80 | 80/80 | 80/80 | 80/80 |
| future-reserved-words | 29 | 26 | 55 | 55/55 | 55/55 | 55/55 | 55/55 | 55/55 |
| global-code | 27 | 15 | 42 | 30/42 | 29/42 | 30/42 | 29/42 | 29/42 |
| identifier-resolution | 12 | 2 | 14 | 13/14 | 13/14 | 13/14 | 13/14 | 14/14 |
| identifiers | 152 | 116 | 120 | 120/120 | 120/120 | 120/120 | 120/120 | 107/120 |
| keywords | 0 | 25 | 25 | 25/25 | 25/25 | 25/25 | 25/25 | 25/25 |
| line-terminators | 17 | 24 | 41 | 41/41 | 41/41 | 41/41 | 41/41 | 41/41 |
| literals | 215 | 321 | 120 | 120/120 | 120/120 | 120/120 | 120/120 | 111/120 |
| punctuators | 1 | 10 | 11 | 11/11 | 11/11 | 11/11 | 11/11 | 11/11 |
| reserved-words | 14 | 12 | 26 | 26/26 | 26/26 | 26/26 | 26/26 | 26/26 |
| rest-parameters | 10 | 1 | 11 | 11/11 | 11/11 | 11/11 | 11/11 | 11/11 |
| source-text | 1 | 0 | 1 | 1/1 | 1/1 | 1/1 | 1/1 | 1/1 |
| statementList | 80 | 0 | 80 | 80/80 | 80/80 | 80/80 | 80/80 | 80/80 |
| statements | 5316 | 1513 | 120 | 119/120 | 118/120 | 119/120 | 118/120 | 114/120 |
| types | 102 | 11 | 91 | 87/91 | 87/91 | 87/91 | 87/91 | 87/91 |
| white-space | 61 | 6 | 67 | 67/67 | 67/67 | 67/67 | 67/67 | 67/67 |

goc-ng 与 native ng 的失败路径相同，goc-bellard 与 native Bellard 的失败路径相同。共同缺口是旧式全局 `var` 属性、少量该抛未抛的早期错误、3 个 `$262.createRealm`、2 个模块片段、1 个 decorator。Bellard 的两个构建比 ng 多过一个 destructuring 求值顺序测试，另失败 `decl-lex-restricted-global` 和 `using/static-init-await-binding-valid`。Goja 多出来的主要是 async generator、class fields、regexp `v` flag。

失败清单：

| 引擎 | 路径 | 结果 |
|---|---|---|
| goc-ng | destructuring/binding/keyed-destructuring-property-reference-target-evaluation-order-with-bindings.js | FAIL undefined: Test262Error: Actual [binding::source, binding::sourceKey, sourceKey, get source, binding::defaultValue, binding::varTarget] |
| goc-ng | eval-code/indirect/lex-env-heritage.js | FAIL ReferenceError: ReferenceError: x is not defined |
| goc-ng | eval-code/indirect/var-env-global-lex-non-strict.js | FAIL undefined: Test262Error: Expected SameValue(«undefined», «undefined») to be false |
| goc-ng | expressions/class/private-setter-brand-check-multiple-evaluations-of-class-realm-function-ctor.js | FAIL Error: Error: $262.createRealm |
| goc-ng | expressions/dynamic-import/assignment-expression/module-code-other_FIXTURE.js | FAIL SyntaxError: SyntaxError: unsupported keyword: export |
| goc-ng | expressions/dynamic-import/syntax/valid/nested-else-import-defer-script-code-valid.js | FAIL SyntaxError: SyntaxError: meta expected |
| goc-ng | global-code/S10.4.1_A1_T1.js | FAIL undefined: Test262Error: #2: variable x has property attribute DontDelete |
| goc-ng | global-code/decl-func.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| goc-ng | global-code/decl-var.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| goc-ng | global-code/script-decl-func.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| goc-ng | global-code/script-decl-lex-deletion.js | FAIL ReferenceError: ReferenceError: test262let is not defined |
| goc-ng | global-code/script-decl-lex-lex.js | FAIL undefined: Test262Error: `let` binding Expected a SyntaxError to be thrown but no exception was thrown at all |
| goc-ng | global-code/script-decl-lex-restricted-global.js | FAIL undefined: Test262Error: Expected a SyntaxError to be thrown but no exception was thrown at all |
| goc-ng | global-code/script-decl-lex-var-declared-via-eval.js | FAIL undefined: Test262Error: Expected SameValue(«undefined», «1») to be true |
| goc-ng | global-code/script-decl-lex-var.js | FAIL undefined: Test262Error: variable Expected a SyntaxError to be thrown but no exception was thrown at all |
| goc-ng | global-code/script-decl-lex.js | FAIL ReferenceError: ReferenceError: test262let is not defined |
| goc-ng | global-code/script-decl-var-collision.js | FAIL undefined: Test262Error: `var` on `let` binding Expected a SyntaxError to be thrown but no exception was thrown at all |
| goc-ng | global-code/script-decl-var.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| goc-ng | identifier-resolution/assign-to-global-undefined.js | FAIL expected ReferenceError |
| goc-ng | statements/class/decorator/syntax/valid/decorator-parenthesized-expr-identifier-reference.js | FAIL SyntaxError: SyntaxError: unexpected token in expression: '@' |
| goc-ng | types/reference/S8.7.1_A2.js | FAIL undefined: Test262Error: #1: y = 1; (delete y) === false. Actual: true |
| goc-ng | types/reference/S8.7_A5_T1.js | FAIL undefined: Test262Error: #3: obj = new Object(); var __ref = obj; delete __ref === false. Actual: true |
| goc-ng | types/reference/get-value-prop-base-primitive-realm.js | FAIL Error: Error: $262.createRealm |
| goc-ng | types/reference/put-value-prop-base-primitive-realm.js | FAIL Error: Error: $262.createRealm |
| goc-bellard | eval-code/indirect/lex-env-heritage.js | FAIL ReferenceError: ReferenceError: 'x' is not defined |
| goc-bellard | eval-code/indirect/var-env-global-lex-non-strict.js | FAIL undefined: Test262Error: Expected SameValue(«undefined», «undefined») to be false |
| goc-bellard | expressions/class/private-setter-brand-check-multiple-evaluations-of-class-realm-function-ctor.js | FAIL Error: Error: $262.createRealm |
| goc-bellard | expressions/dynamic-import/assignment-expression/module-code-other_FIXTURE.js | FAIL SyntaxError: SyntaxError: unsupported keyword: export |
| goc-bellard | expressions/dynamic-import/syntax/valid/nested-else-import-defer-script-code-valid.js | FAIL SyntaxError: SyntaxError: meta expected |
| goc-bellard | global-code/S10.4.1_A1_T1.js | FAIL undefined: Test262Error: #2: variable x has property attribute DontDelete |
| goc-bellard | global-code/decl-func.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| goc-bellard | global-code/decl-lex-restricted-global.js | FAIL expected SyntaxError |
| goc-bellard | global-code/decl-var.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| goc-bellard | global-code/script-decl-func.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| goc-bellard | global-code/script-decl-lex-deletion.js | FAIL ReferenceError: ReferenceError: 'test262let' is not defined |
| goc-bellard | global-code/script-decl-lex-lex.js | FAIL undefined: Test262Error: `let` binding Expected a SyntaxError to be thrown but no exception was thrown at all |
| goc-bellard | global-code/script-decl-lex-restricted-global.js | FAIL undefined: Test262Error: Expected a SyntaxError to be thrown but no exception was thrown at all |
| goc-bellard | global-code/script-decl-lex-var-declared-via-eval.js | FAIL undefined: Test262Error: Expected SameValue(«undefined», «1») to be true |
| goc-bellard | global-code/script-decl-lex-var.js | FAIL undefined: Test262Error: variable Expected a SyntaxError to be thrown but no exception was thrown at all |
| goc-bellard | global-code/script-decl-lex.js | FAIL ReferenceError: ReferenceError: 'test262let' is not defined |
| goc-bellard | global-code/script-decl-var-collision.js | FAIL undefined: Test262Error: `var` on `let` binding Expected a SyntaxError to be thrown but no exception was thrown at all |
| goc-bellard | global-code/script-decl-var.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| goc-bellard | identifier-resolution/assign-to-global-undefined.js | FAIL expected ReferenceError |
| goc-bellard | statements/class/decorator/syntax/valid/decorator-parenthesized-expr-identifier-reference.js | FAIL SyntaxError: SyntaxError: unexpected token in expression: '@' |
| goc-bellard | statements/using/static-init-await-binding-valid.js | FAIL SyntaxError: SyntaxError: expecting ';' |
| goc-bellard | types/reference/S8.7.1_A2.js | FAIL undefined: Test262Error: #1: y = 1; (delete y) === false. Actual: true |
| goc-bellard | types/reference/S8.7_A5_T1.js | FAIL undefined: Test262Error: #3: obj = new Object(); var __ref = obj; delete __ref === false. Actual: true |
| goc-bellard | types/reference/get-value-prop-base-primitive-realm.js | FAIL Error: Error: $262.createRealm |
| goc-bellard | types/reference/put-value-prop-base-primitive-realm.js | FAIL Error: Error: $262.createRealm |
| native ng | destructuring/binding/keyed-destructuring-property-reference-target-evaluation-order-with-bindings.js | FAIL undefined: Test262Error: Actual [binding::source, binding::sourceKey, sourceKey, get source, binding::defaultValue, binding::varTarget] |
| native ng | eval-code/indirect/lex-env-heritage.js | FAIL ReferenceError: ReferenceError: x is not defined |
| native ng | eval-code/indirect/var-env-global-lex-non-strict.js | FAIL undefined: Test262Error: Expected SameValue(«undefined», «undefined») to be false |
| native ng | expressions/class/private-setter-brand-check-multiple-evaluations-of-class-realm-function-ctor.js | FAIL Error: Error: $262.createRealm |
| native ng | expressions/dynamic-import/assignment-expression/module-code-other_FIXTURE.js | FAIL SyntaxError: SyntaxError: unsupported keyword: export |
| native ng | expressions/dynamic-import/syntax/valid/nested-else-import-defer-script-code-valid.js | FAIL SyntaxError: SyntaxError: meta expected |
| native ng | global-code/S10.4.1_A1_T1.js | FAIL undefined: Test262Error: #2: variable x has property attribute DontDelete |
| native ng | global-code/decl-func.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| native ng | global-code/decl-var.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| native ng | global-code/script-decl-func.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| native ng | global-code/script-decl-lex-deletion.js | FAIL ReferenceError: ReferenceError: test262let is not defined |
| native ng | global-code/script-decl-lex-lex.js | FAIL undefined: Test262Error: `let` binding Expected a SyntaxError to be thrown but no exception was thrown at all |
| native ng | global-code/script-decl-lex-restricted-global.js | FAIL undefined: Test262Error: Expected a SyntaxError to be thrown but no exception was thrown at all |
| native ng | global-code/script-decl-lex-var-declared-via-eval.js | FAIL undefined: Test262Error: Expected SameValue(«undefined», «1») to be true |
| native ng | global-code/script-decl-lex-var.js | FAIL undefined: Test262Error: variable Expected a SyntaxError to be thrown but no exception was thrown at all |
| native ng | global-code/script-decl-lex.js | FAIL ReferenceError: ReferenceError: test262let is not defined |
| native ng | global-code/script-decl-var-collision.js | FAIL undefined: Test262Error: `var` on `let` binding Expected a SyntaxError to be thrown but no exception was thrown at all |
| native ng | global-code/script-decl-var.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| native ng | identifier-resolution/assign-to-global-undefined.js | FAIL expected ReferenceError |
| native ng | statements/class/decorator/syntax/valid/decorator-parenthesized-expr-identifier-reference.js | FAIL SyntaxError: SyntaxError: unexpected token in expression: '@' |
| native ng | types/reference/S8.7.1_A2.js | FAIL undefined: Test262Error: #1: y = 1; (delete y) === false. Actual: true |
| native ng | types/reference/S8.7_A5_T1.js | FAIL undefined: Test262Error: #3: obj = new Object(); var __ref = obj; delete __ref === false. Actual: true |
| native ng | types/reference/get-value-prop-base-primitive-realm.js | FAIL Error: Error: $262.createRealm |
| native ng | types/reference/put-value-prop-base-primitive-realm.js | FAIL Error: Error: $262.createRealm |
| native Bellard | eval-code/indirect/lex-env-heritage.js | FAIL ReferenceError: ReferenceError: 'x' is not defined |
| native Bellard | eval-code/indirect/var-env-global-lex-non-strict.js | FAIL undefined: Test262Error: Expected SameValue(«undefined», «undefined») to be false |
| native Bellard | expressions/class/private-setter-brand-check-multiple-evaluations-of-class-realm-function-ctor.js | FAIL Error: Error: $262.createRealm |
| native Bellard | expressions/dynamic-import/assignment-expression/module-code-other_FIXTURE.js | FAIL SyntaxError: SyntaxError: unsupported keyword: export |
| native Bellard | expressions/dynamic-import/syntax/valid/nested-else-import-defer-script-code-valid.js | FAIL SyntaxError: SyntaxError: meta expected |
| native Bellard | global-code/S10.4.1_A1_T1.js | FAIL undefined: Test262Error: #2: variable x has property attribute DontDelete |
| native Bellard | global-code/decl-func.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| native Bellard | global-code/decl-lex-restricted-global.js | FAIL expected SyntaxError |
| native Bellard | global-code/decl-var.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| native Bellard | global-code/script-decl-func.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| native Bellard | global-code/script-decl-lex-deletion.js | FAIL ReferenceError: ReferenceError: 'test262let' is not defined |
| native Bellard | global-code/script-decl-lex-lex.js | FAIL undefined: Test262Error: `let` binding Expected a SyntaxError to be thrown but no exception was thrown at all |
| native Bellard | global-code/script-decl-lex-restricted-global.js | FAIL undefined: Test262Error: Expected a SyntaxError to be thrown but no exception was thrown at all |
| native Bellard | global-code/script-decl-lex-var-declared-via-eval.js | FAIL undefined: Test262Error: Expected SameValue(«undefined», «1») to be true |
| native Bellard | global-code/script-decl-lex-var.js | FAIL undefined: Test262Error: variable Expected a SyntaxError to be thrown but no exception was thrown at all |
| native Bellard | global-code/script-decl-lex.js | FAIL ReferenceError: ReferenceError: 'test262let' is not defined |
| native Bellard | global-code/script-decl-var-collision.js | FAIL undefined: Test262Error: `var` on `let` binding Expected a SyntaxError to be thrown but no exception was thrown at all |
| native Bellard | global-code/script-decl-var.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| native Bellard | identifier-resolution/assign-to-global-undefined.js | FAIL expected ReferenceError |
| native Bellard | statements/class/decorator/syntax/valid/decorator-parenthesized-expr-identifier-reference.js | FAIL SyntaxError: SyntaxError: unexpected token in expression: '@' |
| native Bellard | statements/using/static-init-await-binding-valid.js | FAIL SyntaxError: SyntaxError: expecting ';' |
| native Bellard | types/reference/S8.7.1_A2.js | FAIL undefined: Test262Error: #1: y = 1; (delete y) === false. Actual: true |
| native Bellard | types/reference/S8.7_A5_T1.js | FAIL undefined: Test262Error: #3: obj = new Object(); var __ref = obj; delete __ref === false. Actual: true |
| native Bellard | types/reference/get-value-prop-base-primitive-realm.js | FAIL Error: Error: $262.createRealm |
| native Bellard | types/reference/put-value-prop-base-primitive-realm.js | FAIL Error: Error: $262.createRealm |
| Goja | comments/hashbang/function-constructor.js | FAIL SyntaxError: SyntaxError: SyntaxError: Async generators are not supported yet at <eval>:16:33 |
| Goja | destructuring/binding/syntax/destructuring-array-parameters-function-arguments-length.js | FAIL SyntaxError: SyntaxError: SyntaxError: Async generators are not supported yet at <eval>:34:19 |
| Goja | destructuring/binding/syntax/destructuring-object-parameters-function-arguments-length.js | FAIL SyntaxError: SyntaxError: SyntaxError: Async generators are not supported yet at <eval>:34:19 |
| Goja | destructuring/binding/typedarray-backed-by-resizable-buffer.js | FAIL TypeError: TypeError: Object has no member 'resize' |
| Goja | eval-code/direct/async-gen-func-decl-a-preceding-parameter-is-named-arguments-declare-arguments.js | FAIL SyntaxError: SyntaxError: SyntaxError: Async generators are not supported yet at <eval>:12:1 |
| Goja | eval-code/direct/async-gen-func-decl-fn-body-cntns-arguments-lex-bind-declare-arguments-and-assign.js | FAIL SyntaxError: SyntaxError: SyntaxError: Async generators are not supported yet at <eval>:12:1 |
| Goja | eval-code/direct/async-gen-func-decl-no-pre-existing-arguments-bindings-are-present-declare-arguments-and-assign.js | FAIL SyntaxError: SyntaxError: SyntaxError: Async generators are not supported yet at <eval>:12:1 |
| Goja | eval-code/direct/async-gen-func-expr-a-preceding-parameter-is-named-arguments-declare-arguments-and-assign.js | FAIL SyntaxError: SyntaxError: SyntaxError: Async generators are not supported yet at <eval>:12:9 |
| Goja | eval-code/direct/async-gen-func-expr-fn-body-cntns-arguments-func-decl-declare-arguments.js | FAIL SyntaxError: SyntaxError: SyntaxError: Async generators are not supported yet at <eval>:12:9 |
| Goja | eval-code/direct/async-gen-func-expr-fn-body-cntns-arguments-var-bind-declare-arguments.js | FAIL SyntaxError: SyntaxError: SyntaxError: Async generators are not supported yet at <eval>:12:9 |
| Goja | eval-code/direct/async-gen-meth-a-following-parameter-is-named-arguments-declare-arguments.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 12:18 Unexpected token * (and 9 more errors) |
| Goja | eval-code/direct/async-gen-meth-fn-body-cntns-arguments-func-decl-declare-arguments.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 12:18 Unexpected token * (and 12 more errors) |
| Goja | eval-code/direct/async-gen-meth-fn-body-cntns-arguments-var-bind-declare-arguments-and-assign.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 12:18 Unexpected token * (and 16 more errors) |
| Goja | eval-code/direct/async-gen-named-func-expr-a-following-parameter-is-named-arguments-declare-arguments-and-assign.js | FAIL SyntaxError: SyntaxError: SyntaxError: Async generators are not supported yet at <eval>:12:9 |
| Goja | eval-code/direct/async-gen-named-func-expr-fn-body-cntns-arguments-func-decl-declare-arguments-and-assign.js | FAIL SyntaxError: SyntaxError: SyntaxError: Async generators are not supported yet at <eval>:12:9 |
| Goja | eval-code/direct/async-gen-named-func-expr-fn-body-cntns-arguments-lex-bind-declare-arguments.js | FAIL SyntaxError: SyntaxError: SyntaxError: Async generators are not supported yet at <eval>:12:9 |
| Goja | eval-code/direct/async-gen-named-func-expr-no-pre-existing-arguments-bindings-are-present-declare-arguments.js | FAIL SyntaxError: SyntaxError: SyntaxError: Async generators are not supported yet at <eval>:12:9 |
| Goja | eval-code/direct/var-env-global-lex-non-strict.js | FAIL expected SyntaxError |
| Goja | eval-code/indirect/lex-env-heritage.js | FAIL ReferenceError: ReferenceError: x is not defined |
| Goja | eval-code/indirect/var-env-global-lex-non-strict.js | FAIL undefined: Test262Error: Expected SameValue(«undefined», «undefined») to be false |
| Goja | expressions/async-generator/dstr/dflt-ary-ptrn-elision-step-err.js | FAIL SyntaxError: SyntaxError: SyntaxError: Async generators are not supported yet at <eval>:43:9 |
| Goja | expressions/async-generator/named-dflt-params-ref-self.js | FAIL SyntaxError: SyntaxError: SyntaxError: Async generators are not supported yet at <eval>:35:5 |
| Goja | expressions/class/dstr/async-gen-meth-obj-ptrn-prop-id-init-unresolvable.js | FAIL SyntaxError: SyntaxError: SyntaxError: Async generators are not supported yet at <eval>:62:3 |
| Goja | expressions/class/private-setter-brand-check-multiple-evaluations-of-class-realm-function-ctor.js | FAIL Error: Error: $262.createRealm |
| Goja | expressions/dynamic-import/assignment-expression/module-code-other_FIXTURE.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 6:1 Unexpected reserved word (and 2 more errors) |
| Goja | expressions/dynamic-import/syntax/valid/nested-async-arrow-function-await-nested-imports.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 26:9 Unexpected reserved word (and 2 more errors) |
| Goja | expressions/dynamic-import/syntax/valid/nested-else-import-defer-script-code-valid.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 28:3 Unexpected reserved word (and 1 more errors) |
| Goja | expressions/object/dstr/async-gen-meth-obj-init-undefined.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 32:10 Unexpected token * (and 4 more errors) |
| Goja | global-code/S10.4.1_A1_T1.js | FAIL undefined: Test262Error: #2: variable x has property attribute DontDelete |
| Goja | global-code/decl-func.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| Goja | global-code/decl-lex-restricted-global.js | FAIL expected SyntaxError |
| Goja | global-code/decl-var.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| Goja | global-code/script-decl-func.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| Goja | global-code/script-decl-lex-deletion.js | FAIL ReferenceError: ReferenceError: test262let is not defined |
| Goja | global-code/script-decl-lex-lex.js | FAIL undefined: Test262Error: `let` binding Expected a SyntaxError to be thrown but no exception was thrown at all |
| Goja | global-code/script-decl-lex-restricted-global.js | FAIL undefined: Test262Error: Expected a SyntaxError to be thrown but no exception was thrown at all |
| Goja | global-code/script-decl-lex-var-declared-via-eval.js | FAIL undefined: Test262Error: Expected SameValue(«undefined», «1») to be true |
| Goja | global-code/script-decl-lex-var.js | FAIL undefined: Test262Error: variable Expected a SyntaxError to be thrown but no exception was thrown at all |
| Goja | global-code/script-decl-lex.js | FAIL ReferenceError: ReferenceError: test262let is not defined |
| Goja | global-code/script-decl-var-collision.js | FAIL undefined: Test262Error: `var` on `let` binding Expected a SyntaxError to be thrown but no exception was thrown at all |
| Goja | global-code/script-decl-var.js | FAIL undefined: Test262Error: brandNew descriptor should not be configurable |
| Goja | identifiers/part-unicode-15.1.0-class-escaped.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 19:22 Unexpected token ILLEGAL (and 1 more errors) |
| Goja | identifiers/part-unicode-15.1.0-class.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 16:11 Unexpected token ILLEGAL (and 4 more errors) |
| Goja | identifiers/part-unicode-15.1.0.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 14:12 Unexpected token ILLEGAL (and 3 more errors) |
| Goja | identifiers/part-unicode-16.0.0-class.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 16:5 Unexpected token ILLEGAL (and 133 more errors) |
| Goja | identifiers/part-unicode-16.0.0.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 14:6 Unexpected token ILLEGAL (and 132 more errors) |
| Goja | identifiers/part-unicode-17.0.0-class.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 16:5 Unexpected token ILLEGAL (and 54 more errors) |
| Goja | identifiers/part-unicode-17.0.0.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 14:6 Unexpected token ILLEGAL (and 53 more errors) |
| Goja | identifiers/start-unicode-15.1.0-class.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 16:4 Unexpected token ILLEGAL (and 1865 more errors) |
| Goja | identifiers/start-unicode-15.1.0-escaped.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 16:5 Unexpected token ILLEGAL (and 1242 more errors) |
| Goja | identifiers/start-unicode-16.0.0-class-escaped.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 19:9 Unexpected token ILLEGAL (and 9 more errors) |
| Goja | identifiers/start-unicode-16.0.0-escaped.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 16:5 Unexpected token ILLEGAL (and 8602 more errors) |
| Goja | identifiers/start-unicode-17.0.0-class-escaped.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 19:9 Unexpected token ILLEGAL (and 9 more errors) |
| Goja | identifiers/start-unicode-17.0.0-escaped.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 16:5 Unexpected token ILLEGAL (and 9292 more errors) |
| Goja | literals/regexp/S7.8.5_A1.4_T2.js | FAIL undefined: Test262Error: Code unit: d800 Expected SameValue(«"\\\\\\ud800"», «"\\\ud800"») to be true |
| Goja | literals/regexp/S7.8.5_A2.1_T2.js | FAIL undefined: Test262Error: Code unit: d800 Expected SameValue(«"nnnn\\ud800"», «"nnnn\ud800"») to be true |
| Goja | literals/regexp/invalid-range-lookbehind.js | FAIL expected SyntaxError got String: Test262: This statement should not be evaluated. |
| Goja | literals/regexp/u-case-mapping.js | FAIL undefined: Test262Error: Case mapping is not applied in the absence of the `u` flag Expected SameValue(«true», «false») to be true |
| Goja | literals/regexp/u-invalid-range-lookahead.js | FAIL expected SyntaxError got String: Test262: This statement should not be evaluated. |
| Goja | literals/string/S7.8.4_A4.3_T2.js | FAIL expected SyntaxError got String: Test262: This statement should not be evaluated. |
| Goja | literals/string/legacy-non-octal-escape-sequence-2-strict-explicit-pragma.js | FAIL expected SyntaxError got String: Test262: This statement should not be evaluated. |
| Goja | literals/string/legacy-non-octal-escape-sequence-9-strict-explicit-pragma.js | FAIL expected SyntaxError got String: Test262: This statement should not be evaluated. |
| Goja | literals/string/legacy-octal-escape-sequence.js | FAIL undefined: Test262Error: \400 Expected SameValue(«"Ā"», «" 0"») to be true |
| Goja | statements/class/decorator/syntax/valid/decorator-parenthesized-expr-identifier-reference.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 54:1 Unexpected token ILLEGAL (and 7 more errors) |
| Goja | statements/class/dstr/async-gen-meth-dflt-ary-ptrn-elem-id-iter-val-err.js | FAIL SyntaxError: SyntaxError: SyntaxError: Async generators are not supported yet at <eval>:74:3 |
| Goja | statements/class/dstr/async-gen-meth-static-dflt-obj-ptrn-prop-id-init-throws.js | FAIL SyntaxError: SyntaxError: SyntaxError: Async generators are not supported yet at <eval>:57:10 |
| Goja | statements/for-await-of/let-block-with-newline.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 17:7 Unexpected token await (and 10 more errors) |
| Goja | statements/let/global-closure-set-before-initialization.js | FAIL undefined: Test262Error: Expected a ReferenceError to be thrown but no exception was thrown at all |
| Goja | statements/using/static-init-await-binding-valid.js | FAIL SyntaxError: SyntaxError: SyntaxError: <eval>: Line 17:20 Unexpected token await (and 5 more errors) |
| Goja | types/reference/S8.7.1_A2.js | FAIL undefined: Test262Error: #1: y = 1; (delete y) === false. Actual: true |
| Goja | types/reference/S8.7_A5_T1.js | FAIL undefined: Test262Error: #3: obj = new Object(); var __ref = obj; delete __ref === false. Actual: true |
| Goja | types/reference/get-value-prop-base-primitive-realm.js | FAIL Error: Error: $262.createRealm |
| Goja | types/reference/put-value-prop-base-primitive-realm.js | FAIL Error: Error: $262.createRealm |

## QuickJS 官方测试

![QuickJS 官方测试各文件通过数](charts/qjs-tests.svg)

Bellard 2026-06-04 的 `tests/test_language.js`、`test_closure.js`、`test_loop.js`、`test_bigint.js`、`test_builtin.js`，由 `ports/quickjs/tests/official.py` 拆成每个函数一个进程。`test_builtin.js` 加了 `--std`（gojacli 没有这个参数，不加），QuickJS 四家因此能用到 `std` / `os`。goc-ng 与 native ng 都是 73/77，差的四个函数相同；goc-bellard 与 native Bellard 都是 77/77。失败信息前面多了 qjscli 的 `qjscli:runtime: <t>:` 前缀。Goja 是 58/77，其中 `test_weak_map_cycles` 报 `std is not defined`。

| 文件 | n | goc-ng | goc-bellard | native ng | native Bellard | Goja |
|---|---:|---:|---:|---:|---:|---:|
| test_language.js | 27 | 26 | 27 | 26 | 27 | 23 |
| test_closure.js | 7 | 7 | 7 | 7 | 7 | 6 |
| test_loop.js | 18 | 17 | 18 | 17 | 18 | 17 |
| test_bigint.js | 4 | 4 | 4 | 4 | 4 | 3 |
| test_builtin.js | 21 | 19 | 21 | 19 | 21 | 9 |

逐函数。`pass` 以外的格子是失败信息。

| 文件 | 函数 | goc-ng | goc-bellard | native ng | native Bellard | Goja |
|---|---|---|---|---|---|---|
| test_language | test_op1 | pass | pass | pass | pass | pass |
| test_language | test_cvt | pass | pass | pass | pass | pass |
| test_language | test_eq | pass | pass | pass | pass | pass |
| test_language | test_inc_dec | pass | pass | pass | pass | pass |
| test_language | test_op2 | pass | pass | pass | pass | pass |
| test_language | test_constructor | pass | pass | pass | pass | FAIL Error: assertion failed: got \|Value is not a constructor\|, expected \|G i |
| test_language | test_delete | pass | pass | pass | pass | pass |
| test_language | test_prototype | pass | pass | pass | pass | pass |
| test_language | test_arguments | pass | pass | pass | pass | pass |
| test_language | test_class | pass | pass | pass | pass | FAIL SyntaxError: SyntaxError: <t>: Line 91:15 Unexpected token = (and 3 more er |
| test_language | test_template | pass | pass | pass | pass | pass |
| test_language | test_template_skip | pass | pass | pass | pass | pass |
| test_language | test_object_literal | pass | pass | pass | pass | pass |
| test_language | test_regexp_skip | pass | pass | pass | pass | pass |
| test_language | test_labels | pass | pass | pass | pass | pass |
| test_language | test_labels2 | pass | pass | pass | pass | pass |
| test_language | test_destructuring | pass | pass | pass | pass | pass |
| test_language | test_spread | pass | pass | pass | pass | pass |
| test_language | test_function_length | pass | pass | pass | pass | pass |
| test_language | test_argument_scope | pass | pass | pass | pass | FAIL Error: assertion failed: got \|undefined\|, expected \|12\| at Error (nativ |
| test_language | test_function_expr_name | pass | pass | pass | pass | pass |
| test_language | test_parse_semicolon | pass | pass | pass | pass | pass |
| test_language | test_optional_chaining | pass | pass | pass | pass | FAIL Error: assertion failed: got \|{"b":{"c":2}}\|, expected \|{"b":{}}\| (opti |
| test_language | test_parse_arrow_function | pass | pass | pass | pass | pass |
| test_language | test_unicode_ident | FAIL qjscli:runtime: <t>: Error: assertion failed: got \|number\|, expected \|un | pass | FAIL Error: assertion failed: got \|number\|, expected \|undefined\| | pass | pass |
| test_language | test_global_var_opt | pass | pass | pass | pass | pass |
| test_language | test_number_literals | pass | pass | pass | pass | pass |
| test_closure | test_closure1 | pass | pass | pass | pass | pass |
| test_closure | test_closure2 | pass | pass | pass | pass | pass |
| test_closure | test_closure3 | pass | pass | pass | pass | pass |
| test_closure | test_arrow_function | pass | pass | pass | pass | FAIL Error: assertion failed: got \|4\|, expected \|2\| at Error (native) |
| test_closure | test_with | pass | pass | pass | pass | pass |
| test_closure | test_eval_closure | pass | pass | pass | pass | pass |
| test_closure | test_eval_const | pass | pass | pass | pass | pass |
| test_loop | test_while | pass | pass | pass | pass | pass |
| test_loop | test_while_break | pass | pass | pass | pass | pass |
| test_loop | test_do_while | pass | pass | pass | pass | pass |
| test_loop | test_for | pass | pass | pass | pass | pass |
| test_loop | test_for_break | pass | pass | pass | pass | pass |
| test_loop | test_switch1 | pass | pass | pass | pass | pass |
| test_loop | test_switch2 | pass | pass | pass | pass | pass |
| test_loop | test_for_in | pass | pass | pass | pass | FAIL SyntaxError: SyntaxError: <t>: Line 90:17 for-in loop variable declaration  |
| test_loop | test_for_in2 | pass | pass | pass | pass | pass |
| test_loop | test_for_in_proxy | FAIL qjscli:runtime: <t>: Error: assertion failed: got \|false\|, expected \|tru | pass | FAIL Error: assertion failed: got \|false\|, expected \|true\| | pass | pass |
| test_loop | test_try_catch1 | pass | pass | pass | pass | pass |
| test_loop | test_try_catch2 | pass | pass | pass | pass | pass |
| test_loop | test_try_catch3 | pass | pass | pass | pass | pass |
| test_loop | test_try_catch4 | pass | pass | pass | pass | pass |
| test_loop | test_try_catch5 | pass | pass | pass | pass | pass |
| test_loop | test_try_catch6 | pass | pass | pass | pass | pass |
| test_loop | test_try_catch7 | pass | pass | pass | pass | pass |
| test_loop | test_try_catch8 | pass | pass | pass | pass | pass |
| test_bigint | test_bigint1 | pass | pass | pass | pass | pass |
| test_bigint | test_bigint2 | pass | pass | pass | pass | pass |
| test_bigint | test_bigint3 | pass | pass | pass | pass | FAIL Error: assertion failed: got \|-1\|, expected \|18446744073709552000\| at E |
| test_bigint | test_pi | pass | pass | pass | pass | pass |
| test_builtin | test | pass | pass | pass | pass | pass |
| test_builtin | test_function | pass | pass | pass | pass | pass |
| test_builtin | test_enum | pass | pass | pass | pass | pass |
| test_builtin | test_array | pass | pass | pass | pass | pass |
| test_builtin | test_string | pass | pass | pass | pass | FAIL panic: unexpected unicode length while parsing '\u{10ffff}' |
| test_builtin | test_math | pass | pass | pass | pass | FAIL TypeError: Object has no member 'sumPrecise' at test_math (<t>:68:27(137)) |
| test_builtin | test_number | pass | pass | pass | pass | pass |
| test_builtin | test_eval | pass | pass | pass | pass | FAIL TypeError: Cannot read property 'length' of undefined at <eval>:1:11(2) |
| test_builtin | test_typed_array | pass | pass | pass | pass | FAIL ReferenceError: Float16Array is not defined at test_typed_array (<t>:139:13 |
| test_builtin | test_json | FAIL qjscli:runtime: <t>: Error: unexpected line or column number. error=Bad esc | pass | FAIL Error: unexpected line or column number. error=Bad escaped character in JSO | pass | FAIL Error: unexpected line or column number. error=invalid character 'x' in str |
| test_builtin | test_date | pass | pass | pass | pass | FAIL Error: assertion failed: got number:\|29256\|, expected number:\|29312\| (o |
| test_builtin | test_regexp | pass | pass | pass | pass | FAIL SyntaxError: SyntaxError: Invalid flags supplied to RegExp constructor 'gvi |
| test_builtin | test_symbol | pass | pass | pass | pass | pass |
| test_builtin | test_map | pass | pass | pass | pass | pass |
| test_builtin | test_weak_map | pass | pass | pass | pass | FAIL TypeError: Value is not an object: x1 at set (native) |
| test_builtin | test_weak_map_cycles | pass | pass | pass | pass | FAIL ReferenceError: std is not defined at test_weak_map_cycles (<t>:24:5(15)) |
| test_builtin | test_weak_ref | pass | pass | pass | pass | FAIL ReferenceError: WeakRef is not defined at test_weak_ref (<t>:61:18(18)) |
| test_builtin | test_finalization_registry | pass | pass | pass | pass | FAIL ReferenceError: FinalizationRegistry is not defined at test_finalization_re |
| test_builtin | test_generator | pass | pass | pass | pass | pass |
| test_builtin | test_rope | pass | pass | pass | pass | pass |
| test_builtin | test_line_column_numbers | FAIL qjscli:runtime: <t>: Error: unexpected line or column number. error=hello.g | pass | FAIL Error: unexpected line or column number. error=hello.got \|    at <eval> (< | pass | FAIL Error: unexpected line or column number. error=SyntaxError: <eval>: Line 2: |

## SunSpider 1.0.2

![SunSpider 各项相对 native ng 的耗时](charts/sunspider.svg)

![SunSpider 五引擎绝对耗时，对数轴](charts/sunspider-log.svg)

第一张图是每项耗时除以 native ng 的耗时（对数轴，虚线是 native ng），第二张是五家的绝对耗时（对数轴）。两张图都包含 Goja。

WebKit `sunspider-1.0.2`，由 `bench/sunspider-wrap.py` 包装：每个文件包进一个函数，`document.write` 打了桩。先连续调用 150 ms 定下次数 n，再跑 5 批、每批 n 次，取最快一批的平均单次耗时，用 `Date.now` 计时。ms/次，越低越快，每项取 3 轮中位数。

Goja 的 `3d-cube` 仍然失败（向量和与期望值差在最后几位），所以五家的几何平均是 25 项，不含 Goja 的四个 QuickJS 构建的几何平均是 26 项。两个 goc 构建在全部 26 项上都通过。

| 测试 | goc-ng | goc-bellard | native ng | native Bellard | Goja | goc-ng/ng | goc-bellard/Bellard |
|---|---:|---:|---:|---:|---:|---:|---:|
| 3d-cube | 21.12 | 18.33 | 19.88 | 14.91 | 失败 | 1.06 | 1.23 |
| 3d-morph | 15.70 | 11.62 | 16.20 | 11.14 | 98.50 | 0.97 | 1.04 |
| 3d-raytrace | 1.18 | 0.92 | 1.08 | 0.79 | 39.50 | 1.09 | 1.17 |
| access-binary-trees | 10.71 | 9.81 | 9.93 | 8.59 | 38.00 | 1.08 | 1.14 |
| access-fannkuch | 56.33 | 30.40 | 55.00 | 28.50 | 123.50 | 1.02 | 1.07 |
| access-nbody | 13.17 | 12.75 | 13.91 | 11.54 | 104.00 | 0.95 | 1.10 |
| access-nsieve | 26.83 | 15.60 | 27.17 | 13.42 | 80.00 | 0.99 | 1.16 |
| bitops-3bit-bits-in-byte | 7.40 | 7.55 | 8.78 | 7.25 | 56.00 | 0.84 | 1.04 |
| bitops-bits-in-byte | 13.25 | 12.67 | 15.80 | 12.50 | 75.00 | 0.84 | 1.01 |
| bitops-bitwise-and | 8.67 | 6.38 | 10.00 | 5.62 | 88.00 | 0.87 | 1.14 |
| bitops-nsieve-bits | 13.58 | 13.00 | 16.30 | 11.21 | 149.00 | 0.83 | 1.16 |
| controlflow-recursive | 6.04 | 6.16 | 5.63 | 5.28 | 19.25 | 1.07 | 1.17 |
| crypto-aes | 18.22 | 12.31 | 17.33 | 11.54 | 66.00 | 1.05 | 1.07 |
| crypto-md5 | 6.16 | 5.67 | 6.08 | 5.43 | 52.67 | 1.01 | 1.04 |
| crypto-sha1 | 6.04 | 5.48 | 6.20 | 5.14 | 48.50 | 0.97 | 1.07 |
| date-format-tofte | 4.17 | 3.14 | 3.14 | 2.50 | 17.00 | 1.33 | 1.26 |
| date-format-xparb | 1.08 | 1.18 | 1.50 | 1.27 | 4.83 | 0.72 | 0.93 |
| math-cordic | 18.11 | 18.11 | 18.44 | 17.44 | 99.50 | 0.98 | 1.04 |
| math-partial-sums | 9.88 | 8.94 | 9.18 | 8.05 | 73.67 | 1.08 | 1.11 |
| math-spectral-norm | 8.21 | 10.27 | 7.55 | 6.39 | 41.00 | 1.09 | 1.61 |
| regexp-dna | 22.67 | 20.00 | 22.00 | 12.25 | 60.00 | 1.03 | 1.63 |
| string-base64 | 12.83 | 12.75 | 11.21 | 10.71 | 89.50 | 1.14 | 1.19 |
| string-fasta | 41.75 | 18.11 | 35.80 | 18.00 | 91.50 | 1.17 | 1.01 |
| string-tagcloud | 24.67 | 19.25 | 21.29 | 15.90 | 140.00 | 1.16 | 1.21 |
| string-unpack-code | 40.50 | 35.40 | 33.80 | 29.60 | 54.00 | 1.20 | 1.20 |
| string-validate-input | 10.71 | 8.88 | 9.18 | 7.70 | 211.00 | 1.17 | 1.15 |
| **几何平均 25 项（五家都通过）** | **11.18** | **9.39** | **10.99** | **8.24** | **61.49** | **1.02** | **1.14** |
| **几何平均 26 项（四个 QuickJS 构建都通过，不含 Goja）** | **11.45** | **9.63** | **11.24** | **8.43** | — | **1.02** | **1.14** |

goc-ng 比 native ng 快的几项里，`date-format-xparb` 是 0.72，`bitops-nsieve-bits` 是 0.83，`bitops-bits-in-byte` 和 `bitops-3bit-bits-in-byte` 都是 0.84。慢得最多的是 `date-format-tofte`（1.33）、`string-unpack-code`（1.20）、`string-validate-input` 和 `string-fasta`（都是 1.17）。`3d-morph` 是 0.97，`math-partial-sums` 是 1.08。goc-bellard 对 gcc 版 Bellard 慢得最多的是 `regexp-dna`（1.63）和 `math-spectral-norm`（1.61），然后是 `date-format-tofte`（1.26）和 `string-tagcloud`（1.21）；`3d-morph` 是 1.04，`math-partial-sums` 是 1.11。这些比值没有再用 profile 拆开。

各轮的几何平均（同一批 25 项）：

| 引擎 | 各轮几何平均（25 项） |
|---|---|
| goc-ng | 11.23 / 11.31 / 11.12 |
| goc-bellard | 9.46 / 9.36 / 9.36 |
| native ng | 11.12 / 11.01 / 11.00 |
| native Bellard | 8.36 / 8.22 / 8.23 |
| Goja | 61.43 / 61.51 / 61.29 |

## microbench

![microbench 分组](charts/micro-groups.svg)

![microbench 各项相对 native ng 的耗时](charts/micro-ratio.svg)

第二张图是每项耗时除以 native ng 的耗时，goc-ng、goc-bellard、native Bellard、Goja 四家并排（对数轴，虚线是 native ng），按 goc-ng 的比值从慢到快排。

Bellard 树的 `tests/microbench.js`，前面加了一行 `console` 兜底（goc 的 qjscli 没有 `console` 全局）。TIME 列，ns/op，越低越快，每项取 3 轮中位数。没有参考文件，所以 SCORE 列是空的。

- 五家都用 `performance.now` 计时。goc-bellard 的 `performance.now` 由 qjscli 宿主提供，Goja 的由 `bench/goja` 提供。
- Goja 把 `Date.prototype.toGMTString` 指到 `toUTCString` 才能跑完（`gojacli --micro`），否则会停在 `date_parse`。

|  | goc-ng | goc-bellard | native ng | native Bellard | Goja | goc-ng/ng | goc-bellard/Bellard |
|---|---:|---:|---:|---:|---:|---:|---:|
| TIME 总和（中位数） | 11695 | 4502 | 10535 | 4010 | 24742 | 1.11 | 1.12 |
| 几何平均 72 项 | 46.7 | 35.5 | 42.9 | 31.4 | 152.1 | 1.09 | 1.13 |

TIME 总和被 `map_set_int` 和 `map_set_bigint` 这两项主导：native ng 和 goc-ng 在这两项上都要 3 到 4 µs，两个 Bellard 构建只要 0.1 µs 左右。所以总和不宜直接比，几何平均更能反映整体。

分组是按测试名前缀划的，每项只属于一组，规则在 `bench/report/summarize.py` 的 `MICRO_GROUPS` 里。组内是几何平均。

| 组 | 项数 | goc-ng | goc-bellard | native ng | native Bellard | Goja | goc-ng/ng | goc-bellard/Bellard |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| loop | 4 | 13.6 | 14.2 | 13.9 | 12.6 | 45.8 | 0.98 | 1.13 |
| prop | 6 | 27.1 | 24.6 | 25.8 | 19.0 | 97.3 | 1.05 | 1.30 |
| var | 8 | 28.3 | 23.6 | 26.3 | 21.8 | 187.5 | 1.08 | 1.08 |
| call | 3 | 24.1 | 23.1 | 20.2 | 20.6 | 71.5 | 1.19 | 1.12 |
| array | 16 | 23.2 | 18.7 | 21.7 | 16.6 | 84.1 | 1.07 | 1.13 |
| string | 11 | 44.7 | 33.3 | 41.7 | 30.9 | 237.7 | 1.07 | 1.08 |
| numconv | 7 | 91.7 | 84.4 | 78.9 | 77.1 | 168.9 | 1.16 | 1.09 |
| arith | 3 | 22.2 | 19.9 | 23.0 | 19.0 | 112.8 | 0.96 | 1.05 |
| bigint | 3 | 57.1 | 41.0 | 54.5 | 37.5 | 182.2 | 1.05 | 1.09 |
| map | 6 | 451.8 | 126.6 | 401.2 | 110.3 | 380.0 | 1.13 | 1.15 |
| regexp | 3 | 412.7 | 246.8 | 336.6 | 198.7 | 964.6 | 1.23 | 1.24 |
| date | 2 | 173.8 | 164.8 | 136.2 | 128.3 | 282.9 | 1.28 | 1.28 |

goc-ng 各组对 native ng 在 0.96 到 1.28 之间：`arith` 是 0.96，`loop` 是 0.98，偏慢的是 `date`（1.28）、`regexp`（1.23）、`call`（1.19）和 `numconv`（1.16）。goc-bellard 对 gcc 版 Bellard 各组在 1.05 到 1.30 之间，最高的是 `prop`（1.30）、`date`（1.28）和 `regexp`（1.24）；`string` 组是 1.08。

最慢的几项（按 goc-ng / native ng 排），同时列出 goc-bellard/Bellard、Bellard/ng 和 Goja/ng：

| 测试 | goc-ng/ng | goc-bellard/Bellard | Bellard/ng | Goja/ng |
|---|---:|---:|---:|---:|
| date_now | 1.53 | 1.67 | 0.86 | 2.74 |
| int_toString | 1.31 | 1.21 | 1.00 | 3.15 |
| sort_bench | 1.30 | 1.37 | 0.92 | 3.53 |
| regexp_utf16 | 1.26 | 1.28 | 0.74 | 6.53 |
| array_slice | 1.23 | 1.22 | 1.18 | 5.08 |
| func_call | 1.23 | 1.12 | 1.09 | 3.77 |
| regexp_replace | 1.22 | 1.21 | 0.38 | 0.80 |
| prop_clone | 1.21 | 1.07 | 1.00 | 5.37 |

按 goc-bellard / native Bellard 排的最慢几项：

| 测试 | goc-ng/ng | goc-bellard/Bellard | Bellard/ng | Goja/ng |
|---|---:|---:|---:|---:|
| prop_write | 0.99 | 2.11 | 0.45 | 2.74 |
| date_now | 1.53 | 1.67 | 0.86 | 2.74 |
| prop_update | 1.02 | 1.50 | 0.66 | 4.63 |
| sort_bench | 1.30 | 1.37 | 0.92 | 3.53 |
| array_hole_length_decr | 1.19 | 1.33 | 0.80 | 2.82 |
| regexp_utf16 | 1.26 | 1.28 | 0.74 | 6.53 |
| typed_array_read | 1.03 | 1.27 | 0.99 | 4.12 |
| regexp_ascii | 1.20 | 1.24 | 0.73 | 4.52 |

两个 goc 构建共同偏慢的单项是 `date_now`（goc-ng 70.4 ns 对 native ng 46.0 ns，1.53 倍；goc-bellard 66.2 ns 对 gcc 版 39.7 ns，1.67 倍）。`date_parse` 已经接近原生（1.06 和 0.99）。goc-ng 其余偏慢的是 `int_toString`（1.31）、`sort_bench`（1.30）和 `regexp_utf16`（1.26）；最快的几项是 `empty_do_loop`（0.89）、`string_length` 和 `array_update`（都是 0.90）。goc-bellard 最慢的是 `prop_write`（13.7 ns 对 6.5 ns，2.11 倍）、`date_now`、`prop_update`（1.50）和 `sort_bench`（1.37）。`string_build1`、`string_build1x`、`string_build2c` 对 gcc 版是 1.02、1.02 和 1.01。这些单项没有再用 profile 拆开。

全部 TIME。

| 测试 | 组 | goc-ng | goc-bellard | native ng | native Bellard | Goja | goc-ng/ng | goc-bellard/Bellard |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| arguments_read | var | 149.83 | 116.60 | 133.89 | 107.83 | 801.44 | 1.12 | 1.08 |
| arguments_strict_read | var | 119.73 | 91.88 | 105.70 | 83.62 | 764.70 | 1.13 | 1.10 |
| array_for | array | 15.84 | 17.06 | 16.49 | 15.36 | 79.56 | 0.96 | 1.11 |
| array_for_in | array | 53.29 | 41.58 | 46.05 | 39.81 | 259.66 | 1.16 | 1.04 |
| array_for_of | array | 19.56 | 17.76 | 18.55 | 18.01 | 272.50 | 1.05 | 0.99 |
| array_hole_length_decr | array | 52.69 | 46.89 | 44.11 | 35.27 | 124.41 | 1.19 | 1.33 |
| array_length_decr | array | 38.24 | 40.14 | 33.51 | 34.14 | 136.89 | 1.14 | 1.18 |
| array_length_read | array | 10.13 | 9.95 | 10.65 | 9.54 | 48.39 | 0.95 | 1.04 |
| array_pop | array | 66.05 | 68.22 | 58.60 | 60.11 | 159.99 | 1.13 | 1.13 |
| array_prop_create | array | 31.00 | 14.95 | 31.02 | 13.99 | 121.01 | 1.00 | 1.07 |
| array_push | array | 32.23 | 33.88 | 30.41 | 29.83 | 179.19 | 1.06 | 1.14 |
| array_read | array | 10.24 | 9.35 | 10.14 | 8.63 | 44.27 | 1.01 | 1.08 |
| array_slice | array | 14.37 | 16.86 | 11.66 | 13.80 | 59.20 | 1.23 | 1.22 |
| array_update | array | 13.58 | 9.71 | 15.14 | 9.84 | 60.84 | 0.90 | 0.99 |
| array_write | array | 27.24 | 7.04 | 26.33 | 7.04 | 27.56 | 1.03 | 1.00 |
| bigint256_arith | bigint | 97.88 | 76.28 | 87.75 | 77.15 | 193.26 | 1.12 | 0.99 |
| bigint32_arith | bigint | 36.75 | 26.39 | 36.97 | 22.51 | 176.55 | 0.99 | 1.17 |
| bigint64_arith | bigint | 51.62 | 34.35 | 49.85 | 30.41 | 177.23 | 1.04 | 1.13 |
| date_now | date | 70.43 | 66.17 | 46.00 | 39.67 | 125.93 | 1.53 | 1.67 |
| date_parse | date | 428.87 | 410.55 | 403.46 | 414.73 | 635.55 | 1.06 | 0.99 |
| empty_do_loop | loop | 12.25 | 13.76 | 13.80 | 12.87 | 47.23 | 0.89 | 1.07 |
| empty_down_loop | loop | 13.37 | 14.32 | 14.00 | 12.92 | 42.36 | 0.95 | 1.11 |
| empty_down_loop2 | loop | 16.25 | 17.50 | 16.01 | 15.76 | 51.15 | 1.01 | 1.11 |
| empty_loop | loop | 12.75 | 11.70 | 11.97 | 9.50 | 43.03 | 1.07 | 1.23 |
| float_arith | arith | 22.32 | 18.76 | 23.42 | 18.26 | 143.16 | 0.95 | 1.03 |
| float_toExponential | numconv | 103.04 | 96.53 | 87.91 | 82.79 | 192.91 | 1.17 | 1.17 |
| float_toFixed | numconv | 90.44 | 82.77 | 78.85 | 74.53 | 419.64 | 1.15 | 1.11 |
| float_toPrecision | numconv | 99.39 | 91.92 | 87.81 | 84.10 | 208.97 | 1.13 | 1.09 |
| float_toString | numconv | 186.92 | 180.50 | 166.95 | 171.88 | 166.08 | 1.12 | 1.05 |
| float_to_string | numconv | 174.53 | 165.20 | 155.04 | 159.17 | 154.79 | 1.13 | 1.04 |
| func_call | call | 22.39 | 22.36 | 18.22 | 19.93 | 68.60 | 1.23 | 1.12 |
| func_closure_call | call | 23.85 | 23.55 | 20.39 | 20.97 | 69.77 | 1.17 | 1.12 |
| global_destruct | var | 36.44 | 31.07 | 31.30 | 29.05 | 268.29 | 1.16 | 1.07 |
| global_destruct_strict | var | 36.60 | 31.15 | 31.40 | 29.08 | 291.08 | 1.17 | 1.07 |
| global_func_call | call | 26.05 | 23.26 | 22.26 | 21.05 | 76.39 | 1.17 | 1.10 |
| global_read | var | 8.81 | 7.16 | 9.16 | 7.06 | 43.15 | 0.96 | 1.01 |
| global_write | var | 8.45 | 7.55 | 8.92 | 6.67 | 59.19 | 0.95 | 1.13 |
| global_write_strict | var | 8.82 | 7.59 | 8.85 | 6.75 | 81.15 | 1.00 | 1.12 |
| int_arith | arith | 15.85 | 14.39 | 17.30 | 14.26 | 87.56 | 0.92 | 1.01 |
| int_toString | numconv | 49.98 | 46.26 | 38.20 | 38.29 | 120.21 | 1.31 | 1.21 |
| int_to_string | numconv | 36.05 | 30.02 | 31.56 | 29.92 | 75.16 | 1.14 | 1.00 |
| local_destruct | var | 26.48 | 23.00 | 22.47 | 21.37 | 153.82 | 1.18 | 1.08 |
| map_delete | map | 181.22 | 184.57 | 153.71 | 152.12 | 475.96 | 1.18 | 1.21 |
| map_set_bigint | map | 3222.01 | 127.20 | 2807.38 | 111.37 | 448.93 | 1.15 | 1.14 |
| map_set_int | map | 2625.11 | 94.89 | 2603.69 | 86.11 | 271.48 | 1.01 | 1.10 |
| map_set_string | map | 183.74 | 176.99 | 151.72 | 156.45 | 442.08 | 1.21 | 1.13 |
| math_min | arith | 30.78 | 29.17 | 30.00 | 26.46 | 114.46 | 1.03 | 1.10 |
| prop_clone | prop | 45.91 | 40.54 | 37.86 | 38.03 | 203.39 | 1.21 | 1.07 |
| prop_create | prop | 55.95 | 42.95 | 51.19 | 35.65 | 106.20 | 1.09 | 1.20 |
| prop_delete | prop | 72.54 | 66.23 | 65.25 | 61.71 | 285.15 | 1.11 | 1.07 |
| prop_read | prop | 9.84 | 9.34 | 10.74 | 8.59 | 50.00 | 0.92 | 1.09 |
| prop_update | prop | 15.40 | 14.94 | 15.16 | 9.96 | 70.23 | 1.02 | 1.50 |
| prop_write | prop | 14.17 | 13.65 | 14.31 | 6.47 | 39.27 | 0.99 | 2.11 |
| regexp_ascii | regexp | 210.63 | 158.22 | 176.13 | 127.95 | 796.71 | 1.20 | 1.24 |
| regexp_replace | regexp | 1469.16 | 560.02 | 1199.47 | 461.26 | 956.77 | 1.22 | 1.21 |
| regexp_utf16 | regexp | 227.07 | 169.57 | 180.45 | 132.88 | 1177.51 | 1.26 | 1.28 |
| sort_bench | array | 16.84 | 16.34 | 12.96 | 11.95 | 45.76 | 1.30 | 1.37 |
| string_build1 | string | 41.68 | 19.02 | 37.90 | 18.58 | 105.25 | 1.10 | 1.02 |
| string_build1x | string | 40.90 | 18.89 | 37.21 | 18.58 | 111.02 | 1.10 | 1.02 |
| string_build2 | string | 44.53 | 39.69 | 40.87 | 33.95 | 110.74 | 1.09 | 1.17 |
| string_build2c | string | 48.25 | 22.16 | 49.23 | 21.86 | 199.26 | 0.98 | 1.01 |
| string_build3 | string | 43.32 | 35.36 | 39.41 | 32.65 | 110.51 | 1.10 | 1.08 |
| string_build4 | string | 44.25 | 43.33 | 41.30 | 35.94 | 118.23 | 1.07 | 1.21 |
| string_build_large1 | string | 57.44 | 46.93 | 48.80 | 38.29 | 4906.94 | 1.18 | 1.23 |
| string_build_large2 | string | 52.31 | 40.66 | 46.30 | 39.83 | 5040.00 | 1.13 | 1.02 |
| string_length | string | 11.07 | 10.88 | 12.36 | 10.47 | 88.65 | 0.90 | 1.04 |
| string_to_float | string | 89.08 | 86.09 | 82.29 | 83.72 | 156.86 | 1.08 | 1.03 |
| string_to_int | string | 68.13 | 64.36 | 61.91 | 60.64 | 118.25 | 1.10 | 1.06 |
| typed_array_read | array | 11.43 | 13.98 | 11.08 | 11.02 | 45.65 | 1.03 | 1.27 |
| typed_array_write | array | 29.28 | 11.60 | 28.95 | 10.11 | 42.21 | 1.01 | 1.15 |
| weak_map_delete | map | 250.92 | 157.89 | 224.10 | 141.04 | 592.53 | 1.12 | 1.12 |
| weak_map_set | map | 120.32 | 66.11 | 109.15 | 55.81 | 198.02 | 1.10 | 1.18 |

## 内存占用

![各负载的峰值 RSS](charts/mem-peak.svg)

![多实例：总 RSS 和每个 runtime 的内存](charts/mem-scaling.svg)

这一节在 2026-10-09 约 00:19–01:02（CST）测量，由 `bench/mem.sh` 一次跑完，紧接在计时套件和 clang 参考之后。单位 MiB 和 KiB 都按 1024 进位，越低越好。

测量分两部分：

- 峰值 RSS：每个负载都在一个新进程里运行，用 `/usr/bin/time -v` 读 `Maximum resident set size`。命令行和计时套件相同（goc-ng 和 goc-bellard 用 `qjscli --stack-size 16384 --script`，native ng 加 `-C`），也用 `taskset -c 3` 固定在同一个核上。每个引擎跑 3 轮，轮与轮之间轮换引擎顺序，表里是中位数。仓库里没有 `alloc.js` 和 `mapset.js`，这两项没有测。
- 多实例：一个进程里建 N 个 JS runtime，每个都跑完一小段脚本（[`ports/quickjs/cli/instance.js`](../../ports/quickjs/cli/instance.js)）后保持存活，然后读进程的 `VmRSS`。N 取 0、1、10、100、1000，每个点跑 3 次取中位数。这部分没有绑核，理由见本节末尾的注意事项。

### 空载与各负载的峰值

空脚本是一个空文件，它的峰值就是引擎进程本身的空载占用。V8-v7 的 8 个子项各跑一个进程：文件还是 `bench-v8.js`，只是在 `Run()` 前把 `BenchmarkSuite.suites` 过滤成一个，所以其他子项的代码仍会被解析，但不会运行。SunSpider 每个文件本来就是一个进程，这里取 26 个文件里的最大值，每个文件的数字列在后面。

| 负载 | goc-ng | goc-bellard | native ng | native Bellard | Goja | goc-ng/ng | goc-bellard/Bellard | Bellard/ng | Goja/ng |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 空脚本（空载） | 8.2 | 8.1 | 2.8 | 2.8 | 5.6 | 2.93 | 2.87 | 1.00 | 2.00 |
| V8 Richards | 12.4 | 12.2 | 6.7 | 6.6 | 23.1 | 1.85 | 1.86 | 0.98 | 3.45 |
| V8 DeltaBlue | 12.6 | 12.6 | 6.9 | 6.9 | 24.0 | 1.81 | 1.82 | 0.99 | 3.46 |
| V8 Crypto | 12.0 | 11.4 | 6.0 | 5.6 | 24.6 | 2.00 | 2.03 | 0.94 | 4.10 |
| V8 RayTrace | 12.0 | 11.4 | 6.0 | 5.8 | 27.5 | 2.00 | 1.97 | 0.97 | 4.58 |
| V8 EarleyBoyer | 24.2 | 24.0 | 18.8 | 18.5 | 127.4 | 1.28 | 1.30 | 0.98 | 6.76 |
| V8 RegExp | 14.4 | 14.1 | 8.6 | 8.2 | 38.1 | 1.67 | 1.70 | 0.96 | 4.42 |
| V8 Splay | 164.2 | 170.1 | 154.9 | 146.2 | 1462.2 | 1.06 | 1.16 | 0.94 | 9.44 |
| V8 NavierStokes | 14.2 | 13.9 | 8.0 | 7.8 | 33.6 | 1.78 | 1.77 | 0.98 | 4.20 |
| V8-v7 整套 | 164.4 | 155.8 | 155.6 | 146.9 | 1470.7 | 1.06 | 1.06 | 0.94 | 9.45 |
| SunSpider（26 个文件中的最大值） | 14.6 | 15.4 | 8.0 | 7.4 | 23.0 | 1.82 | 2.08 | 0.92 | 2.86 |
| microbench | 10.7 | 10.5 | 4.5 | 4.3 | 567.3 | 2.38 | 2.43 | 0.96 | 126.06 |

Goja 的 SunSpider `3d-cube` 失败（与计时部分相同），它的 SunSpider 最大值只统计另外 25 个文件。

两个 goc 构建比各自的原生构建多出的部分，在多数负载上接近一个常数。空载时 goc-ng 是 8.2 MiB、goc-bellard 是 8.1 MiB，两份原生构建都是 2.8 MiB，差 5.3 到 5.4 MiB。小负载上的差距在 5 到 6 MiB，所以比值接近 2 倍。整套 V8 上 goc-ng 是 164.4 对 native ng 的 155.6（多 8.8 MiB，1.06 倍），goc-bellard 是 155.8 对 native Bellard 的 146.9（多 8.9 MiB，1.06 倍）。goc-ng 的 Splay 也是多 9.3 MiB（164.2 对 154.9）。goc-bellard 的 Splay 是例外：170.1 对 146.2，多 23.9 MiB，而它的整套 V8 只多 8.9 MiB。QuickJS 对象本身在 goc 的 shim 堆里并没有按比例变大，多出来的主要是进程级固定开销；Splay 这一项没有单独拆。固定开销的来源仍是推测，没有逐项验证：Go 运行时本身；qjscli 比 native qjs 大（这次的文件：goc-ng 4.49 MiB、代码段 3.40 MiB，goc-bellard 4.41 MiB、代码段 3.33 MiB，native ng 1.22 MiB、代码段 1.10 MiB；native Bellard 的文件是 4.78 MiB，代码段 0.98 MiB），载入的代码页更多；qjscli 启动时 `forceGrow(40)` 把主 goroutine 的栈预先撑到 1 MiB 以上。一个旁证是，下面的多实例探针（同一套 goc 目标文件，但不调用 `forceGrow`，也不装 CLI 的宿主对象）在 N=0 时是 4.7 和 4.5 MiB。

native Bellard 比 native ng 略低，多数负载低 2% 到 7%，Splay 和整套 V8 大约低 6%。goc-bellard 的整套 V8 比 goc-ng 低 5%（155.8 对 164.4 MiB）。Splay 和 SunSpider 最大值是例外：Splay 是 170.1 对 164.2 MiB，SunSpider 最大值是 15.4 对 14.6 MiB。

Goja 的峰值高得多：Splay 是 1462 MiB（约 1.43 GiB），是 native ng 的 9.4 倍；整套 V8 是 1471 MiB，是 9.5 倍；microbench 是 567 MiB，达 126 倍。可能的原因是 Go 的垃圾回收在默认 `GOGC=100` 下允许堆长到上次存活量的两倍左右，再加上 Goja 的对象和字符串表示比 QuickJS 占空间，microbench 里 `string_build_large*` 这两项的耗时大约是 native ng 的 100 倍。这些都是推测，没有做堆剖析。

SunSpider 各文件的峰值（MiB）：

| 测试 | goc-ng | goc-bellard | native ng | native Bellard | Goja |
|---|---:|---:|---:|---:|---:|
| 3d-cube | 9.2 | 8.8 | 3.6 | 3.6 | 失败 |
| 3d-morph | 11.1 | 10.7 | 4.1 | 3.9 | 15.1 |
| 3d-raytrace | 9.4 | 9.0 | 3.6 | 3.4 | 16.9 |
| access-binary-trees | 8.8 | 8.6 | 3.2 | 3.0 | 12.6 |
| access-fannkuch | 8.6 | 8.2 | 3.0 | 2.8 | 7.7 |
| access-nbody | 8.6 | 8.6 | 3.2 | 3.0 | 12.4 |
| access-nsieve | 13.9 | 13.5 | 6.4 | 6.2 | 17.8 |
| bitops-3bit-bits-in-byte | 8.4 | 8.2 | 3.0 | 2.8 | 12.6 |
| bitops-bits-in-byte | 8.4 | 8.2 | 3.0 | 2.8 | 12.2 |
| bitops-bitwise-and | 8.4 | 8.2 | 3.0 | 2.8 | 12.0 |
| bitops-nsieve-bits | 8.8 | 8.4 | 3.2 | 3.0 | 13.1 |
| controlflow-recursive | 8.6 | 8.4 | 3.4 | 3.2 | 7.7 |
| crypto-aes | 9.0 | 8.8 | 3.4 | 3.4 | 13.5 |
| crypto-md5 | 9.0 | 8.6 | 3.4 | 3.2 | 13.2 |
| crypto-sha1 | 8.6 | 8.6 | 3.2 | 3.0 | 13.1 |
| date-format-tofte | 9.0 | 8.8 | 3.4 | 3.2 | 13.0 |
| date-format-xparb | 9.0 | 8.8 | 3.4 | 3.2 | 13.1 |
| math-cordic | 8.6 | 8.4 | 3.0 | 2.8 | 12.4 |
| math-partial-sums | 9.0 | 8.8 | 3.4 | 3.2 | 14.2 |
| math-spectral-norm | 8.4 | 8.2 | 3.0 | 2.8 | 12.2 |
| regexp-dna | 11.1 | 11.4 | 5.2 | 5.8 | 13.7 |
| string-base64 | 8.8 | 8.6 | 3.2 | 3.0 | 14.8 |
| string-fasta | 8.6 | 8.4 | 3.0 | 2.8 | 16.8 |
| string-tagcloud | 14.6 | 15.4 | 7.0 | 6.4 | 23.0 |
| string-unpack-code | 14.2 | 13.7 | 8.0 | 7.4 | 19.4 |
| string-validate-input | 9.4 | 10.1 | 3.8 | 3.6 | 14.1 |

### 多实例

这是 goc 使用场景里最关心的一项：一个 Go 进程里同时存活很多个 JS runtime 时，每多一个要多少内存。

- goc-ng：`build/qjs/qjsmem`，它就是 qjscli 这个包加上构建标签 `qjsmem` 编出来的（代码在 [`ports/quickjs/cli/mem_instances.go`](../../ports/quickjs/cli/mem_instances.go)），和 qjscli 走同一条 `ports/quickjs/build.sh` 流程（`bench/mem.sh` 加 `--tags qjsmem`）、链接同一批 goc 目标文件。`qjsmem --mem-instances N` 启动 N 个 goroutine，每个 goroutine 各自 `JS_NewRuntime` + `JS_NewContext`，求值脚本后阻塞在一个 channel 上。默认的 qjscli 二进制里没有这段代码。
- goc-bellard：`build/qjs-bellard/qjsmem`，同一份 Go 代码，用 `ports/quickjs/build.sh --flavor bellard --tags qjsmem` 构建，链接的是 goc 编译的 Bellard 目标文件，输出里的引擎名是 `goc-bellard`。
- native ng 和 native Bellard：[`bench/qjsmem/threads.c`](../../bench/qjsmem/threads.c)，分别链接 ng 的 `libqjs.a`（和 native qjs 同一次 CMake Release 构建）和 Bellard 上游 Makefile 编出的 `.obj/*.o`。每个 runtime 一个 pthread，线程栈设为 1 MiB（`QJSMEM_STACK_KB`），`JS_SetMaxStackSize` 设为线程栈的一半。线程栈只是预留，RSS 只算实际碰过的页。
- Goja：[`bench/goja/mem.go`](../../bench/goja/mem.go)（`goja -mem`），每个 runtime 一个 goroutine，各持有一个 `goja.Runtime`。
- 五家都是一个接一个地建 runtime：上一个求值完、进入阻塞之后才建下一个。goc 这样做是必须的，因为 goc 的 libc shim 堆没有锁，注释里写明同一时刻只能有一个 goroutine 在 QuickJS 里；另外几家为了可比也用同样的顺序。
- native ng 另跑了一组 `MALLOC_ARENA_MAX=1`，用来看 glibc 每线程 malloc arena 的影响。

进程 RSS（MiB）和每个 runtime 的边际内存：

| 引擎 | N=0 | N=1 | N=10 | N=100 | N=1000 | 每个 runtime（N=1→1000 斜率） | 最小二乘斜率 |
|---|---:|---:|---:|---:|---:|---:|---:|
| goc-ng（goroutine） | 4.7 | 6.0 | 7.9 | 27.2 | 225.0 | **224 KiB** | 225 KiB |
| goc-bellard（goroutine） | 4.5 | 5.8 | 7.7 | 24.6 | 199.9 | **199 KiB** | 199 KiB |
| native ng（pthread） | 1.7 | 2.6 | 4.3 | 21.9 | 206.8 | **209 KiB** | 210 KiB |
| native ng，`MALLOC_ARENA_MAX=1` | 1.7 | 2.6 | 4.3 | 21.4 | 205.9 | **208 KiB** | 209 KiB |
| native Bellard（pthread） | 1.7 | 2.4 | 4.1 | 21.0 | 186.9 | **189 KiB** | 189 KiB |
| Goja（goroutine） | 5.8 | 7.7 | 9.8 | 18.0 | 109.7 | **105 KiB** | 104 KiB |

斜率一列是 (RSS(1000) − RSS(1)) / 999；最小二乘斜率用 N=1、10、100、1000 四个点拟合，两者一致，说明在这个范围内是线性增长。斜率比：goc-ng/ng 1.07，goc-bellard/Bellard 1.05。

按 (RSS(N) − RSS(0)) / N 计算的每个 runtime 平均占用（KiB）。N 小的时候，第一个 runtime 要摊掉代码页、原子表等一次性开销，所以数字偏大：

| 引擎 | N=1 | N=10 | N=100 | N=1000 |
|---|---:|---:|---:|---:|
| goc-ng（goroutine） | 1344 | 326 | 230 | 226 |
| goc-bellard（goroutine） | 1344 | 326 | 205 | 200 |
| native ng（pthread） | 960 | 269 | 207 | 210 |
| native ng，`MALLOC_ARENA_MAX=1` | 960 | 269 | 202 | 209 |
| native Bellard（pthread） | 768 | 250 | 198 | 190 |
| Goja（goroutine） | 1920 | 403 | 125 | 106 |

每多一个 runtime，goc-ng 要 224 KiB，是 native ng（209 KiB）的 1.07 倍；goc-bellard 要 199 KiB，是 native Bellard（189 KiB）的 1.05 倍。Goja 要 105 KiB，是五家里最少的；可能是因为 Goja 的内建对象是按需创建的，一段不碰多少内建对象的小脚本用不到它们，这一点没有验证。注意这只是空闲 runtime 的常驻成本，Goja 在真正运行负载时峰值最高（见上一小节）。

`MALLOC_ARENA_MAX=1` 对 native ng 几乎没有影响（208 对 209 KiB）。推测是因为每个线程分到的 arena 只碰到了自己真正用过的页，所以在这个规模下 arena 的额外开销可以忽略；这一点没有单独验证。

主动回收之后再读一次 RSS：goc 和 Goja 调 `runtime.GC()` 加 `debug.FreeOSMemory()`，C 探针调 `malloc_trim(0)`：

| 引擎 | 回收方式 | N=0 | N=1 | N=10 | N=100 | N=1000 | 斜率 |
|---|---|---:|---:|---:|---:|---:|---:|
| goc-ng（goroutine） | `runtime.GC()` + `debug.FreeOSMemory()` | 5.1 | 6.4 | 8.2 | 26.3 | 213.7 | 212 KiB |
| goc-bellard（goroutine） | `runtime.GC()` + `debug.FreeOSMemory()` | 4.9 | 6.2 | 7.9 | 23.8 | 189.2 | 188 KiB |
| native ng（pthread） | `malloc_trim(0)` | 1.7 | 2.6 | 4.3 | 21.9 | 206.8 | 209 KiB |
| native ng，`MALLOC_ARENA_MAX=1` | `malloc_trim(0)` | 1.7 | 2.6 | 4.3 | 21.4 | 205.9 | 208 KiB |
| native Bellard（pthread） | `malloc_trim(0)` | 1.7 | 2.4 | 4.1 | 21.0 | 186.9 | 189 KiB |
| Goja（goroutine） | `runtime.GC()` + `debug.FreeOSMemory()` | 6.2 | 8.1 | 9.4 | 16.1 | 90.5 | 84 KiB |

goc-ng 的斜率从 224 降到 212 KiB，goc-bellard 从 199 降到 188 KiB，下降的部分来自 goroutine 栈被 GC 收缩（见下表）。回收后 goc-ng 与 native ng 基本持平（212 对 209 KiB），goc-bellard 略低于 native Bellard（188 对 189 KiB）。Goja 从 105 降到 84 KiB，是 Go 堆里的垃圾被回收了。

#### goc 的内存去了哪里

goc 探针在所有 runtime 都进入阻塞后读 `runtime.MemStats`。“平均每个 goroutine 栈”是 (StackInuse(N) − StackInuse(0)) / N。goc-ng：

| N | RSS MiB | HeapSys MiB | HeapInuse MiB | StackSys MiB | StackInuse MiB | 平均每个 goroutine 栈 KiB | GC 后每个 goroutine 栈 KiB |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 0 | 4.7 | 3.7 | 0.5 | 0.31 | 0.31 | — | — |
| 1 | 6.0 | 3.7 | 0.6 | 0.34 | 0.34 | 32.0 | -32.0 |
| 10 | 7.9 | 3.4 | 0.7 | 0.62 | 0.62 | 32.0 | 9.6 |
| 100 | 27.2 | 4.6 | 0.8 | 3.44 | 3.44 | 32.0 | 10.6 |
| 1000 | 225.0 | 4.4 | 1.6 | 31.56 | 31.56 | 32.0 | 8.8 |

goc-bellard：

| N | RSS MiB | HeapSys MiB | HeapInuse MiB | StackSys MiB | StackInuse MiB | 平均每个 goroutine 栈 KiB | GC 后每个 goroutine 栈 KiB |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 0 | 4.5 | 3.7 | 0.5 | 0.31 | 0.31 | — | — |
| 1 | 5.8 | 3.7 | 0.6 | 0.34 | 0.34 | 32.0 | 32.0 |
| 10 | 7.7 | 3.4 | 0.7 | 0.62 | 0.62 | 32.0 | 12.8 |
| 100 | 24.6 | 4.6 | 0.8 | 3.44 | 3.44 | 32.0 | 10.9 |
| 1000 | 199.9 | 4.4 | 1.7 | 31.56 | 31.56 | 32.0 | 8.8 |

N=1000 时，goc-ng 进程 RSS 是 225.0 MiB，其中 goroutine 栈 31.6 MiB，Go 堆 4.4 MiB。剩下约 189 MiB 不归 Go 运行时管（再扣掉 Go 运行时其他零碎的元数据还会少一点），它们是 QuickJS 的 runtime、context 和对象，放在 goc 的 libc shim 堆里（64 MiB 的静态 arena，用满后改用 mmap 分配的 slab）。折合每个 runtime 约 189 KiB，和 native ng 每个 runtime 的 209 KiB（其中含 glibc malloc 的开销和线程栈碰过的页）处在同一量级。goc-bellard 的 goroutine 栈和 Go 堆与 goc-ng 相同（31.6 MiB 和 4.4 MiB），RSS 是 199.9 MiB，剩下约 164 MiB，折合每个 runtime 约 164 KiB。比 goc-ng 少的约 25 KiB，和 native 两家之间的 20 KiB 同一量级。

每个 goroutine 的栈在求值后是 32 KiB。goroutine 的初始栈很小（Go 的最小栈是 2 KiB，Go 1.19 起初始大小还会按平均栈用量自适应），QuickJS 的解析器和解释器的 C 帧直接跑在 goroutine 栈上，栈就按倍数长到了 32 KiB；求值结束后栈不会立即缩回去，要等下一次 GC 扫描时才收缩。GC 之后 N=1000 平均降到 8.8 KiB（N=1 和 N=10 的 GC 后数字受栈缓存复用影响，不可靠，goc-ng 在 N=1 时算出 −32 KiB）。goc 比原生多出的边际大约是 15 KiB（goc-ng 224 对 ng 209）和 10 KiB（goc-bellard 199 对 Bellard 189），主要就是这 32 KiB 的 goroutine 栈，减去原生线程栈实际碰过的页。这个解释和上面的数字对得上，但没有逐页核对。

Goja 的同一组数字作对照。它的内存主要在 Go 堆上（N=1000 时 HeapInuse 78.7 MiB），每个 goroutine 的栈大约 7 KiB：

| N | RSS MiB | HeapSys MiB | HeapInuse MiB | StackSys MiB | StackInuse MiB | 平均每个 goroutine 栈 KiB | GC 后每个 goroutine 栈 KiB |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 0 | 5.8 | 3.7 | 1.1 | 0.28 | 0.28 | — | — |
| 1 | 7.7 | 3.7 | 1.3 | 0.31 | 0.31 | 32.0 | 96.0 |
| 10 | 9.8 | 7.6 | 3.1 | 0.44 | 0.44 | 16.0 | 41.6 |
| 100 | 18.0 | 13.9 | 10.3 | 2.09 | 2.09 | 18.6 | 14.1 |
| 1000 | 109.7 | 104.8 | 78.7 | 7.16 | 7.16 | 7.0 | 5.2 |

### 注意事项

- RSS 包括进程映射的可执行文件和共享库里被碰过的页。goc 和 Goja 的二进制比 native qjs 大，这部分算在它们头上。
- goc 和 Goja 的 RSS 里含 Go 运行时本身，以及 GC 留出的余量。这里 `GOGC` 和 `GOMEMLIMIT` 都保持默认（`GOGC=100`，没有内存上限），没有测别的取值。调低 `GOGC` 通常能压低 Goja 的峰值，但会多花 GC 时间。
- 峰值 RSS 那部分绑了核，所以 goc 和 Goja 进程里的 `GOMAXPROCS` 是 1。多实例那部分没有绑核（这台机器 24 个逻辑 CPU，`GOMAXPROCS` 跟着是 24），因为它测的是常驻内存而不是速度，而且 glibc 的 arena 上限和 Go 的每个 P 的缓存都跟 CPU 数有关，绑到一个核上反而不像真实部署。
- C 探针的 native 数字里含 glibc malloc 的 arena 开销和每个线程的栈、TLS。线程栈预留 1 MiB，但只有碰过的页算进 RSS。
- 多实例探针里的 runtime 是依次建立的，没有测多个 runtime 同时运行时的内存，也没有测每个 runtime 跑较大负载后的占用。
- goc 的 shim 堆目前没有锁，所以本节的 goc 探针只能依次在各自的 goroutine 上建 runtime 和求值。要让多个 goroutine 真正并行地运行各自的 runtime，shim 堆需要改成线程安全的（或者加锁），这可能会改变上面的数字。
- 本节原始数据：`data/raw/mem-rss-*.txt`、`data/raw/mem-inst-r*.txt` 和 `data/raw/env-mem.txt`，重跑用 `bench/mem.sh`。

## Bellard QuickJS 移植

goc-bellard 是用同一套 goc 流水线编译 Fabrice Bellard 的 QuickJS 2026-06-04（和 native Bellard 同一个发布包 `quickjs-2026-06-04.tar.xz`）。构建方式和 goc-ng 平行：`ports/quickjs/build.sh --flavor bellard`，源码树在 `third_party/quickjs-bellard`（不入库，取法见 `third_party/README.md`），输出在 `build/qjs-bellard/`，CLI 是 `build/qjs-bellard/qjscli`。不设 `QJS_FLAVOR` 时一切和原来一样，仍然构建 goc-ng 到 `build/qjs/`。两者共用同一个 libc shim、uptr 运行时、同一组 goc 开关（`--default-ptr-color cptr`、morestack、stackmap 等）、同样的 O3 + `-DNDEBUG`，也共用 Go 侧的 `ports/quickjs/cli`。这次跑分的构建还设置了当时的 `GOC_CRESERVE=8192`；现在每个 Go 调 C 的 thunk 帧按该函数的栈参数计算，编译器不再读这个变量。

改了什么：

- 源码补丁 `ports/quickjs/patches/bellard-gstack.patch`，由 `ports/quickjs/build.sh` 自动打上，全部在 `#ifdef GOC_QJS_GSTACK` 里，所以原生构建不受影响：
  - `js_check_stack_overflow`：和 ng 的补丁相同，按当前 `g.stack.hi` 量栈深，因为 goroutine 栈会被整体搬走。
  - `libregexp.c` 的 `lre_exec_backtrack`：和 ng 的补丁逐块相同（Bellard 和 ng 这部分代码几乎一样），回溯栈里存的指针按 uptr 解码，循环计数器不再塞进 `capture[]`。影子栈之后不再需要，2026-12-23 从两个补丁里删除。
  - `JS_AtomGetStrRT`：纯 ASCII 原子的快速路径原本直接返回原子在堆上的字节，否则返回调用者栈上的 `buf`。同一个返回值有时是栈指针、有时是堆指针，goc 的指针着色检查不接受这种混合返回（返回值槽里的指针不是从某个栈上的形参借来的）。补丁改成把 ASCII 名字也拷进 `buf` 再返回。代价是超过 63 字节的名字在用到它的错误信息里会被截断，Bellard 对非 ASCII 名字本来就这样截断。这个函数只用于错误信息、调试输出和内建构造函数的短名字。
- 编译参数：Bellard 多一个 `cutils.c`；定义 `CONFIG_VERSION`；**不加** `-DJS_NAN_BOXING=0`。ng 用 `#if JS_NAN_BOXING`，Bellard 用 `#ifdef JS_NAN_BOXING`，定义成 0 反而会打开 NaN boxing，JSValue 变成 8 字节，和 Go 侧的 16 字节结构对不上（第一次构建就因此在启动时崩溃）。x86-64 上 Bellard 默认就是 16 字节的 `struct JSValue`。
- `ports/quickjs/host/bellard_api.c`（只在 Bellard 构建里）：Go 侧用 `go:linkname` 调的 `JS_FreeValue` 在 Bellard 里是头文件里的 `static inline`，这里导出成真正的函数（连同 `JS_FreeValueRT`、`JS_DupValue`）；另外模拟 ng 的 `JS_AddRuntimeFinalizer`：`quickjs.c` 编译时把自己的 `JS_FreeRuntime` 改名，这个文件提供公开的 `JS_FreeRuntime`，先按 ng 的顺序（后注册先调用）跑终结器，再释放 runtime。和 ng 的区别是终结器在 runtime 最后一次 GC 之前而不是之后运行；CLI 注册的终结器只释放自己的 C 记账结构，不受影响。
- `ports/quickjs/host/bellard_compat.h`：CLI 宿主（`ports/quickjs/host/cli_*.c`）是照 ng 的 API 写的，这个头文件把用到的 ng API 映射到 Bellard 的公开 API 上，例如 `JS_NewClassID(rt, &id)` → `JS_NewClassID(&id)`、`JS_IsBigInt(v)` → `JS_IsBigInt(ctx, v)`、`JS_SetOpaque` 的返回值、`JS_ThrowPlainError`、`JS_NewArrayFrom`、`JS_GetLength`、`JS_NewUint8Array*`、`JS_IsArrayBuffer`、SharedArrayBuffer 表（`JSSABTab`）。宿主源文件本身只改了 include 和几处 `#ifdef`，ng 构建看到的预处理结果不变。
- libc shim：Bellard 的 BigInt 用 `unsigned __int128` 做除法，LLVM 会生成 `__udivti3` 调用，goobj 里没有 libgcc，所以 shim 里加了一个 `__udivti3`（除数不超过 64 位时一条 `divq`，否则移位相减），只在 Bellard 构建里编译。用一批随机生成的大整数做乘除、取模和 `toString`，输出和 native Bellard 逐字节一致。除此之外 Bellard 不需要新的 libc 函数。
- `performance.now()`：ng 在引擎里定义 `globalThis.performance`，Bellard 是在 quickjs-libc 的 `js_std_add_helpers` 里加的，goc 的 CLI 宿主不用 quickjs-libc，所以 Bellard 构建的宿主（`ports/quickjs/host/cli_host.c`，`#ifdef GOC_QJS_BELLARD`）自己补了一个，语义和 Bellard 相同（CLOCK_MONOTONIC，毫秒，浮点）。
- 冒烟测试 `ports/quickjs/embed`：Bellard 没有 `JS_GetVersion` 和 `JS_SetPromiseHook`，探针里给了一个返回版本串的 `JS_GetVersion`，并以 `QJS_PROMISE=0` 跳过 promise hook 那一项；300 次栈增长扫描照常全部通过。

限制：

- CLI 宿主缺少 ng 独有的几项：`import ... with { type: "bytes" }` 得到的 Uint8Array 不是只读的（Bellard 没有 immutable ArrayBuffer）；`qjs:bjson` 没有 `WRITE_OBJ_STRIP_DEBUG` / `WRITE_OBJ_STRIP_SOURCE`；`qjs.getStringKind` 恒为 -1。ng 的 CLI 测试集（`ports/quickjs/tests/cli_tests.py`，这次是 116/116）是针对 ng 的，没有在 goc-bellard 上跑。
- 本页所有 goc 命令都带 `--stack-size 16384`。
- goc 的 shim 堆没有锁，goc-bellard 和 goc-ng 一样，同一时刻只能有一个 goroutine 在 QuickJS 里。

## Go 与 goc 互相调用的开销（2026-12-10）

![Go 与 C 之间单次调用的耗时](charts/callcost.svg)

这一节测的是一次跨语言调用本身：Go 调 goc 编译的 C 函数、goc 的 C 回调 Go，以及调用中触发 goroutine 搬栈的代价。对照组是同样签名的 Go 调 Go（`//go:noinline`）、cgo 和 [purego](https://github.com/ebitengine/purego)（v0.8.4，`CGO_ENABLED=0`，dlopen 同一份 C 编成的动态库）。directcgo 没有测。和上面各节不是同一台机器：Apple M4 Pro，macOS 26.5.1，go1.25.0，darwin/arm64；goc 为 commit `4773043`；cgo 和 purego 的 C 用 Apple clang 17 `-O2` 编译。

`bench/callcost/run.sh [轮数]` 构建四个程序（goc 的用 `goc go` 默认参数，即 `-O3`），四个程序交替运行 5 轮。每个程序用 `testing.Benchmark` 给每个用例计时，`GOMAXPROCS=1`。下表是 5 轮中位数（ns/次），括号里是最小到最大。

| 用例 | Go → Go | goc | cgo | purego |
|---|---:|---:|---:|---:|
| `empty()` | 0.76（0.73–0.80） | 2.11（2.07–2.15） | 20.4（20.3–20.7） | 121（117–126） |
| `int2(a, b)` | 0.76（0.74–0.81） | 2.66（2.61–2.74） | 23.0（22.7–23.5） | 210（208–222） |
| `int6(a, …, f)` | 1.43（1.40–1.47） | 1.47（1.44–1.48） | 23.3（23.2–25.7） | 293（288–301） |
| `ptr(&x)` | 0.77（0.75–0.78） | 1.83（1.79–1.85） | 22.7（22.7–23.9） | 187（186–187） |
| `float3(x, y, z)` | 0.89（0.87–0.91） | 2.67（2.59–2.68） | 23.4（23.1–24.1） | 221（219–227） |
| C 回调 Go，`int2` | 0.75（0.73–0.77）¹ | 3.73（3.69–3.83） | 33.1（31.4–33.7） | 189（186–194） |
| C 调 C，`int2`（回调的底线） | – | 1.30（1.28–1.32） | 0.74（0.71–0.76） | 0.72（0.70–0.75） |
| 新 goroutine + 空调用 | 157（156–162） | 159（158–165） | 183（180–184） | 558（551–578） |
| 同上，被调函数帧 16 KiB | 710（688–727） | 621（617–640） | 192（191–196） | 686（667–783） |

¹ Go 一列是 Go 循环调 Go，作为参照。

- **Go 调 goc 每次约 1.5–2.7 ns，比 cgo 快约 10 倍。** Go → Go 约 0.8 ns，goc 约 1.5–2.7 ns，cgo 约 20–23 ns，purego 120–300 ns。goc 不切栈，不经过 `entersyscall`，多出来的只是一层 ABIInternal thunk：8 条指令（建帧、`bl` 到 C 函数体、恢复）。
- **goc 的 `int6` 比 `empty` 和 `int2` 还快，这不是生成代码的差别。** 四个 thunk 逐条相同，C 函数体只多几条加法。这是 Apple 核心上的微架构效应，比如 thunk 和被调函数紧挨着对同一个栈槽先存后取。在这个量级上只看量级，不比较签名之间的差别。
- **C 回调 Go 每次约 3.7 ns**（经 `__go_extern` stub：保存 C 的 callee-saved 寄存器、装 g 寄存器，再按 ABIInternal 调用），cgo 的 `//export` 回调约 33 ns。
- **这 3.7 ns 里，保存和恢复 callee-saved 寄存器占了大约 2.4 ns。** arm64 的 stub 要保存 Go ABIInternal 可能改掉的 17 个寄存器（x19–x27、d8–d15，136 字节）。原来一条指令存一个，stub 共 43 条指令，每次调用 4.5 ns；成对用 `stp` / `ldp` 后是 27 条、3.7 ns。贵的是搬运的字节数而不是指令条数：少 16 条指令只省了 0.7 ns，而试着不保存 d8–d15（只少 8 条指令、少 64 字节）就降到 1.8 ns，已经接近 C 调 C 的 1.30 ns 底线。要再降只能让调用方只保存自己活着的寄存器，代价见 [roadmap.md](../roadmap.md)。
- **goc 的 C 函数比系统 clang 编的多一对帧记录指令。** C 调 C 的底线 goc 是 1.30 ns，系统 clang 是 0.74 ns：Go 的栈回溯要求帧指针，goc 编的叶子函数也有 `stp x29, x30` / `ldp`，Apple clang 的 `cc_int2` 只有 `add; ret`。
- **搬栈的代价和 Go 帧相当。** 减去"新 goroutine + 空调用"的底线后，在 goc 帧的序言里触发 morestack 并拷栈约 462 ns，在 Go 帧上约 553 ns。cgo 和 purego 在系统栈上跑 C，goroutine 栈不会增长，所以那两列没有这笔开销；但每次调用都要切栈，见上面几行。
- 这些数字只代表 darwin/arm64。linux/amd64 上 goc 的 thunk 还要清零 X15、读 TLS 里的 g，没有在那里测过。

原始输出不入库：重跑 `bench/callcost/run.sh` 会写出 `build/callcost/raw.txt`（每轮每个用例一行 `CALLCOST`）和 `summary.json`；`bench/callcost/summarize.py RAW SUMMARY docs/benchmark/charts` 重新生成表和图。

## 影子栈前后（2026-12-13）

影子栈（[design/shadow-stack.md](../design/shadow-stack.md)）把地址会逃逸的 C 局部挪到每个 goroutine 一条的影子栈上，取代了隐式 uptr 编码/解码。这一节比较 QuickJS-ng 在两种代码生成下的 V8-v7 跑分。和上面各节不是同一台机器：Apple M4 Pro，macOS，go1.25.0 darwin/arm64。

| 构建 | 说明 |
|---|---|
| 之前 | `a0130c2` 以 `--no-shadow-stack` 构建：隐式 uptr 路径，C 局部都在 goroutine 栈上，存进堆的栈地址编码成 uptr，读出时解码 |
| 之后 | `4dc17e9`（开关和 uptr 路径已删除），`ports/quickjs/build.sh` 默认参数 |

两个 `qjscli --stack-size 16384 --script v8.js` 交替跑 5 轮，下表是中位数。

| 子项 | 之前 | 之后 | 变化 |
|---|---:|---:|---:|
| Richards | 1524 | 1541 | +1.1% |
| DeltaBlue | 1460 | 1503 | +2.9% |
| Crypto | 1987 | 1908 | −4.0% |
| RayTrace | 3202 | 3224 | +0.7% |
| EarleyBoyer | 4167 | 4001 | −4.0% |
| RegExp | 746 | 733 | −1.7% |
| Splay | 7033 | 7049 | +0.2% |
| NavierStokes | 4094 | 4090 | −0.1% |
| **总分** | **2446** | **2436** | **−0.4%** |

各轮总分：之前 2418 / 2427 / 2446 / 2456 / 2454，之后 2412 / 2377 / 2436 / 2441 / 2442。

- 总分差距在噪声附近。阶段 1C（影子帧下沉）时同样的比较是 −2.2%，阶段 2 去掉隐式 uptr 编码/解码之后缩到 −0.4% 到 −1.1%（[shadow-stack.md](../design/shadow-stack.md) §5 末尾的表）。
- 变慢的是 Crypto 和 EarleyBoyer（各 −4%）。阶段 1C 的采样显示差距集中在 `JS_GetPropertyInternal` / `JS_SetPropertyInternal2`：属性描述符 `desc` 的地址会交给间接调用，所以在影子栈上，走到那条路径时多一次 `goc_shadowalloc` / `goc_shadowrelease`（内联的池分配）。
- DeltaBlue（+2.9%）和 Richards（+1.1%）变快，没有单独剖析；隐式 uptr 路径在栈地址存进堆、读出时要编码/解码，影子栈下没有这些调用。
- 功能上的变化比性能大：持有 C 局部地址的 context（QuickJS 的 `JSContext`、`JSStackFrame` 链）可以交给别的 goroutine（`test/e2e/crossg`、`shadowstack`），以前在别的 goroutine 上解码会 FATAL。

原始输出不入库，重跑方法：用 `QJS_GOC_FLAGS=... QJS_OUT=... ports/quickjs/build.sh` 构建两份，再交替运行 `v8.js`。

## 原始文件

| 文件 | 内容 |
|------|------|
| [data/all.json](data/all.json) | 汇总后的全部数字（`bench/report/summarize.py` 生成），`bellard_clang_ref` 是 clang 版 Bellard 参考时段的汇总 |
| [data/raw/env.txt](data/raw/env.txt) | 计时套件时段的时间（CST，2026-10-08 23:19）、五个二进制和 sha256、轮数 |
| [data/raw/host.txt](data/raw/host.txt) | 这台机器的 uname、CPU、nproc、gcc、clang、Go 和 goc commit |
| [data/raw/env-mem.txt](data/raw/env-mem.txt) | 内存测量时段，含探针二进制的 sha256 |
| [data/raw/v8-\<引擎\>-r\<轮\>.txt](data/raw/) | V8-v7 每轮原文，末行是墙钟；引擎是 `goc-ng`、`goc-bellard`、`ng`、`bellard`、`goja` |
| [data/raw/ss-\<引擎\>-r\<轮\>.txt](data/raw/) | SunSpider 每轮每项的 ms/次 和 n |
| [data/raw/micro-\<引擎\>-r\<轮\>.txt](data/raw/) | microbench 每轮原文 |
| [data/raw/microcall-r\<轮\>.txt](data/raw/) | 微调用每轮原文，五个引擎（`=== goc ===` 是 goc-ng，`=== native ===` 是 native ng） |
| [data/raw/mem-rss-\<引擎\>-r\<轮\>.txt](data/raw/) | 峰值 RSS，每行是 `负载 最大RSS(KiB) 墙钟(s) 退出码` |
| [data/raw/mem-inst-r\<轮\>.txt](data/raw/) | 多实例，每行一个 `MEMINST` JSON（引擎、N、RSS，goc 和 Goja 另有 `runtime.MemStats`） |
| [data/raw/test262-results.json](data/raw/test262-results.json) | test262 抽样逐文件结果 |
| [data/raw/qjs-tests-results.json](data/raw/qjs-tests-results.json) | 官方测试逐函数结果 |
| [data/raw/v8multi-2026-10-22/](data/raw/v8multi-2026-10-22/) | 多引擎 V8-v7 对比（2026-10-22）：十一个引擎每轮原文、`env.txt`、`engines.txt`、负载记录、`v8multi.json`（`bench/report/v8multi.py` 生成）、被挂起后补测的记录、moejs 的 test262 抽样结果 |
| [data/raw/v8multi-2026-10-21/](data/raw/v8multi-2026-10-21/) | 上一次（2026-10-21）的多引擎 V8-v7 对比：十个引擎每轮原文、`env.txt`、`engines.txt`、`v8multi.json`（`bench/report/v8multi.py` 生成）、test262 抽样结果 |
| [data/raw/bellard-clang/](data/raw/bellard-clang/) | clang 版 Bellard 参考时段：`env.txt`，以及 `bellard-clang`、`bellard`、`goc-bellard` 三家的 V8 / SunSpider / microbench 原文 |

图都在 [`docs/benchmark/charts/`](charts/)，都是 SVG。图由 `bench/report/charts.py` 从 `all.json` 生成，图中文字是英文，五个引擎（goc-ng、goc-bellard、native ng、native Bellard、Goja）在每张性能图里都有。`v8multi-*.svg` 两张由 `bench/report/v8multi.py` 生成，含十一个引擎。
