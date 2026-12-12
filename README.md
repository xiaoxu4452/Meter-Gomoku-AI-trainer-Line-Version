# Meter Gomoku — Line Version

**English** | [Chinese](README_zh.md)

A Windows desktop assistant for Gomoku / Renju. It **reads the board you are already playing on** — any third-party client, a web board or an emulator — keeps a mirror of the position, asks the bundled Rapfi engine for the best move, and can play it for you. This repository is the **Line (screen-recognition) version**: screen capture + always-on-top overlay + simulated clicks. It is not a stand-alone trainer.

<p align="center"><img src="docs/images/main.png" width="780" alt="Main window"></p>

> 📄 **Printable bilingual manual (PDF):** [docs/Meter-Gomoku-Manual.pdf](docs/Meter-Gomoku-Manual.pdf)

Engine: **Rapfi 0.44.1** (mix9 NNUE shipped, mix10 in source) · the version number follows the newest release on the Releases page

---

## 1. What makes it different

| | |
|---|---|
| **Works with any client** | No hooks, no DLL injection, no memory reading. It only takes screenshots and simulates clicks, so it never touches the other program's internals. |
| **Locked-geometry recognition** | The 15×15 grid is located once and then **locked**; afterwards only changed intersections are re-read (a still picture costs almost nothing, one stone costs one cell). |
| **Always-on-top link window** | A fixed 304×712 window that never gets covered by the game, with its own control panel, status line and mirror board. |
| **Real engine** | Rapfi (GPL-3.0), shipped as separate processes in four instruction-set variants; the main lane owns the whole transposition table. |
| **Official balance tools** | Balance search uses the engine's native paired `YXBALANCETWO` search, and swap openings come from the official opening book — not from a hand-made table. |
| **Nothing to install at runtime** | No Python, no Node, no extra DLLs. WebView2 is the only runtime dependency (built into Windows 11). |

---

## 2. Quick start

1. Install **Meter Gomoku 4.48** (from the Releases page) and finish the installer.
2. Start the app, then open your Gomoku client (or a web board) and get to the game screen.
3. In the main window click **Link** in the top bar — the small link window appears.
4. Click **Frame Board** and drag a rectangle around the board *including its outer border*.
5. Choose **AI Black / AI White** (the side the engine plays), the rule and the thinking time, then switch on **Auto Drop**.

The mirror board in the link window starts following the game immediately. If your client ignores simulated clicks, turn on **Real Click**.

---

## 3. The main window

The window is split into four areas:

| Area | What is there |
|---|---|
| **Top bar** | **Link** (opens the link window) · **Image** (screen recognition) · **Review** · **History** · **About** · language toggle (EN / CN) · **Colors** |
| **Left dock** | Engine dashboard: depth / speed / nodes / time / eval / best move, the evaluation curve, and Black/White score & win-rate rows |
| **Board** | 15×15 board with coordinates on all four sides; analysis marks are drawn straight on it |
| **Right dock** | Cards: **Game setup**, **Analysis**, **Engine**. Drag by the title bar to reorder, fold with the dash, close with ✕; the layout is remembered |
| **Bottom bar** | Live analysis · ◀ ▶ (step moves) · Restart · Save position · undo / redo / swap colours · AI side · Settings (add a card) |

### 3.1 Engine dashboard

<table>
<tr>
<td width="34%" valign="top"><img src="docs/images/engine.png" width="300" alt="Engine dashboard"></td>
<td valign="top">
The quickest way to see whether the engine is actually working — every value updates while any calculation runs.
<ul>
<li><b>Depth</b> — current search depth.</li>
<li><b>Speed</b> — nodes per second.</li>
<li><b>Nodes</b> — nodes searched this turn.</li>
<li><b>Time</b> — elapsed search time (accumulates in live analysis).</li>
<li><b>Eval</b> — position score; positive means good for the side to move.</li>
<li><b>Best</b> — the engine's chosen move.</li>
<li><b>Eval curve</b> — score over depth; the vertical axis auto-scales.</li>
<li><b>Black / White — Score · Win rate</b> — each side's score and implied win rate.</li>
</ul>
</td>
</tr>
</table>

### 3.2 Analysis and calculation

