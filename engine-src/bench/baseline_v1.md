# Momoku Bench v1 Baseline (Historical Fixed-Node Search)

This is the historical fixed-100,000-node search baseline. It is retained for
reference only; use `baseline_v2.md` for the current one-second timed-search
metric.

This is a local comparison baseline, not a cross-machine performance target.
Repeat it with the same CPU power mode, compiler, flags, Hash size, and thread
count before treating a change as a regression.

## Environment

- Date: 2026-07-23
- OS: Windows 11 Home China, build 26200, x64
- CPU: AMD Ryzen AI 9 H 365 w/ Radeon 880M (10 cores / 20 logical processors)
- Compiler: MinGW-w64 GCC 15.2.0
- Build flags: `-std=c++20 -O3 -DNDEBUG`
- Engine configuration: 15×15, no forbidden moves, Threads=1, Hash=16 MiB

## Command

```powershell
.\scripts\run-bench.ps1 -Samples 9 -Scale 1 -SearchNodes 100000
```

## Median result

| Workload | Median | Observed range |
| --- | ---: | ---: |
| Position construction / eval init | 0.06 Mops/s | 0.06–0.06 |
| `make_move` + `undo` | 4.44 Mops/s | 3.99–4.60 |
| `MovePicker` generation | 20.87 Mops/s | 18.37–22.69 |
| TT probe + write | 48.48 Mops/s | 47.06–50.21 |
| Fixed-node end-to-end search | 0.68 Mnps | 0.42–0.77 |

The full deterministic `bench_signature` was `0x8fa1afe739c91474`; its
fixed-node-search component was `0x44bbb1d473ca754b` and chose `7,5`.
Compare signatures before comparing throughput.
