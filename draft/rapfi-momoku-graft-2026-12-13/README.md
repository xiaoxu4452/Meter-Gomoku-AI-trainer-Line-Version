# momoku 新提交审查与嫁接（2026-12-13 下午）

本轮目标：把 `mglyn/momoku` 在 12-11 ~ 12-13 的新提交逐条审一遍，能嫁接的直接试，不能嫁
接的说明为什么。所有测量都在这台机器上做，CPU 与其他智能体的实验共享（因此对局降到 4 线程/
侧，定深筛选用单线程）。

---

## 0. 先回顾：昨天已经嫁接的那一项

`dotb1ue/rapfi` PR #42（mglyn 提交的 SIMD/NNUE 累加器改造）是真正落地的一项：

- 合并前 bench `4,457,892 / b50ae77d`，合并后逐位相同 ⇒ 只快不改行为；
- 单核 nps +21~33%，已编译进 `rapfi-native/` 并在发布包里。

所以"从昨天晚上到现在能提升的部分"里，**已落地的有且只有这一项**，其余见下。

---

## 1. momoku 12-11 ~ 12-13 的提交，逐条判定

| 提交 | 内容 | 能不能用 | 理由 |
|---|---|---|---|
| PR #105 `d14f426`/`a49d12f`/`23caa24` | 深线性 RFP（`base 35 + 34~42/ply`，深度上限 12→24） | **试了，不采用** | 见 §2：定深省 17% 节点但质量掉 0.35 pp，等时对局 0.508 |
| `66aac59` | 不把"父节点取负的代理评估"写进 `TTEntry.eval` | **采纳（待对局确认）** | 见 §3：Rapfi 有同一个缺口；修完质量 +0.16 pp |
| `86003fe` | 根节点 `(ss-1)/(ss-2).staticEval` 用真实前两手的评估 | 不需要 | Rapfi 的 `StackArray` 已按 `±initStaticEval` 交替注入（`searchstack.h:98`），momoku 只是把它做细 |
| `2add154` | 根节点/深 PV（depth ≥ 10）用 `SQUARE3_LINE4`，内部节点保持 `SQUARE2_LINE3` | 不能移植 | Rapfi 的候选点是**棋盘增量状态**（`Board::candidateRange` 在 `move()` 里维护 `candStencil`），搜索中换范围会破坏增量与 undo；momoku 是每节点重新生成的架构 |
| `453fced` | MDP 从 `mate_in(ply+1)` 放宽到 `mate_in(ply+2)` | 反向，不要 | 连珠/五子棋里"这一手就成五"，`ply+1` 才是紧界；momoku 放宽是因为它的 `checkMate()` 先行处理，Rapfi 的界本来就对 |
| `16dc6ed` | ARM64 NEON/DotProd/I8MM 后端 + CI | 暂不需要 | 只影响 aarch64；用户群体是 x86，且我们已有 sse/avx2/avxvnni/avx512 四个变体 |
| `00553fb` 等 | AI-vs-AI 评估符号翻转、worker 重启、异常超时 | 不适用 | 是它自己 UI/宿主层的问题，Rapfi 协议层无对应代码 |

**结论**：真正能用的只有两条——RFP 形状（试过，否）和 TT 评估污染（真 bug，已修）。

---

## 2. 深线性 RFP：把它的形状做成开关后测

Rapfi 的这一处（`search.cpp` step 8）本来就是 RFP：`eval - margin >= beta` 直接返回静态分，
并且已经带 momoku 后来加的那个守卫——`(ss-2)->moveP4 >= E_BLOCK4 && (ss-4)->moveP4 >= E_BLOCK4`
（连续两个四不剪）。差别只在边距形状：

- Rapfi：`(68 - 16·noTT) · (d - improving)`，过原点、无深度上限 ⇒ `d=12` 时边距 ≥ 624
- momoku：`35 + (34|42) · max(0, d - 2 - improving)`，`d=12` 时 ≈ 375，且深度上限放到 24

