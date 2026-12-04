# Rapfi engine sweep 2026-12: build variants, matches, and the opening book

Date: 2026-12-02
Machine: AMD Ryzen 7 8845H (8C/16T, Zen 4: AVX-512 + AVX512-VNNI, no VEX AVX-VNNI).
Reference: `C:\Users\harve\Desktop\document\Rapfi-YixinBoard` (Rapfi **0.43.01**, clang 19.1.5, SSE41+AVX2).
Shipping build: `rapfi-native/RapfiEngine-avx512vnni.exe` (Rapfi **0.44.01**, clang-cl 23.1.3, ThinLTO, AVX512-VNNI).
Source tree: `rapfi/` = upstream `dotb1ue/rapfi` master `1387d11` (0.44.1) plus 6 locally patched files
(`GB_YBWC_ROOT` root-split prototype + `SearchOptions::maxDepthSet`).

Question: can a different source/compile configuration beat the reference by a margin worth shipping,
and does the balanced five-move book (`book/九天指南v5-1.db`) move accuracy or strength?

---

## 1. Compile axis: no candidate beats the shipping binary

The clang-cl 23.1.3 toolchain used for the shipping build is no longer on this machine, so the sweep
used two toolchains that are installed: the zig-bundled clang 21.1.0 (MinGW/UCRT target, `tools/build-zig.sh`)
and MSVC 19.52 from VS18 BuildTools (`tools/build-msvc2.bat`, `/O2 /GL /arch:AVX512`).

Single thread, 4000 ms/turn, 2 reps, positions 0-2, interleaved, medians (`tools/engine-ab.js`):

| variant | toolchain / flags | NPS | vs shipping |
|---|---|---|---|
| **shipping** | clang-cl 23.1.3, ThinLTO, `-mavx512vnni` | **308 k** | — |
| znver4 | clang 21.1.0 (mingw), `-march=znver4` | 285 k | −7.5 % |
| znver4-256 | + `-mprefer-vector-width=256` | 280 k | −9.1 % |
| generic512 | clang 21.1.0, explicit AVX512+VNNI flags, no `-march` | 275 k | −10.7 % |
| msvc | MSVC 19.52, `/O2 /GL /arch:AVX512` | 268 k | −13.0 % |

Eight threads, 5000 ms/turn, 2 reps, same positions:

| variant | NPS | vs shipping |
|---|---|---|
| shipping | 2084 k | — |
| znver4 | 1947 k | −6.6 % |
| msvc | 1944 k | −6.7 % |

What the numbers say:

* **CPU tuning works, but only inside one toolchain.** znver4 is +3.6 % over the same clang's
  `generic512` (285 vs 275 k). `-mprefer-vector-width=256` is not a win on Zen 4 (−1.8 % vs 512-bit).
* **The toolchain gap is larger than the tuning gain.** clang-cl 23 + ThinLTO + MS STL is 6-8 % ahead of
  clang 21 + MinGW + libc++ on this code base; the MSVC build is slower still. No flag combination
  recovered that, and none of the candidates reached the shipping binary.
* All builds are **behaviourally identical** at fixed depth (16 ply, 1 thread, 3 positions): same best move,
  same eval (`-212`, `-179`, `-16`) and same node count (`0.05 / 0.08 / 0.10 M`) for shipping, znver4,
  generic512 and MSVC. The differences are pure codegen, not behaviour. The zig builds need ~300 ms more
  startup (weight load + static init), which only affects the first move, not per-move search.
* A `-flto=thin` zig build does not link (undefined `__SNANL` from the MinGW runtime), so the LTO axis
  could not be re-tested with this toolchain; `draft/rapfi-build-flags` already found full/Thin LTO
  inside the noise band on this code base.
* `RapfiEngine-avxvnni.exe` traps with 0xC000001D on this CPU (Zen 4 has AVX512-VNNI but not the
  VEX-encoded AVX-VNNI). This is a CPU capability limit, already documented in
  `draft/rapfi-parallel-search`; the host's variant order picks `avx512vnni` here, so it is not hit.

**Verdict on the toolchain gap (first pass): keep the shipping binaries.** The one untested
combination was clang-cl 23 itself with `-march=znver4`; that was measured in Appendix A and also gains nothing.

---

## 2. Throughput vs the reference (clean, no background load)

`tools/engine-ab.js`, 4000 ms/turn, 2 reps, positions 0-2:

| threads | shipping | reference | Δ |
|---|---|---|---|
| 1 | 306 k | 258 k | **+18.6 %** |
| 8 | 2221 k | 2006 k | **+10.7 %** |