<table>
<tr>
<td width="34%" valign="top"><img src="docs/images/analysis.png" width="300" alt="Analysis card"></td>
<td valign="top">
<ul>
<li><b>Analyze</b> — keeps deepening the position on the main lane and lists the engine candidates on the board (best point plus up to 7 more), with the <b>Routes</b> box filling in ranked alongside. Press again to stop.</li>
<li><b>Scan</b> — engine-native <code>YXSEARCHDEFEND</code>: every point inside the candidate range gets the opponent's win rate if they play there, printed as a percentage inside its ring - higher means defend it. The point set follows the stones (square3_line4 by default) instead of tiling the whole board.</li>
<li><b>Balance picks</b> with <b>Points</b> — the engine's native paired balance search; the key cycles <b>1 point / 2 points</b> (an empty board is fixed at 3 moves). Thin solid ring with a translucent violet / sky-blue fill: win rate on top, score below, rank badge outside.</li>
<li><b>Routes</b> — one ranked route per analysis point: a header (rank / score / depth d / win rate) plus a full pill-style code line. Hover to preview, click to pin, double-click to play that move.</li>
<li><b>Look-ahead · VCF · VCT</b> — forced-line tools. Look-ahead plays the position forward until five in a row actually appears; VCF uses consecutive fours only; VCT adds live threes.</li>
<li><b>Black / White + Commit</b> — the colour and button used to commit a suggested line.</li>
<li><b>Clear</b> — erases this card's marks without touching the position.</li>
<li><b>One job at a time</b> — Analyze, Scan, Balance and Look-ahead are mutually exclusive; switching stops the old job and wipes its marks.</li>
</ul>
</td>
</tr>
</table>

### 3.3 Game setup

The card has three sections; each is shown below with its own explanation.

#### 3.3.1 Game

<table>
<tr>
<td width="30%" valign="top"><img src="docs/images/setup_a.png" width="290" alt="Game section"></td>
<td valign="top">
<ul>
<li><b>Mode</b> — <i>Play</i> · <i>Free</i> (place stones) · <i>Endgame</i> (mate problem).</li>
<li><b>AI plays</b> — Black / White toggles; both off means you play both colours.</li>
<li><b>Think time</b> — 0.2 s to 300 s. Shared with the link window; the two are always in step.</li>
<li><b>Background thinking</b> — rebuilt on the engine-native <b>pondering</b> in 4.46: while it is on the engine works out your reply during the opponent's turn; while it is off the engine stops the moment it moves (no idle spinning). Off by default.</li>
<li><b>Dynamic time</b> — new in 4.48. Instead of a fixed number of seconds per move, the budget follows position difficulty, judged from the engine's own previous output: <i>0.40x</i> once a mate is found, <i>0.70x</i> when the score is decided, <i>0.85x</i> when clearly better or when the best move has stopped changing, <i>1.15x</i> while a level position is still unsettled. The seconds saved go into a bank that hard positions borrow from (bounded to −1xN … +2xN, so it can never snowball). Turn it off to think exactly N seconds every move.</li>
<li><b>Rules</b> — Freestyle · Overline (a six-in-a-row does not win) · Renju (forbidden moves).</li>
</ul>
</td>
</tr>
</table>

<p align="center">
  <img src="docs/images/stones_jade.png" width="330" alt="Jade stones"> &nbsp;&nbsp;
  <img src="docs/images/stones_real.png" width="330" alt="Realistic stones"><br>
  <i>Stone materials on the same position: <b>Jade</b> (left) and <b>Realistic</b> (right) - rendered at 3x.</i>
</p>

#### 3.3.2 Engine

<table>
<tr>
<td width="30%" valign="top"><img src="docs/images/setup_b.png" width="290" alt="Engine section"></td>
<td valign="top">
<ul>
<li><b>Threads</b> — maximum chosen from the real topology (physical cores minus two); <b>Hash</b> — memory-adaptive. Both are persisted.</li>
<li><b>Engine variant</b> — <i>Auto (recommended)</i> picks the fastest binary from the instruction-set builds by measured throughput; 4.46 fixed the auto-bench that used to mis-pick AVX2.</li>
<li><b>Weights</b> — <i>NNUE (accurate)</i> for strength, or <i>classical</i> for speed in fast games.</li>
<li><b>Candidate range</b> — the engine's <code>CAUTION_FACTOR</code> in six steps: 0 most aggressive (5×5 range) … 5 most cautious (whole board), default 3 (7×7+4, the recommended step).</li>
<li><b>Analysis points</b> — 1–8, default 3; the same value shared with Multi-PV and the Analysis card.</li>
<li><b>Max depth / Max nodes</b> — optional hard caps; leave at their defaults for unlimited search.</li>
<li>The Active / Idle / Usage line shows how the hash is split between the main lane and helper lanes.</li>
</ul>
</td>
</tr>
</table>

#### 3.3.3 Board display and position

<table>
<tr>
<td width="30%" valign="top"><img src="docs/images/setup_c.png" width="290" alt="Board display and position"></td>
<td valign="top">
<ul>
<li><b>Move numbers</b> — print the move number on every stone.</li>
<li><b>Hover box</b> — show a rounded box under the cursor while hovering the board.</li>
<li><b>Position code</b> — the whole position as one compact string (lowercase column letter + row, moves concatenated; same format as gomocalc.com). <b>Copy</b> / <b>Paste</b> / <b>Load</b> act on it.</li>
</ul>
</td>
</tr>
</table>

