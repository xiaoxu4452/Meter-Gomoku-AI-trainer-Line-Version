# Rapfi PR #42：可信度判定与合入记录

日期：2026-12-10
对象：`dotb1ue/rapfi` PR #42 `perf(eval): optimize Mix9SVQ SIMD kernels, inference heads, and accumulator`（作者 mglyn，fork 分支 `perf/mix9svq-simd-and-accumulator`，head `65d621e`，base `1387d11`）
改动：4 文件，+1650 / −311（`eval/mix9svqnnue.cpp`、`eval/simd/{linear,activation,vec}.h`）

---

## 0. 结论

**性能声明可信，棋力声明不存在。**
PR 自称 "No Functional Change"、bench `Nodes 4692075 / Hash 9f5efdf0` 在 5 种 ISA 上逐位一致、AVX512-VNNI +26.18% NPS。我们在本机用**自己的配置**独立复现：

- bench 节点数与哈希与出货版**完全相同**（4,457,892 / b50ae77d）；
- 单线程 230k → 293k nodes/s（**+27 %**），搜索 bench 19.36 s → 15.22 s；
- 生产形态 1/8/16 线程分别 **+21.5 % / +21.5 % / +19.7 %** 节点，三档着法一致；
- 定深度 12 的 6 个局面：着法、eval、选择深度**全部相同**（含 `-M14` 杀棋分）。

**但它不等于棋力 +20 %。** 等时 300 ms 对局：PR 对出货 6:7（11 和，出货侧 0.479），PR 对参考包 3:2（19 和，0.521），与出货对参考包的 0.542 在同一噪声带内。+20 % 节点在 24 局分辨率下测不出（预期只有 +10 Elo 量级）。

**处置：合入并替换 `RapfiEngine-avx512vnni.exe`**（同棋力、免费提速；不改搜索行为，风险下限为零）。

---

## 1. 为什么这个 PR 一开始"不可信"

| 项 | 状态 |
|---|---|
| 上游评审 | 0 条评论、未合并、无 CI check（`total_count: 0`） |
| 作者 | 新建 fork（`mglyn`，1 star），PR 提交于 2026-12-10T12:12Z |
| 改动面 | 1650 行，直接重写 NNUE 增量累加器与 value/policy 头 |

按"账号新、无人审、改核心数值代码"这三条，默认应视为不可信。**唯一能翻案的是可复现的等价性证明**——bench 的 `Nodes + Hash` 正好是这类证明的标准形式，所以我们照做，而不是照信。

---

## 2. 独立验证

### 2.1 bench（同一份 `config.toml`，同一批权重）

| 二进制 | Nodes | Hash | Nodes/s | Search bench |
|---|---|---|---|---|
| 出货 `RapfiEngine-avx512vnni.exe`（0.44.01） | 4,457,892 | `b50ae77d` | 230,286 | 19.36 s |
| PR #42 候选 | **4,457,892** | **`b50ae77d`** | **292,954** | **15.22 s** |
| 合入后重编（本次出货） | **4,457,892** | **`b50ae77d`** | 312,615 | — |

节点数与哈希同时相同 ⇒ 搜索树逐节点一致，差异只在代码生成/内核实现。

### 2.2 吞吐（交错 A/B，2 s/手，3 局面 × 2 次）

| 线程 | 出货 nps | PR nps | Δ |
|---|---|---|---|
| 1 | 214k | 260k | **+21.5 %** |
| 8 | 1436k | 1745k | **+21.5 %** |
| 16 | 2488k | 2979k | **+19.7 %** |

作者在 Zen5 + GCC 上测到 +26 %；本机 Zen4 + clang-cl 得 +20~22 %，量级一致。

### 2.3 行为等价（第二道门）

定深度 12、单线程、6 个局面：着法 `7,8 / 6,6 / 10,8 / 8,6 / 10,7 / 6,9` 全部相同，eval 逐个相同（`-66 / -M14 / 55`），选择深度相同。

### 2.4 对局（300 ms、8 线程、Gomocup 2026 官方自由开局 12 组 ×2 色）

| 对局 | 比分 | 得分 | 节点比 |
|---|---|---|---|
| 出货 vs 参考包（历史） | 4:2，18 和 | 0.542 | 1.15 |
| PR vs 参考包 | 3:2，19 和 | 0.521 | **1.34** |
| PR vs 出货 | 6:7，11 和 | 出货 0.479 | 0.85（PR 多 18 %） |

节点确实多了 18~34 %，胜率没有可测变化：19~24 局里 18~19 盘满盘和棋，分辨率不够。

---

## 3. 合入与出货

