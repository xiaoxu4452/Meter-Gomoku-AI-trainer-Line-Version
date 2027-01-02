# Momoku Bench v2 Baseline (1-Second Search Nodes)

This is a local comparison baseline, not a cross-machine performance target.
Repeat it with the same CPU power mode, compiler, flags, Hash size, and thread
count before treating a change as a regression.

## Environment

- Date: 2026-07-23
- OS: Windows 11 Home China, build 26200, x64
- CPU: AMD Ryzen AI 9 H 365 w/ Radeon 880M (10 cores / 20 logical processors)
- Power mode: energy saving disabled
- Compiler: MinGW-w64 GCC 15.2.0
- Build flags: `-std=c++20 -O3 -DNDEBUG`
- Engine configuration: 15x15, no forbidden moves, Threads=1, Hash=16 MiB

## Command

```powershell
.\scripts\run-bench.ps1 -Samples 9 -Scale 1 -SearchTimeMs 1000
```

## Median result

| Workload | Median | Observed range |
| --- | ---: | ---: |
| Position construction / eval init | 0.16 Mops/s | 0.12-0.16 |
| `make_move` + `undo` | 10.91 Mops/s | 10.81-11.03 |
| `MovePicker` generation | 50.04 Mops/s | 49.00-52.21 |
| TT probe + write | 127.67 Mops/s | 123.68-129.79 |
| Timed cold end-to-end search | 1,971,316 nodes / 1,000ms; 1.97 Mnps | 1,917,582-1,982,544 nodes |

The timed search consists of independent cleared-TT/history searches until at
least 1,000ms of active search work is accumulated; preparation/clearing is
not counted. Median active time was 1,000.1ms.

The full deterministic `bench_signature` was `0x8fa1afe739c91474`; its
timed-search component was `0x44bbb1d473ca754b` and chose `7,5`. Compare
signatures before comparing throughput.
