# mglyn/momoku 比原版 Rapfi 强多少（实测）

日期：2026-12-12 · 机器：本机（Zen4，8C/16T，Windows）· 双方同权重 `mix9svqfreestyle_bsmix.bin.lz4`

## 0. 结论先说

**momoku 不是“更强的 Rapfi”，它是另一个引擎（自带搜索），借用 Rapfi 的 NNUE 评估。**

| 协议 | 局数 | 比分（mom : ship） | 得分 | Elo | 判读 |
|---|---:|---|---:|---:|---|
| 等时 300 ms/手，8 线程，512 MB | 96 | 23 : 10（63 和） | **0.568** | **+47**（CI95 −22 ~ +117） | 同钟下确实更强，量级与作者自报 +47.2 吻合 |
| 等节点 100k/手，1 线程，512 MB | 24 | 3 : 8（13 和） | **0.396** | **−73**（CI 很宽） | 同节点反而更弱，说明赢在速度不是评估 |

一句话：**它赢rapfi的是“同样 300 ms 多搜 26% 节点”，不是“同样节点下棋更准”。**

## 1. 仓库来源

`mglyn/momoku`（原 `mglyn/rapfi` 系列工作的延续，作者即 Rapfi PR #42/#63 的提交者）：

- C++20 自研搜索引擎，15×15 无禁手（freestyle），协议是 **UCI 方言**（`position startpos moves x,y`），不吃 Gomocup 的 `YXBOARD/YXNBEST`；
- 评估用 **Rapfi Mix9SVQ NNUE**（同一份 `mix9svqfreestyle_bsmix.bin.lz4`），另保留经典评估；
- 仓库自带 40 项可调参数 + SPSA/SPRT 流程，README 记录 11 个里程碑 22,000 局循环赛、相对自身基线累计 **+535 Elo**（单一自己基线的纵向数据，不构成对 Rapfi 的结论）；
- 它自己也测过对官方 Rapfi：`ARCHITECTURE.md` §「同权重外部基准参考」给出 **+47.2 ± 26.5 Elo**（Zen5、单线程、`15+0`、100 开局换色各 200 局），并注明 **50k 等节点下是 −20.9 ± 36.6**。

我们这次就是独立复验这两条。

## 2. 构建（Windows 官方路径）

momoku 只支持 MinGW-GCC + Ninja（CMakeLists 里显式拒绝非 GNU 编译器）：

```bash
# 工具链（便携，约 100 MB）
x86_64-15.2.0-release-posix-seh-ucrt-rt_v13-rev0.7z   # niXman/mingw-builds-binaries
ninja-win.zip                                          # ninja-build/ninja v1.13.1

cmake --preset native --fresh        # 自动探测 → AVX512VNNI 后端，开 LTO
cmake --build --preset native-build --parallel 8
# 产物：build/cmake/native/bin/release/momok_0.0.9_nnue_release.exe
```

本机自动选中 `AVX512VNNI`，与出货的 `RapfiEngine-avx512vnni.exe` 同一指令集档位，可比。

## 3. 协议适配

`tools/framework-match.js` 扩了三样（都不影响原有 YX 路径）：

| 键 | 作用 |
|---|---|
| `PROTO=uci` | `uci` → `uciok`、`setoption Threads/Hash/NNUEFile`、`ucinewgame`→`readyok`；每手重发 `position startpos moves …` + `go movetime N` |
| `WEIGHTS=…` | 给 UCI 引擎指定同一份 NNUE 权重 |
| `NODES=…` | 等节点模式：UCI 发 `go nodes N`，Rapfi 发 `INFO MAX_NODE N`（并把 `TIMEOUT_TURN` 提到 300 s，否则会被时钟先砍断） |

## 4. 实验一：等时 300 ms（Gomocup 式平衡开局，换色配对）

- 开局库：momoku 的**留出验证库** `ltc_validate_256.json`（1024 个 3~10 手残局，全部由 Rapfi Mix9SVQ 100 万 + 400 万节点双档验过 `±60 cp`），按等距抽 48 个；
- 每个开局下两盘、黑白互换（96 局），300 ms/手、8 线程、512 MB、`maxply 140`。

```
mom 23 : 10 ship  draws 63  score 0.568  (96 games)
   mom : avg 264ms med 281ms nodes 0.77M nps 3129k
   ship: avg 255ms med 271ms nodes 0.61M nps 2453k
   node ratio 1.255
```

