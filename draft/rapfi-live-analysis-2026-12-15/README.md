# 分析链路提速、扫描分析续航、去除前瞻并让 VCT/VCF 回到引擎内（2026-12-15）

目标：在 mix9 权重不变的前提下，让「壳 ↔ Rapfi」的分析交互顺畅（响应快、不卡）、
「扫描分析」像「分析计算」一样跟着落子走，并删掉独立的「前瞻」板块——强制杀由引擎自己算。

改动分四块：引擎协议（`INFO ANALYSIS` / `YXTURN`）、宿主（增量下发 + 首帧即推）、
界面（扫描自动续航 + 表格/瓦片绘制减负 + 去掉前瞻）、引擎内部（VCT 失败置换表 + 分析自动侦察）。

---

## 0. 结论

| 指标 | 改前 | 改后 | 说明 |
|---|---:|---:|---|
| 新落子后「首个 INFO」延迟（多主变实时分析） | 125.9 ms | **26.7 ms** | 同一引擎、同一局面序列，`tools/live-sequence.js`，2 轮平均（n=30） |
| 同上：等 400–500 ms 时达到的深度 | 14.5–15.7 | **15.0–16.1** | 同一时钟 +0.4~0.5 层，节点 +18~40% |
| 界面收到首帧的等待 | 最坏 +333 ms | **首个完整轮即推** | 宿主不再等 333 ms 节拍 |
| 扫描分析在新落子之后 | 只在「手动点棋盘且正在扫」时续扫；摆棋/撤销/AI 应手后不再续 | **任何落子/撤销/摆棋都自动续扫**，旧瓦片保留到新结果到达 | 不闪白 |
| 前瞻板块 | 有（JS 算杀器 + 按钮） | **已删除**；VCT/VCF 由引擎内完成 | 见 §4 |

---

## 1. 引擎协议：`INFO ANALYSIS` 与 `YXTURN <x,y> <pv>`

**问题**：宿主每次分析（实时多主变、扫描）都发 `YXBOARD … DONE`。`getPosition()` 会
`board->newGame()` 重建棋盘再重放全部棋子；而且搜索结束时 `sendActionAndUpdateBoard()`
会把结果手落进引擎内部棋盘，导致下一步又必须整盘重发。

**改动**（`rapfi/command/gomocup.cpp`）：

- `INFO ANALYSIS 1`：搜索结束/被 STOP 时**仍然打印终局着**（调用方要把它当作本轮回执），
  但**不再把它落到内部棋盘**上。于是引擎棋盘始终停在「被询问的局面」。
- `YXTURN x,y [pv]`：像 `TURN` 一样在当前棋盘上走一步并立刻思考，但可带主变数：
  - `pv > 0`：`multiPV = pv`（实时 / 多点分析）
  - `pv <= 0`：`multiPV = 剩余空点`（`YXSEARCHDEFEND` 整盘扫描语义）
  保留棋盘历史、lastMove 与置换表（不 `newGame`、不重放）。
- 与 `TURN` 完全分开：不改动旧客户端语义，外部 GUI 仍按原协议工作。

验证：
- 棋盘一致性：连珠规则下连续 6 次 `YXTURN` 后的 `YXSHOWFORBID` 输出与全新 `YXBOARD`
  重放同一局面的输出**完全一致**（`_engine_bench/yturn-sync.js`，`FORBID 0907.` == `FORBID 0907.`）。
- 增量扫描：`YXTURN x,y 0` 得到 `NUMPV 74` 的整盘候选块，正常回终局着。
- 兼容降级：若宿主在实时请求上触发静默自愈（说明引擎不认识增量帧，比如被换回旧 exe），
  宿主永久关闭增量路径、回退整盘 `YXBOARD`。

## 2. 宿主：分析增量下发与首帧即推

`Source/desktop-connect/src/engine_host.cpp`（同步到 `host/engine_host.cpp`）：

- `wantAnalysis = live && (mode 0 或 3)`；`BuildAskCmds` 只在变化时发 `INFO ANALYSIS 0|1`。
- 增量判定从「仅出棋模式 topN=1」扩到 **分析模式**：上一盘面集合 + 恰好一颗新子、
  新子属于对方、规则未清表 → 发 `YXTURN x,y <topN|0>`，否则照旧整盘 `YXBOARD`。
- 分析模式下不再把引擎终局着折进 `g_seq*`（引擎本来就没落子），序列保持有效。
- **首帧即推**：`OnEngineLine` 里只要本轮是第一个完整根迭代（`ps.cands` 非空且本 ask
  还没推过 tick）就立刻推一次快照，之后才回到 333 ms 节拍；心跳线程同时置 `firstTick` 防止重复。
- 新增 `INFO VCT_RECON` 自动开关（见 §4）。

## 3. 界面：扫描分析续航与减负

`Source/desktop-connect/ui/{src,calc.html}`：

- **扫描自动续航**（`95-analysis.js` 新增 `scanFollowSoon`；`30-engine.js` `place()` /
  `afterMove()`、`70-review-analyze.js` `undoOne()` / `stepBack()`）：
  - 落子前记录 `keepScan = 正在扫描 || autoDefend`，`anaReset()` 清掉标志后立即恢复；
  - 自己落子、AI 应手、重做、撤销、摆棋/残局模式都会自动在新局面上续扫（只避开
    「轮到 AI 走」和终局，避免与 AI 搜索抢引擎）；
  - 续扫时**保留旧瓦片**直到新一帧到达（`anaDefend(renew, keepOld)`），不再每步闪白；
  - 防抖 16 ms，`G.ana.defTimer` 复用；忙时 120 ms 后重试而不是弹「正在分析」。
