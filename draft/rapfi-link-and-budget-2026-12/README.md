# Link and budget, 2026-12: can a better pipe, a better build or a better schedule beat `rapfi-native`?

Date: 2026-12-04
Engine: `rapfi-native/RapfiEngine-avx512vnni.exe` (Rapfi 0.44.01, mix9svq). Machine: 8845H, 8C/16T.
Prior work this depends on: `draft/rapfi-engine-strength-2026-12` (§8 lists the closed doors),
`draft/rapfi-engine-sweep-2026-12` (compile axis, ProbCut, PGO, LMR).

The prior rounds closed the **engine** side: no compile flag, no search constant and no available
weight beats the shipping binary. Two questions were still open, and both of them are about the
*link* rather than the engine:

1. **Time budget by move number.** §8.5 of the strength report flagged it as "the only door still
   open, and it needs host changes": today every move gets the same budget, while the reported
   error peak is at moves 12–20.
2. **The host↔engine channel.** The app drives the engine over an anonymous pipe with a text
   protocol. Does a different transport (named pipe, shared memory, binary framing) buy strength?

---

## 1. Accuracy by move-number band (does the budget distribution matter?)

Ruler: `tools/engine-accuracy.js` with `--nodes` (deterministic, 1 thread, rule 2) on
`_engine_bench/corpus-50.json`, scored against the 4 M-node oracle `c50-oracle4m.json` with
`meanPp` = mean |winrate difference| over the root moves both probes printed.

| nodes | opening (8 stones) | middle (12–20) | late (24–32) | all |
|---|---|---|---|---|
| 250 k | 5.05 pp | 7.86 pp | 8.61 pp | 7.68 pp |
| 500 k | 4.26 pp | 6.83 pp | 6.96 pp | 6.47 pp |
| 1 M | 3.08 pp | 5.38 pp | 4.94 pp | 4.86 pp |

Per doubling of the budget (pp of winrate error removed):

| band | 250 k → 500 k | 500 k → 1 M | slope |
|---|---|---|---|
| opening | 0.79 | 1.18 | ~1.0 pp / doubling |
| middle | 1.03 | 1.45 | ~1.25 pp / doubling |
| late | 1.65 | 2.02 | ~1.8 pp / doubling |

**Reading.** The opening band is the *least* node-hungry of the three, but only by a factor of
~1.8 against the late game; it is not free. A schedule that halves the opening budget and gives
it to the middlegame (the exact proposal in §8.5) trades ~0.8 pp away at 8 stones and buys
~0.6–0.7 pp back at 12–20 stones and ~0.9 pp at 24+, weighted by move count — a net
**0.2–0.4 meanPp** improvement, i.e. worth roughly 2–5 % of effective speed.

That is a real but small effect, and it is not the "110 → 120" order of magnitude. Note also that
any opening book in front of the engine makes the opening half of the trade irrelevant.

## 2. The channel: what a stronger link could actually remove

Harness: `tools/ipc-probe.js` (new). It drives the engine exactly like the host does — anonymous
pipe, `START 15` + `INFO …`, then either `YXBOARD … DONE` + `YXNBEST 1` or an incremental
`TURN x,y` — and reports write latency, time to the first `INFO` line, total turn time, depth,
nodes, and the number of lines/bytes that crossed the pipe.

### 2.1 Cost per turn (2 s budget, 8 threads, SHOW_DETAIL 3, 3 turns each)

| path | write | first INFO | turn | depth | nodes | lines | bytes |
|---|---|---|---|---|---|---|---|
| full `YXBOARD` replay | 0.27 ms | 0.2 ms | 2143 ms | 22 | 1.75 M | 322 | 9.1 KB |
| incremental `TURN x,y` | 0.14 ms | 9.6 ms | 1983 ms | **24** | 1.15 M | 344 | 10.6 KB |