- **得分 0.568，Elo +47.3，CI95 [−22.3, +117.0]**；
- 决胜局 33 盘 23:10（69.7%），二项检验 p≈0.036；
- 开局配对：mom **双杀 2 个开局**、被双杀 0 个、19 个开局 1:1 —— 优势不是靠某一两个开局堆出来的；
- 时钟公平：mom 中位 281 ms、我们 271 ms（它没有偷时间）。

## 5. 实验二：等节点 100k（纯搜索树质量）

同一套开局取 24 局，1 线程，双方各 10 万节点封顶：

```
mom 3 : 8 ship  draws 13  score 0.396  (24 games)
   mom : avg 229ms nodes 0.10M nps 491k
   ship: avg 277ms nodes 0.10M nps 385k
   node ratio 0.979
```

- **得分 0.396（−73 Elo，24 局噪声很大，但方向明确）**；
- 与作者自测的 **−20.9 @50k** 同向：**同样节点数下，我们的搜索树更准**；
- 注意 1 线程下它仍有 491k vs 385k nps（1.28×），所以“同节点”时它其实用时更短——这也是它等时能赢的物理来源。

## 6. 机理：速度从哪来

- 我们已合入 PR #42 的 SIMD/累加器重写（+21% nps，逐位等价）；momoku 的 NNUE 栈是**另一套**（`starBlock4`/int32/射线交错/25-bit 分组提交），本机仍快我们约 1.28×；
- 更关键的是搜索侧：它把 **NNUE policy 头**直接用于着法排序与 **Policy-LMR**（作者记录该项相对其静态度基线 +247.8 Elo），而我们 0.44.1 的搜索基本没用上 policy；
- 它还做了 TT-move RFP、LMR 涨跌重搜、singular extensions、动态时间管理等一整套 SPSA 校准项。

所以“更强”成立于**固定时钟**这个前提；换到固定节点，它的剪枝反而更激进。

## 7. 对我们的可用结论

1. **不要把 momoku 当“新版 Rapfi”直接换**：协议不同、规则只有 freestyle、GPLv3；而且它的优势是速度型。
2. 真正可借鉴的是两条明确、可搬运的：
   - **policy 参与排序/LMR**（我们有权重里的 policy 头，搜索侧没吃）；
   - 它的 NNUE 内核算子（我们可对照 PR #63 之后再评估）。
3. 若把 policy-LMR 搬进 Rapfi 并保持逐位/定深度等价门禁，按它的记录这是 10² 量级的增益，而不是我们此前测的那些 <10 Elo 的调参。

## 8. 复现

```bash
MOM=_engine_bench/build/momoku-src/build/cmake/native/bin/release/momok_0.0.9_nnue_release.exe
W=rapfi-native/mix9svqfreestyle_bsmix.bin.lz4

# 等时
node tools/framework-match.js \
  --a "mom=$MOM|PROTO=uci;WEIGHTS=$W;THREADS=8;HASHKB=524288;TURN=300" \
  --b "ship=rapfi-native/RapfiEngine-avx512vnni.exe|THREADS=8;HASHKB=524288;TURN=300" \
  --games 96 --maxply 140 --rule 0 --openings _engine_bench/mom-ltc48-15.json \
  --out _engine_bench/mom-vs-ship-300ms-ltc48.json

# 等节点
node tools/framework-match.js \
  --a "mom=$MOM|PROTO=uci;WEIGHTS=$W;THREADS=1;HASHKB=524288;NODES=100000;TURN=300000" \
  --b "rapfi=rapfi-native/RapfiEngine-avx512vnni.exe|THREADS=1;HASHKB=524288;NODES=100000;TURN=300000" \
  --games 24 --maxply 120 --rule 0 --openings _engine_bench/mom-ltc48-15.json \
  --out _engine_bench/mom-vs-ship-100k.json
```

原始数据：`_engine_bench/mom-vs-ship-300ms-ltc48.json`、`_engine_bench/mom-vs-ship-100k.json`；
开局：`_engine_bench/mom-ltc48-15.json`（由 momoku 留出库等距抽取 48 组）；
源码：`_engine_bench/build/momoku-src`（`git clone --depth 1`，未改动）。

## 9. 移植尝试一：policy 排序（momoku 的最大单项增益）——实测不成立

momoku 记录里最大的一次跳跃是「跳过经典全局分 + 全深度 NNUE Policy + Policy-LMR」（相对其静态度基线 +247.8）。Rapfi 侧这条管线其实**一直都在**，只是主搜索从未打开：

- `Evaluator::evaluatePolicy()`（mix9svq / mix10 均有实现）
- `MovePicker::scoreAllMoves<POLICY>()`（按 policy 排序）
- `computeLmrReduction` 里的 `policyReduction`（注释标注 ~59 elo）

