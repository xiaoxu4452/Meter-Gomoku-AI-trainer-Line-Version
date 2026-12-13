# Rapfi 单核成本模型与"同质量更便宜"的四次实验（2026-12-13，自由规则）

目的：在不牺牲棋力的前提下提 nps（等时多搜节点）。方法是先把单线程一局搜索的 cycle
真正拆开，再只对占大头的部分动手，每改一次都用同一口径复测。

结论先说：**四个候选全部被数据否证，引擎在这台机器上已经贴住内存系统的上限。**
继续在这一层做微优化没有收益，剩下的只有"换更小的数据"（网络/表），那是研究项目。

---

## 1. 测量方法

`core/gbprofile.h` 的 cycle 账本（`-DGB_PROFILE`，release 编译时完全消失），单线程、
固定局面、3 s 搜索，读进程退出时打印的 `[GBPROF]` 明细。四个关键做法：

- **嵌套关系要显式标注**：`score` 在 `picker` 里、`sync`/`vfwd` 在 `nnue` 里、`policy` 在
  `score` 里。百分比不能相加，必须先减掉嵌套部分。
- **廉价函数的 percall 含 rdtsc 成本**：一次 `GBPROF_SCOPE` 约 35–40 cy。`pickOne`（一条
  `curMove++` 加一次比较）量出 44 cy，就是这条基线；任何 percall < 100 的槽位都不能按字面读。
- **分母要用真实更新数**：`applyMoveCache` 里数 `moves`/`undos`，否则"每 move 多少 cy"会
  因为空同步被稀释。
- **定深筛选用固定深度，不用固定节点**（`INFO MAX_NODE` 挂在轮询计数器上，同二进制同预算
  两次结果不同，之前已测过）。

## 2. 成本模型（自由规则，单线程，千万级 cycles）

| 层 | 占全时 | 调用次数 | per call | 说明 |
|---|---:|---:|---:|---|
| **累加器增量更新** | **27–30%** | 53 万 | **5,700 cy** | 每次落子一份，见 §3 |
| ├ 版本表复制 | 0.7% | | 150 | 1 KB 顺序拷贝，几乎免费 |
| ├ 形状扫描 | 5.1% | | 1,100 | 40 格 × 索引表/形状表随机读写 |
| ├ valueSum 复制 | 1.0% | | 205 | 2.3 KB 顺序拷贝，**不是**瓶颈 |
| ├ 射线特征更新 | 13.1% | | 2,800 | 40 格 × 9 邻域 deltaConv 读改写 |
| └ 提交（conv→valueSum） | 6.7% | | 1,450 | 分组掩码扫描 + relu 差分 |
| **value 前向** | **14–15%** | 23 万 | **8,000 cy** | 每次读约 300 KB 权重 |
| **policy 头** | **8.2%** | 14.5 万 | 6,450 cy | 格内 72 个候选，**43–65 cy/格** |
| ├ 分组求和+relu | 0.1% | | 57 | |
| ├ l1 | 0.2% | | 122 | |
| ├ 超层 l2（528 宽） | 0.9% | | 700 | 528 条 vpdpbusd，已是最优形状 |
| └ 逐格 pwconv | 5.8% | | 4,550 | 72 格 × 16 chunk × 4 条指令 |
| **棋盘 move/undo** | **13%** | 66 万 | 1,870 / 330 | pattern 4 方向更新 |
| **取子 + 排序** | **39.7%** | 581 万 | 778 | 其中 policy 17.9%、score 其余 3.9%、VCF/B4F3 生成与状态机 ~15% |
| movegen | 1.1% | 14.5 万 | 850 | |

单节点（含 qsearch）约 10.5k cycles，一个"策略节点"约 74k cycles。这就是为什么本机
nps 只有 28–40 万。

## 3. 为什么累加器这么贵（27%）

版本化 copy-on-write 累加器，每落一子要重建 40 个受影响格的特征：

- **40 格 × 9 邻域 = 360 次 64 B 读改写**，落在 18 KB 的 `deltaConv` 上。相邻格子的 3×3
  邻域重叠 2/3，所以同一行会被前后两次落子连续改写 → **store-to-load forwarding 串行**，
  这就是 2,800 cy 的主因（每格 70 cy，而指令数只够 30 cy）。
- 形状扫描 1,100 cy：40 格各要读 `versionInnerIndexTable`（101 KB）+ `indexTable`（122 KB）
  + 写新条目，三条随机访问，每格 27 cy，基本是 L2 延迟。
