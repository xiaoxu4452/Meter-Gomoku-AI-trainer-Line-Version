# Engine protocol and tunable parameters

Momoku natively supports **UCI-like** and **Piskvork / Gomocup** dual protocols (automatically recognized by the first line of commands by default, or explicitly specified through the command line `--uci` / `--piskvork`).

---

## 1. UCI-like protocol

Commonly used commands:

```text
uci
tuneparams
isready
setoption name Rule value freestyle
setoption name Threads value 1
setoption name Hash value 64
setoption name nodestime value 0
setoption name NNUEFile value /path/to/mix9svqfreestyle_bsmix.bin.lz4
setoption name NNUEBlackFile value /path/to/mix9svqrenju_bs15_black.bin.lz4
setoption name NNUEWhiteFile value /path/to/mix9svqrenju_bs15_white.bin.lz4
setoption name NNUEHugePages value auto
setoption name DatabaseFile value /path/to/opening.db
setoption name DatabaseReadonly value true
setoption name EvalFile value /path/to/momoku-eval.txt
setoption name PolicyFile value /path/to/momoku-policy.txt
ucinewgame
position startpos moves 7,7 7,8
go movetime 1000
go btime 60000 wtime 60000 binc 600 winc 600
go nodes 100000
go depth 12
eval
policy
bench 12
stop
quit
```

### Core options and command descriptions

- **Rule switch (`Rule`)**: Supports `freestyle` (no forbidden moves, default), `standard` (accurate five consecutive moves, long consecutive winning streak), `renju` (continuous beads, black three three/four four/long consecutive forbidden moves). Switching rules automatically load the default search parameters independently calibrated by the rule; Renju mode uses `NNUEBlackFile` / `NNUEWhiteFile` dual weight slots.
- **`eval` / `policy` / `MultiPV`**：
- `eval` outputs the static evaluation score and the win/draw/loss ratio in thousandths (player’s perspective): `info eval cp <cp> wdl <w> <d> <l> nnue <0|1>`;
- `policy` outputs the prior probability distribution of candidate moves (descending thousandth order): `info policy nnue <0|1> <x,y>:<permille> ...`;
- When `MultiPV` is enabled, each `info depth ...` line carries the `multipv <1..N>` field.
- **63 adjustable search parameters (`tuneparams`)**: Output all **63** adjustable parameters (including `default`/`min`/`max`/`step`/`category`/`tuneGroup`/`tuneScope`), covered by orthogonal grouping:
- **NNUE Zoom** (`scale`): `NNUEValueScale`;
- **Forward pruning and re-search** (`forward_pruning`): `Razor*`, `Futility*`, `LMPDepthCoeff`, `LmrDeeperBase`, `LmrDeeperSlope`;
- **Strange Extensions** (`singular`): `SingularMinDepth`, `SingularTtDepthMargin`, `SingularBetaSlope`, `SingularDepthPct`, `SingularDoubleExtMargin`;
- **Discrete threshold** (`discrete`): `IIRCutDepth`, `IIRReduction`, `LMPBase`, `TrivialPruneDepth`, `Dispersed*`, `QSearchQuietLimit`;
- **Policy-LMR and shallow Policy Cropping** (`policy_lmr`): `PolicyLmrBias`, `PolicyLmrScale`, `PolicyLmrMax`, `PolicyLmr2dSlope`, `PolicyLmrMaxSlope`, `PolicyLmrTtPv`, `PolicyLmrCutNode`, `PolicyLmrNotImproving`, `PolicyLmrGivesThreat`, `PolicyLmrUselessDefend`, `PolicyPruneMaxDepth`, `PolicyPruneBias`, `PolicyPruneSlope`;
- **Aspiration window** (`aspiration`): `AspirationMinDepth`, `AspirationDeltaBase`, `AspirationDeltaDiv`;
- **Point selection and sorting weight** (`ordering` / `classical`): `HistoryThreatDiv`, `HistoryQuietDiv`, `Cont1HistoryPct`, `Cont2HistoryPct`, `CounterMoveBonus`, `HistoryBonusQuad`, `HistoryBonusLin`, `HistoryBonusBias`, `HistoryHighFailMargin`, `HistoryMalusPct`, `NNUEPolicyWeight`, and classic mode `PolicySelfWeight`, `PolicyOppWeight` and external `EvalFile`/`PolicyFile`;
- **Chess clock time management** (`time` + `fixed`): `MoveOverhead`, `TimeMovesToGo`, `TimeOptimumPct`, `TimeMaximumPct`, `TimeIterStopPct`, `TimePhaseAmpPct`, `TimePhaseCenter`, `TimePhaseWidth`, `TimeFallSlope`, `TimeStableSlope`, `TimeInstabPct` (effective with `go btime/wtime/binc/winc`).
- **YXDB Compressed Deployment Library**: Mount LZ4 compressed YXDB through `DatabaseFile` (with `DatabaseReadonly`, `DatabaseCompress`, `DatabaseQueryPly`, `DatabaseBookMinDepth`, `DatabaseWritePly`, `DatabaseWriteMinDepth`, `DatabaseBackups`). When not mounted, the main search takes the zero-cost `search<false>` path.
- **Swap1 first-hand exchange**: first-hand `setoption name Swap1 value true`, empty `go depth 1` returns the rule-aware balanced first hand (Freestyle/Standard is `7,1`, Renju is `7,2`); second-hand `go depth 12 swapable` allows the engine to evaluate and return `bestmove swap`.
- **`nodestime`** (`0..10000`, default `0`): Stockfish style node time mode (Nodes-as-Time). When set to `0`, real wall clock milliseconds are used; when set to a positive integer `N` (for example, `450` corresponds to `450k` virtual NPS), the engine calculates the virtual elapsed milliseconds as `nodes_searched / N` under `go btime/wtime/binc/winc` and `go movetime`, making dynamic time management consistent with SPSA Fully deterministic, no underclocking jitter and no timeouts (`info` line still reports true `time` / `nps` and accurate `nodes`) on laptops, mobile phones (Termux) and heterogeneous clusters.
- **`NNUEHugePages`** (`auto` / `on` / `off`, default `auto`): Controls Linux transparent hugepages (THP `madvise`). `auto` uses large pages for shared right restart, and only enables large pages for each thread `Evaluator` in single thread (`Threads=1`); `on` forces all to be enabled; `off` does not actively request THP.
- Switching weights, rules or parameters will automatically clear the replacement table and search history.

---

## 2. Piskvork/Gomocup protocol (PR #164)

Native protocol front-end for Gomocup / Piskvork game referees, supporting `START 15`, `BEGIN`, `TURN x,y`, `BOARD ... DONE`, `INFO <key> <val>` (`timeout_turn` / `timeout_match` / `time_left` / `max_memory` / `rule` etc.), `RESTART`, `TAKEBACK`, `ABOUT`, `END`.

Startup example:

```bash
# Automatically recognize or explicitly force Piskvork mode
./momok_0.0.9_nnue_release --piskvork --rule freestyle --nnue /path/to/mix9svqfreestyle_bsmix.bin.lz4 --hash 256 --threads 1

# Renju dual weight mode
./momok_0.0.9_nnue_release --piskvork --rule renju \
  --nnue-black /path/to/mix9svqrenju_bs15_black.bin.lz4 \
  --nnue-white /path/to/mix9svqrenju_bs15_white.bin.lz4 \
  --hash 256 --threads 1
```