本次把它接成开关（默认关，出货行为不变）：

| 位置 | 改动 |
|---|---|
| `search/searchcommon.h` | `bool policyOrder = false;` |
| `command/gomocup.cpp` | `INFO POLICY_ORDER 0/1` 解析 |
| `search/ab/search.cpp` | 主 MovePicker 传入 `useNormalizedPolicy = options().policyOrder` |

同二进制、只切开关，24 局（同一套 48 开局抽 12 个换色，300 ms、8 线程、512 MB）：

```
p0 7 : 4 p1  draws 13  score 0.563  (24 games)      # p1 = POLICY_ORDER 1
   p0: nodes 0.54M  nps 2172k
   p1: nodes 0.52M  nps 2052k     <- 排序换掉后 nps -5.5%
```

**结论：不采用。** policy 排序让 p1 侧得 0.437（−44 Elo，11 个决胜局 4:7，p≈0.27，只能算“无增益”），同时 nps 明确掉 5.5%——按 nps 折算期望约 −25 Elo，与实测同向。

为什么它在我们这里没用、在 momoku 那里有用：

1. 我们的 `SQUARE2_LINE3` 候选集 + 经典 pattern 排序 + TT/history 已经是强排序，policy 排序是**替换**而不是叠加，等于把已有信息扔掉；
2. momoku 的 +247.8 是相对**它自己**没有全局排序的基线，不是相对 Rapfi 的排序；
3. 它的 Policy-LMR 用的是重新 SPSA 过的 `PolicyLmrBias/Scale/Max`，直接沿用我们的 `policyReduction` 常数并不成立。

开关保留在树里（默认关），以后若要试“policy 只作同分 tie-break”或“只在浅层算 policy”，不必再接线；但那属于新实验，需要各自过 SPRT 门禁。

## 11. 周期级剖面：1.33× 的差距到底在哪（2026-12-12 夜）

结论先行：**差距不在 NNUE 内核，也不在评估。** NNUE 只占 1.4~2.4%，而着法打分与 policy 头占约 50%。
这也解释了为什么前面移植 PR #42/#63 那类“纯内核提速”在这里只能拿到 1~2%——内核本来就不是瓶颈。

### 11.1 方法

新增 `core/gbprofile.h`（仅在 `/DGB_PROFILE` 时启用，出货构建完全不编译），在
`eval`、`computeEvaluatorValue`、`Board::move`、`Board::undo`、`generate<R>`、`MovePicker::operator()`、
`scoreAllMoves`、`evaluator->evaluatePolicy` 上挂 `__rdtsc` 作用域计数，进程退出时打印一行总账。
单线程运行，计数器非原子（多线程下只作参考）。

复现（构建脚本见 `tools/build-clangcl.ps1`，加 `-Extra @("-DGB_PROFILE")`）：

```
START 15
INFO RULE 0
INFO THREAD_NUM 1
INFO HASH_SIZE 524288
INFO TIMEOUT_TURN 6000
YXBOARD 7,7,1 8,7,2 8,8,1 7,8,2 9,6,1 9,7,2 8,5,1 7,4,2 6,6,1 5,5,2 DONE
YXNBEST 1
（等待 6000 ms 后发 END，进程退出时打印 [GBPROF] 汇总）
```

### 11.2 三种规则的占比（同一残局、1 线程、6 s/手）

| 项目 | Freestyle | Standard | Renju |
|---|---:|---:|---:|
| `MovePicker::operator()`（含打分） | 40.4 % | 41.6 % | 38.6 % |
| └ `scoreAllMoves` | 27.7 % | 28.2 % | 26.6 % |
| └└ `evaluatePolicy`（NNUE policy 头） | 20.2 % | — | 18.8 % |
| `Board::move` | 12.4 % | 12.6 % | **17.3 %** |
| `Board::undo` | 1.6 % | 1.3 % | 1.8 % |
| `generate` | 1.1 % | 1.0 % | 1.0 % |
| `evaluate` 合计 | 1.8 % | 1.2 % | **2.7 %** |
| └ NNUE value | 1.6 % | 1.0 % | 2.4 % |

要点：

1. **规则之间几乎同构**：三种规则的瓶颈排序完全一致，所以在这条轴上做的任何优化都自动覆盖三种规则，
   不需要按规则分别改代码。