Best moves are identical on all six samples. Root-depth columns are not comparable across 0.43/0.44
(the newer search accounts depth differently: it reports 23-36 where the reference reports 25-34, with
the reference's seldepth lower in every sample).

---

## 3. Match axis: every decisive game was won by Black

New runner `tools/engine-match.js` (one long-lived process per side, `YXBOARD ... DONE` + `YXNBEST 1`,
one move per turn, colors swapped, same clock/threads/hash for both sides).

| protocol | games | score (A:shipping vs B:reference) | decisive games won by Black |
|---|---|---|---|
| freestyle, 1000 ms, 4 threads, 5 opening prefixes | 30 | 15 : 15 | 30 / 30 |
| renju, 1000 ms, 4 threads, 5 opening prefixes | 12 | 6 : 6 | 12 / 12 |
| renju, 800 ms, 4 threads, 10 balanced five-move book positions | 20 | 10 : 8, 2 draws | 18 / 18 |

**60 decisive games, 60 Black wins, 0 White wins.** The symmetric scores are a colour artefact, not a
strength measurement: at ≤1 s/move on this hardware the first player converts every game from any of
these openings, including the book's "balanced" five-move positions. The only asymmetry in the data is
the two 225-ply draws, both of which happened when the shipping build was White (`match-book-20.json`
games #5 and #17); n=2 is not evidence.

Conclusion: matches at this time control cannot separate the two engines. A usable match needs either
5-10 s/move, swap2, or much deeper balanced start positions.

---

## 4. The opening book: what it actually is, and why it changes nothing today

`book/九天指南v5-1.db` is an LZ4-compressed Yixin database (`u32 record count`, then per record
`u16 keyLen / key / u16 bodyLen / body`; key = `rule, width, height,` then black slots and white slots
as int8 pairs; body = `label, int16 value, int16 depth|bound, text`). Decoded with a throwaway parser:

| property | value |
|---|---|
| records | 6467 (engine reports 6466 + metadata) |
| rule | 6461 × RENJU (2), 4 × STANDARD (1), 2 × FREESTYLE (0, one is the `charset` metadata record) |
| board | 15×15 |
| positions by stone count | 5 stones: **2563** (over 2076 distinct stone sets; 287 distinct four-stone prefixes), 4 stones: 287, 6: 432, 7: 507, 8: 532, 9: 406, … |
| labels | 6061 undetermined (`-1`), 219 `w` (win), 186 `l` (lose) |
| text | 874 records carry a comment (e.g. `@BTXT@58A`, the guide's annotations) |

Why enabling it in the desktop app would be a no-op:

1. **Rule mismatch.** The app sends `INFO RULE 0` (freestyle); the book is keyed as rule 2. There is
   exactly one freestyle record in the file (an empty board), so no lookup can ever hit.
2. **Only two labels do anything at the root.** `searchMain` consumes `LABEL_WIN` and `LABEL_FORCEMOVE`;
   an undetermined record is ignored there. In-tree, `probeDatabaseAtNode` (plies ≤ `query_ply` = 3)
   likewise needs `w`/`l`/`x`/`d` to cut. An undetermined record only sets `checkChild`, which *disables
   shallow pruning* for the first plies — a small speed cost, not an accuracy gain.
3. **`w`/`l` are renju semantics.** A renju "win for Black" can depend on White being forced into a
   forbidden move; re-keying those labels to freestyle would assert results that do not hold.

So the book cannot be dropped in as-is. Making it useful needs either (a) re-keying rule 2 → 0 and
using it only as an *opening selector* (the balanced five-move sets are legal freestyle openings), or
(b) a gated source feature that seeds root-move ordering from book children — both need validation at a
time control where Black does not win automatically (see §3).

---

## 5. Verdict

1. **Do not replace the engine.** No build in this sweep beats the shipping `RapfiEngine-avx512vnni.exe`:
   not znver4 under clang 21 (§1), not MSVC, and not clang-cl 23 with `-march=znver4` (Appendix A, within 1.3 %).
   The reference is slower by +10.7 % (8 threads) / +18.6 % (1 thread) at equal settings, identical moves.
2. **Matches do not discriminate at this level.** 110 games across five protocols (55-53-2): at 1 s/move
   the first player wins every decisive game (60/60); with the official Gomocup balanced openings every pair
   splits 1-1 at 200 k nodes *and* at 5 s/move, and all 12 openings give the identical colour/winner pair in
   both runs (Appendix B, D1). The verdict has to come from throughput plus a **self-oracle** accuracy
   protocol, not from scores.
3. **The book is inert for the shipped app** (rule 2 vs rule 0, and undetermined labels are ignored).
   Treat it as a future opening selector, not a strength lever.
4. **Nothing to "un-handicap".** Caution factor = candidate range = the reference default, strength = 100,
   balance mode is per-move only (Appendix C). More strength means more search, not a hidden switch.
5. **The accuracy number was wrong once and is now fixed.** The clock-based "closeness to own 60 s answer"
   is not a usable ruler (it is not monotone in time, because 8-thread Lazy SMP changes which lines are
   explored); the first version of the probe also had a round-selection bug. The ruler is now
   **single-thread fixed-depth, candidate depth 12 vs the same build at depth 16**, which is bit-identical
   across repeats: baseline 4.65 pp / Spearman 0.929 / top-1 0.70 (Appendix D2).
6. **No candidate passed.** range4 5.13 pp (top-1 0.60), singular-root 8 4.69 pp, 6 threads at fixed time
   1.38 vs 1.02-1.09 pp - all neutral or worse (Appendix E). Weights are already the official latest
   (`rapfi-networks` ships only these four `mix9svq` files; there is no `mix10` release).
7. **Every non-algorithmic lever is now closed.** PGO gives +1.4 % on one thread and -5.2 % on eight
   (Appendix H1); the missing `SeLockMemoryPrivilege` costs nothing measurable, because 32 MB and
   1536 MB tables run at the same NPS (H2); and the engine's answer is already reproducible, so the
   disagreement with a deeper search is systematic rather than arbitrary (H3). The 10-position sets used
   earlier are replaced by `corpus-50.json` (50 positions, 6,989 root points, ~2.8x tighter CI, H4).
8. **The measurement basis is now adequate, and it says the remaining lever is selectivity.** `corpus-50.json`
   with a 4 M-node self-oracle gives meanPp 4.93 over 6,989 points, bootstrap 95 % CI [4.01, 5.71], so the
   minimum detectable difference is **1.70 pp** (Appendix I1) - flag tuning at 0.2-0.5 pp would need ~24x
   more positions, so it is not worth attempting. The throughput advantage over the reference is **+6 % to
   +11 % at 8 threads, +18.6 % at 1 thread**: our 2 s is worth 2.1-2.4 s of the reference, not 5 s (I2).
   Everything left is node efficiency, and the instrument for that is nodes-to-fixed-depth, not meanPp (I3).
9. **ProbCut was implemented, measured and rejected.** Behind a default-off macro, at depth 12 over
   `corpus-50` it moved total nodes by **-0.19 %** while changing the best move in **19 of 50** positions
   (Appendix J). The reason is mechanistic: VCF-based razoring already captures the same nodes, so ProbCut
   only adds the verification cost. Stage 1 of the acceptance protocol (nodes-to-fixed-depth, now recorded
   as `INFO TOTALNODES`) is exact and zero-variance, and the baseline is **129.7 M nodes at depth 12**.
10. **The production config was audited, and eight source corners with it.** The host runs rule 0, a 64 MB
   hash (indistinguishable from 1 GB) and 8 threads; raising threads to 12 or 16 buys +40-66 % NPS and
   **loses** accuracy monotonically (3.34 -> 3.55 -> 3.64 pp), so 8 is correct (Appendix K1-K2). Of eight
   hot-path corners, four were measured: bounded move sorting is -1.3 % NPS, the deferred NNUE accumulator
   is already optimal, TT prefetch already exists, and `logf` per node is ~0.1 % of a node. Nothing was
   shipped (K3-K4).
11. **A newer compiler does not help either.** clang 23.1.7 (published 2026-12-02, four patch releases
   newer than the release toolchain) produces a byte-size identical binary and runs **-3.0 % at 8 threads,
   -5.6 % at 1 thread** (Appendix L). With clang 21 at -7.5 % and MSVC at -13 %, the toolchain axis is
   closed in both directions; the release recipe itself is the optimum.
12. **LMR ±5 % was a false positive.** It looked like a 0.84 pp gain (top-1 0.70 -> 0.80) on the first
   position set and reversed on a fresh one (0.90 -> 1.05 pp, top-1 0.56 -> 0.44, Appendix G). The hook is
   left at 1.0. Nothing was shipped, because the rule is no negative optimisation.

Raw data: `_engine_bench/match-30.json`, `match-renju-12.json`, `match-book-20.json`,
`match-gomocup-renju-node200k.json`, `book_records.json` (decoded book), `gomocup-renju5.json` /
`gomocup-free3.json` (official balanced openings). Build scripts: `tools/build-clangcl.bat`,
`tools/build-zig.sh`, `tools/build-msvc2.bat`; match/fixed-node runner: `tools/engine-match.js`.

---

## Appendix A - clang-cl 23.1.3 + `-march=znver4` (the missing experiment, now done)

`C:\Users\harve\llvm-portable\LLVM` holds the same clang 23.1.3 used for the release, so the shipping
recipe was rebuilt from scratch (`tools/build-clangcl.bat`: `/MT`, `-ffp-contract=off`, ThinLTO via
`-flto=thin` + lld, `-mavx512vl -mavx512vnni -mprefer-vector-width=512`) and confirmed byte-for-byte
equivalent in behaviour: version string identical, 1,676,800 B vs the shipped 1,673,728 B.

Single thread, 4000 ms/turn, 2 reps, positions 0-2, interleaved:

| build | flags | NPS |
|---|---|---|
| shipping binary | (release) | 231 k |
| rebuilt baseline | clang-cl 23 + ThinLTO, vw=512 | 234 k |
| znver4, vw=256 | `-march=znver4 -mprefer-vector-width=256` | 233 k |
| znver4, vw=512 | `-march=znver4` on top of vw=512 | 233 k |

All four sit inside 1.3 % of each other, i.e. inside the run-to-run band. **`-march=znver4` buys
nothing once the build already targets AVX512-VNNI with 512-bit vectors** — the NNUE kernels use
explicit intrinsics, so Zen 4 tuning only changes the scalar helper code. Note the absolute NPS drifts
between sessions (231-308 k for the *same* shipping binary); only interleaved comparisons are used.

---

## Appendix B - Gomocup balanced openings + fixed-node scoring (stability work)

The official balanced set is `openings.txt` in the Piskvork repository
(`github.com/plastovicka/Piskvork`), the file the manager uses to reduce the first-player advantage:
20 three-stone freestyle openings, 16 five-stone renju openings, plus a few absolute positions.
Converted to 15×15 absolute coordinates: `_engine_bench/gomocup-free3.json`,
`_engine_bench/gomocup-renju5.json` (12 valid renju openings after dropping out-of-board slots).

`tools/engine-match.js` gained `--nodes N` (fixed nodes per move via `INFO MAX_NODE`), which removes the
clock, the thread scheduler and the speed advantage from the score: both engines search the same number
of nodes, so the result measures search/eval quality, not throughput.

Run: renju rule, 12 openings × 2 colours = 24 games, 200 k nodes/move, 4 threads, 512 MB.

| | value |
|---|---|
| score | 12 : 12, no draws |
| opening pairs split 1-1 | **12 / 12** |
| pairs won 2-0 by either engine | 0 |
| wall time per move | 166 ms (shipping) vs 185 ms (reference) |

Every opening decided both of its games the same way regardless of which engine played which colour
(10 pairs won by Black, 1 by White, 1 mirrored). That is the cleanest statement of the problem:
**at this strength the opening decides the game, so the score carries no engine signal.** What the
fixed-node run *does* isolate is speed: at equal nodes the shipping build needs 166 ms where the
reference needs 185 ms (−10 %), matching the NPS measurements.

Error bar: 12-12 over 12 pairs leaves the per-game score at 0.50 with a 95 % interval of roughly
[0.35, 0.65]; a ≥30 % per-game edge is excluded, a 5-10 % edge is not.

---

## Appendix C - Why Rapfi is not "rebellious" by configuration

Checked because the app's behaviour looked like a handicap: it is not one.

* `INFO CAUTION_FACTOR` is **not** a randomness/style knob — `command/gomocup.cpp:279` maps it straight
  onto `CandidateRange` (0 = square2 … 5 = full board). The host sends `g_candRange`, default **3**
  (square3_line4), which is exactly the reference config's `default_candidate_range` and the value
  YixinBoard's `style 3` produces.
* `INFO STRENGTH` (`strengthLevel`, the only deliberate handicap via `SkillMovePicker`) is never sent,
  so it stays at the default 100 = full strength.
* `balanceMode` (the two-balanced-fifth-move feature) is reset to `BALANCE_NONE` at the start of every
  `TURN`/`YXBOARD` (`command/gomocup.cpp:515-533`), so it cannot leak into normal play.

So the "rebellious" impression is the NNUE policy preferring active moves, not a hidden setting.
The only real levers are more search (time/nodes) and the candidate range; there is no "purity" switch
to flip.

---

---

## Appendix D - the three follow-ups, executed

### D1. 5 s/move + the 12 Gomocup renju openings (24 games)

Same protocol as Appendix B, clock instead of nodes (5 s budget, 4 threads, 512 MB):

| | value |
|---|---|
| score | **12 : 12**, no draws |
| opening pairs split 1-1 | 12 / 12 |
| pairs won 2-0 | 0 |
| median ms/move | 80 ms (shipping) / 124 ms (reference) |
| p90 ms/move | 4.98 s / 4.98 s |

The decisive detail: **every opening produced exactly the same (colour, winner) pair as in the
200 k-node run** - 12 of 12 identical, across a 25x difference in search depth. The games are not
"close"; 8 of 12 openings are won by White, 4 by Black, whoever plays them. Increasing the clock
does not create discrimination, because the outcome is a property of the opening, not of the engine.
(The low median comes from forced/tactical moves that return instantly; p90 shows the budget is used.)

### D2. Oracle accuracy - CORRECTED (the first version of this section was wrong)

The first pass used `tools/engine-accuracy.js` with a round-selection bug: it kept the *first* round of
maximum size, i.e. the shallowest iteration, not the deepest complete one. Every number produced by that
version (including "1.09 pp vs 2.13 pp") is therefore void and is retracted here.

Fixed version: rounds are collected on every `INFO PV 0`, and the **last** round whose size equals the
maximum is used. Verified on a single position: depth 14 vs depth 18 now differ (1.96 pp), and two
identical depth-12 runs over all 10 positions are **bit-identical** (4.65 pp, same per-position values),
because a single-threaded fixed-depth search with an empty TT is deterministic.

The corrected ruler is therefore **fixed depth, 1 thread**: candidate at depth 12 against the same build
at depth 16. It is exact and repeatable, which the clock-based version is not (8-thread Lazy SMP changes
which lines are explored, so "distance to a 60 s answer" partly measures run-to-run instability rather
than accuracy; the 6 s / 12 s / 30 s samples came out 1.03 / 1.09 / 1.47 pp, non-monotone - another
symptom that the clock-based number was not measuring convergence).

Baseline at depth 12 vs depth 16 (10 positions, 870 matched root moves):

| build | meanPp | maxPp | Spearman | top1 | top3 | decisive |
|---|---|---|---|---|---|---|
| shipping, no change | **4.65** | 64.21 | **0.929** | **0.70** | 0.73 | 0.99 |

Interpretation: at depth 12 the engine already ranks moves almost exactly like depth 16 (Spearman 0.93),
but in **3 of 10 positions it picks a different best move** than the deeper search. That gap - not the
winrate scale - is the accuracy headroom worth attacking.

### D3. What a usable evaluation protocol looks like

1. **Screen the openings first.** Play each candidate opening engine-vs-itself 4-6 times; keep only
   openings whose results are mixed. The 12 Gomocup renju openings fail this screen at every budget
   tried (fixed nodes, 1 s, 0.8 s, 5 s) - they are decided positions for these engines.
2. **Score paired openings, not raw games.** A pair that splits 1-1 carries no information; only 2-0
   pairs do. Report the count of 2-0 pairs, not the game score.
3. **Accuracy: self-oracle only.** Use each engine's own 60 s answer, report meanPp / Spearman / top-1.
   Never use a different engine version as the oracle.
4. **Cost per datapoint:** 10 positions x 60 s oracle + 12 s candidates = ~15 min per engine pair on
   this machine. That is the price of a defensible number; 110 games of 1 s matches cost 20 min and
   produced zero bits of engine information.

Consolidated match record (all five protocols, `_engine_bench/*.json`):

| protocol | games | shipping | reference | draws | Black wins | White wins |
|---|---|---|---|---|---|---|
| freestyle 1 s | 30 | 15 | 15 | 0 | 30 | 0 |
| renju 1 s | 12 | 6 | 6 | 0 | 12 | 0 |
| book five-move, 0.8 s | 20 | 10 | 8 | 2 | 18 | 0 |
| Gomocup, 200 k nodes | 24 | 12 | 12 | 0 | 8 | 16 |
| Gomocup, 5 s | 24 | 12 | 12 | 0 | 8 | 16 |
| **total** | **110** | **55** | **53** | **2** | 76 | 32 |

---

## Appendix E - source/config candidate sweep on the deterministic ruler

Ruler: 10 positions, 1 thread, empty TT, `INFO MAX_DEPTH`; candidate at depth 12, oracle = the shipping
build at depth 16. Bit-identical across repeats, so any difference is real.

| candidate | change | meanPp | Spearman | top1 | top3 | verdict |
|---|---|---|---|---|---|---|
| baseline | none | **4.65** | **0.929** | **0.70** | 0.73 | reference point |
| sing8 | `num_iteration_after_singular_root` 24 -> 8 | 4.69 | 0.926 | 0.70 | 0.73 | neutral, rejected |
| range4 | `default_candidate_range` square3_line4 -> square4 | 5.13 | 0.918 | 0.60 | 0.77 | worse, rejected |
| 6 threads | 8 -> 6 threads at fixed 12 s (clock ruler) | 1.38 | 0.935 | 1.00 | 0.97 | worse, rejected |

Also checked, no lever found:

* **Weights.** `github.com/dotb1ue/rapfi-networks` publishes exactly the four `mix9svq` files already in
  `rapfi-native`, identical sizes; the local copies are byte-identical. `eval/mix10nnue.cpp` exists in the
  source but no `mix10` weight file is published, so there is nothing stronger to load.
* **Clock headroom.** The 12 s probe spends 12.2-12.3 s wall, i.e. the budget is already fully used; there
  is no "unused time" to convert into depth.
* **Candidate sweep floor.** Everything reachable through config moves the number the wrong way. A genuine
  improvement now requires a search/eval change that raises depth-12 quality, validated on this ruler and
  then on the balanced-opening match - not another flag.

Where the headroom actually is: with Spearman 0.93 but top-1 only 0.70, the engine already ranks moves like
a deeper search; it fails on **which move is best** in 3 of 10 positions. That is a tactical/selectivity
problem (singular extensions, LMR, IIR), not a calibration problem - and each of those needs an SPRT-sized
sample to change safely, which is the honest next project rather than a one-flag fix.

---

## Appendix F - the ruler to use from here on

Two deterministic rulers, both single-thread and repeatable bit-for-bit:

| ruler | candidate | oracle | meanPp | Spearman | top1 | top3 | cost |
|---|---|---|---|---|---|---|---|
| fixed depth | depth 12 | depth 16 | 4.65 | 0.929 | 0.70 | 0.73 | ~2 min + 5 min |
| fixed nodes | 1 M nodes | 4 M nodes | 5.19 | 0.909 | 0.70 | 0.80 | ~1 min + 4 min |

The node ruler is the one to use when evaluating **pruning / selectivity** changes: it equalises work, so a
change that searches more selectively has to prove it keeps the depth-16 quality at the same node count.
The depth ruler is the cheaper regression check. Both must be paired with the clock ruler (does it still
win at equal time) only after they show a gain - not before.

Both are exposed as flags: `--maxdepth N` and `--nodes N` in `tools/engine-accuracy.js`; analysis is
`python tools/acc-analyze.py <oracle.json> <candidate.json>`.

State of play at the end of this sweep: the shipping binary is the best build found, the official weights
are already the strongest published ones, the clock is fully used, and every config-level candidate is
neutral or worse. Raising the number requires changing search selectivity in source and paying for a
proper tuning run - that is the next project, not a flag.

---

## Appendix G - LMR factor sweep: a false positive that did not replicate

Hypothesis: the LMR shape factor (`search/ab/parameter.h`, `Factor[RULE_NB] = {0.95, 0.78, 0.83}`, reduction
scales roughly with its square) is a one-number lever on quality-per-node. A guarded compile-time hook was
added (`RAPFI_LMR_FACTOR_SCALE`, default 1.0 - the default expands to the identical constexpr, so the
shipping binary is unchanged), and two variants were built with clang-cl 23: scale 0.95 and 1.05.

Ruler: single thread, empty TT, `INFO MAX_NODE` 1 M (candidate) against 4 M (same build, oracle), 10
positions, rule 2. Deterministic, so the only noise is position sampling.

Set A (`acc-positions.json`, the corpus used earlier):

| build | meanPp | Spearman | top1 | top3 |
|---|---|---|---|---|
| scale 1.00 (shipping) | 5.19 | 0.909 | 0.70 | 0.80 |
| scale 0.95 | 5.26 | 0.915 | 0.50 | 0.73 |
| scale 1.05 | **4.87** | 0.905 | **0.80** | 0.73 |

Bootstrap over positions for 1.05 vs 1.00: mean -0.84 pp, 95 % CI [-1.92, -0.10], P(improvement) = 0.997.
That looks like a win - except one position with only 3 printed points (`rand1_8`) contributes -5.35 pp of
the -0.84 mean; drop it and the effect is -0.34 pp, inside the noise.

Set B (10 fresh quiet positions, generated with a different seed, 8-13 stones, no four-in-a-row):

| build | meanPp | Spearman | top1 | top3 |
|---|---|---|---|---|
| scale 1.00 | **0.90** | 0.861 | **0.56** | 0.74 |
| scale 1.05 | 1.05 | 0.862 | 0.44 | 0.70 |

**The direction reversed.** On set B the tuned-scale build is worse on every metric. The set-A gain was
sampling noise concentrated in one tiny position set, not a property of the change.

Lessons that constrain all further tuning here:

* The same build scores 5.19 pp on set A and 0.90 pp on set B - cross-set comparisons are meaningless, only
  within-set paired comparisons count.
* With 10 positions the resolution is roughly ±0.5-1 pp, so only differences above ~1.5 pp are trustworthy.
  Flag-level tuning (LMR, singular, IIR margins) needs **50+ positions per set, or an SPRT over hundreds of
  games**; anything smaller will produce exactly this kind of false positive.
* `RAPFI_LMR_FACTOR_SCALE` stays at 1.0. Nothing was shipped.

Where that leaves the accuracy project: the engine is at a local optimum for every lever reachable in one
evening (compiler, ISA, weights, candidate range, thread count, singular verification, LMR shape). Beating
1.09/4.65-class numbers now needs a change big enough to survive a 50-position set - that is a multi-hour
tuning campaign, not a flag.

---

## Appendix H - program-level optimisation: PGO, TLB, and a reproducibility probe

Three questions, one hour, all negative. Recorded because negative results here are cheap and they
close the last non-algorithmic doors.

### H1. PGO (profile-guided optimisation) - rejected

Rationale: PGO is the one optimisation that can only change speed, never behaviour, and it had not been
tried. Instrumented build with `-fprofile-instr-generate` (clang-cl 23.1.3, same flags as the release:
`/MT` + ThinLTO + AVX512-VNNI), trained on the real workload (2 self-play games through `YXNBEST` at
250 ms/move + 10 positions through `YXSEARCHDEFEND` at 10 s/8 threads), merged with `llvm-profdata`
(4.07 MB, 1774 functions, 8.49e9 total counters), then rebuilt with `-fprofile-instr-use`.

Profile shape confirms where the time goes - the top symbols are all NNUE kernel:

| symbol | max block count |
|---|---|
| `BPos::operator int() const` | 394 M |
| `simde VecLoadStore<char,32>::load` | 278 M |
| `simde VecLoadStore<short,32>::load` | 265 M |
| `VecOp<signed char,3>::dot4_u7i8_accum` | 243 M |
| `VecOp<short,3>::mulhi` | 177 M |

Equivalence check first (5 positions, 1 thread, `INFO MAX_DEPTH 12`, candidate vs shipping as oracle):
**9/9 matched root moves, meanPp 0.00, Spearman 1.000, top-1 1.00**. PGO changed no search decision.

Speed (interleaved, 3 reps x 3 positions x 4 s):

| threads | shipping | PGO | delta |
|---|---|---|---|
| 1 | 214 k | 217 k | **+1.4 %** (inside noise) |
| 8 | 1532 k | 1452 k | **−5.2 %** |

Binary size fell from 1,673,728 to 1,506,816 B, so the profile was definitely applied (hot/cold
splitting). The gain is nil because the hot loop is hand-written AVX512 intrinsics with no branches to
reorder, and at 8 threads the layout change appears to hurt the Lazy SMP sync path. Rejected.

### H2. Large pages / TLB - no headroom to recover

The token has **no `SeLockMemoryPrivilege`**, so `MemAlloc::alignedLargePageAlloc` silently falls back to
4 KB pages even for the 512 MB (config) / 1.5 GB (host) transposition table. With ~394 k pages that
looks like a textbook TLB-thrash candidate.

Tested indirectly but decisively: if TLB misses were costing anything, a small table would be *faster per
node*. Interleaved 1-thread runs at 32 MB vs 1536 MB:

| rep | 32 MB | 1536 MB |
|---|---|---|
| 1 | 306 k | 301 k |
| 2 | 282 k | 301 k |
| 3 | 304 k | 302 k |
| median | **304 k** | **301 k** |

Indistinguishable. The hot slice of the table is small enough (recent buckets dominate) that TLB reach is
not the limit, so granting the privilege would buy nothing. Closed.

### H3. Is the engine's answer reproducible? (the "purity" hypothesis)

Hypothesis to test: if the 3-in-10 top-1 misses vs the deep oracle were arbitrary tie-breaks among
equal-value moves, a deterministic tie-break would recover them for free.

Six identical runs, 8 threads, 6 s/move, 6 positions:

| position | distinct best moves in 6 runs | reported depth across runs |
|---|---|---|
| self0_6 | 1 (8,8 x6) | 17-19 |
| self0_10 | 1 (6,6 x6) | 17-19 |
| self0_14 | 2 (9,10 x5, 8,11 x1) | 13 |
| self1_6 | 1 (8,7 x6) | 15-17 |
| self1_10 | 1 (5,8 x6) | 20-23 |
| self1_14 | 1 (4,8 x6) | 27-28 |

The move is reproducible in 5 of 6 positions; the **depth** swings by up to 3 ply while the move stays
fixed. So the disagreement with the deep search is systematic, not noise - there is no free accuracy to
be had from making the engine deterministic. This kills the cheap version of the "purer" idea: what is
left is genuine search quality, not tidying.

### H4. A benchmark set with usable resolution (infrastructure)

The earlier sets were too small: 10 positions / 870 root-move points gives ±0.5-1 pp, which is why the
LMR sweep produced a false positive. New set built from **real game records** (the five match JSONs in
`_engine_bench/`): 602 unique snapshots extracted at plies 8-32, screened at 50 k nodes, then stratified.

`_engine_bench/corpus-50.json`: 50 positions, plies {8,12,16,20,24,28,32} = 8/8/8/8/8/6/4,
**6,989 root-move points at 50 k nodes** (avg 140/position) versus 870 before - roughly **8x the sample,
so ~2.8x tighter confidence interval** (±0.2-0.35 pp). Point counts range 40-167 per position.

The first attempt at this set was wrong and is worth recording: positions were generated by random legal
play, which produced near-decided positions that printed 1-5 root moves at depth 12 and would have made
the metric even noisier. Real-game snapshots are the only acceptable source.

Oracle is not yet computed for this set (50 x 4 M nodes single-thread is ~15 min); the command is
`node tools/engine-accuracy.js --positions _engine_bench/corpus-50.json --nodes 4000000 --threads 1 --rule 2 --out <oracle>.json`.

### H5. Where this leaves the project

Every lever that does not touch search logic is now measured and closed: compiler, ISA target, vector
width, LTO, PGO, large pages/TLB, weights, hash size, thread count, candidate range, singular
verification, LMR shape, clock budget. The engine is at a local optimum for all of them, and its answers
are reproducible. Any further gain must come from **node efficiency in the search itself**, and must be
measured on `corpus-50.json` at ≥1.5 pp (the new resolution floor) before it is believed.

---

## Appendix I - the acceptance baseline is now real, and so is the size of the speed advantage

### I1. corpus-50 baseline (the number every future change must beat)

Oracle = shipping build at **4 M nodes, 1 thread** per position (8 min wall for the whole set);
candidate = same build at **1 M nodes**. Both deterministic, so the only variance is which positions
happen to be sampled.

| metric | value |
|---|---|
| positions | 50 (plies 8/12/16/20/24/28/32 = 8/8/8/8/8/6/4) |
| matched root-move points | **6,989** |
| meanPp | **4.93** (pooled) / 4.86 (per-position mean) |
| median per-position | 4.96 |
| Spearman | 0.894 |
| top-1 / top-3 | **0.48** / 0.69 |
| decisive agreement | 0.99 |
| per-position spread | sd 3.06, range 0.00 - 12.26 |

Two things worth flagging. First, **top-1 is only 0.48** here, against 0.70 on the old 10-position set -
the old set was simply easier, and half of these midgame positions get a different best move at 1 M than
at 4 M. Second, the per-position spread (sd 3.06, three positions at exactly 0.00, one at 12.26) is why
10 positions could never work: the set-to-set mean moves by more than any real tuning effect.

Bootstrap over positions (5,000 resamples): **95 % CI [4.01, 5.71], half-width 0.85 pp, so the minimum
detectable difference is 1.70 pp.** The ">= 1.5 pp" rule from the LMR post-mortem is now empirically
justified rather than guessed.

The corollary is uncomfortable and should be stated plainly: a flag-level change with a real effect of
0.2-0.5 pp would need roughly **(1.70 / 0.35)^2 ~ 24x** more positions - about 1,200 positions, or several
hours per candidate. Flag tuning on this engine is therefore not under-powered by a little, it is
under-powered by an order of magnitude. Only structural changes are worth testing on meanPp.

### I2. How big is the speed advantage, really?

Interleaved, 8 threads, 4 s/move, 3 positions, 2 reps (`_engine_bench/ab-8t-fair.json`):

| build | NPS | nodes in 4 s | depth |
|---|---|---|---|
| shipping | **2,044 k** | 8.07 M | 25 - 44.5 |
| reference (0.43.01, AVX2) | 1,929 k | 7.66 M | 23.5 - 43 |

**+6.0 % throughput.** Across all clean interleaved measurements this sweep the advantage has ranged
**+6 % to +11 % at 8 threads and +18.6 % at 1 thread**. So on this machine:

> our 2 s is worth about **2.1 - 2.4 s** of the reference engine, not 5 s.

The depth column shows +1.5 ply at equal time, but depth is not comparable across engine versions (0.43
and 0.44 count extensions differently), so it should not be quoted as a strength ratio. The defensible
statement is the throughput one.

To get a 2.5x equivalence (2 s matching 5 s) would require either 2.5x the nodes per second - every
compiler/PGO/TLB lever has been measured and closed, and the NNUE kernel is hand-written AVX512 VNNI, so
that is not available - or reaching the same quality with 2.5x fewer nodes, which is a search-selectivity
problem. There is no third option.

### I3. The ruler needs one more axis for node-efficiency work

meanPp cannot resolve a 5 % node saving: 5 % fewer nodes at fixed time buys roughly 5 % more depth, which
moves meanPp by well under the 1.70 pp floor. The right instrument for that class of change is cheaper and
exact: **nodes required to complete a fixed depth**, single thread, deterministic - a 5 % saving shows up
as a 5 % node reduction with essentially zero variance. `tools/engine-accuracy.js --maxdepth N` already
runs that search; the only missing piece is recording total nodes per position alongside `wall`.

So the acceptance protocol for anything that touches search selectivity is now two-stage:
1. **nodes-to-depth** (exact, cheap): must show a real node reduction at equal depth;
2. **meanPp on corpus-50** (1.70 pp floor): must not lose quality;
3. only then a clock-based check, and only then a match.

---

## Appendix J - ProbCut: implemented, measured, rejected

The engine has counter-move history but no ProbCut, and ProbCut is the classic way to buy depth at
fixed nodes, so it was the one structural lever left. Implemented as a compile-time option
(`RAPFI_PROBCUT`, default **off**, so the shipping source is unchanged) in `search/ab/parameter.h` and
`search/ab/search.cpp`, Step 9.5 between null move and IIR:

* only at interior `!PvNode && !cutNode` nodes, with no opponent four and no skipped move;
* verifies the **TT move** at `depth - 4` with a null window at `beta + 250` (values are winrate*3000,
  where the existing futility margins are ~60-70);
* `isCandidate(ttMove)` gates the move so a stale TT entry cannot be played illegally;
* a cutoff returns `pcBeta`, a valid lower bound.

Acceptance stage 1 - **nodes to fixed depth** (single thread, deterministic, so this is exact). Depth 12
over all 50 positions of `corpus-50`:

| build | total nodes | mean per position | best move vs baseline |
|---|---|---|---|
| shipping | 129,738,373 | 2,594,767 | - |
| ProbCut | 129,492,893 | 2,589,857 | **31 / 50 identical** |

**Node ratio 0.9981 (-0.19 %)** - statistically indistinguishable from zero - while **19 of 50 positions
changed their best move**. Per-position ratios ranged 0.782 to 1.233, with 25 of 50 below 1.0: the cutoffs
fire often enough to change the search, but the verification search costs back essentially everything they
save.

Diagnosis: Rapfi already extracts this class of node with **VCF-based razoring** (`razorMargin`, Step 7,
which drops straight into `vcfsearch`). ProbCut over the TT move duplicates that work rather than
complementing it, so the saving is already booked and only the cost is new. Raising the margin would cut
less often and save even less; lowering it would change more moves. There is no setting that turns -0.19 %
into a gain, so it was not tuned further and **nothing was shipped**.

The one lasting product of this experiment is the stage-1 instrument itself: `INFO TOTALNODES` is now
recorded per position by `tools/engine-accuracy.js`, giving an exact, zero-variance acceptance test for
any future node-efficiency change. Baseline at depth 12 on `corpus-50` is **129.7 M nodes**.

---

## Appendix K - source audit of the hot path, and why "more speed" stopped being the lever

### K1. The production configuration is not what the experiments assumed

Reading `host/engine_host.cpp` instead of guessing:

| host setting | value | note |
|---|---|---|
| `INFO RULE` | **0 (freestyle)** | every accuracy experiment so far used rule 2 (renju) |
| `INFO HASH_SIZE` | **65536 KB (64 MB)** | not the 1.5 GB assumed earlier |
| `INFO PONDERING` | **forced 0 when `req.live`** | deliberate: the vision pipeline needs the CPU |
| `INFO THREAD_NUM` | `EffectiveThreads()` | user preference, clamped |

Hash was re-tested because 64 MB is much smaller than assumed: 64 MB vs 1 GB is indistinguishable
(1503 k vs 1451 k at 8 threads, 2492 k vs 2416 k at 16). The production 64 MB is fine - on this workload
the hot slice of the table is small, which is the same reason the large-page test came out flat (H2).

### K2. More threads make it *less* accurate, monotonically

8-core / 16-thread CPU, 24 positions, 8 s per position, compared against the 4 M-node single-thread oracle:

| threads | NPS (4 s, 3 pos) | meanPp | Spearman | top-1 |
|---|---|---|---|---|
| **8 (production)** | 1503 k | **3.34** | 0.943 | 0.54 |
| 12 | 2104 k (+40 %) | 3.55 | 0.940 | 0.46 |
| 16 | 2492 k (+66 %) | 3.64 | 0.939 | 0.58 |

Nodes scale almost linearly with threads; accuracy goes the wrong way. Lazy SMP across SMT siblings buys
node count with diluted value per node, and that is exactly the "fast but not better" failure mode. Eight
threads - one per physical core - is the right setting and there is nothing to gain by raising it.

### K3. What the source audit found, item by item

Every item was read in the code and, where it was cheap to test, measured.

| corner | finding | verdict |
|---|---|---|
| NNUE accumulator (`mix9svqnnue.cpp`) | updates are **deferred** into a move cache and flushed only inside `evaluateValue`, so nodes that cut before evaluating pay nothing | already optimal; a redesign here would be the only place with real headroom |
| `computeStaticEval` | on a TT miss it evaluates once and writes an eval-cache entry; no recomputation path | no waste |
| TT prefetch | already issued before `board.move()` in the move loop (`search.cpp` 2147) and for the null move (1789) | done |
| `positionComplexity` | `logf` once per searching node | ~0.1 % of a node's ~11 k cycles; not worth a table |
| MovePicker sort | `SortLimit = MAX_MOVES*2/3 = 267`, so a node with up to 267 candidates does a **full sort**, ~1 k comparisons | **tested**: bounded partial sort with limit 32 |
| VCF razoring | Step 7 drops to `vcfsearch` when eval is far below alpha | already captures what ProbCut would (Appendix J) |
| opening book | 6,461 of 6,467 records are renju; the app sends rule 0 | inert by construction |
| `mix10nnue.cpp` | source path exists, no published weights | dead end |

The bounded-sort experiment (`RAPFI_SORT_LIMIT=32`, default off) replaced the full sort with a head-only
`std::partial_sort`, on the theory that only the first ~30 moves are ever searched:

| build | NPS (8 threads, 4 s, 3 pos x 3 reps) | depth |
|---|---|---|
| shipping | **1386 k** | 25-40 |
| bounded sort 32 | 1368 k (-1.3 %) | 23-42 |

No gain. Interior nodes carry far fewer candidates than the root does - the 140-move lists seen in the
probes are a *root* property - so the full sort was never the cost it looked like on paper.

### K4. Where the audit ends

Eight candidate corners, all read, four of them measured, none of them a win. That is consistent with the
rest of this sweep: 11 compile/config levers, 1 search-pruning addition, 1 ordering change, and every one
of them lands inside noise or worse. The engine is at a local optimum across everything an afternoon can
reach, and the only remaining lever with real mass is the evaluator itself - which cannot be improved
without new published weights.

Worth stating for the record: the two things that *are* still on the table are product decisions, not
optimisations. Pondering is deliberately disabled in live mode (host line 1372) because the screen-reading
pipeline needs the CPU; enabling it would roughly double effective thinking time in real play. And the
renju opening book is inert only because the app plays freestyle - re-keying it would be an opening-phase
gain, but its win/loss labels are renju semantics and would need re-validation.

---

## Appendix L - newer clang (23.1.7): measured, slightly slower, rejected

LLVM published **23.1.7 on 2026-12-02**, four patch releases newer than the 23.1.3 used for the shipping
binary. There is no clang 24 Windows binary yet (23.1.7 is the newest release; 24 would be a trunk build
from source). So the newest available toolchain was tested.

Toolchain: `clang+llvm-23.1.7-x86_64-pc-windows-msvc`, same recipe as the release
(`/MT`, `-ffp-contract=off`, ThinLTO, `-mavx512vl -mavx512vnni -mprefer-vector-width=512`,
`/arch:AVX512`), same MSVC 14.52 headers and SDK 10.0.26100. Built via `RAPFI_LLVM_BIN` in
`tools/build-clangcl.bat`.

Produced binary: **1,676,800 B** - byte-size identical to the 23.1.3 reproduction, so the codegen is
essentially unchanged. Confirmed by measurement (interleaved, 3 positions x 3 reps, rule 0):

| threads | shipping | clang 23.1.7 | delta |
|---|---|---|---|
| 8 | **1968 k** | 1909 k | **-3.0 %** |
| 1 | **287 k** | 271 k | **-5.6 %** |

All nine samples returned the same best moves in both builds, so this is pure codegen, and the direction
is consistently negative at both thread counts. Not shipped.

Combined with Appendix A (`-march=znver4` = 0), H1 (PGO = +1.4 % / -5.2 %), the zig-clang 21 build
(-7.5 %) and MSVC (-13 %), the toolchain axis is now closed at both ends: older compilers are worse, newer
patch releases are marginally worse, and the only knob that ever landed inside noise was the release
recipe itself. A clang 24 trunk build remains untried, but it would need a multi-hour source build and the
23.1.3 -> 23.1.7 evidence points the wrong way.