---

## 4. Screen recognition

<table>
<tr>
<td width="36%" valign="top"><img src="docs/images/vision.png" width="340" alt="Recognition window"></td>
<td valign="top">
Open it from <b>Image</b> in the top bar. It turns a screenshot into a position code.
<ol>
<li><b>Upload images</b> (multi-select) or <b>Screenshot</b> a region.</li>
<li><b>Crop</b> — the box snaps to the board and keeps about 1/30 of the board as margin, so the outermost stone stays complete.</li>
<li><b>Re-recognize</b> — the result becomes a position code you can copy, or load straight into practice with <b>Load to practice</b>.</li>
<li><b>Edit</b> — swap Black and White, delete stones, add stones; <code>Ctrl+Z</code> undoes.</li>
<li><b>VC Mode</b> — for mate problems: the two stone counts may differ, adding is unlimited, and loading switches to Endgame mode with the attacker preset.</li>
<li><b>Board code</b> + <b>Copy</b> — the position as a compact string.</li>
</ol>
<b>Recog params</b> exposes six thresholds that apply live while you drag:
<ul>
<li><b>Sync interval (ms)</b> — how often stones are re-read; smaller is more responsive but costs more CPU.</li>
<li><b>Grey offset</b> — the grey threshold for "there is a stone here".</li>
<li><b>Black offset / Black percent</b> — grey threshold and in-cell coverage for Black.</li>
<li><b>White offset / White percent</b> — the same two values for White.</li>
</ul>
</td>
</tr>
</table>

### How the recognition works

* **Two-stage fusion** — the first frame is pinned down by the app's own detector, which also reports the exact position of all 15 horizontal and 15 vertical lines. Once locked, the synchronous stone reader takes over and the window fingerprint is handed across, so the full search happens exactly once.
* **Cell-by-cell change detection** — every intersection keeps a 6×6 sample signature, so a still picture re-reads zero cells and a single stone re-reads exactly one.
* **Strict parameters in 4.46** — if any of the five thresholds differs from its default, the strict path is used and the result follows exactly what you set; the whole fallback chain (relaxed re-read, local-contrast reader, grid re-check) only runs while every value is still at its default.
* **Image tolerance** — when the whole board reads empty at default settings, the thresholds are relaxed once against this frame's own peak; if still empty, a local-contrast reader takes over (it compares each intersection's centre patch with the diagonal patches around it). A whole row of 15 stones — impossible in Gomoku — is treated as a one-cell misalignment and re-read after shifting the grid.
* **Capture protection** — every mark the app draws is excluded from screen capture, so it can never misread its own overlay as stones.

---

## 5. Link mode

<table>
<tr>
<td width="30%" valign="top"><img src="docs/images/link.png" width="290" alt="Link window"></td>
<td valign="top">
The link window is a separate top-level window, <b>304×712</b>, always on top. It does <i>all</i> of the recognition and all of the AI work; the main window only mirrors the position.
<ul>
<li><b>Freestyle / Overline / Renju</b> — rule for the current game.</li>
<li><b>Frame Board</b> — drag a rectangle over the board on screen; recognition starts once the frame is set.</li>
<li><b>Recog Params</b> — swaps the button area for the six thresholds, applied live (§6).</li>
<li><b>Real Click</b> — uses the physical mouse cursor. <b>Off by default</b>; only needed for clients that accept nothing but real mouse input.</li>
<li><b>Auto Drop</b> — thinks as soon as the opponent's move is seen and plays for you.</li>
<li><b>×1 / ×2 / ×3</b> — clicks per move.</li>
<li><b>AI Black / AI White</b> — mutually exclusive; the choice is mirrored into the main window immediately.</li>
<li><b>Think Time</b> — 0.2–300 s, one shared value.</li>
<li><b>Swap Balance</b> — opening balance points (see below).</li>
<li><b>Swap Eval</b> — scores the current swap position with the playing engine, to help you decide whether swapping is worth it.</li>
<li><b>Cancel</b> — stops an in-flight balance / evaluation and clears the marks already drawn.</li>
</ul>
</td>
</tr>
</table>

### Status area

`Depth` · `Speed` · `Nodes` · `Eval` update live; below them a fixed-height dashed box explains what is happening (recognising / thinking / points marked …). The mirror board shows the recognised position and the stone count (**Total / Black / White**) and keeps the last good position when a frame reads nothing, instead of clearing itself.

### Auto Drop: the three-stage pipeline