2. **连珠（RULE 2）有两处特有开销**：`move` 12.4 %→17.3 %（禁手/成五判定的合法性维护）与 `evaluate` 1.8 %→2.7 %。
   这是唯一“只有禁手规则才吃”的成本，若要单独优化连珠，入口就在这两个点上。
3. **`evaluatePolicy` 单次约 15 000 周期**，而逐候选的经典打分只有约 200~250 周期/候选（平均 27~38 个候选）。
   也就是说**打分本身很便宜，贵的是每节点重算一遍 policy 头**——单这一项等于全时的约 20 %。
4. **`evaluatePolicy` 在非归一化路径上也会被调用**：`scoreAndSortMoves` 走 `scoreAllMoves<POLICY|ExtraFlags>`，
   `Type & POLICY` 恒真，于是每个 picker 都跑一次 NNUE policy 头，再用它做排序。
   这也解释了 §9 里 `POLICY_ORDER=1` 为什么只掉 nps、不换棋：排序**本来就已经是 policy 排序**，
   那个开关改的只是归一化方式。

### 11.3 与 momoku 的结构差异（为什么它 1.33×）

| | 我们 | momoku |
|---|---|---|
| 每节点评估 | 经典评估（约 750 cy），NNUE value 只在窗口内按需（1.4 %） | NNUE 每节点，value 与 policy **同一次前向** |
| 每节点排序 | 重算 policy 头（15 k cy） | 复用同一次前向里的 policy 输出 |
| 每节点落子 | 约 1 500~1 700 cy（44 次 pattern 更新） | 射线交错 + `mapSum` 预取 + 分组提交 |
| 合计 | 约 13 k cy/node | 约 10.4 k cy/node |

关键不是“谁的算子快”，而是**它的 policy 与 value 共享前向，我们的 policy 是独立一次**。
我们省下了 value（1.4 %），但为此在约 40 % 的节点上多付一次完整 policy 前向。

### 11.4 因此的移植清单（按实测收益排序，均未改动行为）

| 顺序 | 目标 | 实测依据 | 预计收益 | 风险 |
|---|---|---|---|---|
| 1 | 对“policy 排序 vs 经典 pattern 排序”做正面对照；若经典不弱，直接不调用 `evaluatePolicy` | 20 % 全时、15 k cy/次 | nps +10~20 % | 低（只切调用点，可随时回退） |
| 2 | 让 `evaluatePolicy` 复用 value 前向的分层结果，或按节点缓存 policy 输出 | 同上 | nps +8~15 % | 中：要重构 `Accumulator` 的层缓存，必须 bench 逐位一致 |
| 3 | `MovePicker::operator()` 的重复扫描（每次走子 7.4 次 next()，共 40 %） | 20.5 M 次调用 × 665 cy | nps +3~6 % | 低：只动选取顺序，不改分数 |
| 4 | 连珠专用：`move` 里的禁手/成五维护（17.3 % vs 12.4 %） | 差值约 5 % 全时 | 仅连珠 +3~5 % | 中：禁手判定正确性必须用题库回归 |
| 5 | `Board::move` 的 pattern 更新（1 500~1 700 cy，44 次查表） | 12~17 % 全时 | nps +2~4 % | 中高：语义敏感 |

第 1 项是本轮最便宜、也可能是最大的一次提速机会：§9 的 A/B 只证明了“归一化 policy”不如当前，
而**当前本身就是 policy 排序**，真正的对照（policy 排序 vs 经典 pattern 排序）还没有做过。

### 11.5 本轮没有改动任何引擎行为

所有改动都在 `#ifdef GB_PROFILE` 内，或只新增了一个头文件。用同一份 `config.toml` 校验：
出货二进制与“当前源码重编（不带 `GB_PROFILE`）”的 `bench` 输出**完全一致**
（`Nodes 4 587 838 / Hash 4447fd06`；与早前记录的 `4 457 892 / b50ae77d` 不同，只是因为训练区配置补回了
`value_readout_knots`，两者各自在其配置下自洽）。

### 11.6 实测：关掉 policy 头换来 +28.7 % nps，但 −135 Elo（否决）

按 11.4 的第 1 项做了对照：新增 `INFO CLASSICAL_ORDER 0|1`，走 `scoreAllMoves<ExtraFlags>()`
（经典 policy 表：pcode 双查表 + `POLICY_CROSS` 残差），完全跳过 NNUE policy 头。

单核（2 s/手、1 线程、512 MB、同一残局）：

| 排序来源 | nps | 深度 | bestmove |
|---|---:|---:|---|
| NNUE policy 头（默认） | 474 k | 29 | 10,7 |
| 经典 policy 表 | **610 k（+28.7 %）** | 29 | 10,7 |