- **绘制与 DOM 减负**：
  - `rtSetScan` 只重写内容变了的行（行签名缓存），新行按顺序 `insertBefore`，
    不再每帧对 100+ 行全部 `appendChild` 触发重排；
  - `drawDefendMarks` 跳过已被棋子占据的点（保留旧覆盖层期间不会画在棋子上）；
  - 实时分析（分析计算）落子后的重启防抖 120 ms → 64 ms。
- **删除「前瞻」板块**：`calc.html` 移除 `#fwdBox`（前瞻 / VCF / VCT / 确定 / 序列）整块与
  「清除计算」提示里的前瞻字样；`98-balance.js` 的接线改为 `if (els.btn_fwd)` 保护
  （旧页面仍兼容）。JS 里的前瞻函数保留但无入口，`G.fwd.on` 永远为 false。
  打包后的 `ui.pak` 已校验：`calc.html` 不含 `fwdBox`/`btn_fwd_vct`，`calc.js` 含 `scanFollowSoon`。

## 4. VCT/VCF 回到引擎内（参考包语义）

参考包 `Rapfi-YixinBoard/engine.exe`（0.43.01）没有独立前瞻面板：它的 VCF 是**搜索内**
的 `vcfsearch` / `vcfdefend`（深度耗尽时按四的威胁续搜、razoring 里也接 VCF），我们源码里
一直保留并按同一路径工作。本次在此基础上：

1. **VCT 求解器失败置换表**（`rapfi/search/vct.cpp`）：攻击节点按 `zobristKey + 剩余深度`
   缓存「该深度内无强制胜」，只存完整（未中止）子树、只存失败；同一局面不同威胁顺序
   不再重复证明。跨迭代加深共享一张表。
2. **单主变实时分析自动侦察**（宿主）：`live && mode==0 && topN==1` 时自动
   `INFO VCT_RECON 1`（depth 12 / 1.5M 节点）——引擎在搜索前证明强制杀就直接以 `+M`
   返回整条杀线；多主变 / 对弈 / 扫描保持关闭，免得限时搜索白付侦察成本（此前实测
   300 ms 下侦察是负的）。这就是「删掉前瞻，VCT/VCF 由引擎自动算」。
   验证（`gomoc0_16`）：`INFO VCT_RECON 1` + `YXNBEST 1` → 终局着 `8,6`，
   `INFO EVAL +M11`，PV `8,6 7,6 9,4 11,8 10,10 12,7 10,9 9,8 10,8 12,8 10,11`。

## 5. 相对 Rapfi-YixinBoard 的同配置对抗（与 12-13 报告对比）

双方同一份权重（sha256 一致）、41 个 Gomocup 平衡开局换色、每规则 82 局、300 ms/手、4 线程、512 MB，
与 12-13 报告同一协议（`_engine_bench/final213-ref-300ms-*.json`）：

| 规则 | 本轮比分（我 : 参考） | 和 | 得分 | Elo | 12-13 报告得分 / Elo |
|---|---:|---:|---:|---:|---|
| 自由 | 36 : 36 | 10 | 0.500 | 0.0 | 0.537 / +25.5 |
| 标准 | 39 : 38 | 5 | 0.506 | +4.2 | 0.512 / +8.5 |
| 连珠 | 39 : 34 | 9 | 0.530 | +21.2 | 0.506 / +4.2 |
| **合并** | **114 : 108** | **24** | **0.5122** | **+8.5**（95% CI −35 ~ +52） | 0.518 / +12.7 |

节点比 1.31–1.37（与 12-13 的 1.33 一致）：吞吐优势稳定复现。

**判读：对弈棋力没有超出 2 天前的报告，两次合并都在 +9~+13 Elo、置信区间都跨 0**
（本轮 +8.5，上轮 +12.7，差值在噪声内；对弈路径今天没有做强度改动——`YXTURN`/`ANALYSIS`
只在分析时启用，`VCT_RECON` 仅对单主变实时分析开启）。这次提升的是**分析准度与响应**：
同钟深 0.4~0.5 层、首帧 4.7×、强制杀自动被引擎证明，而不是对弈 Elo。
要在对弈上越过这条线，下一步可测的候选是「把 VCT 失败表加速后的根侦察按极小上限
（≤300k 节点）开进限时对弈」——必须用 82×3 局验证，属于下一轮实验。

## 6. 文件清单

- 引擎：`rapfi/command/gomocup.cpp`（`INFO ANALYSIS`、`YXTURN`）、`rapfi/search/vct.cpp`（FailTable）
- 宿主：`Source/desktop-connect/src/engine_host.cpp` → 镜像 `host/engine_host.cpp`
- 界面：`ui/src/{95-analysis,96-live,30-engine,70-review-analyze,98-balance}.js`、`ui/calc.html`、`ui/calc.js`
- 工具：`tools/live-sequence.js`（分析响应 A/B）、`tools/vct-bench.js`（YXVCT 语料基准）
- 二进制：`rapfi-native/RapfiEngine-*.exe`（5 个变体重编）+ `engines.json` 哈希更新

## 7. 复现

```bash
# 分析响应对比（全量重放 vs 增量；--exe 指向 rapfi-native 或构建产物）
node tools/live-sequence.js --topn 4 --ms 400 --repeat 2

# 棋盘一致性（增量链 vs 整盘重放，连珠禁手表）
node _engine_bench/yturn-sync.js

# VCT 语料
node tools/vct-bench.js --exe rapfi-native/RapfiEngine-avx512vnni.exe --corpus _engine_bench/corpus-50.json --depth 12 --nodes 1000000
```
