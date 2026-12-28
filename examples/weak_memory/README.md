# 弱内存示例与调度假设

[统一基准库](../../benchmarks/weak_memory/README.md)会运行本目录的全部协议示例。
另见[五种模型的有限实验矩阵](../../benchmarks/weak_memory/results/matrix.md)。

这些程序把写入、传播和读取分成可单步执行的迁移。每个程序只描述一次有限实验，
字段初值均为 `false`，表示尚未发生或读到零。默认的 `single-transition` 模式
每轮执行一个迁移。换成原子批次会改变允许的行为，不能直接套用下表。

从仓库根目录构建后，先比较同一个问题。两个线程各自写入，再读取对方的位置。
`NoBothZero` 断言两个读操作完成后，不能同时读到零。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 6
m=examples/weak_memory
build/dtessl verify-claim "$m/sb_sc.dtessl" NoBothZero --require-verified
build/dtessl verify-claim "$m/sb_buffered.dtessl" NoBothZero --json
build/dtessl verify-claim "$m/sb_fenced.dtessl" NoBothZero --require-verified
```

中间一条命令预期返回 3。沿 `Store0 → Load0 → Store1 → Load1` 执行时，
两个写入都只在本地缓冲中，对方的读取都看到零。屏障版本要求本线程的写入
先对外可见，才允许该线程继续读。这里每个线程只写一次，一个槽就足够。
三个程序的 `BothVisible` 都能验证通过。每个操作至多执行一次，没有无限轮询。

## 对照结果

| 实验 | 检查的性质 | 预期 |
| --- | --- | --- |
| [SB 顺序一致](sb_sc.dtessl) | `NoBothZero` | 通过 |
| [SB 独立写缓冲](sb_buffered.dtessl) | `NoBothZero` | 有反例 |
| [SB 双侧屏障](sb_fenced.dtessl) | `NoBothZero` | 通过 |
| [MP 独立传播](mp_relaxed.dtessl) | `Published`，看见标志后能读到数据 | 有反例 |
| [MP 按发出顺序传播](mp_fifo.dtessl) | `Published` | 通过 |
| [本地写入转发](forwarding.dtessl) | `ReadYourWrite`，写者能读到自己的写入 | 通过 |
| [本地写入转发](forwarding.dtessl) | `SameView`，随后读取的另一线程也看到这次写入 | 有反例 |
| [IRIW 共享可见性](iriw_shared.dtessl) | `CoherentOrder`，两个读者不能各自只看到相反顺序的第一项 | 通过 |
| [IRIW 分读者传播](iriw_split.dtessl) | `CoherentOrder` | 有反例 |

MP 的写者始终先发数据后发标志，两个版本只改变传播顺序。IRIW 的两个读者
分别按 x、y 和 y、x 读取。分读者传播允许第一个读者看到 x=1、y=0，
同时第二个读者看到 y=1、x=0。模型明确列出这些规则，结论只覆盖所列实验，
不能据此推断某个处理器或 C++ 程序的全部允许行为。

## 公平性影响哪一种反例

写入排队后，调度器可以一直选 `Poll`。弱公平排除一直可执行却永远没有被选中的
`Flush`。强公平还会排除反复变得可执行却永远没有被选中的 `Flush`。

| 对 `Drains` 的查询 | 默认 | `--weak-fair=Flush` | `--strong-fair=Flush` |
| --- | --- | --- | --- |
| [持续可刷写](flush_continuous.dtessl) | 循环反例 | 通过 | 通过 |
| [隔轮可刷写](flush_intermittent.dtessl) | 循环反例 | 循环反例 | 通过 |

```sh
build/dtessl verify-claim "$m/flush_continuous.dtessl" Drains --weak-fair=Flush
build/dtessl verify-claim "$m/flush_intermittent.dtessl" Drains --weak-fair=Flush
build/dtessl verify-claim "$m/flush_intermittent.dtessl" Drains --strong-fair=Flush --json
```

在第二个模型，`Store` 后连续两次 `Poll` 回到循环入口，其中一步禁止刷写。
两个模型的安全性质 `NoEarlyFlush` 都通过。公平性只筛选无限执行，有限失败和
真实死锁仍会报告。可重复指定不同的迁移名，假设按合取处理。请用迁移名
`Flush`，不要写路径 `Flush.step`。

## 比较两种约简

```sh
set -- --symmetry=x:y --symmetry=issued0:issued1 --symmetry=read0:read1 --symmetry=r0:r1
build/dtessl verify-claim "$m/sb_fenced.dtessl" NoBothZero
build/dtessl verify-claim "$m/sb_fenced.dtessl" NoBothZero --por
build/dtessl verify-claim "$m/sb_fenced.dtessl" NoBothZero "$@"
build/dtessl verify-claim "$m/sb_fenced.dtessl" NoBothZero "$@" --por --json
```

多对字段共同定义一次线程交换。只交换 `x:y` 会改变迁移关系，求解器会拒绝。
偏序约简在两个线程的入队步骤独立且性质不可见时只展开一种顺序。传播和读取
可能冲突，仍需探索不同顺序。

下表给出 v0.4.13 的 `explored.embeddings`。反例行计到首次发现违反性质的状态为止。
`explored.por_pruned_edges` 和 `explored.symmetry_pruned_edges` 分别统计直接略去的边。

| 实验 | 完整搜索 | 偏序 | 对称 | 组合 | 四组结论 |
| --- | ---: | ---: | ---: | ---: | --- |
| SB 独立写缓冲 | 19 | 12 | 13 | 10 | 有反例 |
| SB 双侧屏障 | 20 | 15 | 12 | 10 | 通过 |
| IRIW 共享可见性 | 97 | 97 | 53 | 53 | 通过 |
| IRIW 分读者传播 | 364 | 245 | 196 | 136 | 有反例 |

IRIW 交换 `x:y`、`first0:first1`、`second0:second1`、`saw0:saw1` 和
`missed0:missed1`。分读者版本同时交换 `x0:y1` 和 `x1:y0`。

约简仅用于单状态、布尔字段、无历史依赖的过程级 `always` 检查。公平或活性
查询请使用完整搜索。详见[求解器适用范围](../../docs/SOLVER.md#checked-safety-reductions)。
可用 `ctest --test-dir build -R 'model_|fairness_|verify_models' --output-on-failure` 复验。

写缓冲与转发的建模背景见 [x86-TSO](https://www.cl.cam.ac.uk/~pes20/weakmemory/cacm.pdf)。
公平性的背景见 [Specifying Systems 第 8 章](https://lamport.azurewebsites.net/tla/book-21-07-04.pdf)。
本例按迁移实际发生计数，执行后字段值不变的迁移也计入。