* Transport cost is **sub-millisecond on both ends**: 0.14–0.27 ms to write the command, 0.2–9.6 ms
  to the first line. Against a 2000 ms turn that is **< 0.5 %**, and it is already inside the
  engine's own startup jitter.
* Traffic is **9–11 KB per 2 s turn ≈ 4.5 KB/s**, three orders of magnitude below what an
  anonymous pipe moves. A named pipe, shared memory or a binary frame format has nothing to win
  here: the search is CPU-bound and the host is idle.
* The interesting number is the depth column, and it is **not** the transport: the `TURN` leg
  inherits the transposition table from the previous turn, and reaches **depth 24 with 1.15 M
  nodes where the cold replay needs 1.75 M nodes to reach depth 22**. Keeping the TT warm across
  turns is worth roughly **+2 plies / 1.5× time**, and the host already does it (it only clears
  the TT on a rule change, `clearHash`).

### 2.2 What a stalled consumer does

`--mode throttle` re-reads the pipe `lag` ms after every chunk, i.e. a host that stops draining
stdout while it paints or re-encrypts something.

| lag | turn | depth | nodes |
|---|---|---|---|
| 0 ms | 2149 ms | 22 | 1.56 M |
| 60 ms | 4302 ms | 21 | 1.56 M |

Same work, **double the wall time**: while a write blocks on a full pipe the engine cannot check
its own clock, so the budget is burned inside `write()`. That is a *latency* failure (the move
arrives 2 s late), not a strength failure — the node count is unchanged. At 5–20 ms per chunk the
effect is inside run-to-run noise (0.76–2.0 M nodes at identical settings).

The mitigation is not a faster pipe, it is never to stop reading: one dedicated reader thread that
drains stdout into a buffer, parse on the UI side. The host already works this way; this is the
invariant to keep.

## 3. Verdict

| Hypothesis | Result |
|---|---|
| A different build/compile configuration is stronger | closed in `draft/rapfi-engine-sweep-2026-12` (incl. clang-cl `-march=znver4`, PGO, TLB, LMR, ProbCut) |
| A different weight is stronger | closed: 1+1+2 routing is already correct, cross-rule transfer costs 0.9–10.7 pp, mix10 has no published weights |
| A different transport (named pipe / shm / binary) is stronger | **no mechanism**: ≤0.5 % of a turn, 4.5 KB/s |
| A stalled reader is slower | yes, 2× wall time, same nodes — latency only |
| Warm TT across turns is stronger | **yes, ~+2 plies at equal time**, already in the host |
| A smarter per-move time schedule is stronger | **yes, 0.2–0.4 meanPp (~2–5 % effective speed)**, needs a host change |

So: the engine cannot be made stronger by relinking it. The two levers that survive are both
"how the app spends time", not "how the app talks": keep the TT warm (done) and, if the schedule
change is wanted, give the opening fewer seconds and the middlegame more at the same total.

Nothing here justifies rebuilding `rapfi-native`, and nothing here changes the shipping default
(`draft/rapfi-engine-strength-2026-12` §9.4 still holds).

## 4. Reproduction

```
node tools/engine-accuracy.js --exe rapfi-native/RapfiEngine-avx512vnni.exe \
     --positions _engine_bench/corpus-50.json --nodes 250000 --threads 1 --rule 2 \
     --ms 300000 --out _engine_bench/c50-base250k.json
python tools/acc-analyze.py _engine_bench/c50-oracle4m.json _engine_bench/c50-base250k.json

node tools/ipc-probe.js --exe rapfi-native/RapfiEngine-avx512vnni.exe --mode replay \
     --ms 2000 --reps 3 --posfile _engine_bench/corpus-50.json --posindex 6
node tools/ipc-probe.js --exe rapfi-native/RapfiEngine-avx512vnni.exe --mode throttle \
     --ms 2000 --lag 60 --detail 3 --posfile _engine_bench/corpus-50.json --posindex 6
```
