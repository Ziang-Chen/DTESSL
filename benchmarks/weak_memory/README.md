# 弱内存验证基准库

[允许结果矩阵](results/matrix.md) · [所有位串 CSV](results/outcomes.csv) ·
[反例轨迹 YAML](results/evidence.yaml) · [逐查询统计 CSV](results/impact.csv) ·
[可编辑测试清单](suite.yaml)

库里有两类实验。14 组有限 Litmus Test 比较五种内存序配置下的一次完整执行。
另有 [11 个手写协议](../../examples/weak_memory/README.md)，保留缓冲、按读者传播、
调度和循环的显式过程。表中 `protocol` 行只描述相应的 DTESSL 程序。

## 先看一条反例

SB 的两个线程分别执行 `Wx Ry`、`Wy Rx`。写入值为 1，初值全为 0。
按线程编号、再按线程内部读取顺序排列结果。`00` 表示两次读取都返回 0。
对 TSO，生成的 `Ban00` 声称不能以这个结果结束。找到并确认违反该声明的
完整执行，就得到一条允许结果的证据。

| 可见性顺序 | 事件 | 观察 |
| ---: | --- | --- |
| 1 | `P0I1_Ry` | 线程 0 读到 y=0 |
| 2 | `P1I0_Wy` | y=1 对外可见 |
| 3 | `P1I1_Rx` | 线程 1 读到 x=0 |
| 4 | `P0I0_Wx` | x=1 对外可见 |
| 5 | `Finish` | 两个寄存器均为 0 |

这里的事件顺序是模型给出的可见性见证。CPU 实际执行时间和发射顺序不在观测范围内。
可以在下方构建完成后，分别查看验证结果和每一轮的实际读写、状态快照与增量。

```sh
build-litmus/dtessl verify-claim build-litmus/litmus/TSO/SB/SB.dtessl Ban00 --json
build-litmus/dtessl trace build-litmus/litmus/TSO/SB/SB.replay.dtessl Witness00
```

第一条预期退出码 3，第二条为 0。SC 下同一声明通过，因而没有 `Witness00`。

## 从仓库根目录复现

基准依赖 Python 3.10+、PyYAML 和两个 C++ 入口。默认库构建不需要这些额外工具。

```sh
python3 -m venv build-litmus/venv
build-litmus/venv/bin/python -m pip install -r benchmarks/weak_memory/requirements.txt
cmake -S . -B build-litmus -DCMAKE_BUILD_TYPE=Release -DDTESSL_BUILD_LITMUS=ON \
  -DPython3_EXECUTABLE="$PWD/build-litmus/venv/bin/python"
cmake --build build-litmus -j 6
ctest --test-dir build-litmus --output-on-failure -j 4
```

CTest 的 `dtessl.litmus_matrix` 重新生成源码、运行 DTESSL 两种编码及原生回放，
对照已提交的 herd7 结果与输入摘要。生成物在 `build-litmus/litmus/<模型>/<实验>/`，
包含汇编 `.litmus`、全部结果声明 `.dtessl` 和可直接回放的 `.replay.dtessl`。
每个 `Witness<位串>` 仅代表一条执行。同一结果可以有多条执行。

### 用 herd7 实时重新枚举

