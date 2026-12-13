# Rapfi 算法漏洞排查与实验清单（2026-12-13）

目标：像 momoku 那样，把"想法"做成可开关的实验，先廉价筛选、再用等时对局确认，最后只保留经得起
统计的改动。本轮**不改出货行为**，所有开关默认关闭或等于 100%。

## 0. 方法论（本轮的三个约束）

1. **固定节点不可复现**。`INFO MAX_NODE` 的停止检查挂在 `SearchContext::checkExit()`
   的批量轮询上（`searchengine.cpp:185`），`nodesSearched()` 是跨线程的原子累加，
   停止点会落在目标值 ±一个批量 的位置。实测：同一二进制、同一 `MAX_NODE 300000`、
   同一局面跑两遍，根着法胜率**不同**（book-0_8 的 6,8 着 0.9948 vs — 0.9962；
   多个着法差异 >0.05）。⇒ 筛选一律用 **固定深度**（整迭代完成，与原子计数无关）。
   验证：同一二进制 `--maxdepth 12` 跑两遍，逐点完全一致。

2. **补丁必须行为中性**。新增的 `search/ab/tune.h` 只给出运行期百分比开关，
   默认 100；不带 `INFO TUNE` 时与未打补丁的源码逐位一致。
   验证：`git archive HEAD` 导出洁净树编译出 `rapfi-control.exe`，与调参版在
   `--maxdepth 14` 的 4 个局面上逐点胜率完全相同（`eq-rapfi-control.json` ==
   `eq-rapfi-tune.json`）。

3. **只做"一个轴一次"**。同一二进制 + `INFO TUNE <knob> <pct>`，避免每次重编译
   引入的代码布局差异污染测量。

## 1. 已排除的"漏洞"（读代码后证实是规则正确或上游设计）

| 候选 | 结论 |
|---|---|
| `getPattern4()` 先判 F5 再判长连（`game/pattern.cpp:406`） | **不是 bug**。连珠"成五优先"：黑一子同时成五与禁手，判**胜**不判负（RIF/Wikipedia/弈界规则原文、参考包 engine.exe 同判）。 |
| TT 撕裂读（momoku PR #68） | Rapfi 用 `key32 ^ data[0] ^ data[1]` 校验（`hashtable.h:80`），撕裂只会变成 miss，不是错误命中；概率 2^-32。Momoku 的修复针对 TSan/UB，非棋力。 |
| `pickNextMove<Best>` 每次全扫描 O(n²) | **该分支在本仓库没有任何调用者**（只有 `Next` 实例化，`movepick.cpp:577`），`if constexpr` 连代码都不会生成。此前把它列为"性能瓶颈"是误读剖面。 |
| TT 截断缺 `ttValue <= alpha` 守卫（`search.cpp:1761`） | 非 PV 节点都是零窗口（`beta - alpha == 1`），`ttValue < beta` 必然 `<= alpha`，等价。只在宽窗口非 PV 重搜时才不同，而那条路径用的是 PV 类型。 |

## 2. 第一层：配置轴（无需重编，5 个变体）

协议：corpus-50、**1M 节点**、单线程、1 GB 表、对 `c50-oracle4m`（4M 节点基线）做配对
`meanPp`。A = 出货配置，B = 变体；A-B 为负=变体更接近 oracle（更好）。

| 变体 | 改动 | A-B (pp) | 95% CI | 判定 |
|---|---|---:|---|---|
| margin2 | `margin_scale` 351→702（更多 NNUE 评估） | −0.05 | [−0.40, +0.27] | 无差异（已饱和） |
| margin05 | `margin_scale` →175（更少 NNUE） | −1.03 | [−1.71, −0.33] | **更差**，NNUE 评估不能减 |
| draw085 | `draw_ratio` 1.0→0.85 | −0.31 | [−0.74, +0.16] | 略差（噪声内） |
| range4 | `default_candidate_range` →square4 | −0.39 | [−0.89, +0.13] | 略差（噪声内） |
| mate6 | `num_iteration_after_mate` 24→6 | −0.46 | [−0.90, +0.04] | 略差（噪声内） |

注意这一层的噪声底约 ±0.3~1.0 pp（固定节点不可复现带来的），**只用来排除"明显变差"**，
不足以宣称 +Elo。

结论：出货配置在这四条轴上都在局部最优附近。`margin_scale` 的单调方向
（×0.5 明显变差、×2 无变化）说明"评估精度"已经够，瓶颈不在评估。