| Stage | Method | When |
|---|---|---|
| 1 | `PostMessage` straight to the target window | Default: lightest, never disturbs the physical mouse |
| 2 | `SendInput` | Escalated automatically when the next frame says stage 1 failed |
| 3 | `SetCursorPos` + `mouse_event` (a real click) | Last resort; once it works it is pinned and reused |

Every stage is judged by the following frame. If all three fail, a whole round restarts automatically — up to three rounds, then it stops and tells you. A finished game switches Auto Drop off, so the next game starts clean.

### Swap balance

On an **empty board** the app uses the official opening book: the engine returns a three-stone opening for the current rule (freestyle / Renju book), which is expanded through the board's eight symmetries and de-duplicated. The balance engine scores the pair, and that score is the number you can check.

| Stones on board | Points | Colours | Notes |
|---|---|---|---|
| 0 (empty) | 3 | 2 Black, 1 White | Black 1 fixed at the centre; White 2 / Black 3 from the official book |
| 3 stones (5 moves) | 2 | 1 Black, 1 White | One **paired** balance search returns both points together |
| More than 5 stones | — | — | Past the swap window; the app says so |

Marks live inside the recognition frame: blue/purple rings with a number for the order of play, and they disappear once you have played those stones. Pressing **Swap Balance** cancels any selected AI side (they would interfere); if Auto Drop is on, the points are played in order automatically.

---

## 6. Recognition parameters in the link window

<table>
<tr>
<td width="30%" valign="top"><img src="docs/images/link-params.png" width="290" alt="Recognition parameters"></td>
<td valign="top">
One click replaces the button area with the six thresholds; the statistics row folds away and a text box explains each parameter.
<ul>
<li><b>Interval (ms)</b> — 200 by default. Smaller is faster but costs more CPU.</li>
<li><b>Gray offset</b> — larger is easier to detect; smaller is stricter.</li>
<li><b>Black offset / Black percent</b> — the grey threshold and in-cell coverage for Black stones.</li>
<li><b>White offset / White percent</b> — the same for White stones.</li>
<li>Dragging or typing applies the value <b>immediately</b> and also saves it. In 4.46 a non-default value switches recognition to the strict path, so the result follows your numbers instead of being overridden by the fallbacks.</li>
<li><b>General</b> — restores defaults (200 / 50 / 96 / 33 / 96 / 33).</li>
<li><b>Save</b> / <b>Load</b> — store the six values under a name (up to 50 presets).</li>
<li><b>Apply</b> — saves and folds the panel; <b>Cancel</b> restores the last applied values, in the page <i>and</i> in the host.</li>
</ul>
</td>
</tr>
</table>

---

## 7. Rules and forbidden moves

| Rule | Five in a row | Forbidden |
|---|---|---|
| Freestyle | Wins, overline included | none |
| Overline | Wins; **six or more in a row does not win** | none |
| Renju | Wins | overline, double-four, double-three (four-three is legal) |

---

## 8. What's new

### 4.57 (maintenance)

| Area | Change |
|---|---|
| **Smooth while the window is dragged** | Layout runs once per frame with every measurement taken before the first style write; theme colours are cached until the palette changes; hover and live-engine updates are coalesced into one repaint. Before, four resize listeners plus a `ResizeObserver` ran several full relayouts per dragged frame. Measured on the same page: 30 resizes 61 ms → 31 ms, 120 hover moves 70 repaints → 12, 40 board layouts 6 ms → 3 ms. |
| **Decorative animation removed** | Thinking markers are painted once at a fixed opacity instead of a sine "breathing" pulse, and the evaluation curve is drawn straight to its final values instead of morphing for 340 ms. The per-frame repaint loop and the unused `@keyframes` are gone, so the board is static while the engine searches. |
| **Minimum width is the key row** | The floor is the measured width of the whole one-row footer plus 2 px. When the row already sticks out of the client area, its measured right edge is used directly instead of a composed estimate - that is the pixel-exact width the row needs, so the last key cannot be clipped. |
| **Stable CSS → device mapping** | The floor is converted with the window DPI, which is constant for a monitor. `devicePixelRatio` reported by the page overrides it only when it is larger (finer WebView layout) and is capped at 1.5×, so one odd report cannot move the minimum. Deriving the ratio from `clientWidth / innerWidth` was removed: it raced the drag and produced 1.79–2.00 for one and the same window. |
| **Faster engine, same play** | Rapfi PR #42's Mix9SVQ SIMD kernels and rewritten incremental accumulator are merged and rebuilt per ISA. The bench output is **bit-identical** to the previous build (4,457,892 nodes / `b50ae77d`) and fixed-depth moves and evals match, so only speed changed: 214k → 260k nodes/s single-threaded (+21%), 4.22 M → 5.19 M nodes per 2 s at 8 threads, median depth 21.5 → 23.5. |
| **VCT / VCF look-ahead** | The engine gains a threat-space solver, called only when the user picks VCT / VCF; it replies with one line (plies, threat nodes, verdict). The normal search path is untouched (`vctRecon` stays off), so pure-search strength is unaffected. |
| **Eval → win rate scale** | The engine's win rate is `sigmoid(eval / ScalingFactor)` and the NNUE weights override the classical 200 (116.4 measured here). The UI now learns that factor from replies carrying both eval and win rate, and persists it; the two used to disagree by up to 11 points. |
| **One sign for every score** | The gauge, candidate badges, move list and PV all show the score from the **view colour**: the AI's colour, or Black in two-player and pure analysis. The ack carries no `side`, so the analysis panels used the side-to-move value and every badge flipped sign on White's turn. |
| **Version** | 4.57 across trainer, review app and installer. |