新增三个开关（`INFO TUNE futslope|futbase|futshift`），`futslope 100 futbase 0 futshift 0`
＝出货形状，实测逐位等同（`fut-def == fut-explicit`，且 `tune5 默认 == tune2 出货`）。

筛查（60 个真实对局局面，定深 12，单线程）：

| 变体 | 节点 | vs 对照 | CI95 |
|---|---:|---:|---|
| `futslope 60 futbase 35 futshift 2` | 32.6 M | **−18.7%** | [−25.2, −11.2] |
| `futslope 75 futbase 35 futshift 2` | 34.5 M | −14.3% | [−19.4, −9.2] |
| `futslope 45 futbase 35 futshift 2` | 31.3 M | −18.0% | [−24.8, −10.0] |
| `futslope 60`（只压斜率） | 35.6 M | −12.6% | [−20.6, −3.5] |
| `futslope 75` | 38.7 M | −0.3% | [−10.8, +12.4] |

节点确实大幅下降。但**同样的深度、更狠的剪枝必然买质量**，留出集（另 34 题，定深 13，
对 4M 节点 oracle 计分）与等时对局同时给出答案：

| 变体 | 留出集节点 | 质量（A−B，正=变体更好） | 64 局等时 |
|---|---:|---|---|
| m60 | −16.7% [−20.7,−12.7] | **−0.35 pp**（CI [−0.69,−0.01]） | **0.508**（17:16，31 和） |
| m75 | −13.2% [−16.7, −9.9] | −0.31 pp（CI 不含 0） | — |
| s60 | −11.9% [−14.8, −9.0] | −0.14 pp（CI 含 0） | — |

对局里还看得到一个关键事实：**等时下节点并没有省下来**（node ratio 1.015，nps 反而从
1002k 降到 1023k 的同量级），因为多线程共享哈希时树形变化把省下的节点又花了回去，深度还
少了 1 层（21 vs 22）。⇒ **不采用**，ship 配置不变。

momoku 自己在 8,100 局 SPRT 上量到 +6.2 Elo，到我们这里归零，原因是两边的 `depth` 语义与
评估尺度不同：Rapfi 的斜率本来就是 momoku"改小之后"的量级，再压一次就只是过度剪枝。

---

## 3. TT 代理评估污染：这个是真 bug，已修

Rapfi 在 step 6 对"对手有成四/成五"的节点不做自己的静态评估，直接取父节点评估取负：

```cpp
if (oppo4) { ss->staticEval = -(ss - 1)->staticEval; ... }
```

而 step 21 把 `ss->staticEval` 原样写进 TT。也就是说**一个从没为这个局面测过的数**被存了进
去，之后任何一次探测都会把它当作该局面的静态评估，喂给 razoring / futility 的边距。框架里
`computeStaticEval()` 对 `VALUE_NONE` 有专门回退（重新评估），所以正确的存法是"存已有的真
评估，否则存 VALUE_NONE"：

```cpp
const Value storeEval = oppo4 ? (ttHit ? ttEval : VALUE_NONE) : ss->staticEval;
TT.store(posKey, bestValue, storeEval, ss->ttPv, bound, bestMove, (int)depth, ss->ply);
```

测量（同一二进制，仅此一处差异）：

| 指标 | 结果 |
|---|---|
| 60 题定深 12 | 节点 +1.2%（CI [−2.2, +5.0]）= 中性 |
| 34 题留出集定深 13 | 节点 −0.7%（CI [−3.5, +2.1]）= 中性 |
| 同留出集质量 | **+0.16 pp 更好**（CI [−0.01, +0.32]，逐位置 20:9） |
| 64 局等时对局（4 线程/侧，300 ms） | **0.547**（16:10，38 和），深度与节点均与旧版相同 |

方向完全符合预期：树大小不变（不该变），深度不变，质量略好（少用假评估做剪枝判断）。
64 局 0.547 单独看只约 1 个标准误（±0.06 ~ 0.07，即 ±35~45 Elo），但与定深质量同向，
且这一条本身是"把不成立的数值存进表里"的修正，因此**采纳**。

