# Momoku Bench v1

`momoku_bench` is a local, single-thread performance baseline. It is not a
cross-machine CI gate: compare NPS only on the same machine, power plan,
compiler, and flags. The canonical benchmark uses the same MinGW-w64 GCC/CMake toolchain
as the distributable Release engine.

The suite is deterministic and uses a fixed 15×15 no-forbidden-move fixture.
It reports medians across samples for:

- empty `Position` construction / evaluation initialization;
- incremental `make_move()` + `undo()`;
- normal `MovePicker` generation;
- TT probe + write;
- repeated cleared-TT end-to-end searches, reporting the nodes completed in
  at least the one-second default *active search* window and throughput. TT
  clearing is outside the timed window so every search remains cold without
  turning memory clearing into a search-speed result.

Build and run `momoku_bench` with CMake presets:

```bash
cmake --preset bench
cmake --build --preset bench-build -j
./build/cmake/bench/bin/release/momoku_bench
```

For cross-platform engine benchmarking and alternating A/B speed tests (`[perf]` PR gate), use `scripts/momoku_tune.py`:

```bash
python3 scripts/momoku_tune.py bench --engine <engine_bin> --depth 12 --nnue /path/to/mix9svqfreestyle_bsmix.bin.lz4
python3 scripts/momoku_tune.py bench-ab --base <base_bin> --cand <cand_bin> --rounds 9 --depth 14 --nnue /path/to/mix9svqfreestyle_bsmix.bin.lz4
```

Accepted and rejected search, NNUE, and local performance experiments are
archived in [docs/ARCHITECTURE.md](../docs/ARCHITECTURE.md) (Section 4).

The deterministic per-workload signatures and final `bench_signature` catch
accidental functional drift. Throughput is only a local performance signal;
record the compiler version, flags, CPU, and power mode alongside any baseline
result.

`baseline_v1.md` preserves the previous fixed-node measurement; `baseline_v2.md`
preserves an earlier GCC result. `baseline_v3.md` records the historical MSVC
measurements. Rebuild the baseline with the current GCC toolchain before making
a performance comparison; compiler comparison results are in
[the Windows report](../docs/benchmarks/windows-mingw.md).