### 4.56 (maintenance)

| Area | Change |
|---|---|
| **Review app opens again** | The standalone review build now injects the UI decryption key at compile time, exactly like the trainer. A build without it silently showed a "UI resources missing" page even though `ui.pak` was present; both build scripts now verify the key is embedded before publishing and restore the placeholder header afterwards. |
| **Footer stays one row** | All buttons stay on a single non-wrapping row, and the board column may never be narrower than that row (`min-width:min-content`), so keys can no longer spill out of the board area. Shrinking stops exactly when the board is as wide as its buttons. |
| **Dynamic window floor** | The UI reports the client-width floor (button row + surrounding chrome, plus any stage clipping) and the host adds the window frame before applying `ptMinTrackSize`, so the client area really matches the row. DPI is re-read live, so low- and high-density screens keep the same proportions. |
| **Cleaner UI code** | Dead footer-measuring helpers and stale `.bf-two` / `.bf-brk` rules were removed; the host floor is posted from the page and converted at the live window DPI. |

### 4.54.2

| Area | Change |
|---|---|
| **Review: layout survives a restart** | Independent panels for the batch/history column (and the side each panel sits on) are remembered in `gbcalc.rva.layout.v1`; reopening the program restores them. |
| **Review: entries save their position** | Change a few stones in a history entry and click the next one: the entry you left keeps its name, date and place, but stores the position you set up, and its old analysis is cleared. |
| **Review: layout details** | The six labelled rows above the run buttons get a thin dashed frame; More settings is now the same size as the detached-window button. |
| **Trainer: two width steps** | 272 px and 218 px (= 272 × 0.8); the old 189 px step is gone. Cards merge to one column earlier (`COMPACT_W` 1260). |
| **Trainer: stone sounds** | Synthesised with WebAudio (no audio assets): a crisp tap on placement and a bowl rattle on undo, chosen in Display options (off / placement / both). |
| **Trainer: fourth card** | History and batch: same panel as the review app without batch analysis, the trainer-history button, the state chips or the analysis menu items. Settings shows four card toggles in two rows of two. |
| **Import: split glued codes** | A line holding several concatenated games is split at the same boundaries the duplicate check used (game ended, or point already taken), repeatedly instead of once. |

### 4.54.1
### 4.54.1

| Area | Change |
|---|---|
| **Pre-search the opponent's reply** | While you think, the engine now searches the **next** position outright: your move just played plus the reply its own last PV expects. If the opponent plays that, the real search starts with the subtree already in the table — measured **+2 to +4 plies** at a fixed 2 s (depth 41→43 and 32→36 on two midgame positions). A different reply still leaves the common branches warm. |
| **Guards** | Only on your turn in PvE, with background thinking on (now the default), and only when nothing else uses the engine; the position is marked done so kicks cannot spin on it; any real request supersedes it first. |
| **Version** | 4.54.1 across trainer, review app and installer (sub-version only). |

### 4.54

| Area | Change |
|---|---|
| **Clock utilisation (measured)** | Rapfi's time control stops when it predicts the next iteration will not fit, so it hands in early: at a 2 s setting the shipped build actually searched ~1.58 s (79 %), at 1 s ~0.89 s (89 %), while at 0.5 s it overshot to 0.58 s. `TIMEOUT_TURN` is now pre-scaled by 1.26 (short budgets untouched), so 2 s really searches ~1.9 s — about 0.3–0.5 plies for free. Applies to AI moves, evaluation / balance, link mode and the review app. |
| **Budget where the game is open** | The review gives a settled position 35 % of the per-move budget and hands the savings to the second pass, which now refines up to four key moves at double budget (before and after each). |
| **Cross-check** | One extra `topN=2` search per key move measures how far the best move leads the runner-up; under 2.5 points the comment states that the grade sits inside noise rather than pretending certainty. |
| **Reference comparison** | Against `Rapfi-YixinBoard`'s engine: equal nodes (30 000/move) 21 : 18, equal clock (250 ms/move) 10 : 10 — per-node quality is on par, the caller's use of the clock was the actual gap. A local MSVC build of Rapfi (LTO, AVX512, VNNI) measured ~15 % slower than the shipped clang build and was not adopted. |

