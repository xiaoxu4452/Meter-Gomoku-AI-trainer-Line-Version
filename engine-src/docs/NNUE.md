# NNUE Usage and Performance Optimization Guide

Momoku has a built-in **Mix9SVQ** (15×15 backgammon) double-headed NNUE inference engine transplanted and reconstructed from [Rapfi 1387d11](https://github.com/dhbloo/rapfi/tree/1387d11312190ec66665d361ff07a7c70221b78a/Rapfi/eval) (the supporting LZ4 source code is from the same upstream version, and the license is retained with the source code). It also provides situation value evaluation (Value Head) and candidate point a priori sorting (Policy Head). This document covers the construction and running configuration of NNUE, Linux transparent large page memory control, core inference optimization architecture, and performance analysis and verification specifications.

---

## 1. Quickly get started and build presets

All CMake presets statically compile and link NNUE by default, and no longer distinguish between "NNUE build" and "non-NNUE build"; when the weight is not loaded after the engine is started or `NNUEFile` is set to `<internal>`, classic chess evaluation is automatically used.

### 1. Select the command set default (`MOMOKU_NNUE_ISA`)

NNUE adopts an ISA-independent operator backend architecture: CMake compiles only a single native backend file (zero SIMDe dependency) according to `MOMOKU_NNUE_ISA`. During compilation, [cmake/nnue_isa_probe.cpp](../cmake/nnue_isa_probe.cpp) checks the native instruction set macro with each backend header `#error` guard to avoid silently returning scalar/software simulation. All backends maintain **0 ULP bit-for-bit consistency** for Value Head and Policy Head.

| `MOMOKU_NNUE_ISA` | Backend files | Linux / Windows defaults | Core dot product instructions / features | Applicable platforms |
|---|---|---|---|---|
| `SSE` | `backend_sse41.cpp` | `linux-release` / `release` | SSE4.1 (`pmaddubsw` + `pmaddwd`) | Universal x86-64 distribution default |
| `AVX2` | `backend_avx2.cpp` | `linux-nnue-avx2` / `nnue-avx2` | AVX2 + FMA, zero permute `crelu`/`dot2` | Mainstream x86-64 CPU after 2013 |
| `AVX2VNNI` | `backend_avx2.cpp` | `linux-nnue-avx2vnni` / `native` | 256-bit AVX-VNNI (`vpdpbusd`) + prebias | Intel Alder/Raptor/Arrow Lake、AMD Zen 5 |
| `AVX2VNNIINT8` | `backend_avx2.cpp` | `linux-nnue-avx2vnniint8` / `native` | 256-bit signed 8-bit dot product (`vpdpbssd`) | Intel Arrow Lake and other CPUs that support AVX-VNNI-INT8 |
| `AVX512` | `backend_avx512.cpp` | `linux-nnue-avx512` / `native` | AVX-512 F/BW/DQ, Fusion `starBlockFused`, 16-ZMM Resident Policy | AVX-512 CPU without VNNI |
| `AVX512VNNI` | `backend_avx512.cpp` | `linux-nnue-avx512vnni` / `native` | 512-bit AVX-512 VNNI (`vpdpbusd`) + VL | Intel Xeon Ice/Sapphire/Granite Rapids、AMD Zen 4/5 |
| `NEON` | `backend_neon.cpp` | `linux-nnue-neon` / `native` | ARMv8.0 native NEON (`sqdmulh` convolution fast path, `ChunkSize=2` `vmull+vmlal+vpadalq`, `ChunkSize=1` `smlal` Policy) | Universal 64-bit ARM (Raspberry Pi 4/5, old Android/Apple ARM64) |
| `NEON_DOTPROD` | `backend_neon.cpp` | `linux-nnue-neon-dotprod` / `native` | ARMv8.2-A DotProd (index `vdotq_laneq_s32` / `sdot`, tile-major continuous weight) | Apple Silicon M1, ARM Cortex-A55/A76+/Graviton2+, mainstream Android |
| `NEON_I8MM` | `backend_neon.cpp` | `linux-nnue-neon-i8mm` / `native` | ARMv8.2-A DotProd + I8MM (2×8×8×2 `vmmlaq_s32` / `smmla` 4-way StarBlock) | ARM Neoverse-N2/V1/V2 (Etian 710 / Graviton3+), Apple M2+/Snapdragon 8 Gen2+ |
| `SCALAR` | `backend_scalar.cpp` | `-DMOMOKU_NNUE_ISA=SCALAR` | Pure C++20 reference implementation and cross-backend single test Oracle | SIMD-free environment (including old browser WASM cover) / cross-backend truth value comparison |
| `WASM_SIMD` | `backend_wasm.cpp` | Emscripten (`-DMOMOKU_NNUE_ISA=WASM_SIMD`) | Native WebAssembly SIMD128 (`-msimd128`), 2-way `starBlock4` + Policy | Browser universal WASM (Chrome/Edge/Firefox/Safari) |
| `WASM_SIMD_RELAXED` | `backend_wasm.cpp` | Emscripten (`-DMOMOKU_NNUE_ISA=WASM_SIMD_RELAXED`) | WebAssembly Relaxed SIMD (`i32x4.relaxed_dot_i8x16_i7x16_add_s`) | Chrome 114+ / Edge / Firefox 145+ High Speed ​​WASM |
| `native` | Automatic selection | `linux-native` / `native` | Automatically detect the highest available x86-64 or ARM64 backend based on the current host | For local use only, do not distribute to outsiders |

> Windows uses MinGW-w64 GCC + Ninja uniformly (see [Build and Run](BUILD.md) for details), and do not use the `linux-*` preset on Windows.

### 2. Load weights during runtime

Dynamically load local Mix9SVQ weights through UCI `setoption` (the warehouse does not have built-in nor automatically download weights):

```text
uci
setoption name NNUEFile value /path/to/mix9svqfreestyle_bsmix.bin.lz4
isready
bench 12
```

- Fallback to classic chess pattern evaluation: `setoption name NNUEFile value <internal>` (or `default`).
- Switching weights automatically clears the replacement table and search history, and increments internal `generation` to allow each worker thread to rebuild the evaluator as needed.
- When using `verify` / `match` / `spsa` / `review-pr` of `scripts/momoku_tune.py`, you can set the environment variable `MOMOKU_NNUE_WEIGHT=/path/to/mix9svqfreestyle_bsmix.bin.lz4` to avoid repeatedly passing `--nnue`; note that **`bench` and `bench-ab` will not automatically read this environment variable**, and `--nnue "$MOMOKU_NNUE_WEIGHT"` must be passed in explicitly (otherwise the classic evaluation will be measured).

---

## 2. Linux transparent huge pages (`NNUEHugePages`) and memory management

The NNUE runtime contains two types of large blocks of memory:

1. **Shared weight `Weight`** (shared by the whole process, about 18 MiB): includes single-line mapping table `mapping`, convolution weight and Value/Policy MLP weight;
2. **Per-thread evaluator `Evaluator`** (`thread_local`, object size `sizeof(Evaluator)` is about 6.47 MiB; when taking the Linux large page path, press 2 MiB to round up the application **8 MiB**): includes black and white dual-view `Accumulator` state stack and persistent `deltaConv` buffer.

Under Linux, dTLB missing can be significantly reduced by aligning `posix_memalign` by 2 MiB and calling `madvise(..., MADV_HUGEPAGE)`; however, in a multi-threaded high concurrency (such as `Threads=16`) scenario, if each thread's `Evaluator` is forced to be aligned by 2 MiB and apply for THP, it will cause the actual resident memory (RSS) to expand.

Therefore the engine provides UCI options **`NNUEHugePages`** (`auto` / `on` / `off`, default **`auto`**):

| `NNUEHugePages` | Shared `Weight` THP | Per thread `Evaluator` THP | Applicable scenarios |
|---|---|---|---|
| **`auto` (default)** | Enabled | Only enabled when `Threads <= 1`; `Threads > 1` automatically shuts down | Taking into account both single-threaded (Fishtest/regular single-core game) throughput and multi-threaded RSS control |
| `on` | Enable | Forced enablement of all threads | Dedicated machine with sufficient memory and pursuit of multi-threaded extreme throughput |
| `off` | No active request | No active request | Strictly limit memory usage or avoid actively triggering THP (if the system policy is `always`, the actual page size is still determined by the kernel) |

### Linux THP measured RSS comparison (`Hash=16 MiB`, `depth 10`, `AVX512VNNI`)

Actual measurement in Linux `transparent_hugepage/enabled = [madvise]` environment (AMD Ryzen AI 9 H 365 / WSL2):

| Configuration | `Threads=1` `VmRSS` / `AnonHugePages` | `Threads=16` `VmRSS` / `AnonHugePages` |
|---|---|---|
| `master` (no huge pages) | 39.27 MiB / 16.00 MiB | 54.34 MiB / 16.00 MiB |
| `NNUEHugePages=auto` (default) | 46.67 MiB / 42.00 MiB | **53.45–54.28 MiB** / 34.00 MiB |
| `NNUEHugePages=off` | 39.42 MiB / 16.00 MiB | **53.71 MiB** / 16.00 MiB |
| `NNUEHugePages=on` | 46.93 MiB / 42.00 MiB | 172.61 MiB / 162.00 MiB |

- **Implementation details**:
- `src/nnue.cpp` only holds the keep-alive shared weight of `std::shared_ptr<const Weight> activeWeight` and will no longer allocate additional idle `Evaluator` instances;
- When switching `NNUEHugePages`, clone the new allocation directly based on the loaded weight in the memory without re-reading the disk path to avoid operation interruption caused by file movement/deletion;
- Execute `madvise(..., MADV_NOHUGEPAGE)` before releasing large page memory to avoid residual large page marks when glibc reuses VMA, ensuring that setting `NNUEFile` first and then setting `Threads=16` has consistent low RSS with the reverse setting;
- `madvise` large page paths are automatically disabled under ASan builds. This option takes effect safely under Windows/macOS but there is no `madvise` call.
- Before reproducing the RSS data in the above table, please confirm that the output of `/sys/kernel/mm/transparent_hugepage/enabled` contains the literal **`[madvise]`** (square brackets mark the currently effective policy, such as `always [madvise] never`; even if `[never]` is currently selected by the system, `madvise` without square brackets will still appear in the output text).

---

## 3. Search interaction parameters

The interaction between NNUE and the search tree is managed uniformly by [src/search_params.h](../src/search_params.h), which can be viewed with `tuneparams` and adjusted with `setoption`:

| Parameters | Function description |
|---|---|
| `NNUEValueScale` | NNUE Value Head output score scaling ratio (relative to pruning threshold and Aspiration window) |
| `NNUEPolicyWeight` | The sorting weight of NNUE Policy Head in `MovePicker` (full master search depth is enabled, while driving Policy-LMR and shallow policy pruning) |

For search layer parameter tuning principles and SPSA process, see [Tuning Guide](TUNING_GUIDE.md).

---

## 4. Code map and core reasoning optimization architecture

### 1. Code module layout

```text
src/nnue.h, src/nnue.cpp # Thread-level Evaluator, dual-view incremental prefix synchronization, activeWeight and large page strategy
src/nnue/backend.h # Platform-independent 6-operator contract, 15×15 geometry table and cross-architecture shared data structure
src/nnue/network.h, network.cpp # Weight structure, Value/Policy entry forwarding, LargePageDeleter (zero SIMD macro)
src/nnue/weights.cpp # Weight streaming loading, weak reference caching and backend::preprocessWeights call
src/nnue/weight_stream.h/.cpp # Streaming LZ4 frame decompression (eliminates ~13 MiB load peak memory)
src/nnue/nnue_accumulator.h/.cpp # Four-directional single-line encoding, ray state collection and operator scheduling (zero SIMD macro)
src/nnue/backends/backend_scalar.cpp # Pure C++20 reference backend + cross-backend single test Oracle
src/nnue/backends/backend_sse41.cpp # x86-64 native SSSE3/SSE4.1 backend (128-bit XMM)
src/nnue/backends/backend_avx2.cpp # x86-64 native AVX2/FMA/AVX-VNNI/AVX-VNNI-INT8 backend (256-bit YMM)
src/nnue/backends/backend_avx512.cpp # x86-64 native AVX-512 F/BW/DQ/VNNI/VL backend (512-bit ZMM)
src/nnue/backends/backend_neon.cpp # ARM64 native NEON / DotProd / I8MM backend (32×128-bit Q register)
src/nnue/backends/backend_wasm.cpp # WebAssembly native SIMD128 & Relaxed SIMD backend (128-bit v128)
```

### 2. Implemented core performance optimization mechanism

Momoku's NNUE inference link has been optimized through a series of strict NFC (`bench` node number and signature are consistent bit by bit), covering three levels of memory, accumulator and SIMD microarchitecture:

1. **Load option weight preprocessing and sign offset folding** (`weights.cpp` / `backends/backend_*.cpp`):
- Each backend independently completes the weight layout transformation adapted to the microkernel of this architecture in `preprocessWeights()`: AVX2/AVX-512 directly pre-folds `crelu`/`dot2` zero permute rearrangement and dynamic Policy packaging rearrangement into the weight (completely eliminating the inference period `vpermq`/`vpermd`);
- On `AVX512VNNI` / `AVX2VNNI`, prefold the `XOR 0x80` offset of unsigned input and signed weight into `bias`, so that the core multiply-accumulate loop directly uses a single `vpdpbusd` to complete 4 groups of 8-bit multiply-accumulates; `AVX2VNNIINT8` directly uses signed `vpdpbssd`.
2. **Linux transparent huge pages and single-line table prefetch** (`network.h` / `nnue_accumulator.cpp`):
- Use 2 MiB alignment + `MADV_HUGEPAGE` for shared `Weight` (and single-threaded `Evaluator`) to reduce dTLB misses;
- Prefetch the weight cache line corresponding to `mapping_index` before updating the single-line feature of `Accumulator::move` to cover up the random table lookup delay.
3. **Four-ray distance staggered update with SIMD `valueSum` replication** (`nnue_accumulator.cpp` / `backends/backend_*.cpp`):
- When the stone is dropped, it affects a total of 40 single-line grids with a distance of 1–5 in 4 directions (horizontal, vertical, main/secondary diagonal); the cycle is changed to a staggered update based on the distance to the outer layer and the four-direction inner layer, reducing the overlap of the 3×3 `deltaConv` receptive field of two adjacent updates with the 5×5 `valueSum` bucket (among all reachable update pairs, the number of pairs in which 3×3 overlap occurs in consecutive updates is 5,707 down to 2,669 / 6,295) to alleviate Store-to-Load Forwarding blocking in out-of-order execution;
- `valueSum` snapshot when version stack is pushed uses explicit SIMD vector copy instead.
4. **5×5 grouped registered `commit + valueSum`, persistent `deltaConv` and on-demand `global` aggregation** (`backend.h` / `backends/backend_*.cpp`):
- Divide the 15×15 chessboard into 3×3 into a total of 9 5×5 space blocks, press `TouchedGroupMasks` to directly accumulate `deltaConv` in the vector register and update the corresponding `valueSum` bucket synchronously;
- `deltaConv`, as a persistent member of `Accumulator`, is cleared in place after reading, eliminating the need for all `memset` of `move` each time;
- The `global` 9-group summary is reduced on demand when delayed to `evalValueHead` / `evalPolicyHead`, and is not repeatedly maintained on the high-frequency `move/undo` path.
5. **`linearBatch`, `starBlock` and Policy Head microkernels customized by backend** (`backends/backend_*.cpp`):
- Each ISA backend independently designs the blocking strategy based on the real number of physical registers and instruction throughput: `AVX-512` uses 16-ZMM to combine `starBlockFused` and 2-tile (`16+17`) register-resident Policy Head + 4-way transposition reduction; `AVX2VNNI` uses 4-way `starBlock4` and 4-way Policy; non-VNNI `AVX2` uses 2-way `starBlock4`; `SSE4.1` maintains single-channel `starBlock` + 2-way Policy to avoid register overflow; `ARM64 NEON` uses 32 128-bit registers to achieve precise `sqdmulh` deep convolution fast path (a single instruction in `maxFeat < 8192` is equivalent to replacing 3 `smull+smull2+uzp2`, and automatic precise fallback is performed when crossing the boundary), tile-major Continuous weight layout, fusion `up2 + dot2U7I8` with `starBlockFused`, `NEON` level `ChunkSize=2` `vmull+vmlal+vpadalq` (5.33 MACs/op), `NEON_DOTPROD` index `sdot`, `NEON_I8MM` 4-way `smmla` and `ChunkSize=1` `smlal` Policy;
- All backends adopt an identical IEEE-754 reduction tree for 16-channel Policy floating point and enable `-ffp-contract=off`, guaranteeing that `SCALAR` / `SSE4.1` / `AVX2*` / `AVX512*` / `NEON*` / `WASM_SIMD*` outputs are bit-for-bit identical.
6. **GCC native 32-bit vector accumulator `AccOp`** (`backends/backend_{sse41,avx2,avx512}.cpp`):
- GCC treats `__m512i`/`__m256i`/`__m128i` as 64-bit vector mode (`V8DI`/`V4DI`/`V2DI`) by default. When `vpdpbusd`, `vpmaddwd` and `vpaddd` appear alternately, it is easy to trigger a large number of mode conversion copies and stack overflow;
- Introduce the native 32-bit `vector_size` accumulator type under GCC: VNNI paths use signed `int32_t` vectors, non-VNNI x86 (`AVX2`/`SSE4.1`/`AVX512`) paths use unsigned `uint32_t` vectors (to avoid 32-bit signed wraparound false positives under `-fsanitize=undefined`), disassembly verification can put the hot loop inside 14–30 redundant register copies and 2 stack overflows were completely cleared.

### 3. Measured performance reference

The following is the median NPS gain reference of the above optimization stack (relative to `master` `b53088c`, all keeping the number of `bench --depth 20` nodes `489174` and signature `0x2f5c50ea7e50b2b4` strictly consistent) on different platforms in 9 rounds of pairing `bench-ab`:

| Platforms and Compilers | `AVX512VNNI` | `AVX2VNNI` | `AVX2VNNIINT8` | `AVX2` | `SSE4.1` |
|---|---|---|---|---|---|
| Intel Xeon 6982P-C（Linux, GCC 13） | `+12.46%` | `+14.62%` | — | `+7.63%` | `+5.75%` |
| Intel Core Ultra 7 270K Plus（WSL2, GCC 15.2） | — | `+12.78%` | `+9.32%` | `+9.70%` | `+6.06%` |
| AMD Ryzen AI 9 H 365（WSL2, GCC 13.3） | `+9.72%` | — | — | — | — |

ARM64 native backend actual measurement reference (ARM Neoverse-N2/Alibaba Cloud Yitian 710, Ubuntu 26.04, GCC 15.2.0 + LTO, bundled core `cpu=0`, `bench --depth 18`, node number `86175` and signature `0x3df72cc92186621d` are consistent bit by bit across all backends 0 ULP):

| Backend gear | Median NPS (`depth 18`) | Relative to `SCALAR` acceleration | Relative to the first version of NEON optimization income (9 rounds of matching) |
|---|---|---|---|
| `SCALAR` | `~67.6k nps` | `1.00×` | — |
| `NEON`（ARMv8.0） | `124.9k nps` | **`+84.22%`（1.84×）** | **`+15.21%`**（`sqdmulh` + `ChunkSize=2` `vmull+vmlal+vpadalq`） |
| `NEON_DOTPROD` | `205.8k nps` | **`+201.47%` (3.01×)** | **`+18.61%`** (`sqdmulh` + tile-major + fusion `up2+dot2` + `starBlockFused`) |
| `NEON_I8MM` | `209.9k nps` | **`+206.56%` (3.07×)** | **`+17.40%`** (same as above + 2×8×8×2 `smmla` 16B input expansion) |

---

## 5. Performance verification, analysis methods and pit avoidance records

### 1. Standard verification and analysis commands

Any NNUE `[perf]` modifications must meet **Zero Functional Change (NFC)** and pass ASan/UBSan with paired speed gates:

```bash
export MOMOKU_NNUE_WEIGHT=/path/to/mix9svqfreestyle_bsmix.bin.lz4

# 1. Build and generate base verify report on clean baseline worktree
git worktree add /tmp/momoku-base origin/master
python3 scripts/momoku_tune.py verify --worktree /tmp/momoku-base --preset linux-nnue-avx2 --output /tmp/base-verify.json

# 2. Candidate branch construction + full unit test + protocol test + ASan/UBSan
python3 scripts/momoku_tune.py verify --preset linux-nnue-avx2 --asan --output /tmp/cand-verify.json

# 3. Alternating core-binding paired speed measurement (9 rounds, requires non_functional_identical == true and median gain >= +1.5%)
python3 scripts/momoku_tune.py bench-ab \
  --base /tmp/momoku-base/build/cmake/linux-nnue-avx2/bin/release/momok_0.0.9_nnue_release \
  --cand build/cmake/linux-nnue-avx2/bin/release/momok_0.0.9_nnue_release \
  --nnue "$MOMOKU_NNUE_WEIGHT" \
  --rounds 9 --depth 20 --cpu 0 --output /tmp/bench_ab.json

# 4. PR access control
python3 scripts/momoku_tune.py pr-check \
  --base-ref origin/master \
  --base-verify-report /tmp/base-verify.json \
  --verify-report /tmp/cand-verify.json \
  --bench-ab-report /tmp/bench_ab.json
```

It is recommended to use `perf` + disassembly cross-validation to locate NNUE hot instructions and register overflows under Linux:

```bash
perf record -F 999 --call-graph dwarf -- \
  ./build/cmake/linux-nnue-avx2/bin/release/momok_0.0.9_nnue_release bench 18 "$MOMOKU_NNUE_WEIGHT"
perf report --no-children --stdio | head -n 40
objdump -d -C ./build/cmake/linux-nnue-avx2/bin/release/momok_0.0.9_nnue_release | grep -A 80 "linearBatch"
```

### 2. Negative optimization directions that have been excluded from actual testing (do not try again)

The following directions have been tested and verified to have negative returns or lower than the single PR `+1.5%` threshold in a multi-ISA environment, and are recorded here for subsequent optimization reference (see [ARCHITECTURE.md Section 4] (ARCHITECTURE.md) for a complete list of pitfall avoidances for the search layer and local micro-benchmarks):

- **NNZ 4-byte zero block skip (`value_l1`/`l2`/`policy_l2`) and `oldCb == newCb` ray skip**: All-zero 4B blocks account for only 5%–9.9% of the measured Mix9SVQ activation value, and the proportion of single-line encoding hits `oldCb == newCb` after the move is 0.0%. The branch overhead directly offsets the computational savings.
- **Non-VNNI `AVX2` / `SSE4.1` enable 4-way `starBlock4`**: Limited by 16 XMM/YMM registers and non-VNNI multiplication and addition intermediate temporary values, 4-way will trigger severe stack overflow, measured `AVX2 -4.68%`, `SSE4.1 -8.43%` (so `AVX2` only retains 2-way, `SSE4.1` maintains single-way).
- **`commit` introduces `cellsBuf[25]` secondary collection + `mapSum` 4-ahead prefetch**: Additional buffering of read, write and prefetch instructions increases front-end pressure, measured on `AVX512VNNI -1.12%`.
- **`evaluatePolicy` local minor changes (LUT + `MaxAccRegs=24` + `batch8/2` + `_MM_TRANSPOSE4_PS`)**: In the actual measurement of `bench 20` in the default configuration (`NNUEPolicyMinDepth = 1`), `evaluatePolicy` is only calling the internal nodes of the candidate moves, and the overall time-consuming proportion is still significantly lower than that of the high-frequency incremental accumulator and `evaluateValue`. The full set of superposition is only `+0.63%–+1.08%`, which does not reach the single PR `+1.5%` threshold and increased maintenance complexity.
