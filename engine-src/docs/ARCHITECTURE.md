#Momoku engine architecture, design choices and optimization history

> **Baseline snapshot**: `master @ f447fb1` (merged into **PR #165**, supports 15×15 **Freestyle / Standard / Renju** three rules, `1/8-ply` continuous floating point depth and lossless 10-bit TT, YXDB opening library, Piskvork/Gomocup and UCI dual protocols, Lazy SMP multi-threading and WebAssembly)
> **Reference positioning**: This document records the code location, mechanism invariants, key design trade-offs, verified optimization evolution history, and falsified solution files of each core module of Momoku (to prevent repeated exploration).

---

## 1. Global architecture and code map

```mermaid
flowchart LR
PROTO["UCI / Piskvork / WASM protocol entry<br/>src/protocol/{uci,piskvork,cli_main,wasm_entry}.*"] --> ENG["Engine facade & RuleProfile<br/>src/engine.* + src/rule.h"]
    ENG --> TP["ThreadPool & Worker (Lazy SMP)<br/>src/threads.*"]
TP --> ID["Iterative Deepening / Aspiration / Dynamic TM<br/>src/search.cpp + src/time_management.*"]
ID --> AB["Worker::search (PVS · 1/8-ply float depth)<br/>src/search.cpp"]
AB --> QS["Worker::qsearch (partial four)<br/>src/search.cpp"]
AB <--> TT["TranspositionTable (lock-free atomic 64B 5-slot · 10-bit depth)<br/>src/tt.*"]
AB <--> DB["YXDB compressed deployment library<br/>src/db/{database,db_search}.*"]
    QS <--> TT
    AB --> MP["MovePicker (SoA) & History<br/>src/move.* + src/history.h"]
    QS --> MP
AB <--> POS["Position (position board/chess pattern/candCol) & Renju rule plug-in<br/>src/position.* + src/eval.* + src/rules/renju.*"]
    MP --> POS
AB --> NNUE["Nnue (single/double weight lazy synchronization Mix9SVQ)<br/>src/nnue.* + src/nnue/*"]
    MP --> NNUE
    QS --> NNUE
```

| Modules | Documentation | Core Responsibilities |
|---|---|---|
| Common types and rules enumeration | `src/common.h`, `src/rule.h` | `Square`, `Piece`, `FType` (7th threat), `CAND_RANGE = 3`, `Value` / `VALUE_MATE`, `SearchDepth` (`float`, `1.0 = 0.5 ply`, `0.25 = 1/8 ply`), `Rule` (`Freestyle`/`Standard`/`Renju`) |
| Board status, candidate set and forbidden hand plug-in | `src/position.*`, `src/eval.*`, `src/rules/renju.*` | 4-way 2-bit row encoding, `Unit` (8B), `MoveRestore` (256B log regret), `candCol[16]`/`occCol[16]`, classic `LINE_TABLE`/`CombIndex`, Standard precise five-connect and Renju Recursive hand ban/recoil four unlock judgment plug-in |
| NNUE evaluator and native backend | `src/nnue.*`, `src/nnue/*` | Thread-level single/dual view (Renju black and white dual slot) lazy synchronization `Evaluator`, Mix9SVQ incremental `Accumulator`, per-ISA independent zero SIMDe backend (`scalar/sse41/avx2/avx512/neon/wasm`), Fused Tiled `M=2/M=4` with Prebias Sparse Down, streaming LZ4 |
| Move generation and sorting | `src/move.*`, `src/history.h` | Forced hand generation (including `b4Pos` counter defense and Renju recursive forbidden hand release), dual range candidates (`SQUARE2_LINE3` / `SQUARE3_LINE4`), SoA `MovePicker`, NNUE Policy / History / ContHist / CounterMove rating |
| Search and pruning core | `src/search.*` | `checkMate` (including Renju's point-killing and no-touch judgment), iterative deepening, Aspiration, PVS, TT/DB/Razoring/deep linear RFP/IIR & PV TT-lag IIR/LMP/shallow policy clipping/SE & Near-B4 extension/continuous 1/8-ply Policy-LMR & `mainHistory` LMR & invalid defense LMR, `qsearch`, TT PV completion, `singleForcedMove` / `singularRoot` and dynamic TM |
| Tunable parameter metadata | `src/search_params.h` | **63 items** POD `SearchParams` snapshot, independent default table by rule (`Freestyle`/`Standard`/`Renju`), orthogonal `tuneGroup` and `tuneScope` compile-time static assertions |
| Replacement table | `src/tt.*` | 64B cache line alignment 5-slot `TTBucket`, 12B lock-free atomic strip 32-bit XOR parity `TTEntry`, **10-bit uniform `1/8-ply` depth + 6-bit generation**, huge page allocation |
| YXDB deployment library engine | `src/db/database.*`, `src/db/db_search.*` | LZ4 compression YXDB reading and writing, D4 symmetric normalized query, root node plan and `search<UseDb>` compile-time zero-overhead specialization |
| Time management and opening rules | `src/time_management.*`, `src/opening.h` | Step phase S-shaped time allocation and 10 adjustable dynamic clock parameters, rule-aware Swap1 opening (Freestyle/Standard `(7,1)`, Renju `(7,2)`), edge opening automatic frame expansion |
| Thread pool, facade and protocol | `src/threads.*`, `src/engine.*`, `src/protocol/*` | Lazy SMP thread pool and multi-core voting, `Engine` life cycle, UCI / native Piskvork (Gomocup) / WebAssembly protocol entrance |
| Web calculator front-end | `web/` | Browser-side WASM SIMD128 / Relaxed SIMD multi-thread analysis and game, three-rule switching, calibrated WDL model, 63-parameter advanced search laboratory (Lab), parallel weight preloading and COI SW cache |
| Tuning, elastic cluster and audit tool chain | `scripts/momoku_tune.py`, `scripts/momoku_cluster.py`, `tests/*` | `verify`, `bench`, `bench-ab`, Fishtest calibration `[0,+4]` Pentanomial SPRT, asynchronous Fishtest SPSA (including SNR statistics and automatic promotion), UHO offset deployment library, elastic computing power scheduling cluster and `verify-games` independent audit |

---

## 2. Detailed explanation of core components and design trade-offs

### 2.1 Chessboard state, three-rule system and dual-range candidate point geometry

- **Code Location**:
- Data structure and moves: `src/position.h`, `src/position.cpp`, `src/eval.h`, `src/eval.cpp`
- Rule configuration and Renju plug-in: `src/rule.h`, `src/rules/renju.h`, `src/rules/renju.cpp`
- **Key Mechanism**:
1. **8-byte `Unit` + compact log regret** (PR #10, PR #77, PR #109): Only 4 direction bytes `LinePatternPair line[4]` + `typePair` (dual 4-bit `FType` cache) + `square` (`sizeof(Unit) == 8`) are saved per null point. PR #77 Optimize `make_move_impl` threat update and log writing, NFC speedup **`+2.92%` (d14) / `+2.70%` (d20)**; PR #109 Complete expired `T5Square` cache protection.
2. **Complete Kernel of Three Rules** (PR #115–#122, PR #128):
- `Rule::Freestyle` (long winning streak with no forbidden moves), `Rule::Standard` (exact five consecutive moves, long winning streak), `Rule::Renju` (Black's three-three/four-four/long consecutive recursive forbidden moves, White's long winning streak);
- Renju's independent plug-in is packaged in `src/rules/renju.*`, covering recursive hand ban determination, camouflage `TH4`/`T4H3` filtering, backlash four-free ban defense, white ban hand kill and forced victory, and completes hot path NFC optimization through PR #128;
- The three sets of rules in `src/search_params.h` hold completely explicit and independent default search parameter tables and do not drift silently from each other (PR #147).
3. **Double range candidate set `SQUARE2_LINE3` / `SQUARE3_LINE4`** (PR #52, PR #93, PR #99):
- Regular internal node maintenance of 32B aligned `candCol[16]` uncut `SQUARE2_LINE3` (`LINE3 ∪ KNIGHT`, `CAND_RANGE = 3`), single AVX2 instruction to complete `(prev | mask) & ~occ`, `undo()` with zero overhead;
- **PR #99**: The root node, deep PV node (`PvNode && depth >= 10.0f`) and the inevitable defensive lazy expansion (`mp.tryExpandWide()`) automatically enable wider `SQUARE3_LINE4`, taking into account the long-range offensive and defensive vision and the low branching factor of internal nodes.
- **Key trade-offs**:
- Excessive dead ends in complete `Box(±3)` lead to STC **`-19.63 Elo`**; 14-speed `FType` expansion leads to node expansion (H45 `-9.99`, H48 `-6.20`); `make_move_impl` removes unilateral branches, resulting in misprediction of `-0.70%` NPS. Maintaining the 7-speed `FType` + the dual-range `candCol[16]` is significantly better.

---

### 2.2 Move generation, sorting and historical inspiration (`MovePicker` + `History`)

- **Code location**: `src/move.h`, `src/move.cpp`, `src/history.h`, `src/search.cpp`
- **Key Mechanism**:
1. **Forced hand priority ladder**: empty Tianyuan → own `T5` → opponent `T5` (priority O(1) read `st.T5Square`) → own `TH4` → opponent `TH4` → opponent `T4H3` (PR #75 complements `b4Pos` recoil four containment, Renju superimposes recursive release of forbidden defense points) → regular candidate set.
2. **SoA zero-free initialization layout and vectorization optimization** (PR #80): `alignas(32) int16_t moveVals[MAX_MOVE]` + `Square moveSqs[MAX_MOVE]`, eliminate ~1.8 KiB zeroing per node.
3. **Full-depth NNUE Policy + parameterized multi-layer history** (PR #50, PR #64, PR #125, PR #127, PR #153):
- `NNUEPolicyWeight` (Freestyle `52` / Standard `60` / Renju `53`) takes effect in the main search at full depth (PR #158 has removed the redundant old `NNUEPolicyMinDepth` fixed switch);
- Overlay `mainHistory` + `cont1History` (weighted by `Cont1HistoryPct`) + `cont2History` (weighted by `Cont2HistoryPct`) + `CounterMoveBonus`;
- **PR #125**: Fixed the historical risk of mistaking unsorted `rootMoves[0]` for `ttMove` in the first iteration;
- **PR #127**: Synchronous updates threaten history on TT truncation, and increase history reward depth on strong beta truncation (`bestValue >= beta + HistoryHighFailMargin`);
- **PR #153**: Exposed `Cont1HistoryPct`, `Cont2HistoryPct`, `HistoryHighFailMargin`, `HistoryMalusPct`.
- **Key trade-offs**:
- Maintain the default value of 100% negative historical penalty (blindly reduced to 55% and lose `-5.68 Elo` under 5,012 rounds of STC); give up the opponent's `TH4` precise line defense intersection (H4 `-13.12 Elo`), shallow closing Policy (H22 `-30.62 Elo`), 4-ply `cont4History` (H49 `-21.74 Elo`) and `2-Slot Killer` (`expE3 -1.87 Elo`).

---

### 2.3 Evaluation system (Rapfi Mix9SVQ NNUE + cross-architecture native SIMD)

- **Code location**: `src/nnue.h`, `src/nnue.cpp`, `src/nnue/*`
- **Key Mechanism**:
1. **Dual perspective/dual weight lazy synchronization**: Freestyle/Standard carries single weight, **Renju carries black and white dual slot weight** (`NNUEBlackFile` / `NNUEWhiteFile`, PR #115 / #118), and only advances `Accumulator::move` by public prefix increment when static points or policies are really needed.
2. **Full stack zero SIMDe native SIMD backend**:
- Covers `scalar`, `sse41`, `avx2`, `avx512` (including `AVX512VNNI`), **`neon` (PR #106: ARM64 NEON / DotProd / I8MM native backend with macOS ARM64 CI)** and **`wasm` (SIMD128 / Relaxed SIMD)**, maintaining **0 ULP across backends bit-by-bit consistent**;
- **PR #143**: Introduce Fused Tiled AVX2/AVX512 kernel (accurate `M=2/M=4` block fusion) and `prebias sparse down` to further increase AVX2/AVX512 throughput;
- **PR #141**: The WebAssembly side parallelizes NNUE weight download/decompression with engine initialization, and caches deduplicated versioned assets by the COI Service Worker.
3. **Throughput level**: Under the same weight, Momoku single-core AVX512VNNI is about `570–665k NPS` (Botzone AVX2 measured `210–267k NPS` vs Rapfi `124–182k NPS`), continuing to maintain the official Rapfi’s **`1.5× ~ 1.95×`** throughput advantage.

---

### 2.4 Main search tree (`1/8-ply` continuous depth, PVS, pruning, extension and reduction)

- **Code location**: `src/search.h`, `src/search.cpp`
- **Continuous Depth Scale Convention** (**PR #157**):
- The search internally uses `using SearchDepth = float;`, with **`2.0f` = `1` full ply, `0.25f` = `1/8` full ply** as the scale, completely eliminating the quantization dead zone caused by the old integer half-layer truncation;
- Regular recursion `newDepth = depth - 2.0f` (`opT` minus `1.0f`, `opT5` minus `0.0f`), going to `qsearch()` when `depth < 0.5f`.
- **Node execution pipeline and invariants**:

| Steps | Mechanism | Key implementation and evolution |
|---|---|---|
| **Entrance and killing shortcuts** | `check_time()`, `checkMate()`, draw, `MAX_PLY`, killing distance clipping | PR #15 Complete backlash four checks; PR #118 Complete Renju's hand-banned point kill and forced victory; PR #97/453fced protection analysis mode shorter kill and strict MDP |
| **Step 4 / 4b TT & YXDB** | `can_tt_cutoff` + `DbSearch::probe_node` (compilation-time `search<UseDb>` specialization) | Non-PV precise depth TT truncation + PR #127 Synchronously update threat/quiet history; explore the compressed opening library before TT when turning on `DatabaseFile` |
| **Step 5 static evaluation** | `opT` inherits `-(ss-1)->staticEval`, `ttHit`, reuses `ttData.eval` and refines it with `ttData.value` | PR #84 prohibits `opT` proxy analysis from polluting `TTEntry.eval`; PR #91 initializes the first two steps of the root real static analysis with a side-effect-free copy |
| **Step 6 Razoring** | `!opT && !opHasT4H3 && !PvNode && depth < RazorMaxDepth && eval + margin < alpha` → `qsearch` | Reserved PR #55 threat with fail-high protection; reject Rapfi extremely tight `6/11/2` window (`-16.84 Elo`) |
| **Step 7 Deep Linear RFP** | **PR #105**: `FutilityMaxDepth = 24` (upper limit `32`), linear slope `FutilityBase + slope * max(0, depth - 2 - improving)`, protection `!opT && !opHasT4H3 && !ss->ttPv && !contB4` | Repair the old high-depth fault, add continuous punch four `contB4` and opponent `T4H3` guardrail, fail-soft return `(eval + beta) / 2` |
| **Step 9 IIR & PV TT-lag IIR** | ① PV / deep Cut node minus `IIRReduction` when there is no `ttMove`; ② **PR #163**: Apply continuous `1/8-ply` `compute_pv_tt_lag_reduction` when there is `ttMove` but the PV node TT depth seriously lags | It was rejected under the old integer depth (`H1`), in `1/8-ply` significantly turned positive at continuous depth and merged with PR #163 double green |
| **Step 12 LMP / Shallow Policy Pruning** | ① LMP guard before loop; ② `dispersed` / `trivialMove` shallow pruning; ③ **PR #144**: Rapfi-style shallow NNUE Policy pruning (`PolicyPruneMaxDepth=16`, `Bias=372`, `Slope=24`) | MovePicker spits out Policy in descending order points, if it falls below the current depth threshold, it will be clean `break` (PR #144 sets aside LTC strong green) |
| **Step 14 Singular & Near-B4 Extension** | ① **PR #30 + PR #153 Parameterized SE**: `SingularMinDepth/TtDepthMargin/BetaSlope/DepthPct/DoubleExtMargin`, single extension/double extension/Multi-Cut/negative extension; ② **PR #146**: When SE is not triggered, apply Rapfi-style half-layer extension to the adjacent one's own punch four `ttMove` | PR #30 (`+40.7 Elo LTC`) + PR #146 (`+3.3 Elo LTC`) |
| **Step 15/16 Continuous `1/8-ply` Policy-LMR** | Two-dimensional `PolicyLmr2dSlope*logD*logM` + Policy offset + **Continuous accumulation before rounding** `ttPv`/`cutNode`/`!improving`/`givesThreat` (PR #153) + **`mainHistory` Continuous `statScore` reduction** (PR #163) + **Rapfi Formula invalid defense LMR** (PR #145, `PolicyLmrUselessDefend=4` in PR #163) + rise and fall adaptive re-search | PR #145 contribution **`+14.5 Elo LTC`**; PR #163 (three consecutive deep features combined) won **`+7.3 Elo`** in both UHO LTC and Balanced LTC |
| **PV completion** | **PR #97**: `complete_pv_from_tt()` along the read-only TT and the kill logic to complete the truncated complete main transformer | Executed after `get_best_thread()` voting to avoid contaminating multi-core voting |

---

### 2.5 Static/Partial Quad Search (`qsearch`)

- **Code location**: `src/search.cpp` (`Worker::qsearch`), `src/move.cpp` (`MovePicker::genVCFMove`)
- Maintain "local fierce battle stabilizer" positioning: `opT5` skips `staticEval` (PR #11), `opT5 == 1` single Bing takes the fast path to bypass `MovePicker` (PR #80), entry `check_time()` responds to `threads.stop` (PR #53), local `EXPAND_L4` rushes four + `QSearchQuietLimit = 5`. Unbounded full VCF/QVCF have been falsified.

---

### 2.6 Replacement table (`TranspositionTable` · Lossless 10-bit `1/8-ply` depth)

- **Code location**: `src/tt.h`, `src/tt.cpp`
- **Key Mechanic** (PR #68 + **PR #157**):
- 64B cache line alignment `TTBucket` (5 × 12B `TTEntry`), lock-free atomic read and write + 32-bit XOR check;
- **PR #157 bit layout upgrade**: `depthGen` (16-bit) is divided into **10-bit uniform `1/8-ply` depth (`code 3..1023` corresponds to `0.25..255.25` half layer = `127.625` full layer, lossless coverage of `MAX_PLY - 1`) + 6-bit generation (64 generations)**, ** completely retains 0..12 of `flagsMove` The position does not move** (leaving enough space for larger chessboard coordinates in the future).

---

### 2.7 Dynamic time management, YXDB deployment library and protocol front-end

- **Dynamic Time Management** (PR #47, PR #83, PR #87, PR #153, ​​**PR #156**):
- Step phase curve with `fallingEval / instability / timeReduction / effortScale` fully parameterized exposure (10 clock parameters in total);
- **PR #156** Optimized Freestyle static 4 parameters (`TimeMovesToGo 20→19`, `TimeOptimumPct 100→106`, `TimeMaximumPct 400→409`, `TimeIterStopPct 60→63`) for the first time through Fishtest SPSA (5,000 pairs of `30+0.3`), STC `+8.90 Elo` green; dynamic curve 6 parameters (`TimePhase*/Fall/Stable/Instab`) are still waiting for the next round of independent SPSA.
- **YXDB compressed opening library** (PR #126 + 2026-12 detoxification test):
- The engine supports native LZ4 compression YXDB and compile-time zero-overhead `search<false>`/`search<true>` switching;
- **Important empirical findings**: The cross-engine conversion library `freestyle15_swap1_kg24.db` (KataGomo 2,571 items) that was integrated early was deducted **`-19.0 Elo`** in actual Swap1 due to cross-engine valuation inversion; at the same time, writing to the internal node of `DatabaseWritePly > 0` will introduce LMR/IIR distortion points and `-17%` NPS overhead. After switching to **100% pure `MultiPV=1` root node `BOUND_EXACT` native Mix9SVQ database** (28,769 entries, 313 KB, average depth `d36–d39`, cold start `152 ms`, zero NPS loss), the net profit of `ring16` 16 kinds of Swap1 starts compared with the bare engine **`+35.41 ± 18.46 Elo` (`LOS 99.99%`, 128 pairs / 256 rounds)**.
- **Dual protocol support** (**PR #164**):
- Native support for **UCI-like** and **Piskvork/Gomocup** (`START`/`TURN`/`BEGIN`/`BOARD`/`INFO`/`END`, supports command line automatic detection and `--piskvork`/`--uci`/`--nnue`/`--nnue-black`/`--nnue-white`/`--rule`/`--hash`/`--threads`), defer default TT allocation and fully handle asynchronous shutdown, memory capping and clock reset.

---

### 2.8 Current status of multi-threaded Lazy SMP

- PR #68 has eliminated lock-free atomic TT, deadlock, atomic `completedDepth` and 3+ threads must-lose voting defects; WebAssembly supports up to 32 threads; PR #162 The cluster has supported elastic computing power scheduling and multi-thread evaluation.
- The current single-thread gating is still the default acceptance standard; `Worker::pick_next_depth` did not perform 2T layer jump differentiation when `threads.size() < 3`, and lacked differentiation window/LMR perturbation according to `threadIdx`, which is still the focus of subsequent multi-core special projects.

---

### 2.9 Snapshot of the current 63 adjustable parameters (`src/search_params.h` @ `f447fb1`)

> PR #158 has removed 5 old fixed NNUE switches (`NNUEPruning`/`NNUERazorScale`/`NNUEFutilityScale`/`NNUEMoveCountScale`/`NNUEPolicyMinDepth`); PR #147 introduced orthogonal `tuneGroup` and `tuneScope` static guards; each of the three rules explicitly maintains a complete parameter table.

| Orthogonal group (`tuneGroup`) | Parameters and Freestyle default values ​​(`f447fb1`) | Standard / Renju differences |
|---|---|---|
| `scale` (`nnue`) | `NNUEValueScale=100` | Renju `94` |
| `forward_pruning` (`shared`) | `RazorMaxDepth=14, RazorBase=43, RazorQuad=12`, `FutilityMaxDepth=24, FutilityBase=35, FutilitySlope=34, FutilityTtSlope=42`, `LMPDepthCoeff=11`, `LmrDeeperBase=45, LmrDeeperSlope=2` | Std: `FutilitySlope=32, TtSlope=53, LMPDepthCoeff=12`<br>Renju: `RazorBase=44, FutilityBase=34, Slope=33, TtSlope=45, LMPDepthCoeff=12` |
| `singular` (`shared`) | `SingularMinDepth=10, SingularTtDepthMargin=6, SingularBetaSlope=150, SingularDepthPct=50, SingularDoubleExtMargin=50` | All rules are the same (pending the first round of SPSA) |
| `discrete` (`shared`) | `IIRCutDepth=7, IIRReduction=2, LMPBase=1, TrivialPruneDepth=3, DispersedPruneDepth=3, DispersedDistance=2, QSearchQuietLimit=5` | Std: `IIRCutDepth=8` |
| `aspiration` (`shared`) | `AspirationMinDepth=5, AspirationDeltaBase=9, AspirationDeltaDiv=40483` | Std: `DeltaDiv=39166` |
| `ordering` (`shared`/`nnue`) | `HistoryThreatDiv=161, HistoryQuietDiv=266, Cont1HistoryPct=100, Cont2HistoryPct=100, CounterMoveBonus=29, HistoryBonusQuad=24, HistoryBonusLin=73, HistoryBonusBias=107, HistoryHighFailMargin=100, HistoryMalusPct=100, NNUEPolicyWeight=52` | Std: `ThreatDiv=159, QuietDiv=253, CounterMove=32, Quad=23, Lin=75, Bias=122, PolicyWeight=60`<br>Renju: `NNUEPolicyWeight=53` |
| `classical` | `PolicySelfWeight=83, PolicyOppWeight=101` | All rules are the same |
| `policy_lmr` (`nnue`) | `PolicyLmrBias=486, Scale=252, Max=500, 2dSlope=45, MaxSlope=35, TtPv=100, CutNode=100, NotImproving=50, GivesThreat=100, UselessDefend=4`, `PolicyPruneMaxDepth=16, Bias=372, Slope=24` | Std: `Bias=465, Scale=233, Max=540, UselessDefend=2`<br>Renju: `Bias=482, Scale=256, UselessDefend=2, PruneBias=351, PruneSlope=25` |
| `time` (`clock`) + `fixed` | `MoveOverhead=10`, `TimeMovesToGo=19, TimeOptimumPct=106, TimeMaximumPct=409, TimeIterStopPct=63`, `TimePhaseAmpPct=80, Center=52, Width=14, FallSlope=60, StableSlope=30, InstabPct=150` | Std/Renju remains `20/100/400/60` |

---

## 3. Optimization evolution history that has been integrated into the main line (PR #4 → #165)

> All feature/tuning/refactoring PRs are independently audited and merged by `verify --asan` + Pentanomial SPRT + `verify-games`. Early PR #4–#92 milestones have been condensed and archived, and PR #93–#165 have been fully updated by stage.

### Summary of Phases 1 to 4 (PR #4 – #92, cumulative `+602.8 Elo` vs PR #24 baseline)
- **PR #4–#37 (NNUE porting and basic search)**: Balanced public opening library, full-depth Mix9SVQ NNUE Value/Policy sorting (`+64 Elo LTC`), native zero-bridge SIMD inference, Swap1 balanced opening, 2D multi-factor `Policy-LMR`, Singular Extensions / Multi-Cut (`+40.7 Elo LTC`).
- **PR #40–#55 (Stockfish style pruning and history)**: Has `ttMove` RFP unlocking (`+25.3 Elo LTC`), non-PV exact depth TT truncation (`+19.3 Elo LTC`), step phase dynamics TM (`+40.8 Elo LTC`), 1+2-ply continuous history (`+15.1 Elo LTC`), `candCol[16]` candidate set, fixes `cutNode` 94.7% lesions (`+14.1 Elo LTC`), multiple rounds of combined SPSA (PR #48/#49/#51/#59).
- **PR #57–#92 (Clustering, Zero SIMDe full-stack SIMD, WASM and concurrency fixes)**: Distributed SPRT cluster, per-ISA standalone zero SIMDe backend + WebAssembly SIMD128/32T calculator, PR #68 Lazy SMP lock-free atomic TT and voting fixes, PR #75 `T4H3` `b4Pos` anti-defense, PR #77/80 hot path &amp; SoA `MovePicker` NFC speed-up, PR #83/87 `singleForcedMove`/`singularRoot` early shutdown, PR #84/91 TT static evaluation anti-pollution and root truth initialization.

### Phase 5: Deep Linear RFP, Dual-Range Candidates, ARM64 NEON and Three-Rule Complete Engine (PR #93 – #130)

| PR / Commit | Type | Core Content | Measured Effects / Verification Results |
|---|---|---|---|
| **PR #93** (`8855f59`) | `[refactor]` | Open uncut `SQUARE2_LINE3` (`CAND_RANGE = 3`) | Completion of outer ring collinear 3 grid candidates |
| **PR #97** (`2d17b92`) | `[refactor]` | Automatically complete the truncated PV along the read-only TT and kill logic | Complete main variable display without polluting multi-core voting |
| **PR #99** (`bd4ad4f`) | `[refactor]` | Dual range `SQUARE3_LINE4` (root / deep PV / inevitable lazy expansion) | Taking into account long-range attack and defense and internal low branch overhead |
| **PR #105** (`d14f426`) | `[feature]` | Deep Linear RFP (`FutilityMaxDepth=24`) + `contB4` & `opHasT4H3` Guardrails | Set aside LTC passed; accumulated to PR #105 up to `+602.8 Elo` |
| **PR #106** (`2c9758c`) | `[feature]` | Native ARM64 NEON / DotProd / I8MM NNUE backend is consistent with macOS ARM64 CI | 0 ULP, complementing Apple Silicon / ARM64 high-speed inference |
| **PR #109** (`0d3b4eb`) | `[bugfix]` | Protect `genVCFMove` out of date `T5Square` cache and harden `make_move_impl` invariants | Eliminate rare tactical boundary hazards |
| **PR #115–#122** (`6e4e57a`→`16bef73`) | `[feature]`/`[refactor]` | `RuleProfile` infrastructure, Standard (precise five-match) and Renju (recursive hand ban + black and white double weight NNUE) end-to-end engine, plug-in and frozen opening library | Full support for three-rule games, evaluation and web calculator (PR #129) |
| **PR #124** (`4ef64e8`) | `[tune]` | Standard Rule 29 Reference SPSA Default Search Parameter Calibration | Standard Independent Parameter Table Implementation |
| **PR #125** (`1c1bb84`) | `[bugfix]` | It is forbidden to mistakenly seed unsorted `rootMoves[0]` into `ttMove` in the first iteration | Eliminate the first layer wrong sorting bias |
| **PR #126** (`d094164`) | `[feature]` | Access to LZ4 compressed YXDB deployment library engine and `search<UseDb>` zero-overhead specialization | Support millisecond-level external deployment library loading and search pruning |
| **PR #127** (`6d9c303`) | `[feature]` | TT truncation synchronized update threat history + strong beta truncation history reward enhancement | Reserved set LTC passed |
| **PR #128** (`c4477bb`) | `[perf]` | Renju hot path NFC performance optimization | Pure NFC significantly improves hand-banned NPS |

### The sixth stage: Fishtest `[0,+4]` and UHO calibration, Rapfi feature fusion, `1/8-ply` continuous depth and Piskvork (PR #131 – #165)

| PR / Commit | Type | Core Content | Measured Effects / Verification Results |
|---|---|---|---|
| **PR #131 / #132 / #133 / #137 / #151** | `[infra]`/`[feature]` | Calibrate `REFERENCE_NPS = 450k`, STC `20+0.2` / LTC `60+0.6` / VLTC `180+1.8` and **`[0,+4]` SPRT gating**; add distributed asynchronous Fishtest SPSA (with SNR statistics and automatic promotion), bilateral conservative outcome determination and Freestyle/Renju **UHO biased opening library** | Significantly shorten the variance of statistical tests and unify evaluation specifications |
| **PR #134 / #138 / #148–#150 / #155** | `[feature]` | Web UI three-rule calibration WDL model, winning rate band coloring, 63-parameter advanced search laboratory (Lab) and parallel weight preloading (PR #141/142) | Complete browser-side professional analysis experience |
| **PR #143** (`2090d1f`) | `[perf]` | NNUE Fused Tiled AVX2/AVX512 core (exact `M=2/M=4`) + `prebias sparse down` | Pure NFC significantly faster across the board |
| **PR #144** (`02efbd2`) | `[feature]` | Rapfi-style Shallow NNUE Policy Crop (`PolicyPruneMaxDepth/Bias/Slope`) | Holdout Set LTC **`+8.8 Elo`** Strong Green |
| **PR #145** (`2e57daf`) | `[feature]` | Rapfi-style ineffective long-range defense under threat LMR (`PolicyLmrUselessDefend`) | Set aside LTC **`+14.5 Elo`** Big Green |
| **PR #146** (`d4aa856`) | `[feature]` | Rapfi-style non-SE scene near own front-step rush four `ttMove` half-layer extension | Reserve set LTC **`+3.3 Elo`** Passed |
| **PR #147** (`d8afd2c`) | `[refactor]` | Orthogonal SPSA grouping (`tuneGroup`), scope guard (`tuneScope`) and three-rule fully explicit default table | Prevent cross-rule parameter drift and invalid parameter adjustment |
| **PR #152** (`e9287c5`) | `[tune]` | Renju Core 12 Parameter Fishtest SPSA (10,000 pairs `20+0.2`) | STC **`+6.85 ± 5.01`** / LTC **`+4.92 ± 3.89 Elo`** Double Green |
| **PR #153 / #158** (`88272fc`, `cae39bf`) | `[refactor]` | Expose 24 Tier-1 parameters (continuous accumulation before LMR internal coefficient rounding, Singular, Ordering, TM dynamic curve) and remove 5 old fixed NNUE switches (63 parameters in total, pure NFC) | Open the fine-grained orthogonal SPSA entrance |
| **PR #156** (`f96c45c`) | `[tune]` | Freestyle default clock time management 4 parameters Fishtest SPSA (5,000 pairs of `30+0.3`) | STC **`+8.90 Elo`** Strong green, LTC promotion verification passed |
| **PR #157** (`9f2f735`) | `[refactor]` | **`1/8-ply` continuous floating point `SearchDepth` + lossless 10-bit uniform TT depth / 6-bit generation** (retain `flagsMove` 0..12 bits) | Completely eliminate half-layer quantization dead zone, non-degenerate verification passed |
| **PR #162** (`ad981b0`) | `[feature]` | Elastic computing cluster scheduler (pause/resume, role authentication, contributor statistics) | Support multi-cloud Spot elastic throughput |
| **PR #163** (`b7e8cc5`) | `[feature]` | Three benefits based on `1/8-ply` continuous depth: ① Continuous PV TT-lag IIR; ② Continuous `mainHistory` `statScore` LMR; ③ Freestyle `PolicyLmrUselessDefend 2→4` | UHO LTC **`+7.31 Elo`**; Leave **Balanced Opening Library** for retesting (vs `f96c45c`) Also Double Green: Balanced STC **`+8.40 Elo`** (1,358p) / Balanced LTC **`+7.30 Elo`** (1,386p, `LLR +3.07`) |
| **PR #164** (`f447fb1`) | `[feature]` | Native Piskvork / Gomocup protocol frontend (including delayed TT allocation, asynchronous shutdown and dual-weighted Renju support) | Directly compatible with Gomocup / Piskvork game referees |
| **PR #165** (`2874b6c`) | `[docs]` | Updated home page 14,400 full round robin Elo evolution double column chart (vs `Rapfi master 1387d11`) | Freestyle **`+115.3`** / Renju **`+131.7 Elo`** |

### Same weight external benchmark reference: Momoku (`PR #163 b7e8cc5`) vs official `Rapfi master` (`1387d11`)
The same official Mix9SVQ weight, `Threads=1`, `Hash=64 MiB`, `20+0.2` real clock, UHO balanced opening library, `AVX512VNNI + LTO` (a total of **14,400 games, 0 failures / 0 timeouts**):
- **Freestyle (no banned hands)**: Compared with `PR #36`, the cumulative total is **`+244.6 Elo`**, leading `Rapfi master` **`+115.3 ± 14.7 Elo`** (direct confrontation **`+110.7 ± 19.1 Elo`**, winning rate `65.42%`);
- **Renju (with banned hands)**: Compared with `PR #118`, the cumulative total is **`+35.4 Elo`**, leading `Rapfi master` **`+131.7 ± 11.6 Elo`** (direct confrontation **`+122.0 ± 13.3 Elo`**, winning rate `66.88%`).

---

## 4. Falsified/abandoned direction file (to prevent repeated trapping)

> All the plans in the table below have been rejected by actual measurement statistics. **It is forbidden to resubmit or retest without changing the premise assumptions**. Note: If the underlying assumptions have undergone structural changes (for example, after the `1/8-ply` continuous depth was introduced in PR #157, the PV TT-lag IIR and `mainHistory` LMR that failed at the old integer depth were both tested positive in PR #163), the premise of the change must be explicitly stated before conducting a single control experiment.

### 4.1 Search, pruning, window, parameter adjustment methodology and opening library
| Direction | Experiment code | Measured results | Rejection / Boundary root cause |
|---|---|---|---|
| **Static Eval Correction History** | v2 / v3 / H40 | v2 `-5.13`, v3 `-20.02`, H40 (`<4KiB`) `+1.03 ± 14.81` (`H0`, 338p) | Mix9SVQ static points themselves are highly calibrated; historical residuals interfere with RFP boundaries and increase cache pressure |
| **Null Move Pruning (NMP)** | `FIX_NMP` | d12–d18 trigger count `0` | Backgammon discard gives the opponent a huge initiative, and the shallow middle layer has been covered by the deep linear RFP |
| **ProbCut** | v2 | STC `-8.43` (`H0`) | Shallow zero-window detection has a high false-cut rate in backgammon tactically changing situations |
| **Fail-High Reduction (FHR)** | H5 / H21 | H5 `-9.46` (202p), H21 `-12.94` (188p) | In the absence of full VCF/live three complete guardrails, it is easy to miss kills unless the entire layer is reduced |
| **Rapfi unlimited / splicing high depth linear RFP** | H14 / `linear-rfp-d12-23` | H14 `-8.91` (156p), `d12-23` `-5.34 ± 9.85` (`H0`, 878p) | `depth=2` zero boundary miscut; fault splicing lacks continuous four guardrails (later PR #105 unified continuous linear formula + `contB4` Solved) |
| **Rapfi Extremely Tight Shallow Razoring (`6/11/2`)** | `tight-razor-6-11-2` | STC `-16.84 ± 14.67` (`H0`, 382p) | Momoku `qsearch` only scans `lastMove + EXPAND_L4`, lacks the full `vcfsearch`, and cannot accept `13..61 cp` narrow window |
| **Forward Futility Pruning** | v2#3 / H41 | v2 `-14.77` (200p), H41 `+0.64 ± 15.14` (271p) | Covered by Step 6 Razoring and PR #144 shallow policy clipping, hard skipping in the loop is easy to miss double three |
| **Rapfi Non-Linear LMP / Policy Hard Adaptive LMP** | H32 / `policy-adaptive-lmp` | H32 `-47.06` (78p), `policy-adaptive-lmp` `-19.56` (160p) | Too tight to cut out defenders/switchers, or wide distribution relaxation and hard clipping coupling imbalance |
| **Full VCF / Rapfi-style QVCF / Blind-touch mid-tier VCF** | Track1 / H34 / H46 / H46b / `internal-fast-vcf` | Track1 `+2.46` (566p), H34 `-72.57`, H46 `-52.85`, H46b `-55.86`, Mid-tier `d>=6` `-42.56` (`-30.2%` NPS) | Unbounded combination explosion, `qsearch` offensive and defensive failure, or high trigger rate in the endgame to drag down NPS |
| **Additive 2D LMR / 14-stop FType LMR / `cutoffCnt` LMR / `alphaRed`** | H15 / H33 / H48 / `cutoffcnt` / `alpha-imp-red` | H15 `-1.05`, H33 `-17.04`, H48 `-6.20`, `cutoffcnt` `-4.25` (941p), `alpha-imp-red` `+1.91` (`H0`, 3,998p) | Overlaps with existing `Policy-LMR` or benefits fall below threshold |
| **Weakened quiet history negative penalty (`malus=55%`) + old explicit history LMR** | `Split B` / `B1` | `Split B` `-5.68 ± 5.85` (`H0`, 2,506p / 5,012g) | Jingzi Gobang's counter move continues to be invalid, and the negative penalty should be maintained high; `mainHistory` was changed to PR #163 after entering LMR `1/8-ply` Continuous low amplitude formula successfully turned positive |
| **2-Slot Killer Moves** | H6→`expE3` | Post PR #64 Baseline: `expE3` `-1.87` (278p) | Fully absorbed by enhanced `cont1/cont2` + NNUE Policy |
| **Compact SE / Relaxed Aspiration Window in clock mode** | H18 / `FIX_C2` / H27 / `FIX_B2` / **`feat/aspiration-window` (2026-12)** | 8,000 pairs UHO SPSA → STC **`-0.69`** (`1,504p H0`); pure asymmetric `165/125` → STC **`-1.37`** (`1,382p H0`); `movetime 400ms` early full-window escape `FailLowFull=2` → **`-7.66 ~ -8.06`** (`1,096p H0`) | `master` narrow window (`Base=9, Div=40483, ×1.333`) has been fitted to Mix9SVQ variance under real clock; only fixed hard truncation `movetime` is mildly asymmetric + late pocket bottom (`FL=155%/FH=125%/Full=4`) is weakly positive `+2.66 Elo` (`1,500p`) |
| **High-dimensional retuning of saturated old parameters (>15-dimensional hodgepodge SPSA)** | `fs-base21p` (2026-12) | 21-dimensional 16,000 pairs of SPSA → STC **`-2.22 ± 4.67`** (`H0`) | Mixing in old dimensions that have been saturated for many rounds will blow up the SPSA variance and drown the signal; the untuned **4–10-dimensional orthogonal virgin land** must be locked |
| **Cross-engine YXDB and internal node writing YXDB** | `kg24.db` / `New_Botzone600K` (2026-12) | `No_DB vs kg24.db`: **`+19.02 Elo`** (`LOS 92.1%`); 600,000 internal node library vs `No_DB`: **`0.00 ± 15.61`** (NPS **`-17%`**) | The cross-engine valuation is inverted and sent directly to the game; `DatabaseWritePly > 0` + `MultiPV > 1` writes LMR/IIR distortion points and `std::map` slows down the start; **Pure `MultiPV=1` root node `BOUND_EXACT` must be used to build the native database** (28.8K library pair `No_DB` **`+35.41 Elo, LOS 99.99%`**) |
| **4-Ply continuous history / killer move is advanced to Policy / TT aggressive aging** | H49 / H23 / H29 | H49 `-21.74` (`-3.1%` NPS), H23 d16 node `+42%`, H29 `-10.22` | Crowding L2 / NNUE Policy first move sorting is much stronger than killer move / Gobang high replacement graph reuse avoids aggressive aging |
| **Complete `Box(±3)` / Remove horse points / Accurate `TH4` line defense / Shallow layer policy** | H1a / `C_L3_B2` / H4 / H22 | `Box(±3) -19.63`, `C_L3_B2 -7.46`, H4 `-13.12`, H22 `-30.62` | Branch expansion / Loss of sparse starting points / Computation is heavier than provincial nodes / Shallow LMP is extremely dependent on Policy |
| **Ultra-short time control overfitting SPSA / Radical TM** | H38 / H26 / `TM_V2a` | H38 STC `+26.4` → **LTC `-12.32 H0`**; H26 `-5.37`; `TM_V2a -3.05` | A shallow search for too short single-step time control overfitting, and the set LTC was successfully intercepted |

### 4.2 Non-functional performance optimization (`[perf]` NFC)
| Direction | Actual measurement results | Root cause of rejection |
|---|---|---|
| Child node TT prefetch (prefetch subtable before `make_move`) | `-1.46%` NPS | Early 32B 3-entry TT covering main search and `qsearch` (9 groups of alternating 1s pairwise speed test), extra instructions compete with cache bandwidth higher than hit revenue |
| `search`/`qsearch`/`MovePicker` template specialization | `-0.66%` / `-0.77%` NPS | `NodeType` template (relative to `portable-lto`) and `MovePicker` `P_main`/`P_VCF` split (relative to `SearchManager final`) both increase instruction cache pressure due to code expansion |
| Disable portable Release LTO (MSVC 19.44 comparison) | `-6.13%` NPS | Turn off LTO. Throughput is significantly regressed, so release builds and benchmarks enable LTO by default |
| `_candRow[15]` incremental row position chessboard (H13) | `-2.69%` NPS | Inner layer 32 neighbor branch overhead is greater than enumeration savings (later replaced by `candCol[16]`) |
| `make_move_impl` bypasses `COMB_TABLE` / splits unilateral branch (H30 / P2) | `-0.17%` / `-0.70%` NPS | Unconditional table lookup under EPYC L2 is faster than high error prediction branch |
| `Accumulator::move` skips the unchanged codebook (H16/H39a) | `-0.04%` / `-1.39%` NPS | Almost every block of the codebook on the ray changes, and the branch misprediction has negative returns |
| `starBlock4` Fusion `linearBatchCrelu` (H42) | `-1.77%` NPS | Rising register pressure triggers overflow |

> Note: Zero behavioral changes that have been retained in the early local micro-benchmark include turning on portable Release LTO by default and `SearchManager final` (median of 9 pairs `+1.48%`, the noise interval is mainly reserved for closed type layers and deblurring).

---

## 5. The next evolution direction based on `master @ f447fb1`

1. **Modern Stockfish 17 search tree mechanism make-up lesson (making full use of `1/8-ply` continuous depth)**:
- **`opponentWorsening`** (`ss->staticEval + (ss - 1)->staticEval > 0`): Zero extra evaluation overhead for accessing RFP boundaries and continuous LMR;
- **All-Node Fail-Low adds historical points to the parent move** (reward `st.move` when `bestValue <= alpha` leads to full-line refutation);
- **`ttThreat` continuous LMR** (corresponding to Stockfish `ttCapture`) + **Connected to the living and dead code `rootDelta` to drive PV LMR scaling** + **Parent node reduction regret (`priorReduction`)**;
- **`cont1History`/`cont2History` access consecutive `1/8-ply` LMR `statScore`** with root **`lowPlyHistory`**;
- **Continuous `nodesEffort` time distribution curve** (replaces the current single segment `0.88 -> 0.85` ladder) + soft stop protection during fail-low.
2. **High ROI Virgin Land Small Dimension Orthogonal SPSA** (It is strictly prohibited to mix in saturated old 21 parameters):
- `Time` dynamic curve 6 parameters (`TimePhase*/Fall/Stable/Instab`), `PolicyLmr` internal 9 parameters, `singular` 5 parameters, `ordering` new 6 parameters.
3. **Multi-threaded Lazy SMP thread diversity and multi-core expansion ladder**:
- Repair `threads.size() < 3` 2T zero-hop layer differentiation, introduce window/LMR light perturbation differentiated by `threadIdx`, and evaluate `1T/2T/4T/8T` expansion efficiency through the cluster system.
4. **Self-developed NNUE network and weight evolution**:
- Relying on Momoku's nearly `1.5×–1.95×` inference throughput and automated self-playing cluster compared to Rapfi, it continues to iterate the next-generation NNUE network structure and weights for independent training.