### 4.53

| Area | Change |
|---|---|
| **Report: no player rating (removed)** | The Word report no longer produces an estimated rating (800–3300), a rank band or any "Master / Professional" wording. It answers one question per move — *was this move right* — and deliberately stops there: a beginner who wins a game the opponent threw away must not read "estimated master" out of it. |
| **Per-move grading (rewritten)** | One yardstick: win-rate loss against the engine's best move, after removing the engine's repeatability noise at a fixed budget (about 1 point) and with the six tier thresholds widened accordingly. On top of it sit **tactical facts** counted straight off the board — missed five, missed block of a four, made an open four — which **override** the statistical grade, because at 99% win rate the statistic is blind to a move that ignored a finished five. |
| **Accuracy that cannot be gamed** | Every move is weighted by the tension still left in the position: decided moves leave accuracy, forced moves count fully, and a tactical blunder gets a loss floor so it cannot hide as "zero loss". New metric: **key-move hit rate** (loss ≤ 2% where only a few moves are not losing) — the quantity that actually separates players. |
| **Engine: single PV at full strength** | Rapfi only performs best-thread selection when `multiPV == 1`; a review used to ask for 8–12 lines, spreading the same budget. Measured at 2 s / 8 threads over six middlegame positions: **depth 22.8 for one PV vs 20.0 for eight (+2.8 plies)**. Reviews now ask for one PV and take the played move's value from the search of the **next** position (the opponent's best reply), so both numbers come from equally deep searches. |
| **Engine link** | The transposition table is cleared only when the **rule changes** (the host decides), never per batch; consecutive positions go over the incremental `TURN` channel; review batches pass `deep:1` so the match-level `MAX_DEPTH` / `MAX_NODE` caps cannot silently cut a report short. A second pass re-searches the two costliest moves at double budget, so a grade cannot flip on one point of noise. |
| **Fixes** | `topN` was clamped to 8 in two layers while reviews asked for 12 (now 24); the "win rate before the move" was read from the previous move's result only, which left black-only / white-only reports blank (now from the position table); a played move outside the candidate list lost its grade entirely (now derived from the next position); the report's rule now follows the analysed game instead of the main window. |
| **Build** | The trainer no longer inherits the review app's caption and version resource: `icon.rc` / `appver.rc` branch on `/DGB_REVIEW_APP`, with `tools/build-trainer.ps1` as the reference trainer build. |

### 4.52.7

| Area | Change |
|---|---|
| **WebView2 isolation (fix)** | The trainer and the review program used to share one WebView2 user-data folder. Whoever started first owned `msedgewebview2.exe`, and the other one killed it on exit, leaving a window that never painted again; the review program now has its own folder and no process is terminated by hand. A failed renderer or browser process is rebuilt from the main window instead (`RecoverMainWebView`). |
| **Host hardening** | The app window only loads the built-in UI (`https://gbcalc.test/`) — any other navigation is rejected in `NavigationStarting`, so a remote page can never reach the `chrome.webview` bridge; `window.open` is marked handled, built-in DevTools are off, and the history inbox accepts only `POST /history` with a 2 MB body cap and a 5 s socket timeout. |
| **Review UI** | Detached panes (drag review analysis or history to either side, or give one a side of its own), a separate row for batch/history controls, and layout tightening for 1024×600 and 1280×720 sessions. Language switching in detached mode no longer re-opens the hidden trainer cards and squeezes the board. |
| **Themes** | Eight fresh light palettes plus a history of the last three custom themes; the custom editor works on a draft that is applied only when OK is pressed. |
| **History and report** | Import txt / tsv / csv / json / sgf, paste straight into the code box, filter by trainer history and date, multi-select, and export merged CSV or SGF. The Word report adds a per-side summary on top of the move table and win-rate chart (the estimated rating that shipped here was removed again in 4.53). |

### 4.52