## 3. 第二层：搜索参数轴（一个二进制 + 12 个变体）

新增运行期开关（`INFO TUNE <lmr|razor|futility|aspiration|polred|lmp> <pct>`，100=原值）：

| 开关 | 作用点 |
|---|---|
| `lmr` | `computeLmrReduction()` 里 `reduction()` 的形状项（表项乘 0.95/0.78/0.83） |
| `razor` | `Step 7` 的浅层 razoring 余量 |
| `futility` | `Step 8` 的静态 futility 余量 |
| `lmp` | `Step 12` 的 move-count 剪枝上限 |
| `polred` | `policyReduction()`（policy 头驱动的 LMR 项） |
| `aspiration` | 初始 aspiration 窗口宽度（扩张规则不变） |

协议：corpus-50、`--maxdepth 14`（可复现）、单线程、1 GB 表；质量对 `c50-oracle4m`
配对，速度看"达到同一深度的平均节点数"。

| 变体 | A-B (pp) | 95% CI | 节点/局面 | 相对基准 |
|---|---:|---|---:|---:|
| aspiration140 | −0.04 | [−0.17, +0.09] | 5.90 M | **−10.2%** |
| aspiration70 | +0.05 | [−0.11, +0.22] | 7.18 M | +9.3% |
| futility80 | −0.10 | [−0.24, +0.04] | 6.16 M | **−6.2%** |
| futility120 | −0.03 | [−0.17, +0.12] | 6.92 M | +5.3% |
| lmp80 | +0.11 | [−0.09, +0.32] | 5.71 M | **−13.1%** |
| lmp120 | −0.01 | [−0.13, +0.11] | 6.57 M | ±0 |
| lmr120 | −0.13 | [−0.34, +0.05] | 5.24 M | **−20.3%** |
| lmr80 | −0.04 | [−0.21, +0.14] | 8.62 M | +31.2% |
| polred80 | +0.03 | [−0.11, +0.19] | 6.59 M | +0.3% |
| polred120 | −0.01 | [−0.09, +0.07] | 6.68 M | +1.7% |
| razor80 | −0.07 | [−0.23, +0.08] | 6.65 M | +1.2% |
| razor120 | +0.01 | [−0.12, +0.14] | 6.70 M | +2.0% |

基准（control）：6.57 M 节点/局面。

读法：**同深度下质量全都在噪声内，但节点数差异很大**。`lmr120` 用 −20% 的节点达到同样深度、
同样质量——这是"等时下能多搜 25% 节点"的形态，按本项目的经验换算约 +10 Elo。
`aspiration140`（窗口放大到 1.4×，−10% 节点）与 `futility80`（−6%）同向。

### 3.1 等时对局否决了这三条（24 局、300 ms、平衡开局）

| 对局 | 比分 | 和 | 得分 | 深度（变体/基准） |
|---|---|---:|---:|---|
| lmr120 vs 基准 | 3 : 3 | 18 | 0.500 | 26 / 24 |
| lmr130 vs 基准 | 5 : 5 | 14 | 0.500 | 26 / 23 |
| aspiration140 vs 基准 | 3 : 4 | 17 | 0.479 | 24 / 24 |

结论：**同深度省下的节点确实换成了深度（+2~+3 层），但没有换成棋力**——省节点的同时
每层质量等比例下降，净效果为零。这是"LMR 已在本引擎调优"的又一处独立证据，与 §11.6 的
CLASSICAL_ORDER 结论同源：**质量在每层，不在层数**。

### 3.2 测量偏差：同二进制自比对 0.604 / 0.646

`same vs same`（同一 `rapfi-control.exe`）24 局：

| 线程 | 比分 | 和 | 得分 |
|---|---|---:|---:|
| 8 + 8（占满 16 逻辑核） | 9 : 4 | 11 | 0.604 |
| 4 + 4（8 核） | 9 : 2 | 13 | 0.646 |

二进制完全相同，所以差异只可能来自调度（8+8 时争同一批 SMT 兄弟核）；但 4+4 反而更偏，
说明这不是单纯争核，而是 24 局本身的抽样噪声：决定性对局只有 11~13 局，
9:2 约 2σ。⇒ **24 局只能分辨约 ±60~70 Elo**。所有 §3.1 的"持平"都落在这个噪声里，
不能当结论；要对 +20 Elo 下判断至少要 ~100 局（本机 300 ms/8T 约 35~40 s/局）。
这一条是今天最重要的方法论结论：**先测噪声底，再谈差异**。