使用 [herdtools7 7.59](https://github.com/herd/herdtools7/tree/7.59)，例如在独立的
OCaml 环境安装 `herdtools7.7.59`。确保 `herd7 -version` 报告 7.59。
脚本可用 `--herd /path/to/herd7` 指定可执行文件。

```sh
build-litmus/venv/bin/python -B benchmarks/weak_memory/run.py \
  --cli build-litmus/dtessl --reference build-litmus/dtessl_litmus_reference \
  --work build-litmus/live
```

默认实时运行并比较快照。加 `--offline` 可使用已保存的 herd7 集合，仍会重跑 DTESSL。
修改清单后，用实时模式的 `--update` 生成新快照，再审阅 `results/` 差异。
离线模式禁止更新。设置 `--jobs N` 控制并行度。超时、工具异常、未覆盖、预算截断、
两套编码或两种模型不一致、轨迹回放失败、目标预期漂移都会令命令失败。

## 规则和边界

清单里的 `threads` 是每线程的直线程序。`Wx` 写 1，`Rx` 读 x，`F` 为全屏障，
`.rel`、`.acq` 选择表中具体映射。所有地址均为初值 0 的独立普通内存位置。
最多 4 个线程、3 个地址、4 次读取。每个地址只有一个写事件，线程内部没有数据、
地址或控制依赖。仅转发实验允许同一线程先写再读同一个地址。
`target` 是重点观察，`allowed` 是验收期望。两者均不参与计算允许集合。

| 配置 | herd7 输入和模型 | DTESSL 中的顺序约束 |
| --- | --- | --- |
| SC | X86，`sc.cat` | 所有同线程访问按程序顺序 |
| TSO | X86，`x86tso.cat` | 保留读后访问和写后写，允许跨地址写后读放松 |
| PSO | X86 作为指令载体，[本地 pso.cat](pso.cat) | 另允许跨地址写后写放松，保留读后访问 |
| ARM | AArch64，[`aarch64.cat`](https://github.com/herd/herdtools7/blob/7.59/herd/libdir/aarch64.cat) | 对本清单保留屏障、获取之后、释放之前以及 STLR 到 LDAR 的顺序 |
| RVWMO | RISCV，[`riscv.cat`](https://github.com/herd/herdtools7/blob/7.59/herd/libdir/riscv.cat) | 对本清单按实际 FENCE 的前驱和后继约束排序 |

- 全屏障分别使用 MFENCE、DMB SY、FENCE RW,RW。SC、TSO 的获取和释放使用普通读写。
  PSO 的释放写之前使用 SFENCE。PSO 的 [store ordering 依据](https://docs.oracle.com/cd/E19683-01/806-5222/hwovr-17/index.html)
  限于本清单的普通读写，仓库提供独立的受限 CAT 文件。
- ARM 的释放和获取使用 STLR 和 LDAR。RISC-V 具体序列为
  `fence rw,w; sw` 与 `lw; fence r,rw`。SB-RA 的差异只针对这两段序列，
  不推广到其他原子指令、RISC-V 扩展或编译器映射。参见
  [RVWMO](https://docs.riscv.org/reference/isa/unpriv/rvwmo.html)。
- 对单写者的同址转发用例，写者读取 1。另一个线程的读取不与写者同步。
  手写 `forwarding` 程序明确规定了两次读的先后，单独列在协议统计中。
- 本库验证有限观测集合。它没有实现通用 ISA 解释器，也不覆盖多写者竞争、
  RMW、混合宽度、乱序推测细节、设备内存、语言级数据竞争或实机出现概率。
  ARM 和 RVWMO 的简化顺序图须对每个新增测试重新通过独立 CAT 对照。

## 如何读统计

1. `litmus.py` 从同一份输入分别生成汇编和可见性事件模型。herd7 枚举所有观测，
   DTESSL 分别求解每个 `Ban<bits>`。默认编码产生轨迹，独立字符串编码重算集合，
   通过另一编码验证见证。脚本还按事件重算读值，并通过 `trace` 实际回放。
2. `outcomes.csv` 同时列出禁止与允许的所有位串。导入表格时把 `bits` 列设为文本，
   保留前导零。`evidence.yaml` 保存程序和顶层 CAT 的 SHA-256、完整允许集合、
   每条见证和协议循环入口。`loop_start` 是从初始状态 0 开始计的帧下标。
3. 全部位串分别运行完整搜索、POR 和 DPOR。对 `target` 增加弱公平、强公平以及
   清单声明且求解器确认的对称群。非对称观测会区分实例，不能直接纳入相同的群约简。
   `impact.csv` 每行是一条 CLI 查询。矩阵只在相同查询集合上比较总数。
4. 架构实验各操作至多执行一次，施加公平假设不改变有限结果。三个 `flush_*` 模型
   允许无限轮询，适合验证饥饿、弱公平和强公平的区别。其他手写协议单独评估。
   约简减少的持久状态和边不包括 DPOR 探测成本，不能据此推断运行时间收益。
