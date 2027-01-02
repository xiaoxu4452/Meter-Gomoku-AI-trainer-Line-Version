<p align="center">
  <img src="docs/assets/momoku.png" width="144" height="144" alt="Momoku gray-and-white kitten icon">
</p>
<h1 align="center">Momoku</h1>
<p align="center">15×15 Gomoku search engine (Freestyle / Standard / Renju)</p>
<p align="center">
<a href="docs/BUILD.md">Build and run</a> ·
<a href="docs/PROTOCOL.md"> engine protocol </a> ·
<a href="docs/NNUE.md">NNUE Guide</a> ·
<a href="docs/TUNING_GUIDE.md"> Tuning and Verification</a> ·
<a href="docs/CLUSTER.md"> cluster evaluation </a>
</p>

Momoku is written in C++20 and communicates with the board interface or game program through standard input and output. Search supports classic position evaluation and Rapfi Mix9SVQ NNUE, which can analyze the best moves and subsequent changes in a given position.


## Online experience (Web version)

Open **[https://mglyn.github.io/momoku](https://mglyn.github.io/momoku)** directly to run the complete Momoku engine locally in the browser (no need to download and install, supports desktop and mobile browsers):

- **Native WebAssembly Acceleration**: Automatically enable WASM SIMD128 / Relaxed SIMD and multi-threading (`SharedArrayBuffer`, up to 32 cores), and automatically pull and locally cache Mix9SVQ NNUE weights.
- **Analysis and Gameplay**: Supports free analysis (Multi-PV real-time candidates, complete change preview, winning rate trend), human-machine game (black/white/AI mutual fighting), Swap1 one-hand exchange, and game record import, export and link sharing.

## Chess Power Evolution

Under the condition of fixing the same official `Mix9SVQ` NNUE weight and single thread (`Threads=1`, `Hash=64 MiB`, `20+0.2` real clock, `AVX512VNNI + LTO`), **Freestyle (no banned hands)** and **Renju (with banned hands)** each execute 7,200 rounds (total **14,400 rounds, 0 failures / 0 timeouts**). UHO balanced opening library full round-robin competition, competing with **`Rapfi master` (`1387d11`)** on the same stage:

- **Freestyle (no banned hands)**: The current main line (PR #163) has a cumulative improvement of **`+244.6 Elo`** compared to `PR #36`, leading **`Rapfi master` `+115.3 Elo`** (direct confrontation **`+110.7 ± 19.1 Elo`**, winning rate `65.42%`);
- **Renju (with banned hands)**: The current main line (PR #163) has a cumulative improvement of **`+35.4 Elo`** compared to `PR #118`, leading **`Rapfi master` `+131.7 Elo`** (direct confrontation **`+122.0 ± 13.3 Elo`**, winning rate `66.88%`).

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/elo_progression_dark.svg">
    <source media="(prefers-color-scheme: light)" srcset="docs/assets/elo_progression_light.svg">
    <img src="docs/assets/elo_progression_light.svg" alt="Momoku single-thread Freestyle and Renju Elo progression vs Rapfi master 1387d11 over 14,400 games: Freestyle +115.3 Elo, Renju +131.7 Elo" width="100%">
  </picture>
</p>

<details>
<summary> View Freestyle vs. Renju complete round robin data (Bradley-Terry MLE · 14,400 games · 0 glitches) </summary>

### Freestyle (Unlimited · 6 engines full cycle · 7,200 rounds · 2,400 rounds/engine)

| Milestones / Engine | Commit | Major Changes | Relative Rapfi Elo (±95% CI) | Relative Mainline Elo | Head-to-Head vs Rapfi | Overall Win Rate (W / D / L) |
|---|---|---|---:|---:|---:|---:|
| **PR #163** `v05-pr163` | `b7e8cc5` | `1/8-ply` fractional depth + PV TT-lag IIR + history LMR + clock SPSA | **`+115.3 ± 14.7`** | **`+0.0`** | **`+110.7 ± 19.1`** (`65.42%`) | **`62.21%`** (`959 / 1068 / 373`) |
| **PR #146** `v04-pr146` | `d4aa856` | Shallow Strategy Clipping + Ineffective Defense LMR + near-B4 Stretch + Fused Tiled SIMD | `+112.9 ± 14.7` | `-2.4` | `+107.5 ± 18.2` (`65.00%`) | `61.83%` (`959 / 1050 / 391`) |
| **PR #105** `v03-pr105` | `d14f426` | Four-three Counter Defense + Hot Path Speed ​​Boost + Dual Range Candidates + Deep Linear RFP | `+100.1 ± 14.6` | `-15.1` | `+106.7 ± 18.4` (`64.90%`) | `59.81%` (`912 / 1047 / 441`) |
| **PR #64** `v02-pr64` | `3469174` | `candCol[16]` + `cutNode` fix + 28-param SPSA + grouped commit + defensive history | `+28.9 ± 14.4` | `-86.3` | `+26.1 ± 19.4` (`53.75%`) | `48.27%` (`664 / 989 / 747`) |
| **Rapfi** `master` | `1387d11` | Official benchmark (same model `mix9svqfreestyle_bsmix.bin.lz4`, `AVX512VNNI + LTO`) | **`0.0 ± 14.5`** | `-115.3` | — | `43.58%` (`532 / 1028 / 840`) |
| **PR #36** `v01-pr36` | `646e70d` | Full depth NNUE Policy + 2D LMR + SE/Multi-Cut + SIMD speedup | `-129.4 ± 16.3` | `-244.6` | `-122.9 ± 20.7` (`33.02%`) | `24.29%` (`189 / 788 / 1423`) |

### Renju (With restraint · 4 engines full cycle · 7,200 rounds · 3,600 rounds/engine)

| Milestones / Engine | Commit | Major Changes | Relative Rapfi Elo (±95% CI) | Relative Mainline Elo | Head-to-Head vs Rapfi | Overall Win Rate (W / D / L) |
|---|---|---|---:|---:|---:|---:|
| **PR #163** `r03-pr163` | `b7e8cc5` | Renju Fishtest SPSA (12 parameters double green) + `1/8-ply` floating point depth + sub-layer mechanism | **`+131.7 ± 11.6`** | **`+0.0`** | **`+122.0 ± 13.3`** (`66.88%`) | **`58.14%`** (`1406 / 1374 / 820`) |
| **PR #146** `r02-pr146` | `d4aa856` | Shallow Strategy Clipping + Ineffective Defense LMR + near-B4 Stretch + Fused Tiled SIMD | `+123.1 ± 11.6` | `-8.7` | `+129.0 ± 14.0` (`67.75%`) | `56.53%` (`1344 / 1382 / 874`) |
| **PR #118** `r01-pr118` | `16bef73` | Native Renju forbidden engine + black and white dual weight Mix9SVQ reasoning | `+96.4 ± 11.5` | `-35.4` | `+100.0 ± 13.5` (`64.00%`) | `51.54%` (`1167 / 1377 / 1056`) |
| **Rapfi** `master` | `1387d11` | Official benchmark (same model `mix9svqrenju_bs15_black/white`, `AVX512VNNI + LTO`) | **`0.0 ± 12.0`** | `-131.7` | — | `33.79%` (`609 / 1215 / 1776`) |

> Evaluation parameters: Freestyle 15 full cycles × 240 color-changing pairs = 3,600 pairs / 7,200 games (21.9 minutes); Renju 6 full cycles × 600 color-changing pairs = 3,600 pairs / 7,200 games (44.6 minutes) · Real clock `20+0.2` · `Hash=64 MiB` · `Threads=1` · Reserve the UHO balanced opening library (`ltc_uho_freestyle` / `ltc_uho_renju`) · The same official Mix9SVQ weight · `AVX512VNNI + LTO` · **0 faults / 0 timeout decisions** throughout the process. Note: For an earlier evolution of the static baseline (PR #24 → PR #105, `+602.8 Elo`), see [Architecture and Optimization History](docs/ARCHITECTURE.md).

</details>

## Participate and contribute

Human contributors and Coding Agents are welcome to participate in the optimization of search algorithms, NNUE operators, time management, web interfaces and test infrastructure.

- **Architecture, Code Map and Pitfall Avoidance**: First check [Architecture and Optimization History](docs/ARCHITECTURE.md) (including module division, evolution history and complete falsified solution files) to avoid repeated verification of eliminated ideas.
- **Build, Tuning and Verification**: For the Linux/Windows MinGW/WASM build method, see [Build and Run](docs/BUILD.md), for the optimization direction, SPRT/SPSA verification, ruling rules and submission specifications, see [Tuning and Verification Guide](docs/TUNING_GUIDE.md), for multi-machine evaluation, see [Distributed Cluster Guide](docs/CLUSTER.md).
- **Coding Agent Entry**: Directly follow [AGENTS.md](AGENTS.md), and can complete end-to-end compilation, benchmarking, SPRT competition, auditing and PR report generation through the zero-dependency CLI [scripts/momoku_tune.py](scripts/momoku_tune.py).
- **Feedback**: Open a GitHub Issue or Pull Request for bug reports and development discussion.

## Open Source Agreement and Acknowledgments

Momoku is released under [GPL-3.0-only](LICENSE) (when redistributing binary or derivative versions, please follow the agreement to provide source code and retain the copyright and license statement). Search and tuning are borrowed from [Stockfish](https://github.com/official-stockfish/Stockfish), and NNUE inference is transplanted from [Rapfi](https://github.com/dhbloo/rapfi).