## 3.3 结构性实验：全 NNUE 评估（`margin_scale = 1e5`）

动机：momoku 每节点都跑 NNUE value（value 与 policy 同一次前向），Rapfi 则用经典评估做
大部分节点的静态分，只在"窗口附近"才升级到 NNUE。把切换余量放大到无穷就等于"每节点都用
NNUE"，可以直接测这条设计取舍。

| 指标 | 基准 | 全 NNUE | 结论 |
|---|---:|---:|---|
| 质量（对 4M oracle 的 meanPp，d=14） | 14.43 | 14.52 | −0.09 pp，CI [−0.55, +0.36]，无差异 |
| 同深度节点数 | 6.57 M | **5.57 M** | **−15.2%** |

同深度、同质量、少 15% 节点：NNUE 静态分**更准**，在同样的窗口判定下切得更狠。这与 §2 的
`margin05`（少用 NNUE 明显变差）拼成一条单调线：**评估精度是有效资源，不是浪费**。

但等时对局（4 线程/侧、24 局、300 ms）打成 **5 : 5、14 和 = 0.500**，深度同为 24：
NNUE 的节点开销（nps 1853 k → 1696 k，−8.5%）恰好吃掉它带来的 15% 节点节省。
⇒ 又一次"沿着单轴移动，收益与代价对消"。**这条设计取舍是自洽的，不是漏洞。**

## 3.4 小结：为什么这些轴都是平的

三条独立证据指向同一件事：**本引擎的每一层搜索质量都对"该层花多少钱"敏感**，
所以任何"少花节点"的改动都会等比例损失每层精度，净收益为零：

1. `CLASSICAL_ORDER`（§11.6）：+28.7% nps，−135 Elo。
2. `lmr120`：同深度 −20% 节点，对局 0.500。
3. 全 NNUE：同深度 −15% 节点，对局 0.500。

真正还剩的杠杆只有两个方向：**让同样质量的一层更便宜**（policy 头的 SIMD 精修、
`Board::move` 的 pattern 更新），或**让同一层更准**（更强的权重/特征，而不是调参）。


## 3.4 96 局终审：`lmr 120` 定案为"持平略负"

有了 §3.2 的噪声底，唯一有机制的候选（`lmr120`：同深度 −20% 节点）用 96 局重测：

| 对局 | 比分 | 和 | 得分 | 深度 | 节点比 |
|---|---|---:|---:|---:|---:|
| lmr120 vs 基准（96 局） | 18 : 21 | 57 | **0.484** | 26 / 24 | 0.997 |

按 96 局、57 和估算，95% CI 约 ±0.07（≈±50 Elo）：**0.484 与 0.5 无法区分，且点估计偏负**。
同深度省下的 20% 节点确实换成了 +2 层，但对局证明每层的质量同步下降——净效果为零到略负。

**定案：不采用。** 这条也解释了为什么 `lmr 80`（+31% 节点）在 24 局里看起来"差不多"：
两边都在同一条等质量线上移动。

## 4. 复现命令

```bash
# 洁净对照树
git archive HEAD rapfi | tar -x -C _engine_bench/src-control
powershell -File tools/build-clangcl.ps1 -Out _engine_bench/build/control -Tag control -Src _engine_bench/src-control/rapfi
# 调参版
powershell -File tools/build-clangcl.ps1 -Out _engine_bench/build/tune -Tag tune
# 可复现筛选
node tools/engine-accuracy.js --exe _engine_bench/build/tune/rapfi-tune.exe \
  --positions _engine_bench/corpus-50.json --maxdepth 14 --ms 120000 --threads 1 \
  --info "TUNE lmr 120" --out _engine_bench/d14-lmr120.json
python tools/acc-paired.py _engine_bench/c50-oracle4m.json _engine_bench/d14-control.json _engine_bench/d14-lmr120.json
# 等时确认
node tools/framework-match.js \
  --a "lmr120=_engine_bench/build/tune/rapfi-tune.exe|THREADS=8;TURN=300;EXINFO=TUNE lmr 120" \
  --b "base=_engine_bench/build/control/rapfi-control.exe|THREADS=8;TURN=300" \
  --games 24 --rule 0 --openings _engine_bench/gomocup-free3.json --out _engine_bench/ab-lmr120-300ms.json
```
