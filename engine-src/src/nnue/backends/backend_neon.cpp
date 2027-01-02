// SPDX-License-Identifier: GPL-3.0-only
//
// Copyright (C) 2024-2026 Momoku contributors
//
// This file is part of Momoku.

// Native AArch64 NEON (+ optional DotProd / I8MM) Mix9SVQ NNUE backend (zero SIMDe).
// Exploits 32 x 128-bit NEON registers, exact sqdmulh depthwise-conv fast path,
// tile-major contiguous weights, ChunkSize=2 vmull+vmlal+vpadalq base NEON GEMM,
// indexed sdot (vdotq_laneq_s32), 2x8x8x2 smmla (vmmlaq_s32) for 4-way StarBlocks,
// ChunkSize=1 smlal policy scoring, and bit-exact IEEE-754 policy reduction matching backend::scalar.

#include "../backend.h"

#if (!defined(__aarch64__) && !defined(_M_ARM64)) || (!defined(__ARM_NEON) && !defined(__ARM_NEON__))
#error "backend_neon.cpp requires AArch64 NEON (use MOMOKU_NNUE_ISA=SCALAR on non-ARM64)"
#endif
#if defined(USE_NEON_I8MM) && !defined(USE_NEON_DOTPROD)
#error "NEON_I8MM requires USE_NEON_DOTPROD"
#elif defined(USE_NEON_I8MM) && (!defined(__ARM_FEATURE_MATMUL_INT8) || !defined(__ARM_FEATURE_DOTPROD))
#error "NEON_I8MM requires -march=armv8.2-a+dotprod+i8mm"
#elif defined(USE_NEON_DOTPROD) && !defined(__ARM_FEATURE_DOTPROD)
#error "NEON_DOTPROD requires -march=armv8.2-a+dotprod"
#endif

#include <arm_neon.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>