- 提交 1,450 cy：每条被触及的 conv 行要 读旧 mapConv → 加 delta → 写新 mapConv →
  2 次 relu → 差分进 valueSum，全部跨 1.5 MB 的 `mapConv` 随机访问。

分母是 53 万次落子，而棋盘 move 只有 66 万次 —— **每次 `Board::move` 平均触发 0.8 次
累加器重建**，因为黑白两套累加器各自惰性同步（这是 O(1) undo 的代价，实测 undo 只花
`currentVersion--`）。

## 4. 四个"同质量更便宜"的实验（全部否证）

每个实验都保证**逐位等价**：先用 `git archive HEAD` 导出洁净树编 `rapfi-base.exe`，再与
改动版比定深 12 的逐点胜率与节点数（`eq6-*`），再用 5 轮交替墙钟计时定速度。

| # | 改动 | 预期 | 实测 | 判定 |
|---|---|---|---:|---|
| 1 | 逐格 relu 提到每次落子一次（暂存 64 B） | 少 16 条 `vpmaxsw`/格 | 格成本 64 → **74 cy**，整体 **−1.5%** | 否：4 字节读从 64 字节 store 上转发，反而更慢。已回退 |
| 2 | policy 扫描改两趟 + 12 格预取；`mapSum` 目标行写预取；预取距离 6→10 | 打散随机访问延迟 | 整体 **−1.5%** | 否：miss queue 早已饱和，多加预取只是增加发射压力。已回退 |
| 3 | `operator()` 增加 ALLMOVES 快速分支（绕开大 switch） | 省状态机派发 | 5 轮中 5 轮略快，中位 **+0.25%** | 噪声级，已回退 |
| 4 | `valueSum` 只复制会被改动的分组 | 省 1 KB 冷写 | 实测该段本来只占 **1.0%** | 无收益空间，未做 |

第 2、3 项说明了一件重要的事：**剖面里"picker 39.7%"不是状态机开销**。加了快速分支后
`picker` 总量一动不动，说明那 1.8 G cycles 在 VCF/B4F3 生成与 `generate<ALL>` 的外层，
是威胁空间搜索的固有成本 —— 它买的就是棋力，不能为了 nps 砍掉。

## 5. 为什么到了天花板：三条带宽核算

1. **value 前向 = 权重带宽**。每个 bucket 的权重（corner/edge/center/quad 共 13 个
   starBlock，每个 8+8+4 KB，加 l1 的 20 KB）约 300 KB；单次 8,000 cy ⇒ **38 B/cy**。
   Zen4 的 L2 读带宽约 32 B/cy、L3 约 16–32 B/cy，也就是说这个前向已经跑在 L2/L3 带宽上，
   **算力是免费的**。想更快只能减少字节，也就是换更小的网络（需要训练）。
2. **policy 逐格 = `mapConv` 随机访问**。72 格各读一条 64 B 行，来自 1.5 MB 表；折算
   4,550 cy 里大部分是 L2 往返，指令侧只有约 1,150 条 vpdpwssd。
3. **累加器 = 12 KB/次的随机读改写**，摊在 3.2 MB 表上（mapSum 979 KB + mapConv 1.5 MB +
   valueSum 520 KB + 索引表 232 KB），与 300 KB 权重竞争 1 MB 的 L2。

momoku 的 1.33× 单核优势也复核过了：**它的累加器是同一套版本化 CoW 设计**（表容量用的
就是 Rapfi 的上界），`sync()` 只是多了"回退到公共前缀"的记账；它的 1.33× 来自更便宜的
eval 与更简单的搜索，不是更好的累加器。所以"嫁接 momoku 累加器"这条路不存在。

上游权重也查过：dotb1ue/rapfi 最新 release 是 2025-06-15，比我们手上的 2026-08/09 权重**旧**，
没有可嫁接的新网络；`mix10` 架构代码在，但仓库里没有任何 mix10 权重文件。

## 5.5 排序权重扫描（这一项找到了真东西）

速度侧走不通之后，转向"树更小"：同一深度跑得更快等于等时更深。走法排序里唯一自由的是
历史启发三项权重（`MainHistoryAttackWeight/QuietWeight/CounterMoveBonus`，按规则分表）。
给它们加百分数开关（`INFO TUNE hattack|hquiet|hcounter|hbonus`，100 = 出货值），
筛查口径：**定深 13、16 题、单线程、比"完成同一深度所需节点数"**，同时看根着法一致率。

