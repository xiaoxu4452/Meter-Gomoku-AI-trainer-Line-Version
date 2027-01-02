#Momoku Engine Tuning, Matchmaking and PR Verification Guide

This guide is for human contributors and Coding Agents, sorting out the **six major optimization directions**, **code entry points**, **standard game/audit and PR verification specifications** and **pit avoidance index** of Momoku (15×15 Freestyle/Standard/Renju Gomoku C++20 + Rapfi Mix9SVQ NNUE engine).

> **Core principles (aligned Stockfish / Fishtest)**: Only verify **one attributable hypothesis** at a time, fix the clean `master` baseline first and then change the code. All conclusions are based on **Real chess clock Pentanomial SPRT (STC `20+0.2` `[0,+4]` → Leave LTC `60+0.6` `[0,+4]`, deep scaling optional VLTC `180+1.8`)** and **`verify-games` independent audit** Never make a decision based on intuition or a single shallow search.
> **Must read before starting work**: [Architecture, design trade-offs and optimization history] (ARCHITECTURE.md) (including source code location of all components, PR #4 → #165 evolution and **complete list of falsified solutions** to avoid repeated pitfalls).

---

## 1. Six optimization directions and code map

### 1. Search and reasoning performance (NPS optimization · `[perf]`)

**Goal**: Increase the number of search nodes per second (NPS) without changing the search tree results (the number of `bench` nodes is consistent with the signature bit by bit, that is, **NFC / No Functional Change**), so that the search can be deeper in the same time.

- **Core Hot Path File**:
- [src/nnue/nnue_accumulator.cpp](../src/nnue/nnue_accumulator.cpp): Mix9SVQ incremental accumulator `Accumulator::move` (four-ray interleaved updates, 25-bit packet commit mask, persistent `deltaConv`).
- [src/nnue/network.cpp](../src/nnue/network.cpp) / [src/nnue/backends/](../src/nnue/backends/): `starBlock4` / `evalValueHead` / `evalPolicyHead` per ISA independent zero SIMDe native SIMD operator kernel (with PR #106 ARM64 NEON and PR #143 Fused Tiled AVX2/AVX512 `M=2/M=4`).
- [src/position.cpp](../src/position.cpp) / [src/rules/renju.cpp](../src/rules/renju.cpp): `make_move_impl<false>` four-direction single-line chess pattern update, `PackedUnit` log regret chess, `candCol[16]` and Renju forbidden hand hot path.
- [src/move.cpp](../src/move.cpp): SoA `MovePicker::nextMove()`, `extraScore()` and vectorized `popBestMove()`.
- [src/tt.cpp](../src/tt.cpp): 64B 5-slot lock-free atomic replacement table with 10-bit `1/8-ply` depth encoding (verified subtable prefetching is invalid, see [ARCHITECTURE.md Section 4](ARCHITECTURE.md) for details).
- **Validation Standards**:
  ```bash
# Bind cores to alternately measure speed in pairs (requires non_functional_identical == true and median NPS gain >= +1.5%)
  python3 scripts/momoku_tune.py bench-ab \
    --base /tmp/momoku-base/build/cmake/linux-nnue-avx2/bin/release/momok_0.0.9_nnue_release \
    --cand build/cmake/linux-nnue-avx2/bin/release/momok_0.0.9_nnue_release \
    --nnue "$MOMOKU_NNUE_WEIGHT" \
    --rounds 9 --depth 18 --cpu 0 --output /tmp/bench_ab.json
  ```

---

### 2. Pruning, reduction and extension strategies (`[tune]` / `[feature]`)

**Code location**: [src/search.cpp](../src/search.cpp) (`1/8-ply` continuous floating point `SearchDepth`, Step 4–16 pure function contract) and [src/search_params.h](../src/search_params.h) (63 adjustable parameters, according to `Freestyle`/`Standard`/`Renju` Default tables are maintained independently).

The core mechanism that the current engine has implemented and parameterized (all can be exported through `tuneparams` and adjusted through `setoption`):

| Mechanism | Code location | Existing tunable parameters | Current status and tuning points |
|---|---|---|---|
| **TT Truncation** | `search.cpp` Step 4 | — | Non-PV exact depth truncation + synchronized update of threat/quiet history (PR #127) |
| **Razoring** | `search.cpp` Step 6 | `RazorMaxDepth`, `RazorBase`, `RazorQuad` | Protect `!opT && !opHasT4H3` and `qsearch` fail-high fallback |
| **Deep Linear RFP** | `search.cpp` Step 7 | `FutilityMaxDepth`, `FutilityBase`, `FutilitySlope`, `FutilityTtSlope` | PR #105: `FutilityMaxDepth=24`, protect `!opT && !opHasT4H3 && !ss->ttPv && !contB4`, fail-soft return `(eval + beta) / 2` |
| **IIR & PV TT-lag IIR** | `search.cpp` Step 9 | `IIRCutDepth`, `IIRReduction` | No `ttMove` reduction + PR #163 Continuous `1/8-ply` PV TT deep lag reduction |
| **LMP / Shallow Policy Pruning** | `search.cpp` Step 12 | `LMPDepthCoeff`, `LMPBase`, `TrivialPruneDepth`, `Dispersed*`, `PolicyPruneMaxDepth`, `PolicyPruneBias`, `PolicyPruneSlope` | LMP guard before loop + PR #144 Shallow NNUE Policy Descending Threshold Advance `break` |
| **Singular & Near-B4 extension** | `search.cpp` Step 14 | `SingularMinDepth`, `SingularTtDepthMargin`, `SingularBetaSlope`, `SingularDepthPct`, `SingularDoubleExtMargin` | Parametric single extension/double extension/Multi-Cut/negative extension + PR #146 Non-SE adjacent punch four `ttMove` half-layer extension |
| **Continuous `1/8-ply` Policy-LMR** | `search.cpp` Step 15–16 | | PR #153 Continuous accumulation before rounding + PR #145/163 Invalid defense LMR + PR #163 Continuous `mainHistory` `statScore` reduction + rise and fall adaptive re-search |
| **Aspiration window** | `search.cpp` root node loop | `AspirationMinDepth`, `AspirationDeltaBase`, `AspirationDeltaDiv` | The narrow symmetric window has been optimized under the real clock (see [ARCHITECTURE.md Section 4](ARCHITECTURE.md)) |

> **Pit-avoidance reminder**: NMP, ProbCut, FHR, Forward Futility, Static Eval Correction History, high-dimensional re-adjustment and saturated old 21 parameters, and real clock widening Aspiration have all been tested and rejected. For details, see [ARCHITECTURE.md Section 4](ARCHITECTURE.md).

**Orthogonal small dimension SPSA tuning (the use of hold-out sets is strictly prohibited)**:
```bash
# Lock the untuned 4–10-dimensional virgin land by orthogonal tuneGroup (such as time / singular / policy_lmr / ordering)
python3 scripts/momoku_tune.py spsa \
  --engine /tmp/momoku-base/build/cmake/linux-nnue-avx2/bin/release/momok_0.0.9_nnue_release \
  --group singular \
  --iterations 60 --pairs-per-iter 16 \
  --output /tmp/spsa_singular
```
> It is strictly prohibited to use `bench/openings/ltc_*.json` during SPSA or repeated trial and error phases! All parameter adjustment can only be performed on the `stc_*` opening library. It is recommended to use Fishtest `c_end/r_end` scheduling and 4-10-dimensional orthogonal virgin land grouping first; after the winning parameters are written back to the `src/search_params.h` corresponding rule table, then enter the complete STC → set aside LTC (or set aside LTC directly) for final verification.

---

### 3. Point selection generation and move ordering (Move Ordering)

**Code location**: [src/move.cpp](../src/move.cpp), [src/position.cpp](../src/position.cpp) (`candCol[16]`), [src/history.h](../src/history.h).

- **Existing candidate and ranking system**:
1. **Forced hand ladder**: `T5[us]` → `T5[op]` → `TH4[us]` → `TH4[op]` → `T4H3[op]` (`b4Pos` counter-defense + Renju recursive unblocking defense point) → dual range candidate (internal `SQUARE2_LINE3`, root/deep PV/defeat `SQUARE3_LINE4`, PR #99);
2. **TT move (`ttMove`)**: highest priority detection (PR #125 has fixed the first iteration of unsorted seeds);
3. **Full-depth NNUE Policy Head**: `NNUEPolicyWeight` (main search `depth >= 0.5` full-depth enabled, driving Policy-LMR and shallow Policy clipping at the same time);
4. **Multiple layers of history with backhand inspiration**: `MainHistory` (threat/quiet double barrel, TT truncation synchronized updates) + `Cont1HistoryPct`/`Cont2HistoryPct` weighted 1/2-ply continuous history + `CounterMoveHistory` + `HistoryHighFailMargin`/`HistoryMalusPct`.
- **Verified Boundary**: 4-ply `cont4History` squeezes L2 (`-21.7 Elo`); the killer advances to the pre-Policy node `+42%`; `2-Slot Killer` has been absorbed (`-1.87 Elo`).

---

### 4. NNUE interaction and weight evolution

- **Existing control parameters**: `NNUEValueScale`, `NNUEPolicyWeight`; Renju uses `NNUEBlackFile` / `NNUEWhiteFile` dual weight slots.
- For details, see [NNUE Usage and Performance Optimization Guide](NNUE.md). The follow-up focus will be on the next generation self-developed NNUE network and weight iteration based on the self-playing pipeline.

---

### 5. Opening library, time management and multi-thread expansion

- **Freeze test opening library** (`bench/openings/`):
- Balance library: `stc_tune_256.json` (2,048 games)/`ltc_validate_256.json` (1,024 games left), Standard and Renju have corresponding balance libraries;
- **UHO biased opening library** (PR #137): `stc_uho_freestyle.json` / `ltc_uho_freestyle.json` and Renju correspond to the UHO library, which is used to reduce the draw rate and improve the SPRT detection efficiency of high-maturity engines (key milestones are still cross-checked and balanced to set aside).
- **YXDB actual combat opening library (such as Swap1)**:
- It is strictly forbidden to use cross-engine conversion libraries or enable `DatabaseWritePly > 0` + `MultiPV > 1` to write internal nodes (both will poison the evaluation or lower NPS); building the native Mix9SVQ actual library must use **100% pure `MultiPV=1` root node `BOUND_EXACT`** to write.
- **Dynamic time management** ([src/time_management.cpp](../src/time_management.cpp), [src/search.cpp](../src/search.cpp)):
- Contains a total of 10 clock parameters including step phase curve and `fallingEval / instability / timeReduction / effortScale` (PR #153/156), and supports early shutdown of `singleForcedMove` and `singularRoot`.
- **Multi-threaded Lazy SMP**: See [ARCHITECTURE.md section 2.8](ARCHITECTURE.md) and [docs/CLUSTER.md](CLUSTER.md) for details.

---

### 6. Static search (`qsearch`) boundary

**Code location**: [src/search.cpp](../src/search.cpp) (`Worker::qsearch`) and [src/move.cpp](../src/move.cpp) (`MovePicker::genVCFMove`).

- Maintain partial `EXPAND_L4` quad stabilizer + `opT5 == 1` fast path + `QSearchQuietLimit = 5`. Unbounded Full VCF (`-72.6 Elo`), Rapfi-style QVCF (`-52.9 / -55.9 Elo`), and High Trigger Rate Mid-tier VCF (`-42.6 Elo`) have all been falsified.

---

## 2. Standard tuning workflow (from idea to incorporating PR)

```text
Check ARCHITECTURE.md to avoid pitfalls → propose a single hypothesis → [optional small-dimensional orthogonal SPSA (STC library only)]
→ Write code defaults → verify --asan --strict-format
→ Stage 1 STC (20+0.2, [0,+4]) → Stage 2 reserved LTC (60+0.6, [0,+4], optional VLTC 180+1.8)
→ verify-games audit + report.html review → pr-check generate PR description
→ Open PR (CI fully green + maintainer private blind test review)
```

### Quick check of practical commands

```bash
export MOMOKU_NNUE_WEIGHT=/path/to/mix9svqfreestyle_bsmix.bin.lz4

# 0. Compile a clean master baseline in an isolated worktree (do not reuse old binaries)
git fetch origin && git worktree add /tmp/momoku-base origin/master
(cd /tmp/momoku-base && cmake --preset linux-nnue-avx2 && cmake --build --preset linux-nnue-avx2-build -j)

# 1. After writing the code, complete the correctness, format and Sanitizer verification
python3 scripts/momoku_tune.py verify --preset linux-nnue-avx2 --asan --strict-format --output /tmp/exp/verify.json

# 2. Stage 1: Official STC chess clock SPRT (20+0.2, [0,+4], automatically zoom according to REFERENCE_NPS=450k, run to the boundary)
python3 scripts/momoku_tune.py match --preset stc \
  --base /tmp/momoku-base/build/cmake/linux-nnue-avx2/bin/release/momok_0.0.9_nnue_release \
  --cand build/cmake/linux-nnue-avx2/bin/release/momok_0.0.9_nnue_release \
  --workers 32 --output /tmp/exp/stc

# 3. Stage 2: Set aside LTC clock SPRT (60+0.6, [0,+4], strictly set aside, run to the boundary)
python3 scripts/momoku_tune.py match --preset ltc \
  --base /tmp/momoku-base/build/cmake/linux-nnue-avx2/bin/release/momok_0.0.9_nnue_release \
  --cand build/cmake/linux-nnue-avx2/bin/release/momok_0.0.9_nnue_release \
  --workers 32 --output /tmp/exp/ltc

# 4. Independent audit and interactive report (real chess game-by-game rejudgment and statistical verification; fixed node/nodestime mode can be added with --replay 16 sampling replay; open report.html in the browser to view LLR/Elo curve and WW/LL replay)
python3 scripts/momoku_tune.py verify-games --dir /tmp/exp/ltc

# 5. Redline audit and generate standard PR description
python3 scripts/momoku_tune.py pr-check --base-ref origin/master \
  --verify-report /tmp/exp/verify.json \
  --stc-report /tmp/exp/stc/report.json \
  --ltc-report /tmp/exp/ltc/report.json \
  --output /tmp/exp/pr_body.md

# 6. Maintainer authority re-test (re-run bench-ab + LTC SPRT using a private blind test set in an isolated worktree, you can add --comment to reply to the PR)
python3 scripts/momoku_tune.py review-pr --pr <PR number> --workers 16 --comment
```

### Node time mode (`--nodestime`) and heterogeneous equipment SPSA

When running SPSA (including `--group time` dynamic time management parameters) or other node control experiments on a laptop, mobile phone (Termux) or mixed computing cluster, you can turn on the Stockfish style `--nodestime` (`auto` defaults to `450` nodes/ms = `450k` virtual NPS, classic mode `1280`):

```bash
# Local stand-alone (laptop/mobile phone Termux) deterministic virtual chess clock SPSA (supports --group time)
python3 scripts/momoku_tune.py spsa \
  --engine build/cmake/linux-nnue-avx2/bin/release/momok_0.0.9_nnue_release \
  --group time --mode clock --tc 20+0.2 --nodestime auto \
  --iterations 60 --pairs-per-iter 4 --workers 2 --output /tmp/spsa_nodestime

# The cluster submits nodestime asynchronous SPSA and automatically connects to the real wall clock STC -> LTC access control after convergence
python3 scripts/momoku_cluster.py submit-spsa \
  --server http://<coordinator>:8765 --engine-ref origin/master \
  --group time --tc 30+0.3 --nodestime auto --total-pairs 5000 \
  --auto-stc --auto-ltc
```

> **Note**: `--nodestime` will mask the real CPU time difference of each node, so it is very suitable for SPSA adjustment and other node ablation, but **cannot replace the final PR gate** (`pr-check` will automatically reject the `nodestime` report, requiring the final STC/LTC gate to use the real wall clock `--mode clock`).

---

## 3. Game products, ruling rules, frozen opening library and submission standards

### 1. Auditable game products and interactive reports

Each `match --output <dir>` will generate auditable evidence: `games.jsonl` (complete moves per plate + depth/score/node/time-consuming/PV per hand), `report.json`, `audit.json`, and **Single file interactive `report.html`** (open directly in the browser, no need to connect to the Internet): including LLR trajectory and Elo ± 95% CI convergence curve, Pentanomial Comparison of results with the respective teams, search telemetry comparisons between both sides, **tactical and statistical anomaly alerts** (short-step missed kills `blunder_to_mate`, deep vision jump `deep_blunder_to_mate`, false alarms to win `phantom_win`, evaluation cliffs `eval_cliff` and low-clock warnings scaled by effective time control `low_clock`), audit lists, reproducible hashes, and 15×15 drawings based on [momolab](https://github.com/mglyn/momolab) Chess board move-by-hand replay (PV prediction, scoring curve click to jump, filter by WW/LL). During the official competition, the game-by-game log and matchmaking progress are written, and a full replay is generated after the end; when you need to watch it while playing, you can add `--live-report` to `match` (the independent process is refreshed at most every 5 seconds and shares the CPU quota with the engine).

### 2. Timing, sampling and summing rules

- **Timing and Scheduling**: The real chess clock clocks from the referee sending `go` to the read pipeline thread observing `bestmove`, and each step also records the queue dispatch delay `dispatch_ms`. There are two games with different colors at the same start, and the sequence of successive hands alternates according to the pairing number; v3 continuously adds samples according to the pre-arranged number, and the scoring stops when the minimum number of samples is met and the boundary is touched for the first time. Additional pairings completed in transit are saved in `unscored.jsonl`. Failures therein will also invalidate the entire match; timeout or audit failure will return a non-zero exit code (please keep the original directory and check `audit.json` during investigation, and use the new directory for retesting).
- **Win, Loss and Tie Determination**: First check whether the hand is a five-win winner; while the game is still in progress, starting from the 100th move, as long as the last 8 consecutive actual moves have accurate scores and `|score| <= 20 cp`, the draw will be determined based on the score (missing points, `upperbound`, `lowerbound` or exceeding the threshold will clear the count). The 140th move is the soft decision and the upper limit of the non-deciding situation; if it enters a confirmed kill or confirmed big advantage (default `--draw-grace-cp 300`), the draw will be automatically postponed (the confirmed kill continues until the end of the game, and the maximum grace limit for non-killing big advantages is `--draw-grace-max-ply 180`). `verify-games` is independently verified game by game according to the starting rules.

### 3. Freeze the source and isolation specifications of the deployment library

The built-in balanced opening libraries in the warehouse are built by [scripts/openings/build_books.py](../scripts/openings/build_books.py) from five types of public sources (Gomocup 2016–2025 official opening, 26 standard opening + fifth hand RBI, Swap1 first hand exchange balance point, Rapfi deep search equilibrium set `rapfi-balanced-29-v1` and Rapfi `opengen` Equilibrium completion), all after D4 symmetric deduplication and **Rapfi Mix9SVQ 1 million + 4 million nodes double-level review** (score within `±60`, drift `≤45`), and then mutually exclusive segmentation with the same ratio:
- `bench/openings/stc_tune_256.json` (**2,048 starts**, the file name uses the old name to maintain compatibility, only used for STC preliminary screening and SPSA parameter adjustment);
- `bench/openings/ltc_validate_256.json` (**1,024 reserved openings**, the file name uses the old name to maintain compatibility, is only used for final LTC / `simplify` acceptance, and is strictly prohibited for parameter adjustment);
- A private blind test opening library with same origin and mutual exclusion is provided outside the warehouse (default reads `MOMOKU_PRIVATE_OPENINGS` or `../data/momoku-private/blind_review_256.json`, generated by `build_books.py` or `make-private-book`), and is coordinated with `.github/CODEOWNERS` and `review-pr` to check for final integration.

### 4. Submit prefix and PR specifications

- `[perf]`: Non-functional performance optimization (the number of nodes in `bench` must be consistent with the signature bit by bit, and the median NPS gain of `bench-ab` is `>= +1.5%`);
- `[tune]`: Parameter or weight tuning (must pass STC → set aside LTC Pentanomial SPRT);
- `[feature]`: New search mechanism, pruning strategy or protocol capabilities (must pass STC → set aside LTC Pentanomial SPRT);
- `[refactor]`: Code simplification or refactoring (by setting aside LTC `simplify` non-degraded SPRT or zero functional change verification);
- `[bugfix]`: Correctness or stability fix (must be accompanied by regression testing).
- Ordinary contribution PR **Modification of `VERSION`** is strictly prohibited (the version number is incremented by the maintainer when releasing the version).

For complete historical cases and generation-by-generation Elo ledger (PR #4 → #165), please see [ARCHITECTURE.md Section 3](ARCHITECTURE.md).
