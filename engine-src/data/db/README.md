# Freestyle 15×15 Swap1 YXDB Opening Database

`freestyle15_swap1_kg24.db` is a compact LZ4-compressed Yixin/Rapfi-compatible (YXDB) opening book focused exclusively on the **Freestyle 15×15 Swap1 balance boundary** and its balanced follow-up continuations (Plies 1–10). Obvious one-sided openings and instant-win/instant-loss deviations are intentionally excluded so the engine relies on normal search for trivial positions while getting high-precision Swap1 boundary decisions and opening continuations from the book.

## Summary

| Field | Value |
|---|---|
| File | `data/db/freestyle15_swap1_kg24.db` (`39,335` bytes, LZ4) |
| Rule / Board | Freestyle 15×15 (`RULE_FREESTYLE`) |
| Unique D4-Canonical Records | `2,571` (Plies 1–10, zero duplicates, zero illegal/pre-five boards) |
| Teacher Model | KataGomo `katagomo_b24c256h8tflrs` (`gomoku20261004`, 24-block RoPE Transformer, 8-symmetry MCTS) |
| Hybrid Triage & Mate Audit | Momoku `0.0.9` + Rapfi Mix9SVQ NNUE (`mix9svqfreestyle_bsmix.bin.lz4`) |
| Total Retained MCTS Visits | `44,854,286` visits across all 2,571 entries |
| Value Calibration | Side-to-move centipawns `cp = round(260 * ln(p / (1 - p)))`, `bound = exact` |
| Depth Calibration | Stored full-ply depth `18–30` mapped monotonically from visit count (`>=200k -> 30`, `>=100k -> 26`, `>=50k -> 24`, `>=30k -> 22`, `>=18k -> 20`, `>=10k -> 18`) |

## Ply-1 Swap1 Balance Boundary (D4-Canonical)

All 36 D4-canonical Ply-1 squares (`0 <= x <= y <= 7`) were scanned with KataGomo `b24c256h8tflrs` (8-sym MCTS). The 31 clearly one-sided squares (`W_wr <= 6.8%` or `>= 89.3%`) are omitted from the book. The 5 boundary squares below were evaluated at `300k–400k` visits (`FASTCUDA INT8`, RTX 4090) and independently cross-verified at `100k` visits using the official KataGomo `CUDA FP16` backend (`cuBLAS + cuDNN`):

| Canonical Ply-1 | Coord | `FASTCUDA INT8` (300k–400k v) | Official `CUDA FP16` (100k v) | Diff | Swap1 Decision | Top White Reply |
|---|---|---:|---:|---:|---|---|
| `(2,3)` | `C4` | `22.68%` (`-319 cp`) | `23.30%` (`-310 cp`) | `+0.62%` | **SWAP** | `E6` (`4,5`) |
| `(1,6)` | `B7` | `49.65%` (`-4 cp`) | `49.31%` (`-7 cp`) | `-0.34%` | **SWAP** | `E7` (`4,6`) |
| `(1,5)` | `B6` | `49.84%` (`-2 cp`) | `49.84%` (`-2 cp`) | `-0.01%` | **SWAP** | `E7` (`4,6`) |
| `(1,7)` / `(7,1)` | `B8` | `50.67%` (`+7 cp`) | `51.46%` (`+15 cp`) | `+0.79%` | **KEEP** | `E8` (`4,7`) / `(7,4)` |
| `(1,4)` | `B5` | `67.09%` (`+185 cp`) | `67.53%` (`+190 cp`) | `+0.44%` | **KEEP** | `E5` (`4,4`) |

All 5 boundary roots agree 100% on both the Swap/Keep direction and the best White reply between `FASTCUDA INT8` and official `CUDA FP16`.

## Coverage Breakdown

- **By Ply**: Ply 1 (`5`), Ply 2 (`20`), Ply 3 (`86`), Ply 4 (`204`), Ply 5 (`406`), Ply 6 (`299`), Ply 7 (`475`), Ply 8 (`500`), Ply 9 (`540`), Ply 10 (`36`).
- **By Root Branch**: `(1,5)` (`1,315`), `(1,4)` (`580`), `(1,7)` (`419`, mirror-symmetric), `(1,6)` (`248`), `(2,3)` (`9`, shallow Ply 1–3).

## Usage in Momoku

Relative paths for `DatabaseFile` resolve from the engine's current working directory (run from the repository root or pass an absolute path). Enable `swapable` on `go` (or `setoption name Swapable value true`) to trigger Ply-1 Swap1 decisions:

```text
setoption name DatabaseFile value data/db/freestyle15_swap1_kg24.db
setoption name DatabaseReadonly value true
setoption name DatabaseBookMinDepth value 16
dbinfo
position startpos moves 2,3
go depth 12 swapable
```

Expected response on `(2,3)`: instant `bestmove swap` at 0 search nodes.