| 变体 | 节点数(M) | vs 对照 | 根着法与对照一致 |
|---|---:|---:|---:|
| 对照（attack 492） | 38.05 | — | — |
| **hattack 80（393）** | **36.10** | **−5.1%** | 13/16 |
| hattack 75 | 37.49 | −1.5% | 11/16 |
| hattack 85 | 37.57 | −1.2% | 11/16 |
| hattack 60 / 70 / 120 | 38.40 / 38.33 / 38.44 | +0.9 / +0.7 / +1.0 | 11/16 |
| hquiet 80 / 120 | 37.90 / 36.99 | −0.4 / −2.8 | 13/16, 9/16 |
| hcounter 60 / 160 | 38.73 / 39.08 | +1.8 / +2.7 | 9/16, 13/16 |
| hattack80 + hquiet120 | 37.51 | −1.4 | 11/16 |
| hattack80 + hcounter160 | 36.80 | −3.3 | 10/16 |

`hattack 80` 是窄峰（75/85 都差），组合也不叠加 ⇒ 采纳为自由规则的默认值（492→393）。
质量没变差：对 4M oracle 的 meanPp，对照 10.34 vs 新默认 10.44，配对差 −0.10 pp，
CI [−0.50, +0.29]，逐位置 7:8 平。也就是说 **同样的深度、同样的质量，少 5% 节点**。

硬编码后再验一次：新默认值与"老二进制 + `TUNE hattack 80`"在 16 题定深 13 上
**逐点完全一致**（depth / nodes / 每点胜率全等），所以采纳的就是被扫描验证的那份行为。
96 局等时对局（300 ms、8 线程、平衡开局、换色）在跑，用来兜住"别变弱"这条底线。

标准/连珠两表暂不动（没有验证过它们的等比缩放）。

## 6. 还剩下的真杠杆（按性价比）

| 方向 | 预期 | 代价 | 风险 |
|---|---|---|---|
| A. 威胁空间搜索的**增量**化（VCF/B4F3 生成占 ~10% 且每节点重算） | +5~8% nps | 中 | 中（要保证 VCF 语义不变，有 `YXVCTLINE` 可回归） |
| B. 累加器"直算 conv"替换 deltaConv 散射（消掉 360 次重叠读改写） | +4~6% nps | 高 | 高（要重写 commit，靠定深逐点回归守） |
| C. 缩小 NNUE 数据体积（更小网络/更低比特量化） | +15~30% nps | 极高 | 需要训练管线与 GPU |
| D. 棋力侧：连珠禁手（唯一没有赢的规则，0.479）+ 威胁空间 | +20~50 Elo | 高 | 中 |
| E. 棋力侧：走法排序权重（attack/quiet/counter）扫描 | 0~15 Elo | 低 | 低 |

## 7. 复现

```bash
# 剖面（release 无影响）
powershell -File tools/build-clangcl.ps1 -Out _engine_bench/build/prof -Tag prof -Isa avx512vnni -Extra '"-DGB_PROFILE"'
node tools/pos-probe.js --exe _engine_bench/build/prof/rapfi-prof.exe --rule 0 --ms 3000 \
     --threads 1 --board "7,7,1 8,8,2 7,8,1 8,7,2 6,6,1 9,9,2 6,9,1"   # 看 [GBPROF] 账本

# 逐位等价 + 速度门禁（洁净树 vs 改动树，5 轮交替）
git archive HEAD rapfi | tar -x -C _engine_bench/src-base
powershell -File tools/build-clangcl.ps1 -Out _engine_bench/build/base -Tag base -Src _engine_bench/src-base/rapfi
powershell -File tools/build-clangcl.ps1 -Out _engine_bench/build/opt  -Tag opt
node tools/engine-accuracy.js --exe _engine_bench/build/base/rapfi-base.exe \
     --positions _engine_bench/corpus-6.json --maxdepth 12 --threads 1 --rule 0 --out a.json
node tools/engine-accuracy.js --exe _engine_bench/build/opt/rapfi-opt.exe \
     --positions _engine_bench/corpus-6.json --maxdepth 12 --threads 1 --rule 0 --out b.json
# a.json 与 b.json 的 depth/nodes/points 必须完全一致，再比墙钟
```

`tools/nps-ab.js` 也写好了（`bench` 的 Nodes+Hash 指纹 + 中位速度比），但本仓库的默认构建
把命令模块编译掉了（`NO_COMMAND_MODULES`，而 `COMMAND_MODULES` 没有定义），所以 `bench`
在这套构建脚本里不可用；要跑它得补 `external/cxxopts` 并按 `main.cpp` 的宏组合开启。