namespace Momoku::NNUE::backend {
namespace {

#if defined(__GNUC__) || defined(__clang__)
#define NNUE_FORCE_INLINE inline __attribute__((always_inline))
#else
#define NNUE_FORCE_INLINE __forceinline
#endif

#if defined(USE_NEON_I8MM)
constexpr bool HasI8mm = true;
constexpr bool HasDotProd = true;
#elif defined(USE_NEON_DOTPROD)
constexpr bool HasI8mm = false;
constexpr bool HasDotProd = true;
#else
constexpr bool HasI8mm = false;
constexpr bool HasDotProd = false;
#endif

NNUE_FORCE_INLINE int16x8_t mulhi16(int16x8_t a, int16x8_t b) {
	const int32x4_t lo = vmull_s16(vget_low_s16(a), vget_low_s16(b));
	const int32x4_t hi = vmull_high_s16(a, b);
	return vuzp2q_s16(vreinterpretq_s16_s32(lo), vreinterpretq_s16_s32(hi));
}

template <int Shift> NNUE_FORCE_INLINE int16x8_t slli16(int16x8_t a) {
	return vreinterpretq_s16_u16(vshlq_n_u16(vreinterpretq_u16_s16(a), Shift));
}

template <int Shift> NNUE_FORCE_INLINE int32x4_t slli32(int32x4_t a) {
	return vreinterpretq_s32_u32(vshlq_n_u32(vreinterpretq_u32_s32(a), Shift));
}

NNUE_FORCE_INLINE int8x16_t avgU8(int8x16_t a, int8x16_t b) {
	return vreinterpretq_s8_u8(vrhaddq_u8(vreinterpretq_u8_s8(a), vreinterpretq_u8_s8(b)));
}

// Exact signed pairwise dot product for u7 in [0, 127] and i8 in [-128, 127]:
// products lie in [-16256, 16129] and adjacent sums lie in [-32512, 32258],
// so signed vmull_s8 + vpaddq_s16 never overflows int16_t and matches _mm_maddubs_epi16 bit-for-bit.
NNUE_FORCE_INLINE int16x8_t dot2U7I8Vec(int8x16_t u7, int8x16_t i8) {
	const int16x8_t p0 = vmull_s8(vget_low_s8(u7), vget_low_s8(i8));
	const int16x8_t p1 = vmull_high_s8(u7, i8);
	return vpaddq_s16(p0, p1);
}

#if !defined(USE_NEON_DOTPROD)
// Accumulate 2 inputs x 8 outputs (16 MACs) for u7 x i8 using ChunkSize=2 layout:
// two u7*i8 products sum to [-32512, 32258], so vmull_s8 + vmlal_s8 never overflows int16_t,
// and vpadalq_s16 widens to int32 before adding each pair (6 ops / 32 MACs = 5.33 MACs/op).
NNUE_FORCE_INLINE void dot2x2U7I8Octet(int32x4_t& acc0, int32x4_t& acc1, int8x16_t xA, int8x16_t xB, int8x16_t wA,
									   int8x16_t wB) {
	int16x8_t p0 = vmull_s8(vget_low_s8(xA), vget_low_s8(wA));
	int16x8_t p1 = vmull_high_s8(xA, wA);
	p0 = vmlal_s8(p0, vget_low_s8(xB), vget_low_s8(wB));
	p1 = vmlal_high_s8(p1, xB, wB);
	acc0 = vpadalq_s16(acc0, p0);
	acc1 = vpadalq_s16(acc1, p1);
}

// Accumulate 2 inputs x 8 outputs for signed i8 x i8: single product fits [-16256, 16384] in int16_t,
// and vpadalq_s16 widens to int32 before summing pairs (4 ops / 16 MACs, safe even for (-128)*(-128)).
NNUE_FORCE_INLINE void dot2I8I8Octet(int32x4_t& acc0, int32x4_t& acc1, int8x16_t x, int8x16_t w) {
	acc0 = vpadalq_s16(acc0, vmull_s8(vget_low_s8(x), vget_low_s8(w)));
	acc1 = vpadalq_s16(acc1, vmull_high_s8(x, w));
}
#endif

// Pack row-major [OutSize][InSize] weights into sequential tile-major layout:
// for each output tile o0..o0+tileRows-1, store all input chunks k0..k0+ChunkSize-1 contiguously.
// Eliminates multi-KB strided jumps inside hot GEMM loops and unlocks sequential L1/L2 prefetching.
template <int OutSize, int InSize, int ChunkSize, int TileOut> void transposeTiles(int8_t weight[OutSize * InSize]) {
	static_assert(InSize % ChunkSize == 0);
	int8_t scrambled[OutSize * InSize];
	int dst = 0;
	for (int o0 = 0; o0 < OutSize; o0 += TileOut) {
		const int tileRows = std::min(TileOut, OutSize - o0);
		for (int k0 = 0; k0 < InSize; k0 += ChunkSize) {
			for (int r = 0; r < tileRows; ++r) {
				for (int c = 0; c < ChunkSize; ++c)
					scrambled[dst++] = weight[(o0 + r) * InSize + (k0 + c)];
			}
		}
	}
	std::memcpy(weight, scrambled, sizeof(scrambled));
}

// Reorder dynamic policy weight rows from [DynOut][DynIn] to [DynIn][DynOut] (ChunkSize=1)
// so each input channel's 16 output weights are contiguous for single-instruction smlal/smlal2.
template <int DynOut, int DynIn, int HyperIn> void transposeDynamicWeightRowsChunk1(int8_t* weight, int32_t* bias) {
	using Row = std::array<int8_t, HyperIn>;
	Row rowScrambled[DynOut * DynIn];
	int32_t biasScrambled[DynOut * DynIn];
	for (int o = 0; o < DynOut; ++o) {
		for (int c = 0; c < DynIn; ++c) {
			const int srcIdx = o * DynIn + c;
			const int dstIdx = c * DynOut + o;
			std::memcpy(&rowScrambled[dstIdx], weight + srcIdx * HyperIn, sizeof(Row));
			biasScrambled[dstIdx] = bias[srcIdx];
		}
	}
	for (int i = 0; i < DynOut * DynIn; ++i) {
		std::memcpy(weight + i * HyperIn, &rowScrambled[i], sizeof(Row));
		bias[i] = biasScrambled[i];
	}
}

template <int Shift, bool NoReLU>
NNUE_FORCE_INLINE int8x16_t pack4I32ToI8(int32x4_t v0, int32x4_t v1, int32x4_t v2, int32x4_t v3, int8x16_t zero) {
	int16x8_t p01 = vqmovn_high_s32(vqmovn_s32(v0), v1);
	int16x8_t p23 = vqmovn_high_s32(vqmovn_s32(v2), v3);
	if constexpr (Shift > 0) {
		p01 = vshrq_n_s16(p01, Shift);
		p23 = vshrq_n_s16(p23, Shift);
	}
	int8x16_t res = vqmovn_high_s16(vqmovn_s16(p01), p23);
	if constexpr (!NoReLU)
		res = vmaxq_s8(res, zero);
	return res;
}

template <int Size, int Shift, bool NoReLU>
NNUE_FORCE_INLINE void creluI32ToI8(int8_t out[Size], const int32_t in[Size]) {
	static_assert(Size % 16 == 0);
	const int8x16_t zero = vdupq_n_s8(0);
	for (int i = 0; i < Size; i += 16) {
		const int8x16_t res = pack4I32ToI8<Shift, NoReLU>(vld1q_s32(in + i + 0), vld1q_s32(in + i + 4),
														  vld1q_s32(in + i + 8), vld1q_s32(in + i + 12), zero);
		vst1q_s8(out + i, res);
	}
}

// Single-tile dot-product helper (TileBatches x 4 outputs, sequential tile-major weights).
template <int TileBatches, int InSize, bool SignedInput>
NNUE_FORCE_INLINE void accumLinearTile(int32x4_t acc[TileBatches], const int8_t in[InSize], const int8_t* w) {
	static_assert(InSize % 16 == 0);
	constexpr int ChunkBytes = TileBatches * 16;
#if defined(USE_NEON_DOTPROD)
	for (int i16 = 0; i16 < InSize; i16 += 16) {
		const int8x16_t in16 = vld1q_s8(in + i16);
		for (int t = 0; t < TileBatches; ++t)
			acc[t] = vdotq_laneq_s32(acc[t], vld1q_s8(w + t * 16), in16, 0);
		w += ChunkBytes;
		for (int t = 0; t < TileBatches; ++t)
			acc[t] = vdotq_laneq_s32(acc[t], vld1q_s8(w + t * 16), in16, 1);
		w += ChunkBytes;
		for (int t = 0; t < TileBatches; ++t)
			acc[t] = vdotq_laneq_s32(acc[t], vld1q_s8(w + t * 16), in16, 2);
		w += ChunkBytes;
		for (int t = 0; t < TileBatches; ++t)
			acc[t] = vdotq_laneq_s32(acc[t], vld1q_s8(w + t * 16), in16, 3);
		w += ChunkBytes;
	}
#else
	static_assert(TileBatches % 2 == 0);
	constexpr int TileOcts = TileBatches / 2;
	constexpr int HalfChunkBytes = TileOcts * 16; // ChunkSize=2 bytes per TileOut outputs.
	for (int i16 = 0; i16 < InSize; i16 += 16) {
		const int16x8_t in16 = vreinterpretq_s16_s8(vld1q_s8(in + i16));
		auto pairStep = [&](auto pairTag) {
			constexpr int Pair = decltype(pairTag)::value;
			const int8x16_t xA = vreinterpretq_s8_s16(vdupq_laneq_s16(in16, 2 * Pair + 0));
			const int8x16_t xB = vreinterpretq_s8_s16(vdupq_laneq_s16(in16, 2 * Pair + 1));
			const int8_t* wA = w;
			const int8_t* wB = w + HalfChunkBytes;
			for (int g = 0; g < TileOcts; ++g) {
				const int8x16_t wa = vld1q_s8(wA + g * 16);
				const int8x16_t wb = vld1q_s8(wB + g * 16);
				if constexpr (SignedInput) {
					dot2I8I8Octet(acc[2 * g + 0], acc[2 * g + 1], xA, wa);
					dot2I8I8Octet(acc[2 * g + 0], acc[2 * g + 1], xB, wb);
				} else {
					dot2x2U7I8Octet(acc[2 * g + 0], acc[2 * g + 1], xA, xB, wa, wb);
				}
			}
			w += ChunkBytes;
		};
		pairStep(std::integral_constant<int, 0>{});
		pairStep(std::integral_constant<int, 1>{});
		pairStep(std::integral_constant<int, 2>{});
		pairStep(std::integral_constant<int, 3>{});
	}
#endif
}

// Fused linear + CReLU avoiding intermediate int32 stack buffers for OutSize % 64 == 0 (TileOut = 64).
template <int OutSize, int InSize, bool SignedInput, int Shift, bool NoReLU>
void linearI8Crelu(int8_t out[OutSize], const int8_t in[InSize], const int8_t weight[OutSize * InSize],
				   const int32_t bias[OutSize]) {
	static_assert(OutSize % 64 == 0 && InSize % 16 == 0);
	constexpr int TileOut = 64;
	constexpr int TileBatches = TileOut / 4; // 16 accumulators fit in 32 NEON regs without spills.
	const int8x16_t zero = vdupq_n_s8(0);

	for (int o0 = 0; o0 < OutSize; o0 += TileOut) {
		int32x4_t acc[TileBatches];
		for (int t = 0; t < TileBatches; ++t)
			acc[t] = vld1q_s32(bias + o0 + t * 4);

		accumLinearTile<TileBatches, InSize, SignedInput>(acc, in, weight + o0 * InSize);

		for (int t = 0; t < TileBatches; t += 4) {
			const int8x16_t res = pack4I32ToI8<Shift, NoReLU>(acc[t + 0], acc[t + 1], acc[t + 2], acc[t + 3], zero);
			vst1q_s8(out + o0 + t * 4, res);
		}
	}
}

// 4-sample batched linear + fused CReLU (and optional fused dot2U7I8 against up1 into dotsum).
// Weights are tile-major (TileOut = 16): ChunkSize = 8 for NEON_I8MM (smmla), ChunkSize = 4 otherwise.
template <int OutSize, int InSize, bool SignedInput, int Shift, bool NoReLU, bool FuseDot2 = false>
void linearI8CreluBatch4(int8_t* out0, int8_t* out1, int8_t* out2, int8_t* out3, const int8_t* in0, const int8_t* in1,
						 const int8_t* in2, const int8_t* in3, const int8_t weight[OutSize * InSize],
						 const int32_t bias[OutSize], const int8_t* const up1Ptr[4] = nullptr) {
	static_assert(OutSize % 16 == 0 && InSize % 16 == 0);
	const int8x16_t zero = vdupq_n_s8(0);
	constexpr int TileOut = 16;

	auto emitTile = [&](int o0, int8x16_t r0, int8x16_t r1, int8x16_t r2, int8x16_t r3) {
		if constexpr (FuseDot2) {
			const int16x8_t d0 = vshrq_n_s16(dot2U7I8Vec(vld1q_s8(up1Ptr[0] + o0), r0), 7);
			const int16x8_t d1 = vshrq_n_s16(dot2U7I8Vec(vld1q_s8(up1Ptr[1] + o0), r1), 7);
			const int16x8_t d2 = vshrq_n_s16(dot2U7I8Vec(vld1q_s8(up1Ptr[2] + o0), r2), 7);
			const int16x8_t d3 = vshrq_n_s16(dot2U7I8Vec(vld1q_s8(up1Ptr[3] + o0), r3), 7);
			const int outOff = o0 / 2;
			vst1_s8(out0 + outOff, vqmovn_s16(d0));
			vst1_s8(out1 + outOff, vqmovn_s16(d1));
			vst1_s8(out2 + outOff, vqmovn_s16(d2));
			vst1_s8(out3 + outOff, vqmovn_s16(d3));
		} else {
			vst1q_s8(out0 + o0, r0);
			vst1q_s8(out1 + o0, r1);
			vst1q_s8(out2 + o0, r2);
			vst1q_s8(out3 + o0, r3);
		}
	};

#if defined(USE_NEON_I8MM)
	constexpr int TilePairs = TileOut / 2; // 8 output pairs x 2 sample-pairs = 16 accumulators.
	for (int o0 = 0; o0 < OutSize; o0 += TileOut) {
		int32x4_t accA[TilePairs];
		int32x4_t accB[TilePairs];
		for (int p = 0; p < TilePairs; ++p) {
			accA[p] = vdupq_n_s32(0);
			accB[p] = vdupq_n_s32(0);
		}

		const int8_t* w = weight + o0 * InSize;
		for (int k16 = 0; k16 < InSize; k16 += 16) {
			// Load 16 input bytes once per sample (halving input load instructions vs 8-byte loads).
			const int64x2_t q0 = vreinterpretq_s64_s8(vld1q_s8(in0 + k16));
			const int64x2_t q1 = vreinterpretq_s64_s8(vld1q_s8(in1 + k16));
			const int64x2_t q2 = vreinterpretq_s64_s8(vld1q_s8(in2 + k16));
			const int64x2_t q3 = vreinterpretq_s64_s8(vld1q_s8(in3 + k16));

			const int8x16_t inA0 = vreinterpretq_s8_s64(vzip1q_s64(q0, q1));
			const int8x16_t inB0 = vreinterpretq_s8_s64(vzip1q_s64(q2, q3));
			for (int p = 0; p < TilePairs; ++p) {
				const int8x16_t wp = vld1q_s8(w + p * 16);
				accA[p] = vmmlaq_s32(accA[p], inA0, wp);
				accB[p] = vmmlaq_s32(accB[p], inB0, wp);
			}
			w += TileOut * 8;

			const int8x16_t inA1 = vreinterpretq_s8_s64(vzip2q_s64(q0, q1));
			const int8x16_t inB1 = vreinterpretq_s8_s64(vzip2q_s64(q2, q3));
			for (int p = 0; p < TilePairs; ++p) {
				const int8x16_t wp = vld1q_s8(w + p * 16);
				accA[p] = vmmlaq_s32(accA[p], inA1, wp);
				accB[p] = vmmlaq_s32(accB[p], inB1, wp);
			}
			w += TileOut * 8;
		}

		int32x4_t s0[4], s1[4], s2[4], s3[4];
		for (int q = 0; q < 4; ++q) {
			const int32x4_t b = vld1q_s32(bias + o0 + q * 4);
			const int64x2_t a0 = vreinterpretq_s64_s32(accA[2 * q + 0]);
			const int64x2_t a1 = vreinterpretq_s64_s32(accA[2 * q + 1]);
			const int64x2_t b0 = vreinterpretq_s64_s32(accB[2 * q + 0]);
			const int64x2_t b1 = vreinterpretq_s64_s32(accB[2 * q + 1]);
			s0[q] = vaddq_s32(vreinterpretq_s32_s64(vzip1q_s64(a0, a1)), b);
			s1[q] = vaddq_s32(vreinterpretq_s32_s64(vzip2q_s64(a0, a1)), b);
			s2[q] = vaddq_s32(vreinterpretq_s32_s64(vzip1q_s64(b0, b1)), b);
			s3[q] = vaddq_s32(vreinterpretq_s32_s64(vzip2q_s64(b0, b1)), b);
		}
		const int8x16_t r0 = pack4I32ToI8<Shift, NoReLU>(s0[0], s0[1], s0[2], s0[3], zero);
		const int8x16_t r1 = pack4I32ToI8<Shift, NoReLU>(s1[0], s1[1], s1[2], s1[3], zero);
		const int8x16_t r2 = pack4I32ToI8<Shift, NoReLU>(s2[0], s2[1], s2[2], s2[3], zero);
		const int8x16_t r3 = pack4I32ToI8<Shift, NoReLU>(s3[0], s3[1], s3[2], s3[3], zero);
		emitTile(o0, r0, r1, r2, r3);
	}
#else
	constexpr int TileBatches = TileOut / 4; // 4 output batches x 4 samples = 16 accumulators.
	for (int o0 = 0; o0 < OutSize; o0 += TileOut) {
		int32x4_t acc[4][TileBatches];
		for (int t = 0; t < TileBatches; ++t) {
			const int32x4_t b0 = vld1q_s32(bias + o0 + t * 4);
			acc[0][t] = b0;
			acc[1][t] = b0;
			acc[2][t] = b0;
			acc[3][t] = b0;
		}

		const int8_t* w = weight + o0 * InSize;
#if defined(USE_NEON_DOTPROD)
		for (int i16 = 0; i16 < InSize; i16 += 16) {
			const int8x16_t v0 = vld1q_s8(in0 + i16);
			const int8x16_t v1 = vld1q_s8(in1 + i16);
			const int8x16_t v2 = vld1q_s8(in2 + i16);
			const int8x16_t v3 = vld1q_s8(in3 + i16);
			auto laneStep = [&](auto laneTag) {
				constexpr int Lane = decltype(laneTag)::value;
				for (int t = 0; t < TileBatches; ++t) {
					const int8x16_t wt = vld1q_s8(w + t * 16);
					acc[0][t] = vdotq_laneq_s32(acc[0][t], wt, v0, Lane);
					acc[1][t] = vdotq_laneq_s32(acc[1][t], wt, v1, Lane);
					acc[2][t] = vdotq_laneq_s32(acc[2][t], wt, v2, Lane);
					acc[3][t] = vdotq_laneq_s32(acc[3][t], wt, v3, Lane);
				}
				w += TileOut * 4;
			};
			laneStep(std::integral_constant<int, 0>{});
			laneStep(std::integral_constant<int, 1>{});
			laneStep(std::integral_constant<int, 2>{});
			laneStep(std::integral_constant<int, 3>{});
		}
#else
		for (int i16 = 0; i16 < InSize; i16 += 16) {
			const int16x8_t q[4] = {
				vreinterpretq_s16_s8(vld1q_s8(in0 + i16)),
				vreinterpretq_s16_s8(vld1q_s8(in1 + i16)),
				vreinterpretq_s16_s8(vld1q_s8(in2 + i16)),
				vreinterpretq_s16_s8(vld1q_s8(in3 + i16)),
			};
			auto pairStep = [&](auto pairTag) {
				constexpr int Pair = decltype(pairTag)::value;
				// TileOut = 16 -> 2 octets x 2 chunks = 4 weight vectors reused across all 4 samples.
				const int8x16_t wa0 = vld1q_s8(w + 0);
				const int8x16_t wa1 = vld1q_s8(w + 16);
				const int8x16_t wb0 = vld1q_s8(w + 32);
				const int8x16_t wb1 = vld1q_s8(w + 48);
				for (int s = 0; s < 4; ++s) {
					const int8x16_t xA = vreinterpretq_s8_s16(vdupq_laneq_s16(q[s], 2 * Pair + 0));
					const int8x16_t xB = vreinterpretq_s8_s16(vdupq_laneq_s16(q[s], 2 * Pair + 1));
					if constexpr (SignedInput) {
						dot2I8I8Octet(acc[s][0], acc[s][1], xA, wa0);
						dot2I8I8Octet(acc[s][2], acc[s][3], xA, wa1);
						dot2I8I8Octet(acc[s][0], acc[s][1], xB, wb0);
						dot2I8I8Octet(acc[s][2], acc[s][3], xB, wb1);
					} else {
						dot2x2U7I8Octet(acc[s][0], acc[s][1], xA, xB, wa0, wb0);
						dot2x2U7I8Octet(acc[s][2], acc[s][3], xA, xB, wa1, wb1);
					}
				}
				w += TileOut * 4;
			};
			pairStep(std::integral_constant<int, 0>{});
			pairStep(std::integral_constant<int, 1>{});
			pairStep(std::integral_constant<int, 2>{});
			pairStep(std::integral_constant<int, 3>{});
		}
#endif

		const int8x16_t r0 = pack4I32ToI8<Shift, NoReLU>(acc[0][0], acc[0][1], acc[0][2], acc[0][3], zero);
		const int8x16_t r1 = pack4I32ToI8<Shift, NoReLU>(acc[1][0], acc[1][1], acc[1][2], acc[1][3], zero);
		const int8x16_t r2 = pack4I32ToI8<Shift, NoReLU>(acc[2][0], acc[2][1], acc[2][2], acc[2][3], zero);
		const int8x16_t r3 = pack4I32ToI8<Shift, NoReLU>(acc[3][0], acc[3][1], acc[3][2], acc[3][3], zero);
		emitTile(o0, r0, r1, r2, r3);
	}
#endif
}

// Final 4-output value layer (OutSize=4, InSize=64, unsigned u7 input).
// Row-major weights under DotProd/I8MM use 4-vector vdotq_s32 + vpaddq_s32 horizontal sum.
inline void linearI8Out4(int32_t out[4], const int8_t in[ValueDim], const int8_t weight[4 * ValueDim],
						 const int32_t bias[4]) {
#if defined(USE_NEON_DOTPROD)
	int32x4_t s0 = vdupq_n_s32(0), s1 = s0, s2 = s0, s3 = s0;
	for (int k = 0; k < ValueDim; k += 16) {
		const int8x16_t inv = vld1q_s8(in + k);
		s0 = vdotq_s32(s0, inv, vld1q_s8(weight + 0 * ValueDim + k));
		s1 = vdotq_s32(s1, inv, vld1q_s8(weight + 1 * ValueDim + k));
		s2 = vdotq_s32(s2, inv, vld1q_s8(weight + 2 * ValueDim + k));
		s3 = vdotq_s32(s3, inv, vld1q_s8(weight + 3 * ValueDim + k));
	}
	const int32x4_t p01 = vpaddq_s32(s0, s1);
	const int32x4_t p23 = vpaddq_s32(s2, s3);
	const int32x4_t sum = vpaddq_s32(p01, p23);
	vst1q_s32(out, vaddq_s32(sum, vld1q_s32(bias)));
#else
	int32x4_t acc = vld1q_s32(bias);
	const int8_t* w = weight;
	for (int i16 = 0; i16 < ValueDim; i16 += 16) {
		const int16x8_t in16 = vreinterpretq_s16_s8(vld1q_s8(in + i16));
		auto pairStep = [&](auto pairTag) {
			constexpr int Pair = decltype(pairTag)::value;
			const int8x8_t xA = vreinterpret_s8_s16(vdup_laneq_s16(in16, 2 * Pair + 0));
			const int8x8_t xB = vreinterpret_s8_s16(vdup_laneq_s16(in16, 2 * Pair + 1));
			const int8x16_t w4 = vld1q_s8(w);
			int16x8_t p = vmull_s8(xA, vget_low_s8(w4));
			p = vmlal_s8(p, xB, vget_high_s8(w4));
			acc = vpadalq_s16(acc, p);
			w += 16;
		};
		pairStep(std::integral_constant<int, 0>{});
		pairStep(std::integral_constant<int, 1>{});
		pairStep(std::integral_constant<int, 2>{});
		pairStep(std::integral_constant<int, 3>{});
	}
	vst1q_s32(out, acc);
#endif
}

// Single-sample fused StarBlock (value_center, 64->128/128->64->64):
// tiles 32 outputs at once (8 up1 + 8 up2 = 16 accumulators), reading input once and
// fusing dot2U7I8 directly into dotsum with zero up1/up2 stack arrays.
template <int OutSize, int InSize>
void starBlockFused(int8_t out[OutSize], const int8_t in[InSize], const StarBlockWeight<OutSize, InSize>& w) {
	static_assert(OutSize == ValueDim && InSize == FeatureDim);
	constexpr int TileOut = 32;
	constexpr int TileBatches = TileOut / 4; // 8 up1 + 8 up2 = 16 accumulators.
	const int8x16_t zero = vdupq_n_s8(0);
	alignas(16) int8_t dotsum[OutSize];

	for (int o0 = 0; o0 < OutSize * 2; o0 += TileOut) {
		int32x4_t u1[TileBatches], u2[TileBatches];
		for (int t = 0; t < TileBatches; ++t) {
			u1[t] = vld1q_s32(w.value_corner_up1.bias + o0 + t * 4);
			u2[t] = vld1q_s32(w.value_corner_up2.bias + o0 + t * 4);
		}
		const int8_t* w1 = w.value_corner_up1.weight + o0 * InSize;
		const int8_t* w2 = w.value_corner_up2.weight + o0 * InSize;
		constexpr int ChunkBytes = TileBatches * 16;

#if defined(USE_NEON_DOTPROD)
		for (int i16 = 0; i16 < InSize; i16 += 16) {
			const int8x16_t in16 = vld1q_s8(in + i16);
			auto laneStep = [&](auto laneTag) {
				constexpr int Lane = decltype(laneTag)::value;
				for (int t = 0; t < TileBatches; ++t) {
					u1[t] = vdotq_laneq_s32(u1[t], vld1q_s8(w1 + t * 16), in16, Lane);
					u2[t] = vdotq_laneq_s32(u2[t], vld1q_s8(w2 + t * 16), in16, Lane);
				}
				w1 += ChunkBytes;
				w2 += ChunkBytes;
			};
			laneStep(std::integral_constant<int, 0>{});
			laneStep(std::integral_constant<int, 1>{});
			laneStep(std::integral_constant<int, 2>{});
			laneStep(std::integral_constant<int, 3>{});
		}
#else
		constexpr int TileOcts = TileBatches / 2;
		constexpr int HalfChunkBytes = TileOcts * 16;
		for (int i16 = 0; i16 < InSize; i16 += 16) {
			const int16x8_t in16 = vreinterpretq_s16_s8(vld1q_s8(in + i16));
			auto pairStep = [&](auto pairTag) {
				constexpr int Pair = decltype(pairTag)::value;
				const int8x16_t xA = vreinterpretq_s8_s16(vdupq_laneq_s16(in16, 2 * Pair + 0));
				const int8x16_t xB = vreinterpretq_s8_s16(vdupq_laneq_s16(in16, 2 * Pair + 1));
				for (int g = 0; g < TileOcts; ++g) {
					dot2x2U7I8Octet(u1[2 * g + 0], u1[2 * g + 1], xA, xB, vld1q_s8(w1 + g * 16),
									vld1q_s8(w1 + HalfChunkBytes + g * 16));
					dot2x2U7I8Octet(u2[2 * g + 0], u2[2 * g + 1], xA, xB, vld1q_s8(w2 + g * 16),
									vld1q_s8(w2 + HalfChunkBytes + g * 16));
				}
				w1 += ChunkBytes;
				w2 += ChunkBytes;
			};
			pairStep(std::integral_constant<int, 0>{});
			pairStep(std::integral_constant<int, 1>{});
			pairStep(std::integral_constant<int, 2>{});
			pairStep(std::integral_constant<int, 3>{});
		}
#endif

		const int8x16_t p1Lo = pack4I32ToI8<7, false>(u1[0], u1[1], u1[2], u1[3], zero);
		const int8x16_t p1Hi = pack4I32ToI8<7, false>(u1[4], u1[5], u1[6], u1[7], zero);
		const int8x16_t p2Lo = pack4I32ToI8<7, true>(u2[0], u2[1], u2[2], u2[3], zero);
		const int8x16_t p2Hi = pack4I32ToI8<7, true>(u2[4], u2[5], u2[6], u2[7], zero);
		const int16x8_t d0 = vshrq_n_s16(dot2U7I8Vec(p1Lo, p2Lo), 7);
		const int16x8_t d1 = vshrq_n_s16(dot2U7I8Vec(p1Hi, p2Hi), 7);
		vst1q_s8(dotsum + o0 / 2, vqmovn_high_s16(vqmovn_s16(d0), d1));
	}

	linearI8Crelu<OutSize, OutSize, true, 7, false>(out, dotsum, w.value_corner_down.weight, w.value_corner_down.bias);
}

template <int OutSize, int InSize>
void starBlock4(int8_t* out0, int8_t* out1, int8_t* out2, int8_t* out3, const int8_t* in0, const int8_t* in1,
				const int8_t* in2, const int8_t* in3, const StarBlockWeight<OutSize, InSize>& w) {
	alignas(16) int8_t up1[4][OutSize * 2];
	alignas(16) int8_t dotsum[4][OutSize];

	linearI8CreluBatch4<OutSize * 2, InSize, false, 7, false, false>(
		up1[0], up1[1], up1[2], up1[3], in0, in1, in2, in3, w.value_corner_up1.weight, w.value_corner_up1.bias);
	const int8_t* const up1Ptr[4] = {up1[0], up1[1], up1[2], up1[3]};
	// Fused up2 + dot2U7I8 eliminates the 512-byte up2[4][128] stack buffer and its round-trip traffic.
	linearI8CreluBatch4<OutSize * 2, InSize, false, 7, true, true>(dotsum[0], dotsum[1], dotsum[2], dotsum[3], in0, in1,
																   in2, in3, w.value_corner_up2.weight,
																   w.value_corner_up2.bias, up1Ptr);

	linearI8CreluBatch4<OutSize, OutSize, true, 7, false, false>(out0, out1, out2, out3, dotsum[0], dotsum[1],
																 dotsum[2], dotsum[3], w.value_corner_down.weight,
																 w.value_corner_down.bias);
}

inline void sumValueGroups(int32_t global[FeatureDim], const ValueSumType& valueSum) {
	for (int off = 0; off < FeatureDim; off += 4) {
		int32x4_t acc = vld1q_s32(valueSum.group[0][0].data() + off);
		acc = vaddq_s32(acc, vld1q_s32(valueSum.group[0][1].data() + off));
		acc = vaddq_s32(acc, vld1q_s32(valueSum.group[0][2].data() + off));
		acc = vaddq_s32(acc, vld1q_s32(valueSum.group[1][0].data() + off));
		acc = vaddq_s32(acc, vld1q_s32(valueSum.group[1][1].data() + off));
		acc = vaddq_s32(acc, vld1q_s32(valueSum.group[1][2].data() + off));
		acc = vaddq_s32(acc, vld1q_s32(valueSum.group[2][0].data() + off));
		acc = vaddq_s32(acc, vld1q_s32(valueSum.group[2][1].data() + off));
		acc = vaddq_s32(acc, vld1q_s32(valueSum.group[2][2].data() + off));
		vst1q_s32(global + off, acc);
	}
}

// 4-candidate transposed IEEE-754 policy scorer matching backend::scalar/SSE/AVX2/AVX512 bit-for-bit:
// s8 = p[0..7] + p[8..15], s4 = s8[0..3] + s8[4..7], final = ((s4[0]+s4[2]) + (s4[1]+s4[3])) + bias.
NNUE_FORCE_INLINE void scorePolicy4(float* dst, const int32x4_t a[4][4], const float* outWPtr, float outBias) {
	const int32x4_t zero = vdupq_n_s32(0);
	const float32x4_t w0 = vld1q_f32(outWPtr + 0);
	const float32x4_t w1 = vld1q_f32(outWPtr + 4);
	const float32x4_t w2 = vld1q_f32(outWPtr + 8);
	const float32x4_t w3 = vld1q_f32(outWPtr + 12);
	auto to4 = [&](const int32x4_t row[4]) -> float32x4_t {
		const float32x4_t p0 = vmulq_f32(vcvtq_f32_s32(vmaxq_s32(row[0], zero)), w0);
		const float32x4_t p1 = vmulq_f32(vcvtq_f32_s32(vmaxq_s32(row[1], zero)), w1);
		const float32x4_t p2 = vmulq_f32(vcvtq_f32_s32(vmaxq_s32(row[2], zero)), w2);
		const float32x4_t p3 = vmulq_f32(vcvtq_f32_s32(vmaxq_s32(row[3], zero)), w3);
		return vaddq_f32(vaddq_f32(p0, p2), vaddq_f32(p1, p3));
	};
	const float32x4_t r0 = to4(a[0]);
	const float32x4_t r1 = to4(a[1]);
	const float32x4_t r2 = to4(a[2]);
	const float32x4_t r3 = to4(a[3]);

	const float64x2_t t0 = vreinterpretq_f64_f32(vtrn1q_f32(r0, r1));
	const float64x2_t t1 = vreinterpretq_f64_f32(vtrn2q_f32(r0, r1));
	const float64x2_t t2 = vreinterpretq_f64_f32(vtrn1q_f32(r2, r3));
	const float64x2_t t3 = vreinterpretq_f64_f32(vtrn2q_f32(r2, r3));

	const float32x4_t c0 = vreinterpretq_f32_f64(vzip1q_f64(t0, t2));
	const float32x4_t c2 = vreinterpretq_f32_f64(vzip2q_f64(t0, t2));
	const float32x4_t c1 = vreinterpretq_f32_f64(vzip1q_f64(t1, t3));
	const float32x4_t c3 = vreinterpretq_f32_f64(vzip2q_f64(t1, t3));

	const float32x4_t sum = vaddq_f32(vaddq_f32(c0, c2), vaddq_f32(c1, c3));
	vst1q_f32(dst, vaddq_f32(sum, vdupq_n_f32(outBias)));
}

NNUE_FORCE_INLINE void accumulateConvAndValue(const Weight& w, int cx, int cy, int16x8_t oldFeats[8],
											  int16x8_t newFeats[8], std::array<int16_t, FeatDWConvDim>* deltaConv,
											  ValueSumType& valueSumNew) {
	// Every lane of oldFeats[0..3] and newFeats[0..3] is non-negative after ReLU.
	// When all lanes are < 8192 (always true for Mix9SVQ weights), 2*feat <= 16382 and 4*feat <= 32764
	// never wrap int16_t, so sqdmulh(convW, feat << 1) == mulhi16(convW, feat << 2) bit-for-bit
	// using 1 instruction instead of 3 (smull + smull2 + uzp2).
	const int16x8_t anyOld = vorrq_s16(vorrq_s16(oldFeats[0], oldFeats[1]), vorrq_s16(oldFeats[2], oldFeats[3]));
	const int16x8_t anyNew = vorrq_s16(vorrq_s16(newFeats[0], newFeats[1]), vorrq_s16(newFeats[2], newFeats[3]));
	const uint16_t maxFeat = vmaxvq_u16(vreinterpretq_u16_s16(vorrq_s16(anyOld, anyNew)));
	const int outerBase = cy * OuterBoardDim + cx;

	if (maxFeat < 8192u) [[likely]] {
		const int16x8_t o0 = slli16<1>(oldFeats[0]);
		const int16x8_t o1 = slli16<1>(oldFeats[1]);
		const int16x8_t o2 = slli16<1>(oldFeats[2]);
		const int16x8_t o3 = slli16<1>(oldFeats[3]);
		const int16x8_t n0 = slli16<1>(newFeats[0]);
		const int16x8_t n1 = slli16<1>(newFeats[1]);
		const int16x8_t n2 = slli16<1>(newFeats[2]);
		const int16x8_t n3 = slli16<1>(newFeats[3]);

		for (int dy = 0, rowOff = outerBase; dy <= 2; ++dy, rowOff += OuterBoardDim) {
			for (int dx = 0; dx <= 2; ++dx) {
				const int16_t* cw = w.feature_dwconv_weight[8 - dy * 3 - dx];
				int16_t* cp = deltaConv[rowOff + dx].data();

				const int16x8_t w0 = vld1q_s16(cw + 0);
				const int16x8_t w1 = vld1q_s16(cw + 8);
				const int16x8_t w2 = vld1q_s16(cw + 16);
				const int16x8_t w3 = vld1q_s16(cw + 24);

				const int16x8_t d0 = vsubq_s16(vqdmulhq_s16(w0, n0), vqdmulhq_s16(w0, o0));
				const int16x8_t d1 = vsubq_s16(vqdmulhq_s16(w1, n1), vqdmulhq_s16(w1, o1));
				const int16x8_t d2 = vsubq_s16(vqdmulhq_s16(w2, n2), vqdmulhq_s16(w2, o2));
				const int16x8_t d3 = vsubq_s16(vqdmulhq_s16(w3, n3), vqdmulhq_s16(w3, o3));

				vst1q_s16(cp + 0, vaddq_s16(vld1q_s16(cp + 0), d0));
				vst1q_s16(cp + 8, vaddq_s16(vld1q_s16(cp + 8), d1));
				vst1q_s16(cp + 16, vaddq_s16(vld1q_s16(cp + 16), d2));
				vst1q_s16(cp + 24, vaddq_s16(vld1q_s16(cp + 24), d3));
			}
		}
	} else {
		for (int b = 0; b < 4; ++b) {
			oldFeats[b] = slli16<2>(oldFeats[b]);
			newFeats[b] = slli16<2>(newFeats[b]);
		}
		for (int dy = 0, rowOff = outerBase; dy <= 2; ++dy, rowOff += OuterBoardDim) {
			for (int dx = 0; dx <= 2; ++dx) {
				const int16_t* convWeightBase = w.feature_dwconv_weight[8 - dy * 3 - dx];
				int16_t* convPtr = deltaConv[rowOff + dx].data();
				for (int b = 0; b < 4; ++b) {
					const int16x8_t convW = vld1q_s16(convWeightBase + b * 8);
					const int16x8_t delta = vsubq_s16(mulhi16(convW, newFeats[b]), mulhi16(convW, oldFeats[b]));
					vst1q_s16(convPtr + b * 8, vaddq_s16(vld1q_s16(convPtr + b * 8), delta));
				}
			}
		}
	}

	int32_t* vGroup = valueSumNew.group[GroupIndex15[cy]][GroupIndex15[cx]].data();
	for (int b = 4; b < 8; ++b) {
		const int16x8_t diff = vsubq_s16(newFeats[b], oldFeats[b]);
		const int off0 = (2 * b + 0) * 4;
		const int off1 = (2 * b + 1) * 4;
		// Single-instruction saddw / saddw2 widen-and-add on ARM64.
		vst1q_s32(vGroup + off0, vaddw_s16(vld1q_s32(vGroup + off0), vget_low_s16(diff)));
		vst1q_s32(vGroup + off1, vaddw_high_s16(vld1q_s32(vGroup + off1), diff));
	}
}

} // namespace

const char* isaName() {
#if defined(USE_NEON_I8MM)
	return "NEON_I8MM native";
#elif defined(USE_NEON_DOTPROD)
	return "NEON_DOTPROD native";
#else
	return "NEON native";
#endif
}

void preprocessWeights(Weight& w) {
	constexpr int LinearChunk = HasDotProd ? 4 : 2;
	constexpr int Batch4Chunk = HasI8mm ? 8 : LinearChunk;
	for (int bucketIdx = 0; bucketIdx < NumHeadBucket; ++bucketIdx) {
		auto& b = w.buckets[bucketIdx];
		transposeTiles<PolicyDim * 2, FeatureDim, LinearChunk, 64>(b.policy_pwconv_layer_l1.weight);
		// ChunkSize=1 dynamic policy layout matches ARM64 smlal/smlal2 indexed accumulation;
		// TileOut=64 makes all 8 weight tiles + 16-row bias tail 100% contiguous.
		transposeDynamicWeightRowsChunk1<PolicyPWConvDim, PolicyDim, PolicyDim * 2>(b.policy_pwconv_layer_l2.weight,
																					b.policy_pwconv_layer_l2.bias);
		transposeTiles<PolicyPWConvDim * PolicyDim + PolicyPWConvDim, PolicyDim * 2, LinearChunk, 64>(
			b.policy_pwconv_layer_l2.weight);

		auto prepStarSingle = [](auto& sb) {
			constexpr int Out = ValueDim;
			constexpr int In = sizeof(sb.value_corner_up1.weight) / (Out * 2);
			transposeTiles<Out * 2, In, LinearChunk, 32>(sb.value_corner_up1.weight);
			transposeTiles<Out * 2, In, LinearChunk, 32>(sb.value_corner_up2.weight);
			transposeTiles<Out, Out, LinearChunk, 64>(sb.value_corner_down.weight);
		};
		auto prepStarBatch4 = [](auto& sb) {
			constexpr int Out = ValueDim;
			constexpr int In = sizeof(sb.value_corner_up1.weight) / (Out * 2);
			transposeTiles<Out * 2, In, Batch4Chunk, 16>(sb.value_corner_up1.weight);
			transposeTiles<Out * 2, In, Batch4Chunk, 16>(sb.value_corner_up2.weight);
			transposeTiles<Out, Out, Batch4Chunk, 16>(sb.value_corner_down.weight);
		};

		prepStarBatch4(b.value_corner);
		prepStarBatch4(b.value_edge);
		prepStarSingle(b.value_center);
		prepStarBatch4(b.value_quad);

		transposeTiles<ValueDim, FeatureDim + ValueDim * 4, LinearChunk, 64>(b.value_l1.weight);
		transposeTiles<ValueDim, ValueDim, LinearChunk, 64>(b.value_l2.weight);
		if constexpr (!HasDotProd) {
			transposeTiles<4, ValueDim, 2, 4>(b.value_l3.weight);
		}
	}
}

void accumInit(const Weight& w, const std::array<uint32_t, 4>* indexTable, std::array<int16_t, FeatureDim>* mapSum,
			   std::array<int16_t, FeatDWConvDim>* mapConv, ValueSumType& valueSum0) {
	const int16x8_t zero = vdupq_n_s16(0);
	for (int i = 0; i < OuterCells; ++i)
		std::memcpy(mapConv[i].data(), w.feature_dwconv_bias, sizeof(w.feature_dwconv_bias));
	std::memset(&valueSum0, 0, sizeof(valueSum0));

	for (int y = 0, innerIdx = 0; y < BoardDim; ++y) {
		for (int x = 0; x < BoardDim; ++x, ++innerIdx) {
			int16_t* ms = mapSum[innerIdx].data();
			for (int b = 0; b < 8; ++b) {
				int16x8_t sum = zero;
				for (int dir = 0; dir < 4; ++dir) {
					const int m = dir / 2;
					const int cb = w.mapping_index[m][indexTable[innerIdx][dir]];
					sum = vaddq_s16(sum, vld1q_s16(w.codebook[m][cb] + b * 8));
				}
				vst1q_s16(ms + b * 8, sum);
			}

			for (int b = 0; b < 4; ++b) {
				const int16x8_t feat = slli16<2>(vmaxq_s16(vld1q_s16(ms + b * 8), zero));
				for (int dy = 0; dy <= 2; ++dy) {
					for (int dx = 0; dx <= 2; ++dx) {
						const int outerIdx = (y + dy) * OuterBoardDim + (x + dx);
						const int16x8_t convW = vld1q_s16(w.feature_dwconv_weight[8 - dy * 3 - dx] + b * 8);
						int16_t* dst = mapConv[outerIdx].data() + b * 8;
						vst1q_s16(dst, vaddq_s16(vld1q_s16(dst), mulhi16(convW, feat)));
					}
				}
			}

			int32_t* vGroup = valueSum0.group[GroupIndex15[y]][GroupIndex15[x]].data();
			for (int b = 4; b < 8; ++b) {
				const int16x8_t feat = vmaxq_s16(vld1q_s16(ms + b * 8), zero);
				const int off0 = (2 * b + 0) * 4;
				const int off1 = (2 * b + 1) * 4;
				vst1q_s32(vGroup + off0, vaddw_s16(vld1q_s32(vGroup + off0), vget_low_s16(feat)));
				vst1q_s32(vGroup + off1, vaddw_high_s16(vld1q_s32(vGroup + off1), feat));
			}
		}
	}

	for (int y = 0, outerIdx = OuterBoardDim + 1; y < BoardDim; ++y, outerIdx += 2) {
		for (int x = 0; x < BoardDim; ++x, ++outerIdx) {
			int32_t* vGroup = valueSum0.group[GroupIndex15[y]][GroupIndex15[x]].data();
			for (int b = 0; b < 4; ++b) {
				const int16x8_t feat = vmaxq_s16(vld1q_s16(mapConv[outerIdx].data() + b * 8), zero);
				const int off0 = (2 * b + 0) * 4;
				const int off1 = (2 * b + 1) * 4;
				vst1q_s32(vGroup + off0, vaddw_s16(vld1q_s32(vGroup + off0), vget_low_s16(feat)));
				vst1q_s32(vGroup + off1, vaddw_high_s16(vld1q_s32(vGroup + off1), feat));
			}
		}
	}
}

void accumUpdateMapSum(const Weight& w, int centerNewIdx, const uint16_t centerNewCb[4], const MapSumChange* changes,
					   int firstDiagonal, int changeCount, std::array<int16_t, FeatureDim>* mapSum) {
	{
		const int16_t* cb0 = w.codebook[0][centerNewCb[0]];
		const int16_t* cb1 = w.codebook[0][centerNewCb[1]];
		const int16_t* cb2 = w.codebook[1][centerNewCb[2]];
		const int16_t* cb3 = w.codebook[1][centerNewCb[3]];
		int16_t* dst = mapSum[centerNewIdx].data();
		for (int b = 0; b < 8; ++b) {
			const int off = b * 8;
			const int16x8_t sum01 = vaddq_s16(vld1q_s16(cb0 + off), vld1q_s16(cb1 + off));
			const int16x8_t sum23 = vaddq_s16(vld1q_s16(cb2 + off), vld1q_s16(cb3 + off));
			vst1q_s16(dst + off, vaddq_s16(sum01, sum23));
		}
	}

	const int firstRayRow = centerNewIdx + 1;
	constexpr int PrefetchAhead = 4;
	auto applyRange = [&](int begin, int end, int mappingIdx) {
		const auto* const cbRows = w.codebook[mappingIdx];
		for (int i = begin; i < end; ++i) {
			if (i + PrefetchAhead < end) {
				const auto& next = changes[i + PrefetchAhead];
				prefetchFeature(cbRows[next.oldCodebookIdx]);
				prefetchFeature(cbRows[next.newCodebookIdx]);
				prefetchFeature(mapSum[next.oldMapIdx].data());
			}
			const MapSumChange& c = changes[i];
			const int16_t* oldCb = cbRows[c.oldCodebookIdx];
			const int16_t* newCb = cbRows[c.newCodebookIdx];
			const int16_t* oldSrc = mapSum[c.oldMapIdx].data();
			int16_t* newDst = mapSum[firstRayRow + i].data();
			for (int b = 0; b < 8; ++b) {
				const int off = b * 8;
				const int16x8_t oldV = vld1q_s16(oldSrc + off);
				vst1q_s16(newDst + off, vaddq_s16(vsubq_s16(oldV, vld1q_s16(oldCb + off)), vld1q_s16(newCb + off)));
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
	const int16x8_t zero = vdupq_n_s16(0);
	for (int gi = 0; gi < ValueGroupGrid; ++gi)
		for (int gj = 0; gj < ValueGroupGrid; ++gj)
			for (int off = 0; off < FeatureDim; off += 4)
				vst1q_s32(valueSumNew.group[gi][gj].data() + off, vld1q_s32(valueSumOld.group[gi][gj].data() + off));

	for (int y = 0; y < BoardDim; ++y) {
		uint32_t bits = changedRows[y];
		while (bits) {
			const int x = std::countr_zero(bits);
			bits &= bits - 1;
			const int ij = y * BoardDim + x;
			const int16_t* oldSrc = mapSum[oldInner[ij]].data();
			const int16_t* newSrc = mapSum[newInner[ij]].data();
			int16x8_t oldFeats[8], newFeats[8];
			for (int b = 0; b < 8; ++b) {
				const int off = b * 8;
				oldFeats[b] = vmaxq_s16(vld1q_s16(oldSrc + off), zero);
				newFeats[b] = vmaxq_s16(vld1q_s16(newSrc + off), zero);
			}
			accumulateConvAndValue(w, x, y, oldFeats, newFeats, deltaConv, valueSumNew);
		}
	}
}

int accumCommitGroups(const uint32_t groupMasks[NumValueGroups], int newMapConvIdx, const uint16_t* prevOuterTbl,
					  uint16_t* curOuterTbl, std::array<int16_t, FeatDWConvDim>* mapConv,
					  std::array<int16_t, FeatDWConvDim>* deltaConv, ValueSumType& valueSumNew) {
	const int16x8_t zero = vdupq_n_s16(0);

	for (int g = 0; g < NumValueGroups; ++g) {
		uint32_t mask = groupMasks[g];
		if (!mask)
			continue;

		int32_t* vGroup = valueSumNew.group[g / ValueGroupGrid][g % ValueGroupGrid].data();
		int32x4_t acc[8];
		for (int t = 0; t < 8; ++t)
			acc[t] = vld1q_s32(vGroup + t * 4);

		const int baseOuter = GroupBaseOuter[g];
		while (mask & (mask - 1)) {
			const int b0 = std::countr_zero(mask);
			mask &= mask - 1;
			const int b1 = std::countr_zero(mask);
			mask &= mask - 1;
			const int o0 = baseOuter + GroupBitToOuterOff[b0];
			const int o1 = baseOuter + GroupBitToOuterOff[b1];
			const int old0 = prevOuterTbl[o0];
			const int old1 = prevOuterTbl[o1];
			curOuterTbl[o0] = static_cast<uint16_t>(newMapConvIdx);
			curOuterTbl[o1] = static_cast<uint16_t>(newMapConvIdx + 1);
			for (int b = 0; b < 4; ++b) {
				const int off = b * 8;
				const int16x8_t oldF0 = vld1q_s16(mapConv[old0].data() + off);
				const int16x8_t oldF1 = vld1q_s16(mapConv[old1].data() + off);
				const int16x8_t delF0 = vld1q_s16(deltaConv[o0].data() + off);
				const int16x8_t delF1 = vld1q_s16(deltaConv[o1].data() + off);
				vst1q_s16(deltaConv[o0].data() + off, zero);
				vst1q_s16(deltaConv[o1].data() + off, zero);
				const int16x8_t newF0 = vaddq_s16(oldF0, delF0);
				const int16x8_t newF1 = vaddq_s16(oldF1, delF1);
				vst1q_s16(mapConv[newMapConvIdx].data() + off, newF0);
				vst1q_s16(mapConv[newMapConvIdx + 1].data() + off, newF1);
				const int16x8_t df0 = vsubq_s16(vmaxq_s16(newF0, zero), vmaxq_s16(oldF0, zero));
				const int16x8_t df1 = vsubq_s16(vmaxq_s16(newF1, zero), vmaxq_s16(oldF1, zero));
				// saddl + add sums both int16 diffs directly into int32 in 2 instructions per half.
				acc[2 * b + 0] = vaddq_s32(acc[2 * b + 0], vaddl_s16(vget_low_s16(df0), vget_low_s16(df1)));
				acc[2 * b + 1] = vaddq_s32(acc[2 * b + 1], vaddl_high_s16(df0, df1));
			}
			newMapConvIdx += 2;
		}
		if (mask) {
			const int bit = std::countr_zero(mask);
			const int outerIdx = baseOuter + GroupBitToOuterOff[bit];
			const int oldMapConvIdx = prevOuterTbl[outerIdx];
			curOuterTbl[outerIdx] = static_cast<uint16_t>(newMapConvIdx);
			for (int b = 0; b < 4; ++b) {
				const int off = b * 8;
				const int16x8_t oldF = vld1q_s16(mapConv[oldMapConvIdx].data() + off);
				const int16x8_t delF = vld1q_s16(deltaConv[outerIdx].data() + off);
				vst1q_s16(deltaConv[outerIdx].data() + off, zero);
				const int16x8_t newF = vaddq_s16(oldF, delF);
				vst1q_s16(mapConv[newMapConvIdx].data() + off, newF);
				const int16x8_t df = vsubq_s16(vmaxq_s16(newF, zero), vmaxq_s16(oldF, zero));
				acc[2 * b + 0] = vaddw_s16(acc[2 * b + 0], vget_low_s16(df));
				acc[2 * b + 1] = vaddw_high_s16(acc[2 * b + 1], df);
			}
			++newMapConvIdx;
		}

		for (int t = 0; t < 8; ++t)
			vst1q_s32(vGroup + t * 4, acc[t]);
	}
	return newMapConvIdx;
}

std::tuple<float, float, float> evalValueHead(const ValueSumType& valueSum, const Weight::HeadBucket& bucket) {
	alignas(16) int32_t globalSum[FeatureDim];
	sumValueGroups(globalSum, valueSum);

	alignas(16) int8_t layer0[FeatureDim + ValueDim * 4];
	creluI32ToI8<FeatureDim, 8, true>(layer0, globalSum);

	alignas(16) int8_t group0[ValueGroupGrid][ValueGroupGrid][FeatureDim];
	for (int i = 0; i < ValueGroupGrid; ++i)
		for (int j = 0; j < ValueGroupGrid; ++j)
			creluI32ToI8<FeatureDim, 5, true>(group0[i][j], valueSum.group[i][j].data());

	alignas(16) int8_t group1[ValueGroupGrid][ValueGroupGrid][ValueDim];
	starBlock4<ValueDim, FeatureDim>(group1[0][0], group1[0][2], group1[2][0], group1[2][2], group0[0][0], group0[0][2],
									 group0[2][0], group0[2][2], bucket.value_corner);
	starBlock4<ValueDim, FeatureDim>(group1[0][1], group1[1][0], group1[1][2], group1[2][1], group0[0][1], group0[1][0],
									 group0[1][2], group0[2][1], bucket.value_edge);
	starBlockFused<ValueDim, FeatureDim>(group1[1][1], group0[1][1], bucket.value_center);

	alignas(16) int8_t group2[2][2][ValueDim];
	for (int off = 0; off < ValueDim; off += 16) {
		const int8x16_t v00 = vld1q_s8(group1[0][0] + off);
		const int8x16_t v01 = vld1q_s8(group1[0][1] + off);
		const int8x16_t v02 = vld1q_s8(group1[0][2] + off);
		const int8x16_t v10 = vld1q_s8(group1[1][0] + off);
		const int8x16_t v11 = vld1q_s8(group1[1][1] + off);
		const int8x16_t v12 = vld1q_s8(group1[1][2] + off);
		const int8x16_t v20 = vld1q_s8(group1[2][0] + off);
		const int8x16_t v21 = vld1q_s8(group1[2][1] + off);
		const int8x16_t v22 = vld1q_s8(group1[2][2] + off);

		const int8x16_t a01 = avgU8(v00, v01);
		const int8x16_t a11 = avgU8(v10, v11);
		const int8x16_t b01 = avgU8(v01, v02);
		const int8x16_t b11 = avgU8(v11, v12);
		vst1q_s8(group2[0][0] + off, avgU8(a01, a11));
		vst1q_s8(group2[0][1] + off, avgU8(b01, b11));
		vst1q_s8(group2[1][0] + off, avgU8(a11, avgU8(v20, v21)));
		vst1q_s8(group2[1][1] + off, avgU8(b11, avgU8(v21, v22)));
	}

	starBlock4<ValueDim, ValueDim>(layer0 + FeatureDim + 0 * ValueDim, layer0 + FeatureDim + 1 * ValueDim,
								   layer0 + FeatureDim + 2 * ValueDim, layer0 + FeatureDim + 3 * ValueDim, group2[0][0],
								   group2[0][1], group2[1][0], group2[1][1], bucket.value_quad);

	alignas(16) int8_t layer1[ValueDim];
	linearI8Crelu<ValueDim, FeatureDim + ValueDim * 4, false, 7, false>(layer1, layer0, bucket.value_l1.weight,
																		bucket.value_l1.bias);

	alignas(16) int8_t layer2[ValueDim];
	linearI8Crelu<ValueDim, ValueDim, false, 7, false>(layer2, layer1, bucket.value_l2.weight, bucket.value_l2.bias);

	alignas(16) int32_t layer3i32[4];
	linearI8Out4(layer3i32, layer2, bucket.value_l3.weight, bucket.value_l3.bias);

	constexpr float scale = 1.0f / (128 * 128);
	return {layer3i32[0] * scale, layer3i32[1] * scale, layer3i32[2] * scale};
}

void evalPolicyHead(const ValueSumType& valueSum, const Weight::HeadBucket& bucket,
					const std::array<int16_t, FeatDWConvDim>* mapConv, const uint16_t* curOuterTbl,
					const int* candidates, int count, float* scores) {
	alignas(16) int32_t globalSum[FeatureDim];
	sumValueGroups(globalSum, valueSum);

	alignas(16) int8_t layer0[FeatureDim];
	creluI32ToI8<FeatureDim, 8, true>(layer0, globalSum);

	alignas(16) int8_t layer1[PolicyDim * 2];
	linearI8Crelu<PolicyDim * 2, FeatureDim, false, 7, false>(layer1, layer0, bucket.policy_pwconv_layer_l1.weight,
															  bucket.policy_pwconv_layer_l1.bias);

	constexpr int DynWSize = PolicyPWConvDim * PolicyDim;
	alignas(16) int16_t pwconvW[DynWSize];
	alignas(16) int32_t pwBias[PolicyPWConvDim];

	// Tile-major policy hyper-layer 2: streams 8 contiguous 4 KB tiles + 1 contiguous 1 KB bias tail
	// directly into pwconvW and pwBias with zero multi-KB strides and zero intermediate int32 buffer.
	{
		const int8_t* l2W = bucket.policy_pwconv_layer_l2.weight;
		const int32_t* l2B = bucket.policy_pwconv_layer_l2.bias;
		constexpr int TileOut = 64;
		constexpr int TileBatches = TileOut / 4; // 16 accumulators.
		for (int o0 = 0; o0 < DynWSize; o0 += TileOut) {
			int32x4_t acc[TileBatches];
			for (int t = 0; t < TileBatches; ++t)
				acc[t] = vld1q_s32(l2B + o0 + t * 4);
			accumLinearTile<TileBatches, PolicyDim * 2, false>(acc, layer1, l2W + o0 * (PolicyDim * 2));
			for (int t = 0; t < TileBatches; t += 2) {
				const int16x8_t packed16 = vqmovn_high_s32(vqmovn_s32(acc[t]), acc[t + 1]);
				vst1q_s16(pwconvW + o0 + t * 4, packed16);
			}
		}

		int32x4_t bAcc[4];
		for (int t = 0; t < 4; ++t)
			bAcc[t] = vld1q_s32(l2B + DynWSize + t * 4);
		accumLinearTile<4, PolicyDim * 2, false>(bAcc, layer1, l2W + DynWSize * (PolicyDim * 2));
		for (int t = 0; t < 4; ++t)
			vst1q_s32(pwBias + t * 4, slli32<7>(bAcc[t]));
	}

	const int16x8_t zero = vdupq_n_s16(0);

	// 4-way batched ChunkSize=1 policy scoring via indexed smlal/smlal2.
	for (int i = 0; i < count; i += 4) {
		const int rem = std::min(4, count - i);
		const int16_t* p[4] = {
			mapConv[curOuterTbl[InnerToOuter[candidates[i + 0]]]].data(),
			mapConv[curOuterTbl[InnerToOuter[candidates[i + (rem > 1 ? 1 : 0)]]]].data(),
			mapConv[curOuterTbl[InnerToOuter[candidates[i + (rem > 2 ? 2 : 0)]]]].data(),
			mapConv[curOuterTbl[InnerToOuter[candidates[i + (rem > 3 ? 3 : 0)]]]].data(),
		};

		const int32x4_t b0 = vld1q_s32(pwBias + 0);
		const int32x4_t b1 = vld1q_s32(pwBias + 4);
		const int32x4_t b2 = vld1q_s32(pwBias + 8);
		const int32x4_t b3 = vld1q_s32(pwBias + 12);
		int32x4_t a[4][4];
		for (int k = 0; k < 4; ++k) {
			a[k][0] = b0;
			a[k][1] = b1;
			a[k][2] = b2;
			a[k][3] = b3;
		}

		for (int c8 = 0; c8 < PolicyDim; c8 += 8) {
			const int16x8_t in0 = vmaxq_s16(vld1q_s16(p[0] + c8), zero);
			const int16x8_t in1 = vmaxq_s16(vld1q_s16(p[1] + c8), zero);
			const int16x8_t in2 = vmaxq_s16(vld1q_s16(p[2] + c8), zero);
			const int16x8_t in3 = vmaxq_s16(vld1q_s16(p[3] + c8), zero);

			auto step = [&](int c, auto laneTag) {
				constexpr int Lane = decltype(laneTag)::value;
				const int16_t* wRow = pwconvW + c * PolicyPWConvDim;
				const int16x8_t wLo = vld1q_s16(wRow + 0);
				const int16x8_t wHi = vld1q_s16(wRow + 8);
				const int16x4_t wLoLow = vget_low_s16(wLo);
				const int16x4_t wHiLow = vget_low_s16(wHi);

				a[0][0] = vmlal_laneq_s16(a[0][0], wLoLow, in0, Lane);
				a[0][1] = vmlal_high_laneq_s16(a[0][1], wLo, in0, Lane);
				a[0][2] = vmlal_laneq_s16(a[0][2], wHiLow, in0, Lane);
				a[0][3] = vmlal_high_laneq_s16(a[0][3], wHi, in0, Lane);

				a[1][0] = vmlal_laneq_s16(a[1][0], wLoLow, in1, Lane);
				a[1][1] = vmlal_high_laneq_s16(a[1][1], wLo, in1, Lane);
				a[1][2] = vmlal_laneq_s16(a[1][2], wHiLow, in1, Lane);
				a[1][3] = vmlal_high_laneq_s16(a[1][3], wHi, in1, Lane);

				a[2][0] = vmlal_laneq_s16(a[2][0], wLoLow, in2, Lane);
				a[2][1] = vmlal_high_laneq_s16(a[2][1], wLo, in2, Lane);
				a[2][2] = vmlal_laneq_s16(a[2][2], wHiLow, in2, Lane);
				a[2][3] = vmlal_high_laneq_s16(a[2][3], wHi, in2, Lane);

				a[3][0] = vmlal_laneq_s16(a[3][0], wLoLow, in3, Lane);
				a[3][1] = vmlal_high_laneq_s16(a[3][1], wLo, in3, Lane);
				a[3][2] = vmlal_laneq_s16(a[3][2], wHiLow, in3, Lane);
				a[3][3] = vmlal_high_laneq_s16(a[3][3], wHi, in3, Lane);
			};

			step(c8 + 0, std::integral_constant<int, 0>{});
			step(c8 + 1, std::integral_constant<int, 1>{});
			step(c8 + 2, std::integral_constant<int, 2>{});
			step(c8 + 3, std::integral_constant<int, 3>{});
			step(c8 + 4, std::integral_constant<int, 4>{});
			step(c8 + 5, std::integral_constant<int, 5>{});
			step(c8 + 6, std::integral_constant<int, 6>{});
			step(c8 + 7, std::integral_constant<int, 7>{});
		}

		if (rem == 4) {
			scorePolicy4(scores + i, a, bucket.policy_output_weight, bucket.policy_output_bias);
		} else {
			alignas(16) float tmp[4];
			scorePolicy4(tmp, a, bucket.policy_output_weight, bucket.policy_output_bias);
			for (int k = 0; k < rem; ++k)
				scores[i + k] = tmp[k];
		}
	}
}

#undef NNUE_FORCE_INLINE

} // namespace Momoku::NNUE::backend
