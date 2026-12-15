# momoku 嫁接续篇：连续历史 + 放开防守安静历史（2026-12-15 晚）

目标：按用户要求，只在**引擎**上动刀，继续从 `mglyn/momoku` 找可嫁接的部分，并用
`Rapfi-YixinBoard/engine.exe`（0.43.01 参考包）同配置对局验证「至少不降、最好再进一步」。

---

## 1. momoku 12-14 ~ 12-15 提交审查

`gh api repos/mglyn/momoku/commits` 显示 12-14~12-15 的新提交基本都在它自己的
**规则仲裁与测试夹具**：

| 提交 | 内容 | 对 Rapfi 的可用性 |
|---|---|---|
| `618bf01` 等 ~10 条 Renju R1–R8 | momoku 自研 Renju 规则插件：禁手递推、White 单四禁手杀、反冲四等 | 不可搬：Rapfi 的 `Board`/`movegen` 已有独立禁手实现；这些是 momoku 自己新代码的修补 |
| `09a417b` / `16bef73` | 把 per-rule 搜索参数抽到 `search_params.h`、加强 Renju 测试与 CI | 结构重构，无棋力机制 |
| `d8042cd` / `80081d9` 等 | Standard 规则支持、冻结开局库、harness/cluster 审计 | 非搜索算法 |
| 更早的 `PR #50` / `PR #64`（架构文档与调参指南） | 1-ply + 2-ply **连续历史表**（`cont1History`/`cont2History`，d12 节点 −15.7%）；**放开 `!opT5` 下的安静防守历史**（留出集 LTC H1_ACCEPTED） | **这两项 Rapfi 没有**，本轮实现并实测 |

结论：这两天 momoku 的最新提交本身没有可直接利用的 Rapfi 棋力模块；真正可嫁接的是它更早
合入、Rapfi 尚未具备的两项着法排序机制。

## 2. 实现（保留运行期开关）

- `rapfi/search/history.h`：新增 `ContinuationHistory`（`[side][prev][cur]` 的 int16
  历史表，按 15×15 紧凑坐标索引，每表约 198 KiB）。`MoveHistoryScoring` 增加连续历史
  指针、前 1/2 步格子索引与权重百分比。
- `rapfi/search/ab/searcher.h` / `search.cpp`：`ABSearchData` 持有两张表，每次新搜索清零；
  两处 `makeMoveHistoryScoring` 传入 `board.getRecentMove(0/1)`。
- `rapfi/search/movepick.cpp`：`scoreAllMoves()` 在 `POLICY|MAIN_HISTORY|COUNTER_MOVE`
  排序分上按主历史同权重（`Tune hcont1/hcont2`，默认 100%）加上 1-ply / 2-ply 连续历史
  贡献；空格/出界不索引（大棋盘自动跳过）。
- `rapfi/search/ab/history.cpp`：
  * `updateBestmoveStats` / `updateTTMoveStats` / `updateQuietStats` 同步更新连续历史；
  * 安静防守历史的门槛从 `!oppo4`（对手无柔四）放宽为 `!oppo5`（对手无即成五点），对应
    momoku PR #64；
  * `INFO TUNE hcont1|hcont2 <0..400>` 运行期可关/可调，默认 100。

## 3. 筛查（定深、单线程、带 NNUE 权重）

**先记一个已修正的测量错误**：新建构建目录默认不含 `config.toml` 与权重文件，若直接跑会
悄悄退化成经典评估。本轮所有最终数据都在把 `config.toml + 4 个 lz4 + model*.bin` 拷入构建
目录、启动日志确认 `Evaluator set to mix9svq` 之后重测。

### 3.1 corpus-16，depth 13（自由规则）

| 变体 | 节点 | vs 对照 | 95% CI | 质量 (oracle, 正=变差) |
|---|---:|---:|---|---|
| 对照（无连续历史） | 38.1 M | — | — | 2.72 |
| hcont 60/60 | 37.7 M | −3.4% | [−9.3%, +3.1%] | +0.19 pp（更差） |
| hcont 100/100 | 38.3 M | −2.1% | [−8.6%, +4.9%] | +0.02 pp（中性） |
| hcont 150/150 | 38.1 M | −2.8% | [−8.9%, +3.2%] | +0.10 pp |

在带 NNUE 的出货配置下，**单开连续历史收益很小、且质量无改善**（与经典评估时代的 −7%
节点效应不同——NNUE policy 排序已吸收了大部分排序信号）。

### 3.2 留出集 corpus-34，depth 13（自由规则）

| 变体 | 节点 | vs 对照 | 95% CI | 质量 (oracle, 负=更好) |
|---|---:|---:|---|---|
| 对照 | 91.8 M | — | — | 3.64 |
| 仅连续历史 100% | 127.7 M | **+31.3%** | [+20.7%, +41.6%] | −0.03 pp（[−0.34,+0.27]） |
| 仅放开防守历史 | 117.3 M | **+23.8%** | [+16.1%, +31.5%] | −0.08 pp（[−0.27,+0.11]） |
| **两者同时（出货候选）** | **87.2 M** | **−4.7%** | **[−6.6%, −2.9%]**（26/34 更少） | **−0.04 pp**（[−0.22,+0.13]） |

两项单独打开都会把树做大（全局历史被保防手污染 / 连续表缺少强制防守样本），但**一起打开
时互相补位**：被保防的安静着只落在上下文相关的连续历史行里，留出集节点稳定减少 4.7%，
质量中性略好。这个交互在 screening 阶段要诚实记录，不能只报组合结果。

