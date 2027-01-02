# Comparison between Windows native MinGW-w64 GCC and MSVC

Same commit: `a287e455d28084db9933a14e26a111ff3f0cc1df`. All compilation, testing and speed testing using native Windows, no WSL.

- CPU: AMD Ryzen AI 9 H 365, 10 cores/20 threads, powered on, maintaining Windows Balanced Power Scheme.
- MSVC 19.44.35221.0: Release `/O2 /Ob2 /DNDEBUG`, LTO enabled.
- MinGW-w64 GCC 15.2.0: MinGW-Builds win32/seh/ucrt rt_v13 rev0, Release `-O3 -DNDEBUG`, LTO enabled, `-static` link runtime.
- Search core native optimization is turned off on both sides; each group uses the same NNUE ISA. native selects AVX512VNNI on both sides. No PGO was used.
- Windows API is bound to logical CPU 4, and the affinity of the child processes is verified to be `0x10` one by one. The core is not exclusive; there is still normal desktop activity.
- Built-in 8 positions, depth 22, Threads=1, Hash=16 MiB, each group of 9 pairs runs alternately, and each engine is preheated once.
- Weighted CTest for all six compiler/ISA combinations is 8/8 pass. The exe import tables for all three builds of GCC were checked: no GCC/3rd party runtime DLLs, only Windows system DLLs.

| ISA | MSVC Median NPS | GCC Median NPS | Median Pair Lift | Pair Range |
|---|---:|---:|---:|---:|
| AVX512VNNI (native) | 460,440 | 616,605 | +34.22% | +23.09% ～ +43.47% |
| AVX2 | 405,955 | 427,246 | +2.69% | -9.03% ～ +10.51% |
| SSE4.1 | 247,833 | 245,393 | -1.36% | -6.22% ～ +13.93% |

All official samples are **1,303,639 nodes / `0x5f5dc2c8ce78d907`**. What is measured here is the actual search speed of each compiler Release build, not the chess power/Elo, nor does it mix WSL data from different times into the comparison.

## Original paired sample

| ISA | Rounds | Sequence | MSVC NPS | GCC NPS | Promotion |
|---|---:|---|---:|---:|---:|
| native | 1 | MSVC → GCC | 462621 | 620909 | +34.22% |
| native | 2 | GCC → MSVC | 460031 | 619619 | +34.69% |
| native | 3 | MSVC → GCC | 456435 | 592234 | +29.75% |
| native | 4 | GCC → MSVC | 462044 | 616605 | +33.45% |
| native | 5 | MSVC → GCC | 461855 | 630864 | +36.59% |
| native | 6 | GCC → MSVC | 460440 | 631844 | +37.23% |
| native | 7 | MSVC → GCC | 460630 | 601180 | +30.51% |
| native | 8 | GCC → MSVC | 412392 | 507631 | +23.09% |
| native | 9 | MSVC → GCC | 403305 | 578620 | +43.47% |
| avx2 | 1 | MSVC → GCC | 436705 | 448466 | +2.69% |
| avx2 | 2 | GCC → MSVC | 405955 | 403283 | -0.66% |
| avx2 | 3 | MSVC → GCC | 392840 | 427246 | +8.76% |
| avx2 | 4 | GCC → MSVC | 461080 | 446932 | -3.07% |
| avx2 | 5 | MSVC → GCC | 440253 | 442301 | +0.47% |
| avx2 | 6 | GCC → MSVC | 368070 | 396696 | +7.78% |
| avx2 | 7 | MSVC → GCC | 425829 | 387356 | -9.03% |
| avx2 | 8 | GCC → MSVC | 398769 | 419350 | +5.16% |
| avx2 | 9 | MSVC → GCC | 395017 | 436550 | +10.51% |
| sse | 1 | MSVC → GCC | 227678 | 231395 | +1.63% |
| sse | 2 | GCC → MSVC | 215261 | 245248 | +13.93% |
| sse | 3 | MSVC → GCC | 233954 | 245393 | +4.89% |
| sse | 4 | GCC → MSVC | 247973 | 236912 | -4.46% |
| sse | 5 | MSVC → GCC | 276020 | 258957 | -6.18% |
| sse | 6 | GCC → MSVC | 259004 | 252901 | -2.36% |
| sse | 7 | MSVC → GCC | 244666 | 268337 | +9.67% |
| sse | 8 | GCC → MSVC | 276964 | 273206 | -1.36% |
| sse | 9 | MSVC → GCC | 247833 | 232414 | -6.22% |

## Product identity

Weight SHA256: `6bc0d1b0ff8e1d857f7f412923cd458f38f1a435087c91ae71fec3676c23ef62`.

| ISA | MSVC exe SHA256 | GCC exe SHA256 |
|---|---|---|
| native | `abb36b3d95e170354525b0a68cf9b708c82af0abe99677432957ae229a37af42` | `322967b2a735c45d20421e327eebe67d19cfef25442ea3c5590b81d27fd57127` |
| avx2 | `2cca61e7411e8ad4abfecfb34ee57f4740ed43d10c015117446bbd56562f461c` | `cb222b2453cea432e88d191ba6b3710e4825547d46cb961102ba04d61e666ad3` |
| sse | `3f73cacb99b3f3bbb9488722e8f64393d93388b75e5990072abaa836671878a6` | `29180e91d54bbedf3060545abf38b0c09c326bce74d4502f6848130d9df3b09a` |

## Reproduction caliber

Use the same source code to build MSVC and MinGW Release respectively: `MOMOKU_ENABLE_IPO=ON`, `MOMOKU_ENABLE_NATIVE=OFF`, `MOMOKU_NNUE_ISA=SSE/AVX2/native`, MinGW adds `CMAKE_EXE_LINKER_FLAGS=-static`.

In Windows, first fix the Python driver to logical CPU 4 through `SetProcessAffinityMask`, and then execute `scripts/momoku_tune.py bench-ab --base <MSVC.exe> --cand <GCC.exe> --depth 22 --rounds 9 --nnue < local weight > --output < report .json>`. The affinity inherited by the child process must be checked; the current warehouse `--cpu` parameter only takes effect on Linux.

Raw JSON, affinity records, compile/CTest logs, `run_pinned.py` saved in the `.tmp/native-exp/mingw-msvc/` experiment directory of the local workspace. Different host/compiler versions require revalidation.