| Area | Change |
|---|---|
| **Review and analyze (new app)** | A companion executable built from the same sources and UI (compiled with `/DGB_REVIEW_APP`, page opened as `?rva=1`). It keeps its own archive, so it never overwrites the main program's games. |
| **Move-by-move analysis** | Every move of a loaded game gets its own Rapfi search: analysis side (black / white / both), 0.2–100 s per move, and a start move. Asking again only fills the moves that have no result yet, so nothing is searched twice. |
| **Chart and range slider** | Win-rate and score curves sit above the board, with a draggable **range slider** below them: the last 12 moves by default, drag either end to move the boundary, drag the middle to pan the whole window (about 5 moves minimum, 225 maximum). Until you drag it, it follows the newest move. |
| **Mistake grading** | Moves are graded in seven bands by win-rate loss (good / fair / inaccuracy / mistake / blunder / severe / losing move) and marked on both the board and the chart, so it is obvious where the game collapsed. |
| **History and export** | Analysed games are collected in history and batch analysis: reopen, filter, merge into CSV / TSV / JSON, and generate a Word report straight from the pane. |
| **Draggable panes** | Review analysis and the history pane can be docked on either side or stand alone; when the window narrows they merge onto one side and split again when it widens. |

### 4.48

| Area | Change |
|---|---|
| **Stone material** | Font → stones now offers **Realistic** (default), **Jade** (layered pale tints with a glass-like sheen) and **Flat**; Realistic and Jade both cast a soft contact shadow so the stones sit on the board instead of floating. |
| **HD board** | The board canvas renders at **2x supersampling** — stone edges, move counters, grid lines and coordinates are visibly sharper on any display. Contact shadows are baked sprites, so a full repaint of ~40 stones costs well under 1 ms. |
| **Dynamic time** | New switch in the Game section (see 3.3.1): less time on trivial positions, up to +15 % on hard ones, 40 % on forced wins, with a bounded time bank. Off = exactly the configured seconds. |
| **Forced-win responsiveness** | Fixed positions that took very long while the depth display stayed at 0: the engine no longer runs 24 empty iterations after finding a mate, and `START_DEPTH` resuming is capped (24 plies max, no resume on a cold hash, no resume on a short budget). |
| **Settings look** | Option labels are sky blue — and switch to black or white automatically when the page colour is close to sky blue, so they never become unreadable. The three window-card switches gained a titled **Window cards** frame. |
| **Stone row layout** | The Font → stones row uses fixed pixel sizes with the button groups sharing the remaining width, so Medium / Large no longer overflow the window; move-counter sizes were reduced one step. |

#### 4.47

| Area | Change |
|---|---|
| **Settings window** | Now a standalone master panel: always on top, fixed 1:1.618 ratio that scales with the screen, pre-created at boot, and it minimises into its own taskbar entry. |
| **Two-way sync** | AI side, threads, hash, candidate range, analysis points, theme and language apply to every window at once. |
| **Link window** | Opening a link session no longer reshapes the main window and no longer keeps its own settings archive; link AI parameters start from the main window. |
| **Board rendering** | Lines and coordinates are device-pixel aligned, the position-code box moved under the engine log, move numbers are on by default. |

#### 4.46

| Area | Change |
|---|---|
| **Recognition parameters** | Now really take effect: if any of the five thresholds differs from its default, the strict path is used and the fallback chain no longer silently overrides your values; the fallbacks run only while every value is at its default. |
| **Background thinking** | Rebuilt on engine-native **pondering** (the same rhythm as the official bundle): on = the engine pre-computes your reply during the opponent's turn; off = it stops the moment it moves, so CPU is no longer held high while idle. |
| **Game settings** | New **style (caution)** selector with six steps (0 most aggressive … 5 most cautious, default 3) plus a **Multi-PV** row (1–8, default 3), each step explained. |
| **Analysis points** | Shared with Multi-PV and kept in sync both ways; also drives multi-point analysis, look-ahead deep search (floor lowered to 1–2) and the candidate cap of the defence scan. |
| **Engine variant** | The auto-bench used to mis-pick AVX2 as fastest; it now picks the genuinely fastest variant from measured nodes/s. |
| **Candidate de-duplication** | Moved down to the engine reply layer, so each point appears once and duplicate ranks are gone. |
| **Card grouping** | Only the Engine section (candidate range / analysis points / threads / hash) uses the dashed frame; the other sections have no frame. |
| **Localisation** | All placeholders are filled in the English UI (<code>{n}</code> / <code>{p}</code> no longer leak), and occasional lost lines in concurrent logging are fixed. |

---

## 9. Engine: Rapfi 0.44.1

The bundled engine is **Rapfi 0.44.1**, built as four instruction-set variants with clang + LTO. The source also carries the newer **mix10** NNUE architecture alongside mix9; the shipped weights are the **mix9svq** network (`model260809.bin`), and the Weights selector can fall back to the classical evaluator for speed.