1. 备份原二进制 → `_engine_bench/build/shipping-backup-20261210/RapfiEngine-avx512vnni.exe`
   `sha256 52e33243…58e2db8`（与 `engines.json` 原记录一致）
2. 4 个源文件已按 PR 分支覆盖（`rapfi/eval/…`），原文件备份在 `_engine_bench/build/src-backup-pr42/`
3. 重编生产形态，替换 `rapfi-native/RapfiEngine-avx512vnni.exe`
   新 `sha256 48a77d62…7b52407`，`engines.json` 已同步
4. `tools/pack-rapfi-native.ps1` 五个变体全部 OK

---

## 4. 跨厂商 CPU：五个 ISA 档的处置

同一份 `config.toml` 下，三档 bench 全部得到 `Nodes 4,457,892 / Hash b50ae77d`，即 PR 的改动在 AVX2 / AVX512 / AVX512-VNNI 上逐位等价。

| 档位 | 状态 | 说明 |
|---|---|---|
| `avx512vnni` | **已替换** | 1T/8T +21.5%，16T +19.7% |
| `avx512` | **已替换** | 1T 291k→327k（+12.4%），bench 与 VNNI 同哈希 |
| `avx2` | **已替换** | 1T 285k→311k（+9.1%），bench 与 VNNI 同哈希 |
| `avxvnni` | 保留原版 | 在 Zen4 上**新旧都跑不起来**（加载权重后无搜索输出），本机无法验证，留给 Intel 12~14 代实测 |
| `sse` | 保留原版 | 按 `/arch:SSE2` 重编后反而 209k→113k，加 SSE3/SSE4.1 宏则链接失败；这一档不动 |

Intel 用户走 avx2 / avxvnni，AMD 用户走 avx512 / avx512vnni；host 用 CPUID 选档，并对每档先跑冒烟，失败的档自动降级。

---

## 5. 局限与待办

- **`avxvnni` 与 `sse` 两档未更新**：前者在本机（AMD Zen4）新旧都无搜索输出，无法验证；后者按 SSE2 重编反而变慢，加 SSE3/SSE4.1 宏链接失败。host 对每档都会先冒烟、失败自动降级，所以保留旧档是安全选择。
- **上游未评审。** 若作者后续修改同一分支，我们已分叉；跟踪时以本仓库的 4 个文件为准。
- **棋力差距没有被 PR 解决。** PR 是"同棋力、快 20 %"，把等时 300 ms 的有效节点从 0.45 M 抬到 0.53 M；要越过 0.60 仍需开局库或新权重。

---

## 6. 联通性实测：传输不是瓶颈

`tools/ipc-probe.js`（同一引擎、8 线程）实测每手：

| 项目 | 数值 |
|---|---|
| 全盘 YXBOARD 写入 | 0.34 ms |
| 命令 → 首行 INFO 延迟 | 0.3 ms |
| 单次搜索输出 | 393 行 / 11.8 KB |
| 消费端滞后 60 ms | 出招从 102 ms 恶化到 **1800 ms** |

前两项合计约 0.6 ms，占 300 ms 预算的 0.2%，没有可省的强度。唯一真会吃棋力的是最后一行——管道回压，
而 host 已经用 1 MB 管道 + 独立读线程 + 环形缓冲 + 333 ms tick 节流把它隔离掉（`g_ringFullWaits` 可观测）。

结论：**该改的是引擎内核（已做，+20~24%），不是 C++ 通讯层。** 解析层还剩一处每行两次 `std::string`
构造（约 2600 次/秒），理论收益 <1%，需要 GUI 冒烟才敢动，暂不提交。

---

## 7. 构建链修正（本次新增）

`tools/build-clangcl.bat` 在 Git Bash 下调不起来：参数被吞、且 `cd /d %SRC%` 之后相对 `%OUT%` 失效。新增 `tools/build-clangcl.ps1`（同样的 clang-cl 23.1.3 / ThinLTO / AVX512-VNNI 配方），并解决两个环境坑：

- Desktop 目录名里有一个非 ASCII 连字符，硬编码路径 `Test-Path` 恒为 False → 改为从 `$PSScriptRoot` 推导；
- PowerShell 5.1 把 clang-cl 的 stderr 警告当终止错误 → 只信 `$LASTEXITCODE`。

复现：

```powershell
. .\tools\build-clangcl.ps1 -Out "_engine_bench/build/cand" -Tag cand
. .\tools\build-clangcl.ps1 -Out "_engine_bench/build/cand-cmd" -Tag candcmd -Modules   # 带 bench
echo "bench" | .\_engine_bench\build\cand-cmd\rapfi-candcmd.exe
```
