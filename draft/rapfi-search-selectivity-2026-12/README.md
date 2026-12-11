# 搜索选择率（search selectivity）：三个候选，全部为负

日期：2026-12-11
引擎：Rapfi 0.44.01 + PR #42 SIMD（本机 avx512vnni，2494k nps @8t）
标尺：`_engine_bench/corpus-50.json`，**两段验收**（`draft/rapfi-engine-sweep-2026-12` Appendix I）

1. **节点效率（精确、零方差）**：单线程、`INFO MAX_DEPTH 12`、1 GB 哈希、rule 0，统计 `TOTALNODES`；
2. **质量（不许回退）**：单线程、`INFO MAX_NODE 1000000`，与 `c50-oracle4m.json`（4 M 节点 oracle）比
   `meanPp`，用 `tools/acc-paired.py` 做**按局面重采样**的配对 bootstrap。

## 0. 结论

**三个方向都没能同时满足两段**：省节点的那个掉质量，不掉质量的反而更费节点。这是本机对"剪枝维度
局部最优"的又一次直接确认 —— 和 Appendix E/J/K 的结论一致：**再往下只能改结构（威胁空间搜索），
不是调参**。

| 候选 | 改动 | 节点@d12（基线 103,844,695） | 选点不变 | meanPp@1M vs 出货 | 判定 |
| --- | --- | --- | --- | --- | --- |
| A | move-count 曲线 `pow(i,1.30)` → `pow(i,1.18)`（更早停搜） | **+1.6 %**（更费） | 31 / 50 | 未测（第一阶段已否） | 否 |
| C | VCF razoring 深度闸 `d < 2.6` → `d < 3.4` | **−4.9 %**（真的省） | 34 / 50 | **+0.55 pp（更差，CI [+0.12,+0.97]，P 更好=0.7 %）** | 否 |
| D | futility 余量 ×1.12（更早判"不如 beta"） | **+11.3 %**（更费） | 29 / 50 | +0.28 pp（CI [−0.12,+0.68]） | 否 |

出货基线：节点 103,844,695 @d12；1 M 节点 meanPp **16.13**（46 个有效局面，≥8 个根着法点）。

## 1. 为什么"C 省了 4.9 % 节点"也不能要

按 I3 的协议，节点只是第一阶段；第二阶段必须不掉质量。C 在 1 M 节点上比出货**差 0.55 pp**，
95 % 置信区间整段在 0 以上 ⇒ 不是噪声。

把两段换算到同一把尺子（定**时间**）：省 4.9 % 节点 ≈ 同样 300 ms 多 5 % 节点 ≈ 约 +0.3~0.4 pp 的质量
回报；而 C 本身已经先亏 0.55 pp。**净负**，所以不发。

## 2. 为什么 A / D "剪得更狠反而更费节点"

两者都是把"少搜一些着法"当成省节点的手段，但实测节点上升、且一半局面的选点变了。机制是：

* 剪掉的着法改变了 returned value / 最佳着法 ⇒ **PV 换线**；
* PV 一换，aspiration window 要重搜，`fail-high` 路径全部重来；
* 一个更"早收工"的节点省下几百个节点，一次 PV 重搜要多花几万。

也就是说：**在这套引擎里，"节点数"主要不是由剪枝阈值决定，而是由 PV 稳定性决定**。想让节点真的
降下来，得让搜索**更快锁定正确主线**（更好的排序 / 更强的威胁侦察），而不是少看几个着法。

## 3. 复现命令

```bash
# 编译候选（默认值 = 出货行为，用 -D 覆盖；本次实验的宏已随实验撤回，源码与出货逐字节一致）
powershell -File tools/build-clangcl.ps1 -Out <build_dir> -Tag <tag> -Isa avx512vnni \
  -Extra @("/DRAPFI_RAZOR_MAXD=3.4f")

# 第一阶段：节点
node tools/engine-accuracy.js --exe <cand>.exe --positions _engine_bench/corpus-50.json \
  --maxdepth 12 --threads 1 --hashkb 1048576 --rule 0 --ms 300000 --out c50-d12-x.json

# 第二阶段：质量（配对 bootstrap，负数=更接近 oracle）
python tools/acc-paired.py _engine_bench/c50-oracle4m.json c50-1m-x.json c50-1m-ship.json
```

数据（`_engine_bench/`，不入库）：`c50-d12-ship.json`、`c50-d12-a|-c|-d.json`、
`c50-1m-ship.json`、`c50-1m-c|-d.json`、`c50-oracle4m.json`。

## 4. 真正还有肉的地方（按性价比）

1. **VCT（连续威胁取胜，含活三）**：Rapfi 只有 VCF（冲四）分支（`search/ab/search.cpp:2487`），
   `game/movegen.cpp` 的 `GenType` 已经预留 `VCT` 位但搜索里没用。补一个 VCT 侦察（根节点 +
   `!PvNode` 的浅层节点）是这类引擎最大的结构性提升，预期 +30~80 Elo；代价是要写威胁递归 +
   在 corpus-50 / 对局上双验，**半天到两天**，不是一次编译。
2. **混 10 权重**：`eval/mix10nnue.cpp` 路径在，官方至今只有 4 个 `mix9svq` 文件，没得换。
3. **产品层**：线程已在物理核（8）、哈希 1.5 GB、回合预算由用户设定 —— 这三项在真实对局里的
   影响远大于 5 % 节点，且不需要改引擎。