| Area | What it gives |
|---|---|
| **NNUE** | **mix9** shipped (upstream VLTC vs mix8: **+29 Elo** freestyle-15, **+21 Elo** freestyle-20, **+34 Elo** standard-15, **+56 Elo** renju-15); **mix10** is in the source tree and selectable once weights are added. |
| **Instruction sets** | **AVX-VNNI** and **AVX512-VNNI** builds alongside SSE / AVX2 / AVX512; Auto picks the fastest by measured throughput. |
| **Search** | Optimised search and better scaling on multi-core machines; candidate de-duplication at the reply layer. |
| **Protocol** | `SWAPABLE` flag and the native `YXBALANCEONE` / `YXBALANCETWO` balance commands, used directly by exchange balance. |
| **Startup** | NNUE weights are decompressed at launch (several hundred ms); the host waits for the engine to speak before sending the first position. |

The `rapfi/` folder tracks the upstream source. Rapfi is distributed under **GPL-3.0** — see `rapfi/` for the licence text and full source.

---

## 10. Performance notes

* The engine runs as a **separate process** and is never pinned to specific cores — pinning it costs about 5× the nodes per second on modern hybrid CPUs.
* Recognition gets its own share of the cores and runs at high priority; it is intermittent (cell-by-cell change detection), so it uses a small fraction of one core.
* The main engine lane owns the whole transposition table; helper lanes drop to a floor value, so total hash usage equals the size you selected.
* With Background thinking off the engine no longer idles at high CPU after moving (4.46).

---

## 11. Frequently asked questions

| Symptom | Cause | Fix |
|---|---|---|
| The board is found but no stones appear | Frame is too tight, or the stones have very low contrast | Frame the board **with its border**, then try lower black/white offsets |
| Too many or too few stones of one colour | Thresholds not tuned for this theme | Use Recog Params: set the black/white offset for the grey threshold, percent for the in-cell coverage |
| Automatic dropping does nothing | The client only accepts real mouse input | Turn on **Real Click**; keep the window position fixed (the frame is geometry-locked) |
| The window is blank on start | Security software quarantined the UI package | Whitelist the install folder and reinstall |
| Antivirus flags the installer | Unsigned executable that captures the screen | Allow it, or sign the build |
| The board mirror stops following | The board moved, or the window was resized | Click **Frame Board** again |

---

## 12. Repository layout

```
host/      Win32 C++ host: board scan, recognition IPC, engine processes,
           overlay window, simulated clicks (host.cpp, engine_host.*, appver.*)
ui/        WebView2 front-end: calc.html / calc.css / calc.js / bridge.js
vision/    screen board & stone recognition (statically linked OpenCV)
core/      legacy shared engine glue, kept for reference (not loaded by 4.46)
rapfi/     Rapfi 0.44.1 search core + per-ISA build presets
           (upstream: dhbloo/rapfi, GPL-3.0)
docs/      screenshots and the printable manual used by this document
```

> The `ui/` folder is a **reading snapshot** of the shipped 4.46 front-end, not a complete build tree (the engine adapter and a few helper modules are not included). Build scripts, the UI packing tool and intermediate artefacts are intentionally not part of this repository.

The installer ships the UI as a single packed container (`calc/ui.pak`, binary-encrypted), which the host decrypts in memory before handing it to WebView2 — there is no plain HTML on disk.

---

## 13. Requirements

* Windows 10 / 11 (x64)
* [WebView2 Runtime](https://developer.microsoft.com/microsoft-edge/webview2/) (already present on Windows 11)
* No Python, no Node, no separate engine install — the installer bundles the Rapfi variants (SSE / AVX2 / AVX512 / AVX-VNNI) and the network weights

---

## 14. Building from source (reference)

Toolchain: MSVC 2022 (v143), Windows 10/11 SDK, WebView2 SDK, statically linked OpenCV.

* `host/` — Win32 host project (manifest, `appver.rc`, icon resources). The same sources build
  two products: `trainer.rc` links the trainer executable, while `icon.rc` + `appver.rc` produce
  the standalone **Review and analyze** executable (`/DGB_REVIEW_APP`, see `tools/build-review.ps1`).
* `vision/` — builds a DLL against static OpenCV; the host calls its exported functions.
* `rapfi/` — built with the CMake presets in `rapfi/`, one binary per instruction set.
* `ui/` — plain sources; the shipped build packs and encrypts them into `calc/ui.pak` with a local tool that is not part of this repository.

---

## 15. Credits & licence

* Engine: [Rapfi](https://github.com/dhbloo/rapfi) by dhbloo and contributors — the world-class Gomoku/Renju engine behind the search, the evaluation and the `YXBALANCE` opening commands. Distributed under **GPL-3.0**; see `rapfi/` for the licence text and the source.
* Vision pipeline built on **OpenCV** (Apache-2.0), statically linked.
* Document fonts: Source Han Serif / Source Han Sans, **SIL OFL 1.1**.
* Application code: provided for study and reference. Use the assistant in line with the rules of the platform you play on.
