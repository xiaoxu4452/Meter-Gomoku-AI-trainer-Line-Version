// SPDX-License-Identifier: GPL-3.0-only
//
// Copyright (C) 2024-2026 Momoku contributors
//
// This file is part of Momoku.

// Native WebAssembly SIMD128 (+ optional Relaxed SIMD) Mix9SVQ NNUE backend (zero SIMDe).
// Preserves exact bit-identical integer and IEEE-754 float results across x86 and ARM64 hosts.

#include "../backend.h"

#if !defined(__wasm_simd128__)
#error "backend_wasm.cpp requires WebAssembly SIMD128 (-msimd128)"
#endif
#if defined(USE_WASM_SIMD_RELAXED) && !defined(__wasm_relaxed_simd__)
#error "USE_WASM_SIMD_RELAXED requires -mrelaxed-simd"
#endif

#include <wasm_simd128.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>

namespace Momoku::NNUE::backend {
namespace {

#define NNUE_FORCE_INLINE inline __attribute__((always_inline))
#define NNUE_NOINLINE __attribute__((noinline))

#if defined(USE_WASM_SIMD_RELAXED)
constexpr bool HasRelaxedDot = true;
#else
constexpr bool HasRelaxedDot = false;
#endif

// Under Relaxed SIMD, all unsigned u7 layers and prebiased-64 StarBlock down layers use
// ChunkSize=4 via wasm_i32x4_relaxed_dot_i8x16_i7x16_add (lowering to single-instruction
// vpdpbusd on AVX-VNNI x86 and sdot on ARM64); standard SIMD128 uses ChunkSize=2
// (pre-widened int16 + wasm_i32x4_dot_i16x8).
constexpr int ActiveChunkSize = HasRelaxedDot ? 4 : 2;

NNUE_FORCE_INLINE v128_t mulhi16Ext(v128_t a, v128_t b) {
	const v128_t lo = wasm_i32x4_extmul_low_i16x8(a, b);
	const v128_t hi = wasm_i32x4_extmul_high_i16x8(a, b);
	return wasm_i16x8_shuffle(lo, hi, 1, 3, 5, 7, 9, 11, 13, 15);
}

NNUE_FORCE_INLINE v128_t dot2U7I8Pair(const int8_t* u7, const int8_t* i8) {
#if defined(USE_WASM_SIMD_RELAXED)
	return wasm_i16x8_relaxed_dot_i8x16_i7x16(wasm_v128_load(i8), wasm_v128_load(u7));
#else
	const v128_t s0 = wasm_i32x4_dot_i16x8(wasm_u16x8_load8x8(u7 + 0), wasm_i16x8_load8x8(i8 + 0));
	const v128_t s1 = wasm_i32x4_dot_i16x8(wasm_u16x8_load8x8(u7 + 8), wasm_i16x8_load8x8(i8 + 8));
	return wasm_i16x8_narrow_i32x4(s0, s1);
#endif
}

#if defined(USE_WASM_SIMD_RELAXED)
// Preserve wasm_i32x4_relaxed_dot_i8x16_i7x16_add so V8/SpiderMonkey/JSC lower directly
// to single-instruction vpdpbusd (Intel 12th+ Gen / AMD Zen 5) and sdot (ARM64).
NNUE_FORCE_INLINE void dot4U7I8Accum(v128_t& acc, v128_t u7, v128_t i8) {
	acc = wasm_i32x4_relaxed_dot_i8x16_i7x16_add(i8, u7, acc);
}
#endif

NNUE_FORCE_INLINE void dot2I16Accum(v128_t& acc, v128_t a, v128_t b) {
	acc = wasm_i32x4_add(acc, wasm_i32x4_dot_i16x8(a, b));
}

template <int Size, bool SignedInput> NNUE_FORCE_INLINE void widenI8ToI16(int16_t out[Size], const int8_t in[Size]) {
	static_assert(Size % 8 == 0);
	for (int i = 0; i < Size; i += 8) {
		const v128_t v = SignedInput ? wasm_i16x8_load8x8(in + i) : wasm_u16x8_load8x8(in + i);
		wasm_v128_store(out + i, v);
	}
}

// Pack row-major [OutSize][InSize] weights into sequential tile-major layout:
// for each output tile of TileOut rows, store all input chunks of ChunkSize bytes contiguously.
template <int OutSize, int InSize, int TileOut, int ChunkSize> void transposeTiles(int8_t weight[OutSize * InSize]) {
	static_assert(OutSize % TileOut == 0 && InSize % ChunkSize == 0);
	constexpr int NumTiles = OutSize / TileOut;
	constexpr int NumChunks = InSize / ChunkSize;
	int8_t scrambled[OutSize * InSize];
	for (int tile = 0; tile < NumTiles; ++tile) {
		for (int chunk = 0; chunk < NumChunks; ++chunk) {
			for (int to = 0; to < TileOut; ++to) {
				const int o = tile * TileOut + to;
				const int dst = ((tile * NumChunks + chunk) * TileOut + to) * ChunkSize;
				const int src = o * InSize + chunk * ChunkSize;
				std::memcpy(scrambled + dst, weight + src, ChunkSize);
			}
		}
	}
	std::memcpy(weight, scrambled, sizeof(scrambled));
}

// Reorder policy L2 [528][64] into 16 full tiles of 32 outputs + 1 tail tile of 16 bias outputs.
template <int InSize, int ChunkSize>
void transposePolicyL2Tiles(int8_t weight[(PolicyPWConvDim * PolicyDim + PolicyPWConvDim) * InSize]) {
	constexpr int OutSize = PolicyPWConvDim * PolicyDim + PolicyPWConvDim; // 528
	constexpr int MainOut = PolicyPWConvDim * PolicyDim;				   // 512 = 16 * 32
	constexpr int TailOut = PolicyPWConvDim;							   // 16
	constexpr int TileOut = 32;
	constexpr int NumChunks = InSize / ChunkSize;
	int8_t scrambled[OutSize * InSize];
	for (int tile = 0; tile < MainOut / TileOut; ++tile) {
		for (int chunk = 0; chunk < NumChunks; ++chunk) {
			for (int to = 0; to < TileOut; ++to) {
				const int o = tile * TileOut + to;
				const int dst = ((tile * NumChunks + chunk) * TileOut + to) * ChunkSize;
				const int src = o * InSize + chunk * ChunkSize;
				std::memcpy(scrambled + dst, weight + src, ChunkSize);
			}
		}
	}
	constexpr int TailBase = MainOut * InSize;
	for (int chunk = 0; chunk < NumChunks; ++chunk) {
		for (int to = 0; to < TailOut; ++to) {
			const int o = MainOut + to;
			const int dst = TailBase + (chunk * TailOut + to) * ChunkSize;
			const int src = o * InSize + chunk * ChunkSize;
			std::memcpy(scrambled + dst, weight + src, ChunkSize);
		}
	}
	std::memcpy(weight, scrambled, sizeof(scrambled));
}

template <int DynOut, int DynIn, int ChunkSize, int HyperIn>
void transposeDynamicWeightRows(int8_t* weight, int32_t* bias) {
	using Row = std::array<int8_t, HyperIn>;
	Row rowScrambled[DynOut * DynIn];
	int32_t biasScrambled[DynOut * DynIn];
	for (int i = 0; i < DynOut * DynIn; ++i) {
		const int offset = i % ChunkSize;
		const int idxChunk = i / ChunkSize;
		const int colChunk = idxChunk % (DynIn / ChunkSize);
		const int rowChunk = i / DynIn;
		const int dstIdx = (colChunk * DynOut + rowChunk) * ChunkSize + offset;
		std::memcpy(&rowScrambled[dstIdx], weight + i * HyperIn, sizeof(Row));
		biasScrambled[dstIdx] = bias[i];
	}
	for (int i = 0; i < DynOut * DynIn; ++i) {
		std::memcpy(weight + i * HyperIn, &rowScrambled[i], sizeof(Row));
		bias[i] = biasScrambled[i];
	}
}

#if defined(USE_WASM_SIMD_RELAXED)
// Fold -64 * row_sum(weight) into bias (modular uint32 wrap for INT32_MIN/INT32_MAX exactness)
// so signed StarBlock down inputs ds in [-64, +63] shift cleanly into u7 = (ds + 64) in [0, 127],
// unlocking 4-way relaxed dot products with sparse +-128 correction for out-of-range lanes (<0.5%).
template <int OutSize, int InSize>
void foldSignedPrebias64(const int8_t weight[OutSize * InSize], int32_t bias[OutSize]) {
	for (int o = 0; o < OutSize; ++o) {
		uint32_t rowSum = 0;
		for (int k = 0; k < InSize; ++k)
			rowSum += static_cast<uint32_t>(static_cast<int32_t>(weight[o * InSize + k]));
		bias[o] = static_cast<int32_t>(static_cast<uint32_t>(bias[o]) - rowSum * 64u);
	}
}
#endif

template <int Shift, bool NoReLU>
NNUE_FORCE_INLINE v128_t pack4I32ToI8(v128_t v0, v128_t v1, v128_t v2, v128_t v3, v128_t zero) {
	v128_t p01 = wasm_i16x8_narrow_i32x4(v0, v1);
	v128_t p23 = wasm_i16x8_narrow_i32x4(v2, v3);
	if constexpr (Shift > 0) {
		p01 = wasm_i16x8_shr(p01, Shift);
		p23 = wasm_i16x8_shr(p23, Shift);
	}
	v128_t res = wasm_i8x16_narrow_i16x8(p01, p23);
	if constexpr (!NoReLU)
		res = wasm_i8x16_max(res, zero);
	return res;
}

template <int Shift, bool NoReLU> NNUE_FORCE_INLINE v128_t pack2I32ToI8Lo64(v128_t v0, v128_t v1, v128_t zero) {
	v128_t p01 = wasm_i16x8_narrow_i32x4(v0, v1);
	if constexpr (Shift > 0)
		p01 = wasm_i16x8_shr(p01, Shift);
	v128_t res = wasm_i8x16_narrow_i16x8(p01, p01);
	if constexpr (!NoReLU)
		res = wasm_i8x16_max(res, zero);
	return res;
}

template <int Size, int Shift, bool NoReLU>
NNUE_FORCE_INLINE void creluI32ToI8(int8_t out[Size], const int32_t in[Size]) {
	static_assert(Size % 16 == 0);
	const v128_t zero = wasm_i32x4_splat(0);
	for (int i = 0; i < Size; i += 16) {
		const v128_t res = pack4I32ToI8<Shift, NoReLU>(wasm_v128_load(in + i + 0), wasm_v128_load(in + i + 4),
													   wasm_v128_load(in + i + 8), wasm_v128_load(in + i + 12), zero);
		wasm_v128_store(out + i, res);
	}
}

#if !defined(USE_WASM_SIMD_RELAXED)
template <int OutSize>
NNUE_FORCE_INLINE void dot2U7I8ToI16(int16_t out[OutSize], const int8_t u7[OutSize * 2], const int8_t i8[OutSize * 2]) {
	static_assert(OutSize % 8 == 0);
	const v128_t lo8 = wasm_i16x8_splat(-128);
	const v128_t hi8 = wasm_i16x8_splat(127);
	for (int i = 0; i < OutSize; i += 8) {
		const v128_t d = wasm_i16x8_shr(dot2U7I8Pair(u7 + 2 * i, i8 + 2 * i), 7);
		wasm_v128_store(out + i, wasm_i16x8_min(wasm_i16x8_max(d, lo8), hi8));
	}
}
#endif

#if defined(USE_WASM_SIMD_RELAXED)
// Accumulate one 64-byte input block across 32 outputs strictly in SSA registers (8 acc regs ->
// zero V8 TurboFan stack spills on 16-XMM x86-64).
NNUE_FORCE_INLINE void accum64BlockInReg(v128_t& a0, v128_t& a1, v128_t& a2, v128_t& a3, v128_t& a4, v128_t& a5,
										 v128_t& a6, v128_t& a7, const int8_t* inBlk, const int8_t* wp) {
	for (int i = 0; i < 16; ++i) {
		const v128_t in0 = wasm_v128_load32_splat(inBlk + i * 4);
		dot4U7I8Accum(a0, in0, wasm_v128_load(wp + 0));
		dot4U7I8Accum(a1, in0, wasm_v128_load(wp + 16));
		dot4U7I8Accum(a2, in0, wasm_v128_load(wp + 32));
		dot4U7I8Accum(a3, in0, wasm_v128_load(wp + 48));
		dot4U7I8Accum(a4, in0, wasm_v128_load(wp + 64));
		dot4U7I8Accum(a5, in0, wasm_v128_load(wp + 80));
		dot4U7I8Accum(a6, in0, wasm_v128_load(wp + 96));
		dot4U7I8Accum(a7, in0, wasm_v128_load(wp + 112));
		wp += 128;
	}
}
#endif

#if !defined(USE_WASM_SIMD_RELAXED)
template <int OutSize, int InSize, int Shift, bool NoReLU>
NNUE_NOINLINE void linearI16Crelu(int8_t out[OutSize], const int16_t in16[InSize],
								  const int8_t weight[OutSize * InSize], const int32_t bias[OutSize]) {
	static_assert(OutSize % 32 == 0 && InSize % 2 == 0);
	constexpr int NumChunks = InSize / 2;
	constexpr int NumTiles = OutSize / 32;
	const v128_t zero = wasm_i32x4_splat(0);

	for (int tile = 0; tile < NumTiles; ++tile) {
		v128_t a0 = wasm_v128_load(bias + tile * 32 + 0);
		v128_t a1 = wasm_v128_load(bias + tile * 32 + 4);
		v128_t a2 = wasm_v128_load(bias + tile * 32 + 8);
		v128_t a3 = wasm_v128_load(bias + tile * 32 + 12);
		v128_t a4 = wasm_v128_load(bias + tile * 32 + 16);
		v128_t a5 = wasm_v128_load(bias + tile * 32 + 20);
		v128_t a6 = wasm_v128_load(bias + tile * 32 + 24);
		v128_t a7 = wasm_v128_load(bias + tile * 32 + 28);

		const int8_t* wp = weight + tile * 32 * InSize;
		for (int i = 0; i < NumChunks; ++i) {
			const v128_t in0 = wasm_v128_load32_splat(in16 + i * 2);
			dot2I16Accum(a0, in0, wasm_i16x8_load8x8(wp + 0));
			dot2I16Accum(a1, in0, wasm_i16x8_load8x8(wp + 8));
			dot2I16Accum(a2, in0, wasm_i16x8_load8x8(wp + 16));
			dot2I16Accum(a3, in0, wasm_i16x8_load8x8(wp + 24));
			dot2I16Accum(a4, in0, wasm_i16x8_load8x8(wp + 32));
			dot2I16Accum(a5, in0, wasm_i16x8_load8x8(wp + 40));
			dot2I16Accum(a6, in0, wasm_i16x8_load8x8(wp + 48));
			dot2I16Accum(a7, in0, wasm_i16x8_load8x8(wp + 56));
			wp += 64;
		}

		wasm_v128_store(out + tile * 32 + 0, pack4I32ToI8<Shift, NoReLU>(a0, a1, a2, a3, zero));
		wasm_v128_store(out + tile * 32 + 16, pack4I32ToI8<Shift, NoReLU>(a4, a5, a6, a7, zero));
	}
}

template <int OutSize, int InSize, int Shift, bool NoReLU>
NNUE_NOINLINE void linearI16CreluBatch4(int8_t* out0, int8_t* out1, int8_t* out2, int8_t* out3, const int16_t* in0Ptr,
										const int16_t* in1Ptr, const int16_t* in2Ptr, const int16_t* in3Ptr,
										const int8_t weight[OutSize * InSize], const int32_t bias[OutSize]) {
	static_assert(OutSize % 8 == 0 && InSize % 2 == 0);
	constexpr int NumChunks = InSize / 2;
	constexpr int NumTiles = OutSize / 8;
	const v128_t zero = wasm_i32x4_splat(0);

	for (int tile = 0; tile < NumTiles; ++tile) {
		v128_t a0 = wasm_v128_load(bias + tile * 8 + 0);
		v128_t a1 = wasm_v128_load(bias + tile * 8 + 4);
		v128_t b0 = a0, b1 = a1;
		v128_t c0 = a0, c1 = a1;
		v128_t d0 = a0, d1 = a1;

		const int8_t* wp = weight + tile * 8 * InSize;
		for (int i = 0; i < NumChunks; ++i) {
			const v128_t x0 = wasm_v128_load32_splat(in0Ptr + i * 2);
			const v128_t x1 = wasm_v128_load32_splat(in1Ptr + i * 2);
			const v128_t x2 = wasm_v128_load32_splat(in2Ptr + i * 2);
			const v128_t x3 = wasm_v128_load32_splat(in3Ptr + i * 2);
			const v128_t w0 = wasm_i16x8_load8x8(wp + 0);
			dot2I16Accum(a0, x0, w0);
			dot2I16Accum(b0, x1, w0);
			dot2I16Accum(c0, x2, w0);
			dot2I16Accum(d0, x3, w0);
			const v128_t w1 = wasm_i16x8_load8x8(wp + 8);
			dot2I16Accum(a1, x0, w1);
			dot2I16Accum(b1, x1, w1);
			dot2I16Accum(c1, x2, w1);
			dot2I16Accum(d1, x3, w1);
			wp += 16;
		}

		wasm_v128_store64_lane(out0 + tile * 8, pack2I32ToI8Lo64<Shift, NoReLU>(a0, a1, zero), 0);
		wasm_v128_store64_lane(out1 + tile * 8, pack2I32ToI8Lo64<Shift, NoReLU>(b0, b1, zero), 0);
		wasm_v128_store64_lane(out2 + tile * 8, pack2I32ToI8Lo64<Shift, NoReLU>(c0, c1, zero), 0);
		wasm_v128_store64_lane(out3 + tile * 8, pack2I32ToI8Lo64<Shift, NoReLU>(d0, d1, zero), 0);
	}
}
#endif

template <int OutSize, int InSize, int Shift, bool NoReLU>
NNUE_NOINLINE void linearU7Crelu(int8_t out[OutSize], const int8_t in[InSize], const int8_t weight[OutSize * InSize],
								 const int32_t bias[OutSize]) {
	static_assert(OutSize % 32 == 0 && InSize % 64 == 0);
#if defined(USE_WASM_SIMD_RELAXED)
	constexpr int NumTiles = OutSize / 32;
	constexpr int NumBlocks = InSize / 64;
	const v128_t zero = wasm_i32x4_splat(0);

	for (int tile = 0; tile < NumTiles; ++tile) {
		v128_t a0 = wasm_v128_load(bias + tile * 32 + 0);
		v128_t a1 = wasm_v128_load(bias + tile * 32 + 4);
		v128_t a2 = wasm_v128_load(bias + tile * 32 + 8);
		v128_t a3 = wasm_v128_load(bias + tile * 32 + 12);
		v128_t a4 = wasm_v128_load(bias + tile * 32 + 16);
		v128_t a5 = wasm_v128_load(bias + tile * 32 + 20);
		v128_t a6 = wasm_v128_load(bias + tile * 32 + 24);
		v128_t a7 = wasm_v128_load(bias + tile * 32 + 28);

		const int8_t* wTile = weight + tile * 32 * InSize;
		for (int b = 0; b < NumBlocks; ++b)
			accum64BlockInReg(a0, a1, a2, a3, a4, a5, a6, a7, in + b * 64, wTile + b * 64 * 32);

		wasm_v128_store(out + tile * 32 + 0, pack4I32ToI8<Shift, NoReLU>(a0, a1, a2, a3, zero));
		wasm_v128_store(out + tile * 32 + 16, pack4I32ToI8<Shift, NoReLU>(a4, a5, a6, a7, zero));
	}
#else
	alignas(16) int16_t in16[InSize];
	widenI8ToI16<InSize, false>(in16, in);
	linearI16Crelu<OutSize, InSize, Shift, NoReLU>(out, in16, weight, bias);
#endif
}

#if defined(USE_WASM_SIMD_RELAXED)
// 4-sample batched linear sharing each loaded weight vector across 4 samples (8 acc + 2 weights
// + 1 input = 11 XMM live -> zero V8 TurboFan stack spills).
template <int OutSize, int InSize, int Shift, bool NoReLU>
NNUE_NOINLINE void linearU7CreluBatch4Relaxed(int8_t* out0, int8_t* out1, int8_t* out2, int8_t* out3,
											  const int8_t* in0Ptr, const int8_t* in1Ptr, const int8_t* in2Ptr,
											  const int8_t* in3Ptr, const int8_t weight[OutSize * InSize],
											  const int32_t bias[OutSize]) {
	static_assert(OutSize % 8 == 0 && InSize == 64);
	constexpr int NumTiles = OutSize / 8;
	const v128_t zero = wasm_i32x4_splat(0);

	for (int tile = 0; tile < NumTiles; ++tile) {
		v128_t a0 = wasm_v128_load(bias + tile * 8 + 0);
		v128_t a1 = wasm_v128_load(bias + tile * 8 + 4);
		v128_t b0 = a0, b1 = a1;
		v128_t c0 = a0, c1 = a1;
		v128_t d0 = a0, d1 = a1;
		const int8_t* wp = weight + tile * 8 * InSize;

		for (int i = 0; i < 16; ++i) {
			const v128_t w0 = wasm_v128_load(wp + 0);
			const v128_t w1 = wasm_v128_load(wp + 16);
			wp += 32;
			const v128_t x0 = wasm_v128_load32_splat(in0Ptr + i * 4);
			dot4U7I8Accum(a0, x0, w0);
			dot4U7I8Accum(a1, x0, w1);
			const v128_t x1 = wasm_v128_load32_splat(in1Ptr + i * 4);
			dot4U7I8Accum(b0, x1, w0);
			dot4U7I8Accum(b1, x1, w1);
			const v128_t x2 = wasm_v128_load32_splat(in2Ptr + i * 4);
			dot4U7I8Accum(c0, x2, w0);
			dot4U7I8Accum(c1, x2, w1);
			const v128_t x3 = wasm_v128_load32_splat(in3Ptr + i * 4);
			dot4U7I8Accum(d0, x3, w0);
			dot4U7I8Accum(d1, x3, w1);
		}

		wasm_v128_store64_lane(out0 + tile * 8, pack2I32ToI8Lo64<Shift, NoReLU>(a0, a1, zero), 0);
		wasm_v128_store64_lane(out1 + tile * 8, pack2I32ToI8Lo64<Shift, NoReLU>(b0, b1, zero), 0);
		wasm_v128_store64_lane(out2 + tile * 8, pack2I32ToI8Lo64<Shift, NoReLU>(c0, c1, zero), 0);
		wasm_v128_store64_lane(out3 + tile * 8, pack2I32ToI8Lo64<Shift, NoReLU>(d0, d1, zero), 0);
	}
}

__attribute__((noinline, cold)) void applySparseCorr1x32(v128_t& a0, v128_t& a1, v128_t& a2, v128_t& a3, v128_t& a4,
														 v128_t& a5, v128_t& a6, v128_t& a7,
														 const int8_t cPos[ValueDim], const int8_t cNeg[ValueDim],
														 uint32_t chunkMask, const int8_t* wTile) {
	const v128_t zero = wasm_i32x4_splat(0);
	v128_t cp[8] = {zero, zero, zero, zero, zero, zero, zero, zero};
	v128_t cn[8] = {zero, zero, zero, zero, zero, zero, zero, zero};
	while (chunkMask) {
		const int ci = std::countr_zero(chunkMask);
		chunkMask &= chunkMask - 1;
		const v128_t vp = wasm_v128_load32_splat(cPos + ci * 4);
		const v128_t vn = wasm_v128_load32_splat(cNeg + ci * 4);
		const int8_t* wp = wTile + ci * 128;
		for (int t = 0; t < 8; ++t) {
			const v128_t wt = wasm_v128_load(wp + t * 16);
			dot4U7I8Accum(cp[t], vp, wt);
			dot4U7I8Accum(cn[t], vn, wt);
		}
	}
	v128_t* outAcc[8] = {&a0, &a1, &a2, &a3, &a4, &a5, &a6, &a7};
	for (int t = 0; t < 8; ++t)
		*outAcc[t] = wasm_i32x4_add(*outAcc[t], wasm_i32x4_shl(wasm_i32x4_sub(cp[t], cn[t]), 7));
}

__attribute__((noinline, cold)) void applySparseCorr4x8(v128_t& a0, v128_t& a1, v128_t& b0, v128_t& b1, v128_t& c0,
														v128_t& c1, v128_t& d0, v128_t& d1,
														const int8_t cPos[4][ValueDim], const int8_t cNeg[4][ValueDim],
														const uint32_t chunkMask[4], const int8_t* wTile) {
	const v128_t zero = wasm_i32x4_splat(0);
	v128_t* acc0[4] = {&a0, &b0, &c0, &d0};
	v128_t* acc1[4] = {&a1, &b1, &c1, &d1};
	for (int k = 0; k < 4; ++k) {
		uint32_t m = chunkMask[k];
		if (!m)
			continue;
		v128_t cp0 = zero, cp1 = zero, cn0 = zero, cn1 = zero;
		while (m) {
			const int ci = std::countr_zero(m);
			m &= m - 1;
			const v128_t vp = wasm_v128_load32_splat(cPos[k] + ci * 4);
			const v128_t vn = wasm_v128_load32_splat(cNeg[k] + ci * 4);
			const int8_t* wp = wTile + ci * 32;
			const v128_t w0 = wasm_v128_load(wp + 0);
			const v128_t w1 = wasm_v128_load(wp + 16);
			dot4U7I8Accum(cp0, vp, w0);
			dot4U7I8Accum(cn0, vn, w0);
			dot4U7I8Accum(cp1, vp, w1);
			dot4U7I8Accum(cn1, vn, w1);
		}
		*acc0[k] = wasm_i32x4_add(*acc0[k], wasm_i32x4_shl(wasm_i32x4_sub(cp0, cn0), 7));
		*acc1[k] = wasm_i32x4_add(*acc1[k], wasm_i32x4_shl(wasm_i32x4_sub(cp1, cn1), 7));
	}
}

NNUE_NOINLINE void dot2U7I8Prebias64(int8_t dotsum[ValueDim], int8_t cPos[ValueDim], int8_t cNeg[ValueDim],
									 uint32_t& chunkMask, const int8_t u7[ValueDim * 2],
									 const int8_t i8[ValueDim * 2]) {
	static_assert(ValueDim == 64);
	const v128_t bias64 = wasm_i8x16_splat(64);
	const v128_t mask7f = wasm_i8x16_splat(0x7f);
	uint32_t cm = 0;
	for (int g = 0; g < 4; ++g) {
		const v128_t d0 = wasm_i16x8_shr(dot2U7I8Pair(u7 + g * 32 + 0, i8 + g * 32 + 0), 7);
		const v128_t d1 = wasm_i16x8_shr(dot2U7I8Pair(u7 + g * 32 + 16, i8 + g * 32 + 16), 7);
		const v128_t ds = wasm_i8x16_narrow_i16x8(d0, d1);
		const v128_t sh = wasm_i8x16_add(ds, bias64);
		wasm_v128_store(dotsum + g * 16, wasm_v128_and(sh, mask7f));
		const uint32_t m16 = static_cast<uint32_t>(wasm_i8x16_bitmask(sh));
		if (__builtin_expect(m16 != 0, 0)) {
			const uint32_t cm4 = (((m16 & 0x000Fu) != 0) ? 1u : 0u) | (((m16 & 0x00F0u) != 0) ? 2u : 0u) |
								 (((m16 & 0x0F00u) != 0) ? 4u : 0u) | (((m16 & 0xF000u) != 0) ? 8u : 0u);
			cm |= (cm4 << (g * 4));
			const v128_t zero = wasm_i32x4_splat(0);
			const v128_t one8 = wasm_i8x16_splat(1);
			const v128_t badMask = wasm_i8x16_lt(sh, zero);
			const v128_t dsNegMask = wasm_i8x16_lt(ds, zero);
			wasm_v128_store(cNeg + g * 16, wasm_v128_and(wasm_v128_and(badMask, dsNegMask), one8));
			wasm_v128_store(cPos + g * 16, wasm_v128_and(wasm_v128_andnot(badMask, dsNegMask), one8));
		}
	}
	chunkMask = cm;
}

NNUE_NOINLINE void linearPrebias64DownBatch4(int8_t* out0, int8_t* out1, int8_t* out2, int8_t* out3,
											 const int8_t dotsum[4][ValueDim], const int8_t cPos[4][ValueDim],
											 const int8_t cNeg[4][ValueDim], const uint32_t chunkMask[4],
											 const int8_t weight[ValueDim * ValueDim], const int32_t bias[ValueDim]) {
	static_assert(ValueDim == 64);
	const v128_t zero = wasm_i32x4_splat(0);
	const uint32_t anyCorr = chunkMask[0] | chunkMask[1] | chunkMask[2] | chunkMask[3];

	for (int tile = 0; tile < 8; ++tile) {
		v128_t a0 = wasm_v128_load(bias + tile * 8 + 0);
		v128_t a1 = wasm_v128_load(bias + tile * 8 + 4);
		v128_t b0 = a0, b1 = a1;
		v128_t c0 = a0, c1 = a1;
		v128_t d0 = a0, d1 = a1;

		const int8_t* wTile = weight + tile * 8 * ValueDim;
		const int8_t* wp = wTile;
		for (int i = 0; i < ValueDim / 4; ++i) {
			const v128_t w0 = wasm_v128_load(wp + 0);
			const v128_t w1 = wasm_v128_load(wp + 16);
			wp += 32;
			const v128_t x0 = wasm_v128_load32_splat(dotsum[0] + i * 4);
			dot4U7I8Accum(a0, x0, w0);
			dot4U7I8Accum(a1, x0, w1);
			const v128_t x1 = wasm_v128_load32_splat(dotsum[1] + i * 4);
			dot4U7I8Accum(b0, x1, w0);
			dot4U7I8Accum(b1, x1, w1);
			const v128_t x2 = wasm_v128_load32_splat(dotsum[2] + i * 4);
			dot4U7I8Accum(c0, x2, w0);
			dot4U7I8Accum(c1, x2, w1);
			const v128_t x3 = wasm_v128_load32_splat(dotsum[3] + i * 4);
			dot4U7I8Accum(d0, x3, w0);
			dot4U7I8Accum(d1, x3, w1);
		}
		if (__builtin_expect(anyCorr != 0, 0))
			applySparseCorr4x8(a0, a1, b0, b1, c0, c1, d0, d1, cPos, cNeg, chunkMask, wTile);

		wasm_v128_store64_lane(out0 + tile * 8, pack2I32ToI8Lo64<7, false>(a0, a1, zero), 0);
		wasm_v128_store64_lane(out1 + tile * 8, pack2I32ToI8Lo64<7, false>(b0, b1, zero), 0);
		wasm_v128_store64_lane(out2 + tile * 8, pack2I32ToI8Lo64<7, false>(c0, c1, zero), 0);
		wasm_v128_store64_lane(out3 + tile * 8, pack2I32ToI8Lo64<7, false>(d0, d1, zero), 0);
	}
}
#endif

inline void linearI8Out4(int32_t out[4], const int8_t in[ValueDim], const int8_t weight[4 * ValueDim],
						 const int32_t bias[4]) {
	v128_t s0 = wasm_i32x4_splat(0);
	v128_t s1 = s0, s2 = s0, s3 = s0;
#if defined(USE_WASM_SIMD_RELAXED)
	for (int j = 0; j < ValueDim; j += 16) {
		const v128_t inv = wasm_v128_load(in + j);
		dot4U7I8Accum(s0, inv, wasm_v128_load(weight + 0 * ValueDim + j));
		dot4U7I8Accum(s1, inv, wasm_v128_load(weight + 1 * ValueDim + j));
		dot4U7I8Accum(s2, inv, wasm_v128_load(weight + 2 * ValueDim + j));
		dot4U7I8Accum(s3, inv, wasm_v128_load(weight + 3 * ValueDim + j));
	}
#else
	for (int j = 0; j < ValueDim; j += 8) {
		const v128_t inv = wasm_u16x8_load8x8(in + j);
		dot2I16Accum(s0, inv, wasm_i16x8_load8x8(weight + 0 * ValueDim + j));
		dot2I16Accum(s1, inv, wasm_i16x8_load8x8(weight + 1 * ValueDim + j));
		dot2I16Accum(s2, inv, wasm_i16x8_load8x8(weight + 2 * ValueDim + j));
		dot2I16Accum(s3, inv, wasm_i16x8_load8x8(weight + 3 * ValueDim + j));
	}
#endif
	const v128_t t0 = wasm_i32x4_shuffle(s0, s1, 0, 4, 2, 6);
	const v128_t t1 = wasm_i32x4_shuffle(s0, s1, 1, 5, 3, 7);
	const v128_t t2 = wasm_i32x4_shuffle(s2, s3, 0, 4, 2, 6);
	const v128_t t3 = wasm_i32x4_shuffle(s2, s3, 1, 5, 3, 7);
	const v128_t p01 = wasm_i32x4_add(t0, t1);
	const v128_t p23 = wasm_i32x4_add(t2, t3);
	const v128_t lo = wasm_i32x4_shuffle(p01, p23, 0, 1, 4, 5);
	const v128_t hi = wasm_i32x4_shuffle(p01, p23, 2, 3, 6, 7);
	const v128_t res = wasm_i32x4_add(wasm_i32x4_add(lo, hi), wasm_v128_load(bias));
	wasm_v128_store(out, res);
}

template <int OutSize, int InSize>
void starBlock(int8_t out[OutSize], const int8_t in[InSize], const StarBlockWeight<OutSize, InSize>& w) {
	static_assert(OutSize == ValueDim && InSize == FeatureDim);
	alignas(16) int8_t up1[OutSize * 2];
	alignas(16) int8_t up2[OutSize * 2];

#if defined(USE_WASM_SIMD_RELAXED)
	linearU7Crelu<OutSize * 2, InSize, 7, false>(up1, in, w.value_corner_up1.weight, w.value_corner_up1.bias);
	linearU7Crelu<OutSize * 2, InSize, 7, true>(up2, in, w.value_corner_up2.weight, w.value_corner_up2.bias);

	alignas(16) int8_t dotsum[OutSize];
	alignas(16) int8_t cPos[OutSize];
	alignas(16) int8_t cNeg[OutSize];
	uint32_t chunkMask = 0;
	dot2U7I8Prebias64(dotsum, cPos, cNeg, chunkMask, up1, up2);

	const v128_t zero = wasm_i32x4_splat(0);
	for (int tile = 0; tile < 2; ++tile) {
		v128_t a0 = wasm_v128_load(w.value_corner_down.bias + tile * 32 + 0);
		v128_t a1 = wasm_v128_load(w.value_corner_down.bias + tile * 32 + 4);
		v128_t a2 = wasm_v128_load(w.value_corner_down.bias + tile * 32 + 8);
		v128_t a3 = wasm_v128_load(w.value_corner_down.bias + tile * 32 + 12);
		v128_t a4 = wasm_v128_load(w.value_corner_down.bias + tile * 32 + 16);
		v128_t a5 = wasm_v128_load(w.value_corner_down.bias + tile * 32 + 20);
		v128_t a6 = wasm_v128_load(w.value_corner_down.bias + tile * 32 + 24);
		v128_t a7 = wasm_v128_load(w.value_corner_down.bias + tile * 32 + 28);
		const int8_t* wTile = w.value_corner_down.weight + tile * 32 * OutSize;
		accum64BlockInReg(a0, a1, a2, a3, a4, a5, a6, a7, dotsum, wTile);
		if (__builtin_expect(chunkMask != 0, 0))
			applySparseCorr1x32(a0, a1, a2, a3, a4, a5, a6, a7, cPos, cNeg, chunkMask, wTile);
		wasm_v128_store(out + tile * 32 + 0, pack4I32ToI8<7, false>(a0, a1, a2, a3, zero));
		wasm_v128_store(out + tile * 32 + 16, pack4I32ToI8<7, false>(a4, a5, a6, a7, zero));
	}
#else
	alignas(16) int16_t in16[InSize];
	widenI8ToI16<InSize, false>(in16, in);
	linearI16Crelu<OutSize * 2, InSize, 7, false>(up1, in16, w.value_corner_up1.weight, w.value_corner_up1.bias);
	linearI16Crelu<OutSize * 2, InSize, 7, true>(up2, in16, w.value_corner_up2.weight, w.value_corner_up2.bias);
	alignas(16) int16_t dotsum16[OutSize];
	dot2U7I8ToI16<OutSize>(dotsum16, up1, up2);
	linearI16Crelu<OutSize, OutSize, 7, false>(out, dotsum16, w.value_corner_down.weight, w.value_corner_down.bias);
#endif
}

template <int OutSize, int InSize>
void starBlock4(int8_t* out0, int8_t* out1, int8_t* out2, int8_t* out3, const int8_t* in0, const int8_t* in1,
				const int8_t* in2, const int8_t* in3, const StarBlockWeight<OutSize, InSize>& w) {
	alignas(16) int8_t up1[4][OutSize * 2];
	alignas(16) int8_t up2[4][OutSize * 2];

#if defined(USE_WASM_SIMD_RELAXED)
	linearU7CreluBatch4Relaxed<OutSize * 2, InSize, 7, false>(up1[0], up1[1], up1[2], up1[3], in0, in1, in2, in3,
															  w.value_corner_up1.weight, w.value_corner_up1.bias);
	linearU7CreluBatch4Relaxed<OutSize * 2, InSize, 7, true>(up2[0], up2[1], up2[2], up2[3], in0, in1, in2, in3,
															 w.value_corner_up2.weight, w.value_corner_up2.bias);

	alignas(16) int8_t dotsum[4][OutSize];
	alignas(16) int8_t cPos[4][OutSize];
	alignas(16) int8_t cNeg[4][OutSize];
	uint32_t chunkMask[4];
	for (int k = 0; k < 4; ++k)
		dot2U7I8Prebias64(dotsum[k], cPos[k], cNeg[k], chunkMask[k], up1[k], up2[k]);

	linearPrebias64DownBatch4(out0, out1, out2, out3, dotsum, cPos, cNeg, chunkMask, w.value_corner_down.weight,
							  w.value_corner_down.bias);
#else
	alignas(16) int16_t in16[4][InSize];
	widenI8ToI16<InSize, false>(in16[0], in0);
	widenI8ToI16<InSize, false>(in16[1], in1);
	widenI8ToI16<InSize, false>(in16[2], in2);
	widenI8ToI16<InSize, false>(in16[3], in3);
	linearI16CreluBatch4<OutSize * 2, InSize, 7, false>(up1[0], up1[1], up1[2], up1[3], in16[0], in16[1], in16[2],
														in16[3], w.value_corner_up1.weight, w.value_corner_up1.bias);
	linearI16CreluBatch4<OutSize * 2, InSize, 7, true>(up2[0], up2[1], up2[2], up2[3], in16[0], in16[1], in16[2],
													   in16[3], w.value_corner_up2.weight, w.value_corner_up2.bias);
	alignas(16) int16_t dotsum16[4][OutSize];
	for (int k = 0; k < 4; ++k)
		dot2U7I8ToI16<OutSize>(dotsum16[k], up1[k], up2[k]);
	linearI16CreluBatch4<OutSize, OutSize, 7, false>(out0, out1, out2, out3, dotsum16[0], dotsum16[1], dotsum16[2],
													 dotsum16[3], w.value_corner_down.weight, w.value_corner_down.bias);
#endif
}

// Fused 9-group reduction + >>8 CReLU packing directly into int8 (eliminates 256-byte globalSum stack buffer).
NNUE_FORCE_INLINE void sumValueGroupsCrelu8(int8_t out[FeatureDim], const ValueSumType& valueSum) {
	const v128_t zero = wasm_i32x4_splat(0);
	for (int base = 0; base < FeatureDim; base += 16) {
		v128_t g[4];
		for (int k = 0; k < 4; ++k) {
			const int off = base + k * 4;
			v128_t acc = wasm_v128_load(valueSum.group[0][0].data() + off);
			acc = wasm_i32x4_add(acc, wasm_v128_load(valueSum.group[0][1].data() + off));
			acc = wasm_i32x4_add(acc, wasm_v128_load(valueSum.group[0][2].data() + off));
			acc = wasm_i32x4_add(acc, wasm_v128_load(valueSum.group[1][0].data() + off));
			acc = wasm_i32x4_add(acc, wasm_v128_load(valueSum.group[1][1].data() + off));
			acc = wasm_i32x4_add(acc, wasm_v128_load(valueSum.group[1][2].data() + off));
			acc = wasm_i32x4_add(acc, wasm_v128_load(valueSum.group[2][0].data() + off));
			acc = wasm_i32x4_add(acc, wasm_v128_load(valueSum.group[2][1].data() + off));
			acc = wasm_i32x4_add(acc, wasm_v128_load(valueSum.group[2][2].data() + off));
			g[k] = acc;
		}
		wasm_v128_store(out + base, pack4I32ToI8<8, true>(g[0], g[1], g[2], g[3], zero));
	}
}

NNUE_FORCE_INLINE float scorePolicy16(v128_t a0, v128_t a1, v128_t a2, v128_t a3, const float* outW, float outBias) {
	const v128_t zero = wasm_i32x4_splat(0);
	const v128_t p0 = wasm_f32x4_mul(wasm_f32x4_convert_i32x4(wasm_i32x4_max(a0, zero)), wasm_v128_load(outW + 0));
	const v128_t p1 = wasm_f32x4_mul(wasm_f32x4_convert_i32x4(wasm_i32x4_max(a1, zero)), wasm_v128_load(outW + 4));
	const v128_t p2 = wasm_f32x4_mul(wasm_f32x4_convert_i32x4(wasm_i32x4_max(a2, zero)), wasm_v128_load(outW + 8));
	const v128_t p3 = wasm_f32x4_mul(wasm_f32x4_convert_i32x4(wasm_i32x4_max(a3, zero)), wasm_v128_load(outW + 12));
	const v128_t s4 = wasm_f32x4_add(wasm_f32x4_add(p0, p2), wasm_f32x4_add(p1, p3));
	const v128_t hi = wasm_i32x4_shuffle(s4, s4, 2, 3, 2, 3);
	const v128_t pair = wasm_f32x4_add(s4, hi);
	const float sum = wasm_f32x4_extract_lane(pair, 0) + wasm_f32x4_extract_lane(pair, 1);
	return sum + outBias;
}

NNUE_FORCE_INLINE void accumulateConvExt(const Weight& w, int cx, int cy, const v128_t oldS[4], const v128_t newS[4],
										 std::array<int16_t, FeatDWConvDim>* deltaConv) {
	const int outerBase = cy * OuterBoardDim + cx;
	for (int dy = 0, rowOff = outerBase; dy <= 2; ++dy, rowOff += OuterBoardDim) {
		for (int dx = 0; dx <= 2; ++dx) {
			const int16_t* convWeightBase = w.feature_dwconv_weight[8 - dy * 3 - dx];
			int16_t* convPtr = deltaConv[rowOff + dx].data();
			for (int b = 0; b < 4; ++b) {
				const v128_t convW = wasm_v128_load(convWeightBase + b * 8);
				const v128_t delta = wasm_i16x8_sub(mulhi16Ext(convW, newS[b]), mulhi16Ext(convW, oldS[b]));
				int16_t* dst = convPtr + b * 8;
				wasm_v128_store(dst, wasm_i16x8_add(wasm_v128_load(dst), delta));
			}
		}
	}
}

#if defined(USE_WASM_SIMD_RELAXED)
__attribute__((noinline, cold)) void accumulateConvExtCold(const Weight& w, int cx, int cy, const v128_t oldF[4],
														   const v128_t newF[4],
														   std::array<int16_t, FeatDWConvDim>* deltaConv) {
	v128_t oldS[4], newS[4];
	for (int b = 0; b < 4; ++b) {
		oldS[b] = wasm_i16x8_shl(oldF[b], 2);
		newS[b] = wasm_i16x8_shl(newF[b], 2);
	}
	accumulateConvExt(w, cx, cy, oldS, newS, deltaConv);
}

// Exact 4-instruction mulhi16(w, f << 2) for all f in [0, 8191] (every real Mix9SVQ ReLU feature):
// Writing w * (4*f) = 65536*H + L (L in [0, 65535]), relaxed_q15mulr(w, 2*f) = floor((4*w*f + 32768)/65536)
// = H + [L >= 32768], and sign-bit(w * (4*f)) = -1 iff L >= 32768 else 0, so their sum is H bit-for-bit.
// Processes two 8-lane blocks per pass (8 live feature regs) to keep V8 TurboFan spill-free.
NNUE_FORCE_INLINE void accumulateConv(const Weight& w, int cx, int cy, const v128_t oldF[4], const v128_t newF[4],
									  std::array<int16_t, FeatDWConvDim>* deltaConv) {
	static_assert(FeatDWConvDim == 32);
	const v128_t anyF = wasm_v128_or(wasm_v128_or(wasm_v128_or(oldF[0], newF[0]), wasm_v128_or(oldF[1], newF[1])),
									 wasm_v128_or(wasm_v128_or(oldF[2], newF[2]), wasm_v128_or(oldF[3], newF[3])));
	if (__builtin_expect(wasm_v128_any_true(wasm_v128_and(anyF, wasm_i16x8_splat(static_cast<int16_t>(0xe000)))), 0)) {
		accumulateConvExtCold(w, cx, cy, oldF, newF, deltaConv);
		return;
	}
	const int outerBase = cy * OuterBoardDim + cx;
	for (int p = 0; p < 2; ++p) {
		const int b0 = p * 2;
		const int b1 = b0 + 1;
		const v128_t o2_0 = wasm_i16x8_shl(oldF[b0], 1);
		const v128_t n2_0 = wasm_i16x8_shl(newF[b0], 1);
		const v128_t o4_0 = wasm_i16x8_shl(oldF[b0], 2);
		const v128_t n4_0 = wasm_i16x8_shl(newF[b0], 2);
		const v128_t o2_1 = wasm_i16x8_shl(oldF[b1], 1);
		const v128_t n2_1 = wasm_i16x8_shl(newF[b1], 1);
		const v128_t o4_1 = wasm_i16x8_shl(oldF[b1], 2);
		const v128_t n4_1 = wasm_i16x8_shl(newF[b1], 2);
		for (int dy = 0, rowOff = outerBase; dy <= 2; ++dy, rowOff += OuterBoardDim) {
			for (int dx = 0; dx <= 2; ++dx) {
				const int16_t* convWeightBase = w.feature_dwconv_weight[8 - dy * 3 - dx];
				int16_t* convPtr = deltaConv[rowOff + dx].data();
				{
					const v128_t cw = wasm_v128_load(convWeightBase + b0 * 8);
					const v128_t qDiff =
						wasm_i16x8_sub(wasm_i16x8_relaxed_q15mulr(cw, n2_0), wasm_i16x8_relaxed_q15mulr(cw, o2_0));
					const v128_t cNew = wasm_i16x8_shr(wasm_i16x8_mul(cw, n4_0), 15);
					const v128_t cOld = wasm_i16x8_shr(wasm_i16x8_mul(cw, o4_0), 15);
					const v128_t delta = wasm_i16x8_add(qDiff, wasm_i16x8_sub(cNew, cOld));
					int16_t* dst = convPtr + b0 * 8;
					wasm_v128_store(dst, wasm_i16x8_add(wasm_v128_load(dst), delta));
				}
				{
					const v128_t cw = wasm_v128_load(convWeightBase + b1 * 8);
					const v128_t qDiff =
						wasm_i16x8_sub(wasm_i16x8_relaxed_q15mulr(cw, n2_1), wasm_i16x8_relaxed_q15mulr(cw, o2_1));
					const v128_t cNew = wasm_i16x8_shr(wasm_i16x8_mul(cw, n4_1), 15);
					const v128_t cOld = wasm_i16x8_shr(wasm_i16x8_mul(cw, o4_1), 15);
					const v128_t delta = wasm_i16x8_add(qDiff, wasm_i16x8_sub(cNew, cOld));
					int16_t* dst = convPtr + b1 * 8;
					wasm_v128_store(dst, wasm_i16x8_add(wasm_v128_load(dst), delta));
				}
			}
		}
	}
}
#else
NNUE_FORCE_INLINE void accumulateConv(const Weight& w, int cx, int cy, const v128_t oldF[4], const v128_t newF[4],
									  std::array<int16_t, FeatDWConvDim>* deltaConv) {
	v128_t oldS[4], newS[4];
	for (int b = 0; b < 4; ++b) {
		oldS[b] = wasm_i16x8_shl(oldF[b], 2);
		newS[b] = wasm_i16x8_shl(newF[b], 2);
	}
	accumulateConvExt(w, cx, cy, oldS, newS, deltaConv);
}
#endif

} // namespace

const char* isaName() {
#if defined(USE_WASM_SIMD_RELAXED)
	return "WASM_SIMD128+RELAXED native";
#else
	return "WASM_SIMD128 native";
#endif
}

void preprocessWeights(Weight& w) {
	constexpr int Chunk = ActiveChunkSize;
	for (int bucketIdx = 0; bucketIdx < NumHeadBucket; ++bucketIdx) {
		auto& b = w.buckets[bucketIdx];
		transposeTiles<PolicyDim * 2, FeatureDim, 32, Chunk>(b.policy_pwconv_layer_l1.weight);
		transposeDynamicWeightRows<PolicyPWConvDim, PolicyDim, 2, PolicyDim * 2>(b.policy_pwconv_layer_l2.weight,
																				 b.policy_pwconv_layer_l2.bias);
		transposePolicyL2Tiles<PolicyDim * 2, Chunk>(b.policy_pwconv_layer_l2.weight);

		auto prepStar = [](auto& sb, auto tileTag) {
			constexpr int TileOut = decltype(tileTag)::value;
			constexpr int Out = ValueDim;
			constexpr int In = sizeof(sb.value_corner_up1.weight) / (Out * 2);
			transposeTiles<Out * 2, In, TileOut, Chunk>(sb.value_corner_up1.weight);
			transposeTiles<Out * 2, In, TileOut, Chunk>(sb.value_corner_up2.weight);
#if defined(USE_WASM_SIMD_RELAXED)
			foldSignedPrebias64<Out, Out>(sb.value_corner_down.weight, sb.value_corner_down.bias);
#endif
			transposeTiles<Out, Out, TileOut, Chunk>(sb.value_corner_down.weight);
		};
		prepStar(b.value_corner, std::integral_constant<int, 8>{});
		prepStar(b.value_edge, std::integral_constant<int, 8>{});
		prepStar(b.value_center, std::integral_constant<int, 32>{});
		prepStar(b.value_quad, std::integral_constant<int, 8>{});

		transposeTiles<ValueDim, FeatureDim + ValueDim * 4, 32, Chunk>(b.value_l1.weight);
		transposeTiles<ValueDim, ValueDim, 32, Chunk>(b.value_l2.weight);
	}
}

void accumInit(const Weight& w, const std::array<uint32_t, 4>* indexTable, std::array<int16_t, FeatureDim>* mapSum,
			   std::array<int16_t, FeatDWConvDim>* mapConv, ValueSumType& valueSum0) {
	const v128_t zero = wasm_i32x4_splat(0);
	for (int i = 0; i < OuterCells; ++i)
		std::memcpy(mapConv[i].data(), w.feature_dwconv_bias, sizeof(w.feature_dwconv_bias));
	std::memset(&valueSum0, 0, sizeof(valueSum0));

	for (int y = 0, innerIdx = 0; y < BoardDim; ++y) {
		for (int x = 0; x < BoardDim; ++x, ++innerIdx) {
			int16_t* ms = mapSum[innerIdx].data();
			for (int b = 0; b < 8; ++b) {
				v128_t sum = zero;
				for (int dir = 0; dir < 4; ++dir) {
					const int m = dir / 2;
					const int cb = w.mapping_index[m][indexTable[innerIdx][dir]];
					sum = wasm_i16x8_add(sum, wasm_v128_load(w.codebook[m][cb] + b * 8));
				}
				wasm_v128_store(ms + b * 8, sum);
			}

			for (int b = 0; b < 4; ++b) {
				const v128_t feat = wasm_i16x8_shl(wasm_i16x8_max(wasm_v128_load(ms + b * 8), zero), 2);
				for (int dy = 0; dy <= 2; ++dy) {
					for (int dx = 0; dx <= 2; ++dx) {
						const int outerIdx = (y + dy) * OuterBoardDim + (x + dx);
						const v128_t convW = wasm_v128_load(w.feature_dwconv_weight[8 - dy * 3 - dx] + b * 8);
						int16_t* dst = mapConv[outerIdx].data() + b * 8;
						wasm_v128_store(dst, wasm_i16x8_add(wasm_v128_load(dst), mulhi16Ext(convW, feat)));
					}
				}
			}

			int32_t* vGroup = valueSum0.group[GroupIndex15[y]][GroupIndex15[x]].data();
			for (int b = 4; b < 8; ++b) {
				const v128_t feat = wasm_i16x8_max(wasm_v128_load(ms + b * 8), zero);
				const int off0 = (2 * b + 0) * 4;
				const int off1 = (2 * b + 1) * 4;
				wasm_v128_store(vGroup + off0,
								wasm_i32x4_add(wasm_v128_load(vGroup + off0), wasm_i32x4_extend_low_i16x8(feat)));
				wasm_v128_store(vGroup + off1,
								wasm_i32x4_add(wasm_v128_load(vGroup + off1), wasm_i32x4_extend_high_i16x8(feat)));
			}
		}
	}

	for (int y = 0, outerIdx = OuterBoardDim + 1; y < BoardDim; ++y, outerIdx += 2) {
		for (int x = 0; x < BoardDim; ++x, ++outerIdx) {
			int32_t* vGroup = valueSum0.group[GroupIndex15[y]][GroupIndex15[x]].data();
			for (int b = 0; b < 4; ++b) {
				const v128_t feat = wasm_i16x8_max(wasm_v128_load(mapConv[outerIdx].data() + b * 8), zero);
				const int off0 = (2 * b + 0) * 4;
				const int off1 = (2 * b + 1) * 4;
				wasm_v128_store(vGroup + off0,
								wasm_i32x4_add(wasm_v128_load(vGroup + off0), wasm_i32x4_extend_low_i16x8(feat)));
				wasm_v128_store(vGroup + off1,
								wasm_i32x4_add(wasm_v128_load(vGroup + off1), wasm_i32x4_extend_high_i16x8(feat)));
			}
		}
	}
}

void accumUpdateMapSum(const Weight& w, int centerNewIdx, const uint16_t centerNewCb[4], const MapSumChange* changes,
					   int firstDiagonal, int changeCount, std::array<int16_t, FeatureDim>* mapSum) {
	{
		int16_t* newRow = mapSum[centerNewIdx].data();
		const int16_t* cb0 = w.codebook[0][centerNewCb[0]];
		const int16_t* cb1 = w.codebook[0][centerNewCb[1]];
		const int16_t* cb2 = w.codebook[1][centerNewCb[2]];
		const int16_t* cb3 = w.codebook[1][centerNewCb[3]];
		for (int b = 0; b < 8; ++b) {
			const int off = b * 8;
			const v128_t sum01 = wasm_i16x8_add(wasm_v128_load(cb0 + off), wasm_v128_load(cb1 + off));
			const v128_t sum23 = wasm_i16x8_add(wasm_v128_load(cb2 + off), wasm_v128_load(cb3 + off));
			wasm_v128_store(newRow + off, wasm_i16x8_add(sum01, sum23));
		}
	}

	const int firstRayRow = centerNewIdx + 1;
	auto applyRange = [&](int begin, int end, int mappingIdx) {
		const auto* const cbRows = w.codebook[mappingIdx];
		for (int i = begin; i < end; ++i) {
			const MapSumChange& c = changes[i];
			const int16_t* oldRow = mapSum[c.oldMapIdx].data();
			int16_t* newRow = mapSum[firstRayRow + i].data();
			const int16_t* oldCb = cbRows[c.oldCodebookIdx];
			const int16_t* newCb = cbRows[c.newCodebookIdx];
			for (int b = 0; b < 8; ++b) {
				const int off = b * 8;
				const v128_t oldV = wasm_v128_load(oldRow + off);
				const v128_t newV =
					wasm_i16x8_add(wasm_i16x8_sub(oldV, wasm_v128_load(oldCb + off)), wasm_v128_load(newCb + off));
				wasm_v128_store(newRow + off, newV);
			}
		}
	};
	applyRange(0, firstDiagonal, 0);
	applyRange(firstDiagonal, changeCount, 1);
}

void accumScatterBatch(const Weight& w, const uint16_t changedRows[BoardDim], const uint16_t* oldInner,
					   const uint16_t* newInner, const std::array<int16_t, FeatureDim>* mapSum,
					   std::array<int16_t, FeatDWConvDim>* deltaConv, const ValueSumType& valueSumOld,
					   ValueSumType& valueSumNew) {
	const v128_t zero = wasm_i32x4_splat(0);
	std::memcpy(&valueSumNew, &valueSumOld, sizeof(ValueSumType));

	for (int y = 0; y < BoardDim; ++y) {
		uint32_t bits = changedRows[y];
		while (bits) {
			const int x = std::countr_zero(bits);
			bits &= bits - 1;
			const int ij = y * BoardDim + x;
			const int16_t* oldRow = mapSum[oldInner[ij]].data();
			const int16_t* newRow = mapSum[newInner[ij]].data();
			v128_t oldF[4], newF[4];
			for (int b = 0; b < 4; ++b) {
				const int off = b * 8;
				oldF[b] = wasm_i16x8_max(wasm_v128_load(oldRow + off), zero);
				newF[b] = wasm_i16x8_max(wasm_v128_load(newRow + off), zero);
			}
			int32_t* vGroup = valueSumNew.group[GroupIndex15[y]][GroupIndex15[x]].data();
			for (int b = 4; b < 8; ++b) {
				const int off = b * 8;
				const v128_t oldV = wasm_v128_load(oldRow + off);
				const v128_t newV = wasm_v128_load(newRow + off);
				const v128_t diff = wasm_i16x8_sub(wasm_i16x8_max(newV, zero), wasm_i16x8_max(oldV, zero));
				const int off0 = (2 * b + 0) * 4;
				const int off1 = (2 * b + 1) * 4;
				wasm_v128_store(vGroup + off0,
								wasm_i32x4_add(wasm_v128_load(vGroup + off0), wasm_i32x4_extend_low_i16x8(diff)));
				wasm_v128_store(vGroup + off1,
								wasm_i32x4_add(wasm_v128_load(vGroup + off1), wasm_i32x4_extend_high_i16x8(diff)));
			}
			accumulateConv(w, x, y, oldF, newF, deltaConv);
		}
	}
}

int accumCommitGroups(const uint32_t groupMasks[NumValueGroups], int newMapConvIdx, const uint16_t* prevOuterTbl,
					  uint16_t* curOuterTbl, std::array<int16_t, FeatDWConvDim>* mapConv,
					  std::array<int16_t, FeatDWConvDim>* deltaConv, ValueSumType& valueSumNew) {
	const v128_t zero = wasm_i32x4_splat(0);

	for (int g = 0; g < NumValueGroups; ++g) {
		uint32_t mask = groupMasks[g];
		if (!mask)
			continue;

		int32_t* vGroup = valueSumNew.group[g / ValueGroupGrid][g % ValueGroupGrid].data();
		v128_t acc[8];
		for (int t = 0; t < 8; ++t)
			acc[t] = wasm_v128_load(vGroup + t * 4);

		const int baseOuter = GroupBaseOuter[g];
		while (mask) {
			const int bit = std::countr_zero(mask);
			mask &= mask - 1;
			const int outerIdx = baseOuter + GroupBitToOuterOff[bit];
			const int oldMapConvIdx = prevOuterTbl[outerIdx];
			curOuterTbl[outerIdx] = static_cast<uint16_t>(newMapConvIdx);
			const int16_t* oldRow = mapConv[oldMapConvIdx].data();
			int16_t* delRow = deltaConv[outerIdx].data();
			int16_t* newRow = mapConv[newMapConvIdx].data();
			for (int b = 0; b < 4; ++b) {
				const int off = b * 8;
				const v128_t oldF = wasm_v128_load(oldRow + off);
				const v128_t delF = wasm_v128_load(delRow + off);
				wasm_v128_store(delRow + off, zero);
				const v128_t newF = wasm_i16x8_add(oldF, delF);
				wasm_v128_store(newRow + off, newF);
				const v128_t df = wasm_i16x8_sub(wasm_i16x8_max(newF, zero), wasm_i16x8_max(oldF, zero));
				acc[2 * b + 0] = wasm_i32x4_add(acc[2 * b + 0], wasm_i32x4_extend_low_i16x8(df));
				acc[2 * b + 1] = wasm_i32x4_add(acc[2 * b + 1], wasm_i32x4_extend_high_i16x8(df));
			}
			++newMapConvIdx;
		}

		for (int t = 0; t < 8; ++t)
			wasm_v128_store(vGroup + t * 4, acc[t]);
	}
	return newMapConvIdx;
}

std::tuple<float, float, float> evalValueHead(const ValueSumType& valueSum, const Weight::HeadBucket& bucket) {
	alignas(16) int8_t layer0[FeatureDim + ValueDim * 4];
	sumValueGroupsCrelu8(layer0, valueSum);

	alignas(16) int8_t group0[ValueGroupGrid][ValueGroupGrid][FeatureDim];
	for (int i = 0; i < ValueGroupGrid; ++i)
		for (int j = 0; j < ValueGroupGrid; ++j)
			creluI32ToI8<FeatureDim, 5, true>(group0[i][j], valueSum.group[i][j].data());

	alignas(16) int8_t group1[ValueGroupGrid][ValueGroupGrid][ValueDim];
	starBlock4<ValueDim, FeatureDim>(group1[0][0], group1[0][2], group1[2][0], group1[2][2], group0[0][0], group0[0][2],
									 group0[2][0], group0[2][2], bucket.value_corner);
	starBlock4<ValueDim, FeatureDim>(group1[0][1], group1[1][0], group1[1][2], group1[2][1], group0[0][1], group0[1][0],
									 group0[1][2], group0[2][1], bucket.value_edge);
	starBlock<ValueDim, FeatureDim>(group1[1][1], group0[1][1], bucket.value_center);

	alignas(16) int8_t group2[2][2][ValueDim];
	for (int off = 0; off < ValueDim; off += 16) {
		const v128_t v00 = wasm_v128_load(group1[0][0] + off);
		const v128_t v01 = wasm_v128_load(group1[0][1] + off);
		const v128_t v02 = wasm_v128_load(group1[0][2] + off);
		const v128_t v10 = wasm_v128_load(group1[1][0] + off);
		const v128_t v11 = wasm_v128_load(group1[1][1] + off);
		const v128_t v12 = wasm_v128_load(group1[1][2] + off);
		const v128_t v20 = wasm_v128_load(group1[2][0] + off);
		const v128_t v21 = wasm_v128_load(group1[2][1] + off);
		const v128_t v22 = wasm_v128_load(group1[2][2] + off);

		const v128_t a01 = wasm_u8x16_avgr(v00, v01);
		const v128_t a11 = wasm_u8x16_avgr(v10, v11);
		const v128_t b01 = wasm_u8x16_avgr(v01, v02);
		const v128_t b11 = wasm_u8x16_avgr(v11, v12);
		wasm_v128_store(group2[0][0] + off, wasm_u8x16_avgr(a01, a11));
		wasm_v128_store(group2[0][1] + off, wasm_u8x16_avgr(b01, b11));
		wasm_v128_store(group2[1][0] + off, wasm_u8x16_avgr(a11, wasm_u8x16_avgr(v20, v21)));
		wasm_v128_store(group2[1][1] + off, wasm_u8x16_avgr(b11, wasm_u8x16_avgr(v21, v22)));
	}

	starBlock4<ValueDim, ValueDim>(layer0 + FeatureDim + 0 * ValueDim, layer0 + FeatureDim + 1 * ValueDim,
								   layer0 + FeatureDim + 2 * ValueDim, layer0 + FeatureDim + 3 * ValueDim, group2[0][0],
								   group2[0][1], group2[1][0], group2[1][1], bucket.value_quad);

	alignas(16) int8_t layer1[ValueDim];
	linearU7Crelu<ValueDim, FeatureDim + ValueDim * 4, 7, false>(layer1, layer0, bucket.value_l1.weight,
																 bucket.value_l1.bias);

	alignas(16) int8_t layer2[ValueDim];
	linearU7Crelu<ValueDim, ValueDim, 7, false>(layer2, layer1, bucket.value_l2.weight, bucket.value_l2.bias);

	alignas(16) int32_t layer3i32[4];
	linearI8Out4(layer3i32, layer2, bucket.value_l3.weight, bucket.value_l3.bias);

	constexpr float scale = 1.0f / (128 * 128);
	return {layer3i32[0] * scale, layer3i32[1] * scale, layer3i32[2] * scale};
}

void evalPolicyHead(const ValueSumType& valueSum, const Weight::HeadBucket& bucket,
					const std::array<int16_t, FeatDWConvDim>* mapConv, const uint16_t* curOuterTbl,
					const int* candidates, int count, float* scores) {
	alignas(16) int8_t layer0[FeatureDim];
	sumValueGroupsCrelu8(layer0, valueSum);

	alignas(16) int8_t layer1[PolicyDim * 2];
	linearU7Crelu<PolicyDim * 2, FeatureDim, 7, false>(layer1, layer0, bucket.policy_pwconv_layer_l1.weight,
													   bucket.policy_pwconv_layer_l1.bias);

	constexpr int DynWSize = PolicyPWConvDim * PolicyDim;
	constexpr int InDim = PolicyDim * 2;
	alignas(16) int16_t pwconvW[DynWSize];
	alignas(16) int32_t pwBias[PolicyPWConvDim];
	const int8_t* l2W = bucket.policy_pwconv_layer_l2.weight;
	const int32_t* l2B = bucket.policy_pwconv_layer_l2.bias;

#if defined(USE_WASM_SIMD_RELAXED)
	static_assert(InDim == 64 && DynWSize % 32 == 0);
	for (int tile = 0; tile < DynWSize / 32; ++tile) {
		v128_t a0 = wasm_v128_load(l2B + tile * 32 + 0);
		v128_t a1 = wasm_v128_load(l2B + tile * 32 + 4);
		v128_t a2 = wasm_v128_load(l2B + tile * 32 + 8);
		v128_t a3 = wasm_v128_load(l2B + tile * 32 + 12);
		v128_t a4 = wasm_v128_load(l2B + tile * 32 + 16);
		v128_t a5 = wasm_v128_load(l2B + tile * 32 + 20);
		v128_t a6 = wasm_v128_load(l2B + tile * 32 + 24);
		v128_t a7 = wasm_v128_load(l2B + tile * 32 + 28);
		accum64BlockInReg(a0, a1, a2, a3, a4, a5, a6, a7, layer1, l2W + tile * 32 * InDim);
		wasm_v128_store(pwconvW + tile * 32 + 0, wasm_i16x8_narrow_i32x4(a0, a1));
		wasm_v128_store(pwconvW + tile * 32 + 8, wasm_i16x8_narrow_i32x4(a2, a3));
		wasm_v128_store(pwconvW + tile * 32 + 16, wasm_i16x8_narrow_i32x4(a4, a5));
		wasm_v128_store(pwconvW + tile * 32 + 24, wasm_i16x8_narrow_i32x4(a6, a7));
	}
	{
		v128_t acc[4];
		for (int t = 0; t < 4; ++t)
			acc[t] = wasm_v128_load(l2B + DynWSize + t * 4);
		const int8_t* wp = l2W + DynWSize * InDim;
		for (int i = 0; i < InDim / 4; ++i) {
			const v128_t in0 = wasm_v128_load32_splat(layer1 + i * 4);
			for (int t = 0; t < 4; ++t)
				dot4U7I8Accum(acc[t], in0, wasm_v128_load(wp + t * 16));
			wp += 64;
		}
		for (int t = 0; t < 4; ++t)
			wasm_v128_store(pwBias + t * 4, wasm_i32x4_shl(acc[t], 7));
	}
#else
	alignas(16) int16_t layer1_i16[InDim];
	widenI8ToI16<InDim, false>(layer1_i16, layer1);
	for (int tile = 0; tile < DynWSize / 32; ++tile) {
		v128_t acc[8];
		for (int t = 0; t < 8; ++t)
			acc[t] = wasm_v128_load(l2B + tile * 32 + t * 4);
		const int8_t* wp = l2W + tile * 32 * InDim;
		for (int i = 0; i < InDim / 2; ++i) {
			const v128_t in0 = wasm_v128_load32_splat(layer1_i16 + i * 2);
			for (int t = 0; t < 8; ++t)
				dot2I16Accum(acc[t], in0, wasm_i16x8_load8x8(wp + t * 8));
			wp += 64;
		}
		for (int t = 0; t < 8; t += 2)
			wasm_v128_store(pwconvW + tile * 32 + t * 4, wasm_i16x8_narrow_i32x4(acc[t], acc[t + 1]));
	}
	{
		v128_t acc[4];
		for (int t = 0; t < 4; ++t)
			acc[t] = wasm_v128_load(l2B + DynWSize + t * 4);
		const int8_t* wp = l2W + DynWSize * InDim;
		for (int i = 0; i < InDim / 2; ++i) {
			const v128_t in0 = wasm_v128_load32_splat(layer1_i16 + i * 2);
			for (int t = 0; t < 4; ++t)
				dot2I16Accum(acc[t], in0, wasm_i16x8_load8x8(wp + t * 8));
			wp += 32;
		}
		for (int t = 0; t < 4; ++t)
			wasm_v128_store(pwBias + t * 4, wasm_i32x4_shl(acc[t], 7));
	}
#endif

	const float* outW = bucket.policy_output_weight;
	const float outBias = bucket.policy_output_bias;
	const v128_t zero = wasm_i32x4_splat(0);

	int i = 0;
	for (; i + 1 < count; i += 2) {
		const int16_t* p0 = mapConv[curOuterTbl[InnerToOuter[candidates[i + 0]]]].data();
		const int16_t* p1 = mapConv[curOuterTbl[InnerToOuter[candidates[i + 1]]]].data();

		v128_t a00 = wasm_v128_load(pwBias + 0);
		v128_t a01 = wasm_v128_load(pwBias + 4);
		v128_t a02 = wasm_v128_load(pwBias + 8);
		v128_t a03 = wasm_v128_load(pwBias + 12);
		v128_t a10 = a00, a11 = a01, a12 = a02, a13 = a03;
		for (int c = 0; c < PolicyDim / 2; ++c) {
			const v128_t in0 = wasm_i16x8_max(wasm_v128_load32_splat(p0 + c * 2), zero);
			const v128_t in1 = wasm_i16x8_max(wasm_v128_load32_splat(p1 + c * 2), zero);
			const int16_t* wBase = pwconvW + c * PolicyPWConvDim * 2;
			const v128_t w0 = wasm_v128_load(wBase + 0);
			dot2I16Accum(a00, in0, w0);
			dot2I16Accum(a10, in1, w0);
			const v128_t w1 = wasm_v128_load(wBase + 8);
			dot2I16Accum(a01, in0, w1);
			dot2I16Accum(a11, in1, w1);
			const v128_t w2 = wasm_v128_load(wBase + 16);
			dot2I16Accum(a02, in0, w2);
			dot2I16Accum(a12, in1, w2);
			const v128_t w3 = wasm_v128_load(wBase + 24);
			dot2I16Accum(a03, in0, w3);
			dot2I16Accum(a13, in1, w3);
		}
		scores[i + 0] = scorePolicy16(a00, a01, a02, a03, outW, outBias);
		scores[i + 1] = scorePolicy16(a10, a11, a12, a13, outW, outBias);
	}
	if (i < count) {
		const int16_t* p0 = mapConv[curOuterTbl[InnerToOuter[candidates[i]]]].data();
		v128_t a0 = wasm_v128_load(pwBias + 0);
		v128_t a1 = wasm_v128_load(pwBias + 4);
		v128_t a2 = wasm_v128_load(pwBias + 8);
		v128_t a3 = wasm_v128_load(pwBias + 12);
		for (int c = 0; c < PolicyDim / 2; ++c) {
			const v128_t in0 = wasm_i16x8_max(wasm_v128_load32_splat(p0 + c * 2), zero);
			const int16_t* wBase = pwconvW + c * PolicyPWConvDim * 2;
			dot2I16Accum(a0, in0, wasm_v128_load(wBase + 0));
			dot2I16Accum(a1, in0, wasm_v128_load(wBase + 8));
			dot2I16Accum(a2, in0, wasm_v128_load(wBase + 16));
			dot2I16Accum(a3, in0, wasm_v128_load(wBase + 24));
		}
		scores[i] = scorePolicy16(a0, a1, a2, a3, outW, outBias);
	}
}

#undef NNUE_FORCE_INLINE
#undef NNUE_NOINLINE

} // namespace Momoku::NNUE::backend