等时 300 ms / 8 线程 / 32 局（同一二进制，只切开关）：

```
pol 16 : 4 cls   draws 12   score 0.688
   pol: nodes 0.73M  nps 3140k  depth 21
   cls: nodes 1.02M  nps 4686k  depth 19     <- 节点 +39%，但仍被压制
```

**结论：否决。** 关掉 policy 头后单核快 28.7 %、节点多 39 %，但对局端得 0.312（约 −135 Elo），
连深度都从 21 掉到 19——说明 policy 排序的**质量**远高于它省下的时间。

这也把 §9 的结论补全了：`POLICY_ORDER` 那个开关改的只是“归一化”，而**默认排序本来就是 policy 排序**；
真正决定棋力的是“用 NNUE policy 头排序”，不是“用不用 policy”这一层。

因此 11.4 的清单需要重排：第 1 项作废（已实测否决），剩下的是“**在不改分数前提上让 policy 头更便宜**”：

| 顺序 | 目标 | 依据 | 说明 |
|---|---|---|---|
| 1 | policy 头再提速（2× 展开 / 减少 weight tile 组装 / 复用 value 前向） | 15 k cy/次、20 % 全时 | 现在已是 momoku 式融合（4 格批、寄存器驻留权重、只算 flagged 格），属于 SIMD 精修 |
| 2 | `MovePicker::operator()` 重复扫描 | 20.5 M × 665 cy | 只动选取顺序，不动分数 |
| 3 | 连珠专用 `move` 17.3 % | 与自由规则差 5 % 全时 | 禁手/成五维护 |
| 4 | `Board::move` pattern 更新 | 1 500~1 700 cy | 语义敏感 |

三种规则的开关是共用的（`SearchOptions` 级），所以任何一项都不需要按规则分别实现。

### 11.7 树里新增的开关（全部默认关，出货行为不变）

| 开关 | 默认 | 用途 |
|---|---|---|
| `INFO POLICY_ORDER 0|1` | 0 | 归一化 policy 排序（§9 否决） |
| `INFO CLASSICAL_ORDER 0|1` | 0 | 用经典 policy 表替代 NNUE policy 头（§11.6 否决） |
| `/DGB_PROFILE` | 关 | 周期级剖面，见 11.1 |

最终等价性校验（同一 `config.toml`）：不带 `GB_PROFILE` 重编的当前源码与出货二进制
`bench` 完全相同（`Nodes 4 587 838 / Hash 4447fd06`）。

### 11.8 三规则对参考包的复核（72 局，12-13 凌晨）

条件：300 ms/手、8 线程、512 MB、Gomocup 官方平衡开局（每规则 12 组、黑白各一局）。

| 规则 | 比分 | 和 | 得分 | Elo | 节点比 | nps（我 / 参考） |
|---|---:|---:|---:|---:|---:|---:|
| 自由 | 10 : 4 | 10 | **0.625** | **+88.7** | 1.39 | 2159 k / 1538 k |
| 标准 | 5 : 2 | 17 | **0.562** | **+43.7** | 1.50 | 2037 k / 1372 k |
| 连珠 | 7 : 8 | 9 | 0.479 | −14.5 | 1.40 | 1935 k / 1401 k |
| **合并** | 22 : 14 | 36 | **0.556** | **≈ +39** | 1.43 | — |

两点必须说明：

1. **连珠这组有两个局是无效样本**：`gi21` / `gi22` 中参考包单手挂起 6 231 s 与 13 968 s（引擎无响应），
   整轮因此跑了 5.8 小时。剔除后连珠为 22 局 6:7、9 和 = **0.477**，结论不变：**连珠没有优势**。
2. 工具缺陷：`tools/framework-match.js` 对“引擎不回包”没有硬上限，一局可以挂十几小时。
   需要补一个按 `TURN` 推导的 max-move 硬超时，否则长轮次会被单局拖死。

结论：对“拉满的参考包”，**自由规则已经明显更强（+89 Elo）**，标准有中等优势（+44），
**连珠基本持平略亏**——与 11.2 的剖面吻合：连珠多付了 `move` 17.3 %（禁手/成五维护）与 `eval` 2.7 %，
而这两块恰好是我们尚未优化的地方。

## 10. 待补

- 2 s/手的长考对照：**中途取消**（跑了 37 min，预计还要 40 min+；当时要把 CPU 让给上面的 policy A/B，且原始 JSON 未落盘，数据没有产出）。要补可以重排，但优先级低于速度类改动。