### 3.3 等时 64 局（h64+cont vs 对照，2 线程/侧，300 ms，Gomocup 开局）

| 对局 | 比分 | 和 | 得分 | 平均深度 | 节点/手 | NPS |
|---|---:|---:|---:|---:|---:|---:|
| 组合 vs 对照 | 31 : 30 | 3 | 0.508 | 21.65 / 21.57 | 121.3k / 128.8k（0.94×） | 646k / 681k |

节点 −5.1% 被 NPS −5.1%（两张 198 KiB 表的缓存代价）抵消，点估计持平（+0.8% 得分，1σ 内）。

## 4. 收盘对局（待填）

与 12-13 / 12-15 同一协议（41 个 Gomocup 平衡开局 × 换色，每规则 164 局 = 82 对，共 492 局；
4 线程/侧、512 MB、300 ms/手；`_engine_bench/final1215b-ref-300ms-*.json`）：

| 规则 | 比分（新引擎 : 参考） | 和 | 得分 | 平均深度（我 / 参） | 节点比 |
|---|---:|---:|---:|---:|---:|
| 自由 | 78 : 72 | 14 | 0.5183 | 22.32 / 21.85 | 1.245 |
| 标准 | 75 : 73 | 16 | 0.5061 | 22.78 / 21.82 | 1.257 |
| 连珠 | 78 : 71 | 15 | 0.5213 | 23.00 / 21.69 | 1.255 |
| **合并** | **231 : 216** | **45** | **0.5152（+10.6 Elo）** | — | — |

95% CI：得分 0.471–0.559，Elo **−20.1 ~ +41.5**（492 局）。

**判读（诚实）**：
- 严格按点估计，**没有超过 12-13 报告**：12-13（旧引擎，246 局）是 0.518（+12.7），
  今天（新引擎，492 局）是 0.5152（+10.6）——低约 2 Elo，统计上不可区分（旧报告 CI 本身
  ±43 Elo）。比 12-15（同旧引擎，0.512）高，但也只是噪声内的 +2 Elo。
- 直接 A/B（同 exe、TUNE 开关，64 局等时）新组合 vs 旧排序：31:30、3 和 = 0.508；
  节点比 0.949、NPS 比 0.948 —— 定深少 4.7% 的节点正好被 198 KiB×2 连续历史表的缓存代价吃掉。
- 所以今天没有拿到「智力上一个台阶」；能拿出来的只是一个固定深度树更小（−4.7%，质量中性）
  但等时强度持平的小改动，已装进 `rapfi-native/`（5 个 ISA 变体），不是退步也不是突破。
- 一个透明性注记：连珠第 137 号对局（white=我方）参考引擎在 6 手后 60 s 未给出着法（no move），
  按规则判我方胜。剔除该局：230:217、45 和 = 0.5132（+9.2 Elo），结论不变。

### 4.1 为什么「今天没找到台阶」

| 候选 | 实测 | 判定 |
|---|---|---|
| momoku 12-14/15 新提交（Renju 规则插件、Standard 支持、per-rule 参数重构、harness） | 都不是 Rapfi 缺失的棋力机制 | 不可嫁接 |
| 连续历史 1-ply+2-ply（momoku PR #50） | 经典评估下 −7.2% 节点；带 NNUE 后单独 −2.1%（CI 跨 0）、质量中性 | 单独不成立 |
| 放开防守分安静历史（PR #64） | 单独打开节点 **+23.8%**（全局历史被保防手污染） | 单独不可用 |
| 两者组合 | 留出集 −4.7% 节点（CI [−6.6,−2.9]）、质量 −0.04 pp；等时对局 0.508 | 定深有收益，等时被 NPS 抵消 |
| 纯 policy 排序（`POLICY_ORDER 1`） | 节点 +16.9%、质量 +0.18 pp 更差 | 否 |
| 构建目录权重缺失教训 | 新建目录未拷 `config.toml`+权重会退化成经典评估（本轮已发现并重测） | 方法论 |

也就是说：在 mix9 权重 + NNUE policy 排序不变的前提下，按当前测量分辨率（492 局 ±31 Elo）
没有找到能称为「一个台阶」的引擎内改动。要真正再上一个台阶，仍只剩两条路：更强的 mix10
权重（没有发布），或训练管线/新特征；以及项目报告里提过的开局库离线深析（本机数分钟可建，
但属于开局准备而非纯搜索智力，本轮未做，等你的意思）。


## 5. 复现

```bash
# 构建（目录需拷 config.toml + *.lz4 + model*.bin，否则会退化为经典评估）
powershell -ExecutionPolicy Bypass -File tools/build-clangcl.ps1 -Out _engine_bench/build/fin1215-avx512vnni -Tag avx512vnni -Isa avx512vnni
# 筛查（默认=组合；TUNE hcont1 0 + hcont2 0 可退回旧排序）
node tools/engine-accuracy.js --exe _engine_bench/build/fin1215-avx512vnni/rapfi-avx512vnni.exe \
  --positions _engine_bench/corpus-34-heldout.json --maxdepth 13 --threads 1 --rule 0 --out out.json
# 对比
python tools/ord-analyze.py _engine_bench/nctrl-h34-d13.json out.json
python tools/acc-paired.py _engine_bench/r0-oracle4m.json out.json _engine_bench/nctrl-h34-d13.json
# 账本（492 局）
bash _engine_bench/run-ledger-2026-12-15b.sh
```