同一类问题在 qsearch 里还有一处（null-move 节点存 `-(ss-1)->staticEval`），但那是"过手"局
面的评估，语义上接近本局面评估，且 null-move 节点很少被后续剪枝引用；没有数据支持改动，
保持原样。

---

## 4. 同时记一笔方法论：赢家诅咒

昨天那个"`hattack 80` 省 5.1% 节点"的结论，今天用三条独立证据全部推翻：

1. 同样 16 题的**留出 34 题**：+0.2% 节点（19/34 更少，噪声）；
2. 质量：−0.05 pp（CI [−0.24, +0.13]）；
3. 96 局等时对局：**0.500**（19:19，58 和）。

再把"从 12 个变体里挑最好"这件事本身放到 120 题上重做：`hattack 75/80/85` 全部 +0.4%~+0.7%
（CI 全跨 0），只有 `hattack 120` 的 CI 不含 0——而且是 **+5.4% 更差**。也就是说 16 题上
−5.1% 的"最优"只是选择偏差：该语料逐局面节点数的标准差约 12%，16 题的均值标准误就有 3%，
取 12 个均值的最小值，天然会低 2~4%。

**规则**：以后任何"某变体更好"的结论，必须过留出集或 ≥96 局对局；定深筛查只用来淘汰明显
更差的候选。

---

## 5. 复现命令

```bash
# 1) 编译带开关的开发版
. ./tools/build-clangcl.ps1 -Out _engine_bench/build/tune6 -Tag tune6 -Isa avx512vnni

# 2) 默认路径必须与出货逐位一致
node tools/engine-accuracy.js --exe _engine_bench/build/tune6/rapfi-tune6.exe \
  --positions _engine_bench/tune-pos-4.json --maxdepth 12 --threads 1 --rule 0 --out /tmp/a.json
#   再加 --info "TUNE futslope 100|TUNE futbase 0|TUNE futshift 0" 应完全相同

# 3) 定深筛查（节点数 + 自助 CI）
node tools/engine-accuracy.js --exe $EXE --positions _engine_bench/fut-sel60.json \
  --maxdepth 12 --threads 1 --rule 0 --info "TUNE futslope 60|TUNE futbase 35|TUNE futshift 2" \
  --out _engine_bench/fut-m60.json
python tools/ord-analyze.py _engine_bench/fut-ctrl.json _engine_bench/fut-m60.json

# 4) 质量（对 4M oracle，正=更好）
python tools/acc-paired.py _engine_bench/c50-oracle4m.json \
  _engine_bench/held13-tune2.json _engine_bench/h13-m60.json --boot 4000

# 5) 等时对局（与他人实验共享 CPU 时用 4 线程/侧）
node tools/framework-match.js \
  --a "m60=$EXE|THREADS=4;HASHKB=524288;TURN=300;EXINFO=TUNE futslope 60+TUNE futbase 35+TUNE futshift 2" \
  --b "base=$EXE|THREADS=4;HASHKB=524288;TURN=300" \
  --games 64 --rule 0 --openings _engine_bench/gomocup2026-freestyle-15.json \
  --out _engine_bench/ab-fut-m60-64.json
```

---

## 6. 现状

- 代码：TT 修复已采纳（`13bb378`）；`futslope/futbase/futshift` 三个开关保留，但默认值
  就是出货形状（RFP 形状本身被否）。
- 出货二进制：avx512vnni / avx2 / avx512 三个变体已按修复后的源码重编，`rapfi-native/`
  已更新；发布包（安装器/便携 7z）**未改**，等你的意思。
- 结论一句话：momoku 这两天的提交里，能换成棋力的只有一条——它顺手修掉的那个 TT 评估污染，
  而 Rapfi 有同一个缺口；其余五项在这里要么已经具备、要么架构上不可移植、要么方向相反。
