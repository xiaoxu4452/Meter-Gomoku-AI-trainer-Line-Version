// SPDX-License-Identifier: GPL-3.0-only
//
// Copyright (C) 2024-2026 Momoku contributors
//
// This file is part of Momoku.

// Native x86-64 AVX-512 F/BW/DQ (+ optional AVX512-VNNI/VL) Mix9SVQ NNUE backend
// (512-bit ZMM, zero-permute crelu/dot2, fused starBlock, 16-ZMM register-resident policy, zero SIMDe).

#include "../backend.h"

#if !defined(__AVX512F__) || !defined(__AVX512BW__) || !defined(__AVX512DQ__)
#error "backend_avx512.cpp requires native AVX512 F/BW/DQ"
#endif
#if defined(USE_VNNI) && !defined(_MSC_VER) && (!defined(__AVX512VNNI__) || !defined(__AVX512VL__))
#error "AVX512VNNI requires native AVX512 VNNI/VL"
#endif

#include <immintrin.h>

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

#if defined(__clang__)
#define NNUE_UNROLL _Pragma("clang loop unroll(full)")
#elif defined(__GNUC__)
#define NNUE_UNROLL _Pragma("GCC unroll 16")
#else
#define NNUE_UNROLL
#endif

#if defined(USE_VNNI)
constexpr bool HasVnni = true;
#else
constexpr bool HasVnni = false;
#endif

constexpr bool UsePrebiasedSigned = HasVnni;

#if defined(__GNUC__) && !defined(__clang__)
struct AccOp {
#if defined(USE_VNNI)
	using R = int32_t __attribute__((vector_size(64)));
#else
	using R = uint32_t __attribute__((vector_size(64)));
#endif

	static NNUE_FORCE_INLINE R fromI32(__m512i v) {
		return reinterpret_cast<R>(v);
	}
	static NNUE_FORCE_INLINE __m512i toI32(R v) {
		return reinterpret_cast<__m512i>(v);
	}
	static NNUE_FORCE_INLINE void addI32(R& acc, __m512i v) {
		acc += reinterpret_cast<R>(v);
	}
	static NNUE_FORCE_INLINE void dot4_u7i8(R& acc, __m512i a, __m512i b) {
#if defined(USE_VNNI)
		acc = __builtin_ia32_vpdpbusd_v16si(acc, reinterpret_cast<R>(a), reinterpret_cast<R>(b));
#else
		__m512i prod = _mm512_maddubs_epi16(a, b);
		acc += reinterpret_cast<R>(_mm512_madd_epi16(prod, _mm512_set1_epi16(1)));
#endif
	}
	static NNUE_FORCE_INLINE void dot4_i8i8(R& acc, __m512i a, __m512i b) {
		const __m512i hi = _mm512_set1_epi8(static_cast<char>(0x80));
#if defined(USE_VNNI)
		__m512i msb = _mm512_and_si512(a, hi);
		__m512i low7 = _mm512_andnot_si512(hi, a);
		acc = __builtin_ia32_vpdpbusd_v16si(acc, reinterpret_cast<R>(low7), reinterpret_cast<R>(b));
		R msbDot = __builtin_ia32_vpdpbusd_v16si(reinterpret_cast<R>(_mm512_setzero_si512()), reinterpret_cast<R>(msb),
												 reinterpret_cast<R>(b));
		acc = reinterpret_cast<R>(_mm512_sub_epi32(reinterpret_cast<__m512i>(acc), reinterpret_cast<__m512i>(msbDot)));
#else
		const __m512i one = _mm512_set1_epi16(1);
		__m512i msb = _mm512_maddubs_epi16(_mm512_and_si512(a, hi), b);
		__m512i low7 = _mm512_maddubs_epi16(_mm512_andnot_si512(hi, a), b);
		acc += reinterpret_cast<R>(_mm512_madd_epi16(low7, one)) - reinterpret_cast<R>(_mm512_madd_epi16(msb, one));
#endif
	}
	static NNUE_FORCE_INLINE void dot2_i16(R& acc, __m512i a, __m512i b) {
#if defined(USE_VNNI)
		acc = __builtin_ia32_vpdpwssd_v16si(acc, reinterpret_cast<R>(a), reinterpret_cast<R>(b));
#else
		acc += reinterpret_cast<R>(_mm512_madd_epi16(a, b));
#endif
	}
};
#else
struct AccOp {
	using R = __m512i;

	static NNUE_FORCE_INLINE R fromI32(__m512i v) {
		return v;
	}
	static NNUE_FORCE_INLINE __m512i toI32(R v) {
		return v;
	}
	static NNUE_FORCE_INLINE void addI32(R& acc, __m512i v) {
		acc = _mm512_add_epi32(acc, v);
	}
	static NNUE_FORCE_INLINE void dot4_u7i8(R& acc, __m512i a, __m512i b) {
#if defined(USE_VNNI)
		acc = _mm512_dpbusd_epi32(acc, a, b);
#else
		__m512i prod = _mm512_maddubs_epi16(a, b);
		acc = _mm512_add_epi32(acc, _mm512_madd_epi16(prod, _mm512_set1_epi16(1)));
#endif
	}
	static NNUE_FORCE_INLINE void dot4_i8i8(R& acc, __m512i a, __m512i b) {
		const __m512i hi = _mm512_set1_epi8(static_cast<char>(0x80));
		__m512i msb = _mm512_and_si512(a, hi);
		__m512i low7 = _mm512_andnot_si512(hi, a);
#if defined(USE_VNNI)
		acc = _mm512_dpbusd_epi32(acc, low7, b);
		msb = _mm512_dpbusd_epi32(_mm512_setzero_si512(), msb, b);
		acc = _mm512_sub_epi32(acc, msb);
#else
		const __m512i one = _mm512_set1_epi16(1);
		msb = _mm512_madd_epi16(_mm512_maddubs_epi16(msb, b), one);
		low7 = _mm512_madd_epi16(_mm512_maddubs_epi16(low7, b), one);
		acc = _mm512_add_epi32(acc, _mm512_sub_epi32(low7, msb));
#endif
	}
	static NNUE_FORCE_INLINE void dot2_i16(R& acc, __m512i a, __m512i b) {
#if defined(USE_VNNI)
		acc = _mm512_dpwssd_epi32(acc, a, b);
#else
		acc = _mm512_add_epi32(acc, _mm512_madd_epi16(a, b));
#endif
	}
};
#endif

template <int OutSize, int InSize> void preprocessCreluInputCols(int8_t weight[OutSize * InSize]) {
	constexpr int Block = 64;
	static_assert(InSize % Block == 0);
	int8_t buf[Block];
	for (int base = 0; base < OutSize * InSize; base += Block) {
		int8_t* blk = weight + base;
		for (int dst = 0; dst < Block; ++dst) {
			const int lane = dst >> 4;
			const int grp = (dst >> 2) & 3;
			const int elem = dst & 3;
			const int src = grp * 16 + lane * 4 + elem;
			buf[dst] = blk[src];
		}
		std::memcpy(blk, buf, Block);
	}
}

template <int OutSize, int InSize> void preprocessDot2InputCols(int8_t weight[OutSize * InSize]) {
	constexpr int Block = 64;
	static_assert(InSize % Block == 0);
	int8_t buf[Block];
	for (int base = 0; base < OutSize * InSize; base += Block) {
		int8_t* blk = weight + base;
		for (int wIdx = 0; wIdx < Block / 2; ++wIdx) {
			const int lane = wIdx >> 3;
			const int half = (wIdx >> 2) & 1;
			const int grp = wIdx & 3;
			const int p = half * 16 + grp * 4 + lane;
			buf[2 * wIdx + 0] = blk[2 * p + 0];
			buf[2 * wIdx + 1] = blk[2 * p + 1];
		}
		std::memcpy(blk, buf, Block);
	}
}

template <int DynamicSize, int HyperInSize> void preprocessDynamicPack32(int8_t* weight, int32_t* bias) {
	constexpr int Block = 32;
	static_assert(DynamicSize % Block == 0);
	using Row = std::array<int8_t, HyperInSize>;
	Row rowBuf[Block];
	int32_t biasBuf[Block];
	for (int base = 0; base < DynamicSize; base += Block) {
		for (int i = 0; i < Block; ++i) {
			const int half = i >> 4;
			const int lane = (i >> 2) & 3;
			const int elem = i & 3;
			const int src = base + lane * 8 + half * 4 + elem;
			std::memcpy(&rowBuf[i], weight + src * HyperInSize, sizeof(Row));
			biasBuf[i] = bias[src];
		}
		for (int i = 0; i < Block; ++i) {
			std::memcpy(weight + (base + i) * HyperInSize, &rowBuf[i], sizeof(Row));
			bias[base + i] = biasBuf[i];
		}
	}
}

template <int OutSize, int InSize, int ChunkSize> void transposeChunks(int8_t weight[OutSize * InSize]) {
	static_assert(InSize % ChunkSize == 0);
	int8_t scrambled[OutSize * InSize];
	for (int i = 0; i < OutSize * InSize; ++i) {
		const int offset = i % ChunkSize;
		const int idxChunk = i / ChunkSize;
		const int colChunk = idxChunk % (InSize / ChunkSize);
		const int rowChunk = i / InSize;
		const int dstChunk = colChunk * OutSize + rowChunk;
		scrambled[dstChunk * ChunkSize + offset] = weight[i];
	}
	std::memcpy(weight, scrambled, sizeof(scrambled));
}

// Reorder policy L2 [528][64] into two contiguous tiles:
// tile 0 = outputs [0..255] (16 ZMMs), tile 1 = outputs [256..527] (17 ZMMs), each ChunkSize=4.
template <int InSize>
void transposePolicyL2TwoTiles(int8_t weight[(PolicyPWConvDim * PolicyDim + PolicyPWConvDim) * InSize]) {
	constexpr int OutSize = PolicyPWConvDim * PolicyDim + PolicyPWConvDim; // 528
	constexpr int Tile0Out = 256;
	constexpr int Tile1Out = OutSize - Tile0Out; // 272
	constexpr int ChunkSize = 4;
	constexpr int NumChunks = InSize / ChunkSize;
	int8_t scrambled[OutSize * InSize];
	for (int chunk = 0; chunk < NumChunks; ++chunk) {
		for (int o = 0; o < Tile0Out; ++o) {
			const int dst = (chunk * Tile0Out + o) * ChunkSize;
			const int src = o * InSize + chunk * ChunkSize;
			std::memcpy(scrambled + dst, weight + src, ChunkSize);
		}
	}
	constexpr int Tile1Base = Tile0Out * InSize;
	for (int chunk = 0; chunk < NumChunks; ++chunk) {
		for (int to = 0; to < Tile1Out; ++to) {
			const int o = Tile0Out + to;
			const int dst = Tile1Base + (chunk * Tile1Out + to) * ChunkSize;
			const int src = o * InSize + chunk * ChunkSize;
			std::memcpy(scrambled + dst, weight + src, ChunkSize);
		}
	}
	std::memcpy(weight, scrambled, sizeof(scrambled));
}

template <int OutSize, int InSize, int TileOut, int ChunkSize> void transposeTiles(int8_t weight[OutSize * InSize]) {
	static_assert(OutSize % TileOut == 0 && InSize % ChunkSize == 0);
	int8_t scrambled[OutSize * InSize];
	constexpr int NumTiles = OutSize / TileOut;
	constexpr int NumChunks = InSize / ChunkSize;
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

template <int OutSize, int InSize>
void foldSignedPrebias(const int8_t weight[OutSize * InSize], int32_t bias[OutSize]) {
	constexpr uint32_t Shift = UsePrebiasedSigned ? 128u : 32u;
	for (int o = 0; o < OutSize; ++o) {
		uint32_t rowSum = 0;
		for (int k = 0; k < InSize; ++k)
			rowSum += static_cast<uint32_t>(static_cast<int32_t>(weight[o * InSize + k]));
		bias[o] = static_cast<int32_t>(static_cast<uint32_t>(bias[o]) - rowSum * Shift);
	}
}

NNUE_FORCE_INLINE __m512i pack4I32ToI8NoPerm(__m512i a0, __m512i a1, __m512i a2, __m512i a3, bool doRelu) {
	__m512i p01 = _mm512_srai_epi16(_mm512_packs_epi32(a0, a1), 7);
	__m512i p23 = _mm512_srai_epi16(_mm512_packs_epi32(a2, a3), 7);
	__m512i res = _mm512_packs_epi16(p01, p23);
	if (doRelu)
		res = _mm512_max_epi8(res, _mm512_setzero_si512());
	return res;
}

template <int Size, int Shift, bool NoReLU>
NNUE_FORCE_INLINE void creluI32ToI8NoPerm(int8_t out[Size], const int32_t in[Size]) {
	static_assert(Size % 64 == 0);
	const __m512i zero = _mm512_setzero_si512();
	for (int i = 0; i < Size; i += 64) {
		__m512i v0 = _mm512_load_si512(in + i + 0);
		__m512i v1 = _mm512_load_si512(in + i + 16);
		__m512i v2 = _mm512_load_si512(in + i + 32);
		__m512i v3 = _mm512_load_si512(in + i + 48);
		__m512i p01 = _mm512_packs_epi32(v0, v1);
		__m512i p23 = _mm512_packs_epi32(v2, v3);
		if constexpr (Shift > 0) {
			p01 = _mm512_srai_epi16(p01, Shift);
			p23 = _mm512_srai_epi16(p23, Shift);
		}
		__m512i res = _mm512_packs_epi16(p01, p23);
		if constexpr (!NoReLU)
			res = _mm512_max_epi8(res, zero);
		_mm512_store_si512(out + i, res);
	}
}

#if !defined(USE_VNNI)
// Exact weight-independent M=2 / M=4 pairwise int16 accumulation safety checks for u7 inputs in [0, 127].
// Returns 2 = M4 safe (all 8-byte quad sums <= 255), 1 = M2 safe (all 4-byte pair sums <= 255), 0 = M1.
NNUE_FORCE_INLINE int checkM2M4Safe64(const int8_t* in) {
	const __m512i ones = _mm512_set1_epi8(1);
	const __m512i maskHi = _mm512_set1_epi16(static_cast<short>(0xff00));
	const __m512i s = _mm512_maddubs_epi16(_mm512_load_si512(in), ones);
	const __m512i p = _mm512_add_epi16(s, _mm512_srli_epi64(s, 32));
	if (_mm512_test_epi16_mask(p, maskHi) != 0)
		return 0;
	const __m512i q = _mm512_add_epi16(p, _mm512_bsrli_epi128(p, 8));
	return _mm512_test_epi16_mask(q, maskHi) == 0 ? 2 : 1;
}

NNUE_FORCE_INLINE int checkM2M4Safe4x64(const int8_t* in0, const int8_t* in1, const int8_t* in2, const int8_t* in3) {
	const __m512i ones = _mm512_set1_epi8(1);
	const __m512i maskHi = _mm512_set1_epi16(static_cast<short>(0xff00));
	auto pairSum = [&](const int8_t* in) {
		const __m512i s = _mm512_maddubs_epi16(_mm512_load_si512(in), ones);
		return _mm512_add_epi16(s, _mm512_srli_epi64(s, 32));
	};
	const __m512i p0 = pairSum(in0), p1 = pairSum(in1), p2 = pairSum(in2), p3 = pairSum(in3);
	const __m512i orP = _mm512_or_si512(_mm512_or_si512(p0, p1), _mm512_or_si512(p2, p3));
	if (_mm512_test_epi16_mask(orP, maskHi) != 0)
		return 0;
	const __m512i q0 = _mm512_add_epi16(p0, _mm512_bsrli_epi128(p0, 8));
	const __m512i q1 = _mm512_add_epi16(p1, _mm512_bsrli_epi128(p1, 8));
	const __m512i q2 = _mm512_add_epi16(p2, _mm512_bsrli_epi128(p2, 8));
	const __m512i q3 = _mm512_add_epi16(p3, _mm512_bsrli_epi128(p3, 8));
	const __m512i orQ = _mm512_or_si512(_mm512_or_si512(q0, q1), _mm512_or_si512(q2, q3));
	return _mm512_test_epi16_mask(orQ, maskHi) == 0 ? 2 : 1;
}

NNUE_FORCE_INLINE bool isM2Safe4x64(const int8_t* in0, const int8_t* in1, const int8_t* in2, const int8_t* in3) {
	const __m512i ones = _mm512_set1_epi8(1);
	const __m512i maskHi = _mm512_set1_epi16(static_cast<short>(0xff00));
	auto pairSum = [&](const int8_t* in) {
		const __m512i s = _mm512_maddubs_epi16(_mm512_load_si512(in), ones);
		return _mm512_add_epi16(s, _mm512_srli_epi64(s, 32));
	};
	const __m512i orP =
		_mm512_or_si512(_mm512_or_si512(pairSum(in0), pairSum(in1)), _mm512_or_si512(pairSum(in2), pairSum(in3)));
	return _mm512_test_epi16_mask(orP, maskHi) == 0;
}

NNUE_FORCE_INLINE void accum64Block_M4(AccOp::R acc[4], const int8_t* in, const int8_t* wp) {
	const __m512i one16 = _mm512_set1_epi16(1);
	for (int i = 0; i < 4; ++i) {
		int32_t p0, p1, p2, p3;
		std::memcpy(&p0, in + i * 16 + 0, 4);
		std::memcpy(&p1, in + i * 16 + 4, 4);
		std::memcpy(&p2, in + i * 16 + 8, 4);
		std::memcpy(&p3, in + i * 16 + 12, 4);
		const __m512i v0 = _mm512_set1_epi32(p0);
		const __m512i v1 = _mm512_set1_epi32(p1);
		const __m512i v2 = _mm512_set1_epi32(p2);
		const __m512i v3 = _mm512_set1_epi32(p3);
		NNUE_UNROLL
		for (int t = 0; t < 4; ++t) {
			const __m512i s01 = _mm512_add_epi16(_mm512_maddubs_epi16(v0, _mm512_load_si512(wp + 0 + t * 64)),
												 _mm512_maddubs_epi16(v1, _mm512_load_si512(wp + 256 + t * 64)));
			const __m512i s23 = _mm512_add_epi16(_mm512_maddubs_epi16(v2, _mm512_load_si512(wp + 512 + t * 64)),
												 _mm512_maddubs_epi16(v3, _mm512_load_si512(wp + 768 + t * 64)));
			AccOp::addI32(acc[t], _mm512_madd_epi16(_mm512_add_epi16(s01, s23), one16));
		}
		wp += 1024;
	}
}

NNUE_FORCE_INLINE void accum64Block_M2(AccOp::R acc[4], const int8_t* in, const int8_t* wp) {
	const __m512i one16 = _mm512_set1_epi16(1);
	for (int i = 0; i < 8; ++i) {
		int32_t pa, pb;
		std::memcpy(&pa, in + i * 8 + 0, 4);
		std::memcpy(&pb, in + i * 8 + 4, 4);
		const __m512i va = _mm512_set1_epi32(pa);
		const __m512i vb = _mm512_set1_epi32(pb);
		NNUE_UNROLL
		for (int t = 0; t < 4; ++t) {
			const __m512i s = _mm512_add_epi16(_mm512_maddubs_epi16(va, _mm512_load_si512(wp + 0 + t * 64)),
											   _mm512_maddubs_epi16(vb, _mm512_load_si512(wp + 256 + t * 64)));
			AccOp::addI32(acc[t], _mm512_madd_epi16(s, one16));
		}
		wp += 512;
	}
}
#endif

// Fused 64-output (4 ZMM) u7 x i8 linear + CReLU, 4-way K-unrolled (16 acc ZMMs) to break
// vpdpbusd RAW dependency latency on dual-pipe AVX-512 VNNI cores, and M=4/M=2 pairwise
// int16 accumulation on non-VNNI AVX-512.
template <int InSize, int Shift, bool NoReLU>
NNUE_FORCE_INLINE void linearI8Crelu64(int8_t out[64], const int8_t in[InSize], const int8_t weight[64 * InSize],
									   const int32_t bias[64]) {
	static_assert(InSize % 64 == 0 && Shift == 7);
#if !defined(USE_VNNI)
	AccOp::R acc[4];
	NNUE_UNROLL
	for (int t = 0; t < 4; ++t)
		acc[t] = AccOp::fromI32(_mm512_load_si512(bias + t * 16));
	for (int blk = 0; blk < InSize; blk += 64) {
		const int8_t* inBlk = in + blk;
		const int8_t* wp = weight + blk * 64;
		const int mode = checkM2M4Safe64(inBlk);
		if (mode == 2) {
			accum64Block_M4(acc, inBlk, wp);
		} else if (mode == 1) {
			accum64Block_M2(acc, inBlk, wp);
		} else {
			for (int i = 0; i < 16; ++i) {
				int32_t packed;
				std::memcpy(&packed, inBlk + i * 4, 4);
				const __m512i x0 = _mm512_set1_epi32(packed);
				NNUE_UNROLL
				for (int t = 0; t < 4; ++t)
					AccOp::dot4_u7i8(acc[t], x0, _mm512_load_si512(wp + t * 64));
				wp += 256;
			}
		}
	}
	_mm512_store_si512(out, pack4I32ToI8NoPerm(AccOp::toI32(acc[0]), AccOp::toI32(acc[1]), AccOp::toI32(acc[2]),
											   AccOp::toI32(acc[3]), !NoReLU));
#else
	constexpr int NumChunks = InSize / 4;
	AccOp::R a0 = AccOp::fromI32(_mm512_load_si512(bias + 0));
	AccOp::R a1 = AccOp::fromI32(_mm512_load_si512(bias + 16));
	AccOp::R a2 = AccOp::fromI32(_mm512_load_si512(bias + 32));
	AccOp::R a3 = AccOp::fromI32(_mm512_load_si512(bias + 48));
	const AccOp::R z = AccOp::fromI32(_mm512_setzero_si512());
	AccOp::R b0 = z, b1 = z, b2 = z, b3 = z;
	AccOp::R c0 = z, c1 = z, c2 = z, c3 = z;
	AccOp::R d0 = z, d1 = z, d2 = z, d3 = z;

	const int8_t* w = weight;
	for (int i = 0; i < NumChunks; i += 4) {
		int32_t p0, p1, p2, p3;
		std::memcpy(&p0, in + (i + 0) * 4, 4);
		std::memcpy(&p1, in + (i + 1) * 4, 4);
		std::memcpy(&p2, in + (i + 2) * 4, 4);
		std::memcpy(&p3, in + (i + 3) * 4, 4);
		const __m512i x0 = _mm512_set1_epi32(p0);
		const __m512i x1 = _mm512_set1_epi32(p1);
		const __m512i x2 = _mm512_set1_epi32(p2);
		const __m512i x3 = _mm512_set1_epi32(p3);

		AccOp::dot4_u7i8(a0, x0, _mm512_load_si512(w + 0));
		AccOp::dot4_u7i8(a1, x0, _mm512_load_si512(w + 64));
		AccOp::dot4_u7i8(a2, x0, _mm512_load_si512(w + 128));
		AccOp::dot4_u7i8(a3, x0, _mm512_load_si512(w + 192));

		AccOp::dot4_u7i8(b0, x1, _mm512_load_si512(w + 256));
		AccOp::dot4_u7i8(b1, x1, _mm512_load_si512(w + 320));
		AccOp::dot4_u7i8(b2, x1, _mm512_load_si512(w + 384));
		AccOp::dot4_u7i8(b3, x1, _mm512_load_si512(w + 448));

		AccOp::dot4_u7i8(c0, x2, _mm512_load_si512(w + 512));
		AccOp::dot4_u7i8(c1, x2, _mm512_load_si512(w + 576));
		AccOp::dot4_u7i8(c2, x2, _mm512_load_si512(w + 640));
		AccOp::dot4_u7i8(c3, x2, _mm512_load_si512(w + 704));

		AccOp::dot4_u7i8(d0, x3, _mm512_load_si512(w + 768));
		AccOp::dot4_u7i8(d1, x3, _mm512_load_si512(w + 832));
		AccOp::dot4_u7i8(d2, x3, _mm512_load_si512(w + 896));
		AccOp::dot4_u7i8(d3, x3, _mm512_load_si512(w + 960));

		w += 1024;
	}

	const __m512i r0 = _mm512_add_epi32(_mm512_add_epi32(AccOp::toI32(a0), AccOp::toI32(b0)),
										_mm512_add_epi32(AccOp::toI32(c0), AccOp::toI32(d0)));
	const __m512i r1 = _mm512_add_epi32(_mm512_add_epi32(AccOp::toI32(a1), AccOp::toI32(b1)),
										_mm512_add_epi32(AccOp::toI32(c1), AccOp::toI32(d1)));
	const __m512i r2 = _mm512_add_epi32(_mm512_add_epi32(AccOp::toI32(a2), AccOp::toI32(b2)),
										_mm512_add_epi32(AccOp::toI32(c2), AccOp::toI32(d2)));
	const __m512i r3 = _mm512_add_epi32(_mm512_add_epi32(AccOp::toI32(a3), AccOp::toI32(b3)),
										_mm512_add_epi32(AccOp::toI32(c3), AccOp::toI32(d3)));
	_mm512_store_si512(out, pack4I32ToI8NoPerm(r0, r1, r2, r3, !NoReLU));
#endif
}

inline void linearI8Out4(int32_t out[4], const int8_t in[ValueDim], const int8_t weight[4 * ValueDim],
						 const int32_t bias[4]) {
	const __m512i inv = _mm512_load_si512(in);
	AccOp::R s0 = AccOp::fromI32(_mm512_setzero_si512());
	AccOp::R s1 = s0, s2 = s0, s3 = s0;
	AccOp::dot4_u7i8(s0, inv, _mm512_load_si512(weight + 0 * ValueDim));
	AccOp::dot4_u7i8(s1, inv, _mm512_load_si512(weight + 1 * ValueDim));
	AccOp::dot4_u7i8(s2, inv, _mm512_load_si512(weight + 2 * ValueDim));
	AccOp::dot4_u7i8(s3, inv, _mm512_load_si512(weight + 3 * ValueDim));

	auto fold256 = [](__m512i v) {
		return _mm256_add_epi32(_mm512_castsi512_si256(v), _mm512_extracti64x4_epi64(v, 1));
	};
	__m256i h01 = _mm256_hadd_epi32(fold256(AccOp::toI32(s0)), fold256(AccOp::toI32(s1)));
	__m256i h23 = _mm256_hadd_epi32(fold256(AccOp::toI32(s2)), fold256(AccOp::toI32(s3)));
	__m256i h = _mm256_hadd_epi32(h01, h23);
	__m128i res = _mm_add_epi32(_mm256_castsi256_si128(h), _mm256_extracti128_si256(h, 1));
	res = _mm_add_epi32(res, _mm_load_si128(reinterpret_cast<const __m128i*>(bias)));
	_mm_store_si128(reinterpret_cast<__m128i*>(out), res);
}

// 4-sample x 64-output (4 ZMM) contiguous tile kernel for unsigned u7 (or pre-XOR'd u8) inputs.
template <int InSize>
NNUE_FORCE_INLINE void accumTile4U7(AccOp::R acc[4][4], const int8_t* in0, const int8_t* in1, const int8_t* in2,
									const int8_t* in3, const int8_t* wTile, const int32_t* biasTile) {
	static_assert(InSize % 4 == 0);
	constexpr int NumChunks = InSize / 4;
	NNUE_UNROLL
	for (int t = 0; t < 4; ++t) {
		const AccOp::R b = AccOp::fromI32(_mm512_load_si512(biasTile + t * 16));
		acc[0][t] = b;
		acc[1][t] = b;
		acc[2][t] = b;
		acc[3][t] = b;
	}
	const int8_t* wp = wTile;
	for (int i = 0; i < NumChunks; ++i) {
		int32_t p0, p1, p2, p3;
		std::memcpy(&p0, in0 + i * 4, 4);
		std::memcpy(&p1, in1 + i * 4, 4);
		std::memcpy(&p2, in2 + i * 4, 4);
		std::memcpy(&p3, in3 + i * 4, 4);
		const __m512i v0 = _mm512_set1_epi32(p0);
		const __m512i v1 = _mm512_set1_epi32(p1);
		const __m512i v2 = _mm512_set1_epi32(p2);
		const __m512i v3 = _mm512_set1_epi32(p3);
		NNUE_UNROLL
		for (int t = 0; t < 4; ++t) {
			const __m512i wj = _mm512_load_si512(wp + t * 64);
			AccOp::dot4_u7i8(acc[0][t], v0, wj);
			AccOp::dot4_u7i8(acc[1][t], v1, wj);
			AccOp::dot4_u7i8(acc[2][t], v2, wj);
			AccOp::dot4_u7i8(acc[3][t], v3, wj);
		}
		wp += 256;
	}
}

#if !defined(USE_VNNI)
// Exact sparse fixup for prebias-32 down layer (single sample, 64 outputs).
NNUE_FORCE_INLINE void applySparseCorr64_1x64(AccOp::R acc[4], const int8_t cPos[64], const int8_t cNeg[64],
											  uint32_t chunkMask, const int8_t* weight) {
	const __m512i zero = _mm512_setzero_si512();
	const __m512i scale64 = _mm512_set1_epi16(64);
	__m512i corr[4] = {zero, zero, zero, zero};
	while (chunkMask) {
		const int ci = std::countr_zero(chunkMask);
		chunkMask &= chunkMask - 1;
		int32_t p32, n32;
		std::memcpy(&p32, cPos + ci * 4, 4);
		std::memcpy(&n32, cNeg + ci * 4, 4);
		const __m512i vp = _mm512_set1_epi32(p32);
		const __m512i vn = _mm512_set1_epi32(n32);
		const int8_t* wp = weight + ci * 256;
		NNUE_UNROLL
		for (int t = 0; t < 4; ++t) {
			const __m512i wt = _mm512_load_si512(wp + t * 64);
			corr[t] =
				_mm512_add_epi16(corr[t], _mm512_sub_epi16(_mm512_maddubs_epi16(vp, wt), _mm512_maddubs_epi16(vn, wt)));
		}
	}
	NNUE_UNROLL
	for (int t = 0; t < 4; ++t)
		AccOp::addI32(acc[t], _mm512_madd_epi16(corr[t], scale64));
}

// Exact sparse fixup for prebias-32 down layer (4 samples, 64 outputs).
NNUE_FORCE_INLINE void applySparseCorr64_4x64(AccOp::R acc[4][4], const int8_t cPos[4][64], const int8_t cNeg[4][64],
											  const uint32_t chunkMask[4], const int8_t* weight) {
	const __m512i zero = _mm512_setzero_si512();
	const __m512i scale64 = _mm512_set1_epi16(64);
	for (int k = 0; k < 4; ++k) {
		uint32_t m = chunkMask[k];
		if (!m)
			continue;
		__m512i corr[4] = {zero, zero, zero, zero};
		while (m) {
			const int ci = std::countr_zero(m);
			m &= m - 1;
			int32_t p32, n32;
			std::memcpy(&p32, cPos[k] + ci * 4, 4);
			std::memcpy(&n32, cNeg[k] + ci * 4, 4);
			const __m512i vp = _mm512_set1_epi32(p32);
			const __m512i vn = _mm512_set1_epi32(n32);
			const int8_t* wp = weight + ci * 256;
			NNUE_UNROLL
			for (int t = 0; t < 4; ++t) {
				const __m512i wt = _mm512_load_si512(wp + t * 64);
				corr[t] = _mm512_add_epi16(
					corr[t], _mm512_sub_epi16(_mm512_maddubs_epi16(vp, wt), _mm512_maddubs_epi16(vn, wt)));
			}
		}
		NNUE_UNROLL
		for (int t = 0; t < 4; ++t)
			AccOp::addI32(acc[k][t], _mm512_madd_epi16(corr[t], scale64));
	}
}

// 4-sample x 64-output tile with M=2 pairwise int16 accumulation (exact whenever pair sums <= 255).
template <int InSize>
NNUE_FORCE_INLINE void accumTile4U7_M2(AccOp::R acc[4][4], const int8_t* in0, const int8_t* in1, const int8_t* in2,
									   const int8_t* in3, const int8_t* wTile, const int32_t* biasTile) {
	static_assert(InSize % 8 == 0);
	constexpr int NumPairs = InSize / 8;
	const __m512i one16 = _mm512_set1_epi16(1);
	NNUE_UNROLL
	for (int t = 0; t < 4; ++t) {
		const AccOp::R b = AccOp::fromI32(_mm512_load_si512(biasTile + t * 16));
		acc[0][t] = b;
		acc[1][t] = b;
		acc[2][t] = b;
		acc[3][t] = b;
	}
	const int8_t* wp = wTile;
	for (int i = 0; i < NumPairs; ++i) {
		int32_t p0a, p1a, p2a, p3a, p0b, p1b, p2b, p3b;
		std::memcpy(&p0a, in0 + i * 8 + 0, 4);
		std::memcpy(&p0b, in0 + i * 8 + 4, 4);
		std::memcpy(&p1a, in1 + i * 8 + 0, 4);
		std::memcpy(&p1b, in1 + i * 8 + 4, 4);
		std::memcpy(&p2a, in2 + i * 8 + 0, 4);
		std::memcpy(&p2b, in2 + i * 8 + 4, 4);
		std::memcpy(&p3a, in3 + i * 8 + 0, 4);
		std::memcpy(&p3b, in3 + i * 8 + 4, 4);
		const __m512i v0a = _mm512_set1_epi32(p0a), v0b = _mm512_set1_epi32(p0b);
		const __m512i v1a = _mm512_set1_epi32(p1a), v1b = _mm512_set1_epi32(p1b);
		const __m512i v2a = _mm512_set1_epi32(p2a), v2b = _mm512_set1_epi32(p2b);
		const __m512i v3a = _mm512_set1_epi32(p3a), v3b = _mm512_set1_epi32(p3b);
		NNUE_UNROLL
		for (int t = 0; t < 4; ++t) {
			const __m512i wa = _mm512_load_si512(wp + 0 + t * 64);
			const __m512i wb = _mm512_load_si512(wp + 256 + t * 64);
			AccOp::addI32(acc[0][t],
						  _mm512_madd_epi16(
							  _mm512_add_epi16(_mm512_maddubs_epi16(v0a, wa), _mm512_maddubs_epi16(v0b, wb)), one16));
			AccOp::addI32(acc[1][t],
						  _mm512_madd_epi16(
							  _mm512_add_epi16(_mm512_maddubs_epi16(v1a, wa), _mm512_maddubs_epi16(v1b, wb)), one16));
			AccOp::addI32(acc[2][t],
						  _mm512_madd_epi16(
							  _mm512_add_epi16(_mm512_maddubs_epi16(v2a, wa), _mm512_maddubs_epi16(v2b, wb)), one16));
			AccOp::addI32(acc[3][t],
						  _mm512_madd_epi16(
							  _mm512_add_epi16(_mm512_maddubs_epi16(v3a, wa), _mm512_maddubs_epi16(v3b, wb)), one16));
		}
		wp += 512;
	}
}

// 4-sample x 64-output tile with M=4 quadwise int16 accumulation (exact whenever quad sums <= 255).
template <int InSize>
NNUE_FORCE_INLINE void accumTile4U7_M4(AccOp::R acc[4][4], const int8_t* in0, const int8_t* in1, const int8_t* in2,
									   const int8_t* in3, const int8_t* wTile, const int32_t* biasTile) {
	static_assert(InSize % 16 == 0);
	constexpr int NumQuads = InSize / 16;
	const __m512i one16 = _mm512_set1_epi16(1);
	NNUE_UNROLL
	for (int t = 0; t < 4; ++t) {
		const AccOp::R b = AccOp::fromI32(_mm512_load_si512(biasTile + t * 16));
		acc[0][t] = b;
		acc[1][t] = b;
		acc[2][t] = b;
		acc[3][t] = b;
	}
	const int8_t* ins[4] = {in0, in1, in2, in3};
	const int8_t* wp = wTile;
	for (int i = 0; i < NumQuads; ++i) {
		NNUE_UNROLL
		for (int t = 0; t < 4; ++t) {
			const __m512i wa = _mm512_load_si512(wp + 0 + t * 64);
			const __m512i wb = _mm512_load_si512(wp + 256 + t * 64);
			const __m512i wc = _mm512_load_si512(wp + 512 + t * 64);
			const __m512i wd = _mm512_load_si512(wp + 768 + t * 64);
			NNUE_UNROLL
			for (int k = 0; k < 4; ++k) {
				int32_t pa, pb, pc, pd;
				std::memcpy(&pa, ins[k] + i * 16 + 0, 4);
				std::memcpy(&pb, ins[k] + i * 16 + 4, 4);
				std::memcpy(&pc, ins[k] + i * 16 + 8, 4);
				std::memcpy(&pd, ins[k] + i * 16 + 12, 4);
				const __m512i s01 = _mm512_add_epi16(_mm512_maddubs_epi16(_mm512_set1_epi32(pa), wa),
													 _mm512_maddubs_epi16(_mm512_set1_epi32(pb), wb));
				const __m512i s23 = _mm512_add_epi16(_mm512_maddubs_epi16(_mm512_set1_epi32(pc), wc),
													 _mm512_maddubs_epi16(_mm512_set1_epi32(pd), wd));
				AccOp::addI32(acc[k][t], _mm512_madd_epi16(_mm512_add_epi16(s01, s23), one16));
			}
		}
		wp += 1024;
	}
}
#endif

// Fused single-sample StarBlock (used for value_center: 64 -> 128/128 -> 64 -> 64).
void starBlockFused(int8_t out[ValueDim], const int8_t in[FeatureDim], const StarBlockWeight<ValueDim, FeatureDim>& w) {
	constexpr int NumChunks = FeatureDim / 4;
	alignas(64) int8_t up1[128];
	{
		AccOp::R acc[8];
		NNUE_UNROLL
		for (int t = 0; t < 8; ++t)
			acc[t] = AccOp::fromI32(_mm512_load_si512(w.value_corner_up1.bias + t * 16));
		const int8_t* wp = w.value_corner_up1.weight;
#if !defined(USE_VNNI)
		const int mode = checkM2M4Safe64(in);
		const __m512i one16 = _mm512_set1_epi16(1);
		if (mode == 2) {
			for (int i = 0; i < 4; ++i) {
				int32_t p0, p1, p2, p3;
				std::memcpy(&p0, in + i * 16 + 0, 4);
				std::memcpy(&p1, in + i * 16 + 4, 4);
				std::memcpy(&p2, in + i * 16 + 8, 4);
				std::memcpy(&p3, in + i * 16 + 12, 4);
				const __m512i v0 = _mm512_set1_epi32(p0), v1 = _mm512_set1_epi32(p1);
				const __m512i v2 = _mm512_set1_epi32(p2), v3 = _mm512_set1_epi32(p3);
				NNUE_UNROLL
				for (int t = 0; t < 8; ++t) {
					const __m512i s01 =
						_mm512_add_epi16(_mm512_maddubs_epi16(v0, _mm512_load_si512(wp + 0 + t * 64)),
										 _mm512_maddubs_epi16(v1, _mm512_load_si512(wp + 512 + t * 64)));
					const __m512i s23 =
						_mm512_add_epi16(_mm512_maddubs_epi16(v2, _mm512_load_si512(wp + 1024 + t * 64)),
										 _mm512_maddubs_epi16(v3, _mm512_load_si512(wp + 1536 + t * 64)));
					AccOp::addI32(acc[t], _mm512_madd_epi16(_mm512_add_epi16(s01, s23), one16));
				}
				wp += 2048;
			}
		} else if (mode == 1) {
			for (int i = 0; i < 8; ++i) {
				int32_t pa, pb;
				std::memcpy(&pa, in + i * 8 + 0, 4);
				std::memcpy(&pb, in + i * 8 + 4, 4);
				const __m512i va = _mm512_set1_epi32(pa), vb = _mm512_set1_epi32(pb);
				NNUE_UNROLL
				for (int t = 0; t < 8; ++t) {
					const __m512i s = _mm512_add_epi16(_mm512_maddubs_epi16(va, _mm512_load_si512(wp + 0 + t * 64)),
													   _mm512_maddubs_epi16(vb, _mm512_load_si512(wp + 512 + t * 64)));
					AccOp::addI32(acc[t], _mm512_madd_epi16(s, one16));
				}
				wp += 1024;
			}
		} else
#endif
		{
			for (int i = 0; i < NumChunks; ++i) {
				int32_t packed;
				std::memcpy(&packed, in + i * 4, 4);
				const __m512i x0 = _mm512_set1_epi32(packed);
				NNUE_UNROLL
				for (int t = 0; t < 8; ++t)
					AccOp::dot4_u7i8(acc[t], x0, _mm512_load_si512(wp + t * 64));
				wp += 512;
			}
		}
		_mm512_store_si512(up1 + 0, pack4I32ToI8NoPerm(AccOp::toI32(acc[0]), AccOp::toI32(acc[1]), AccOp::toI32(acc[2]),
													   AccOp::toI32(acc[3]), true));
		_mm512_store_si512(up1 + 64, pack4I32ToI8NoPerm(AccOp::toI32(acc[4]), AccOp::toI32(acc[5]),
														AccOp::toI32(acc[6]), AccOp::toI32(acc[7]), true));
	}

	alignas(64) int8_t dotsum[ValueDim];
#if !defined(USE_VNNI)
	alignas(64) int8_t cPos[ValueDim];
	alignas(64) int8_t cNeg[ValueDim];
	uint32_t chunkMask = 0;
#endif
	{
		AccOp::R acc[8];
		NNUE_UNROLL
		for (int t = 0; t < 8; ++t)
			acc[t] = AccOp::fromI32(_mm512_load_si512(w.value_corner_up2.bias + t * 16));
		const int8_t* wp = w.value_corner_up2.weight;
#if !defined(USE_VNNI)
		const int mode = checkM2M4Safe64(in);
		const __m512i one16 = _mm512_set1_epi16(1);
		if (mode == 2) {
			for (int i = 0; i < 4; ++i) {
				int32_t p0, p1, p2, p3;
				std::memcpy(&p0, in + i * 16 + 0, 4);
				std::memcpy(&p1, in + i * 16 + 4, 4);
				std::memcpy(&p2, in + i * 16 + 8, 4);
				std::memcpy(&p3, in + i * 16 + 12, 4);
				const __m512i v0 = _mm512_set1_epi32(p0), v1 = _mm512_set1_epi32(p1);
				const __m512i v2 = _mm512_set1_epi32(p2), v3 = _mm512_set1_epi32(p3);
				NNUE_UNROLL
				for (int t = 0; t < 8; ++t) {
					const __m512i s01 =
						_mm512_add_epi16(_mm512_maddubs_epi16(v0, _mm512_load_si512(wp + 0 + t * 64)),
										 _mm512_maddubs_epi16(v1, _mm512_load_si512(wp + 512 + t * 64)));
					const __m512i s23 =
						_mm512_add_epi16(_mm512_maddubs_epi16(v2, _mm512_load_si512(wp + 1024 + t * 64)),
										 _mm512_maddubs_epi16(v3, _mm512_load_si512(wp + 1536 + t * 64)));
					AccOp::addI32(acc[t], _mm512_madd_epi16(_mm512_add_epi16(s01, s23), one16));
				}
				wp += 2048;
			}
		} else if (mode == 1) {
			for (int i = 0; i < 8; ++i) {
				int32_t pa, pb;
				std::memcpy(&pa, in + i * 8 + 0, 4);
				std::memcpy(&pb, in + i * 8 + 4, 4);
				const __m512i va = _mm512_set1_epi32(pa), vb = _mm512_set1_epi32(pb);
				NNUE_UNROLL
				for (int t = 0; t < 8; ++t) {
					const __m512i s = _mm512_add_epi16(_mm512_maddubs_epi16(va, _mm512_load_si512(wp + 0 + t * 64)),
													   _mm512_maddubs_epi16(vb, _mm512_load_si512(wp + 512 + t * 64)));
					AccOp::addI32(acc[t], _mm512_madd_epi16(s, one16));
				}
				wp += 1024;
			}
		} else
#endif
		{
			for (int i = 0; i < NumChunks; ++i) {
				int32_t packed;
				std::memcpy(&packed, in + i * 4, 4);
				const __m512i x0 = _mm512_set1_epi32(packed);
				NNUE_UNROLL
				for (int t = 0; t < 8; ++t)
					AccOp::dot4_u7i8(acc[t], x0, _mm512_load_si512(wp + t * 64));
				wp += 512;
			}
		}
		const __m512i u2Lo = pack4I32ToI8NoPerm(AccOp::toI32(acc[0]), AccOp::toI32(acc[1]), AccOp::toI32(acc[2]),
												AccOp::toI32(acc[3]), false);
		const __m512i u2Hi = pack4I32ToI8NoPerm(AccOp::toI32(acc[4]), AccOp::toI32(acc[5]), AccOp::toI32(acc[6]),
												AccOp::toI32(acc[7]), false);
		const __m512i d0 = _mm512_srai_epi16(_mm512_maddubs_epi16(_mm512_load_si512(up1 + 0), u2Lo), 7);
		const __m512i d1 = _mm512_srai_epi16(_mm512_maddubs_epi16(_mm512_load_si512(up1 + 64), u2Hi), 7);
		__m512i ds = _mm512_packs_epi16(d0, d1);
		if constexpr (UsePrebiasedSigned) {
			ds = _mm512_xor_si512(ds, _mm512_set1_epi8(static_cast<char>(0x80)));
			_mm512_store_si512(dotsum, ds);
		} else {
#if !defined(USE_VNNI)
			const __m512i sh = _mm512_add_epi8(ds, _mm512_set1_epi8(32));
			_mm512_store_si512(dotsum, _mm512_and_si512(sh, _mm512_set1_epi8(0x3f)));
			chunkMask = static_cast<uint32_t>(_mm512_test_epi32_mask(sh, _mm512_set1_epi8(static_cast<char>(0xc0))));
			if (chunkMask != 0) [[unlikely]] {
				const __m512i bias32_16 = _mm512_set1_epi16(32);
				const __m512i zero = _mm512_setzero_si512();
				const __m512i s0 =
					_mm512_srai_epi16(_mm512_add_epi16(_mm512_cvtepi8_epi16(_mm512_castsi512_si256(ds)), bias32_16), 6);
				const __m512i s1 = _mm512_srai_epi16(
					_mm512_add_epi16(_mm512_cvtepi8_epi16(_mm512_extracti64x4_epi64(ds, 1)), bias32_16), 6);
				const __m512i c =
					_mm512_inserti64x4(_mm512_castsi256_si512(_mm512_cvtepi16_epi8(s0)), _mm512_cvtepi16_epi8(s1), 1);
				const __m512i cp = _mm512_max_epi8(c, zero);
				const __m512i cn = _mm512_sub_epi8(cp, c);
				_mm512_store_si512(cPos, cp);
				_mm512_store_si512(cNeg, cn);
			}
#endif
		}
	}

	if constexpr (UsePrebiasedSigned) {
		linearI8Crelu64<ValueDim, 7, false>(out, dotsum, w.value_corner_down.weight, w.value_corner_down.bias);
	} else {
#if !defined(USE_VNNI)
		AccOp::R acc[4];
		NNUE_UNROLL
		for (int t = 0; t < 4; ++t)
			acc[t] = AccOp::fromI32(_mm512_load_si512(w.value_corner_down.bias + t * 16));
		accum64Block_M2(acc, dotsum, w.value_corner_down.weight);
		if (chunkMask != 0) [[unlikely]]
			applySparseCorr64_1x64(acc, cPos, cNeg, chunkMask, w.value_corner_down.weight);
		_mm512_store_si512(out, pack4I32ToI8NoPerm(AccOp::toI32(acc[0]), AccOp::toI32(acc[1]), AccOp::toI32(acc[2]),
												   AccOp::toI32(acc[3]), true));
#endif
	}
}

// Fully fused 4-sample StarBlock (up1 -> up2+dot2 -> down) using tile-major 64-output tiles.
template <int OutSize, int InSize, bool TryM4 = false>
void starBlock4(int8_t* out0, int8_t* out1, int8_t* out2, int8_t* out3, const int8_t* in0, const int8_t* in1,
				const int8_t* in2, const int8_t* in3, const StarBlockWeight<OutSize, InSize>& w) {
	static_assert(OutSize == 64 && InSize == 64);
	constexpr int TileWeightBytes = 64 * InSize;
	alignas(64) int8_t up1[4][128];

#if !defined(USE_VNNI)
	const int upMode = TryM4 ? checkM2M4Safe4x64(in0, in1, in2, in3) : (isM2Safe4x64(in0, in1, in2, in3) ? 1 : 0);
#endif
	auto runUpTile = [&](AccOp::R acc[4][4], const int8_t* wTile, const int32_t* bTile) {
#if !defined(USE_VNNI)
		if constexpr (TryM4) {
			if (upMode == 2) [[likely]] {
				accumTile4U7_M4<InSize>(acc, in0, in1, in2, in3, wTile, bTile);
				return;
			}
		}
		if (upMode >= 1) [[likely]] {
			accumTile4U7_M2<InSize>(acc, in0, in1, in2, in3, wTile, bTile);
			return;
		}
#endif
		accumTile4U7<InSize>(acc, in0, in1, in2, in3, wTile, bTile);
	};

	{
		AccOp::R acc[4][4];
		runUpTile(acc, w.value_corner_up1.weight + 0 * TileWeightBytes, w.value_corner_up1.bias + 0);
		NNUE_UNROLL
		for (int k = 0; k < 4; ++k)
			_mm512_store_si512(up1[k] + 0, pack4I32ToI8NoPerm(AccOp::toI32(acc[k][0]), AccOp::toI32(acc[k][1]),
															  AccOp::toI32(acc[k][2]), AccOp::toI32(acc[k][3]), true));

		runUpTile(acc, w.value_corner_up1.weight + 1 * TileWeightBytes, w.value_corner_up1.bias + 64);
		NNUE_UNROLL
		for (int k = 0; k < 4; ++k)
			_mm512_store_si512(up1[k] + 64, pack4I32ToI8NoPerm(AccOp::toI32(acc[k][0]), AccOp::toI32(acc[k][1]),
															   AccOp::toI32(acc[k][2]), AccOp::toI32(acc[k][3]), true));
	}

	alignas(64) int8_t dotsum[4][64];
#if !defined(USE_VNNI)
	alignas(64) int8_t cPos[4][64];
	alignas(64) int8_t cNeg[4][64];
	uint32_t chunkMask[4] = {0, 0, 0, 0};
#endif
	{
		AccOp::R acc[4][4];
		__m512i d0[4];
		runUpTile(acc, w.value_corner_up2.weight + 0 * TileWeightBytes, w.value_corner_up2.bias + 0);
		NNUE_UNROLL
		for (int k = 0; k < 4; ++k) {
			const __m512i u2Lo = pack4I32ToI8NoPerm(AccOp::toI32(acc[k][0]), AccOp::toI32(acc[k][1]),
													AccOp::toI32(acc[k][2]), AccOp::toI32(acc[k][3]), false);
			d0[k] = _mm512_srai_epi16(_mm512_maddubs_epi16(_mm512_load_si512(up1[k] + 0), u2Lo), 7);
		}

		runUpTile(acc, w.value_corner_up2.weight + 1 * TileWeightBytes, w.value_corner_up2.bias + 64);
		[[maybe_unused]] const __m512i signFlip = _mm512_set1_epi8(static_cast<char>(0x80));
#if !defined(USE_VNNI)
		const __m512i bias32 = _mm512_set1_epi8(32);
		const __m512i bias32_16 = _mm512_set1_epi16(32);
		const __m512i mask3f = _mm512_set1_epi8(0x3f);
		const __m512i maskC0 = _mm512_set1_epi8(static_cast<char>(0xc0));
		const __m512i zero = _mm512_setzero_si512();
#endif
		NNUE_UNROLL
		for (int k = 0; k < 4; ++k) {
			const __m512i u2Hi = pack4I32ToI8NoPerm(AccOp::toI32(acc[k][0]), AccOp::toI32(acc[k][1]),
													AccOp::toI32(acc[k][2]), AccOp::toI32(acc[k][3]), false);
			const __m512i d1 = _mm512_srai_epi16(_mm512_maddubs_epi16(_mm512_load_si512(up1[k] + 64), u2Hi), 7);
			__m512i ds = _mm512_packs_epi16(d0[k], d1);
			if constexpr (UsePrebiasedSigned) {
				ds = _mm512_xor_si512(ds, signFlip);
				_mm512_store_si512(dotsum[k], ds);
			} else {
#if !defined(USE_VNNI)
				const __m512i sh = _mm512_add_epi8(ds, bias32);
				_mm512_store_si512(dotsum[k], _mm512_and_si512(sh, mask3f));
				const uint32_t m16 = static_cast<uint32_t>(_mm512_test_epi32_mask(sh, maskC0));
				chunkMask[k] = m16;
				if (m16 != 0) [[unlikely]] {
					const __m512i s0 = _mm512_srai_epi16(
						_mm512_add_epi16(_mm512_cvtepi8_epi16(_mm512_castsi512_si256(ds)), bias32_16), 6);
					const __m512i s1 = _mm512_srai_epi16(
						_mm512_add_epi16(_mm512_cvtepi8_epi16(_mm512_extracti64x4_epi64(ds, 1)), bias32_16), 6);
					const __m512i c = _mm512_inserti64x4(_mm512_castsi256_si512(_mm512_cvtepi16_epi8(s0)),
														 _mm512_cvtepi16_epi8(s1), 1);
					const __m512i cp = _mm512_max_epi8(c, zero);
					const __m512i cn = _mm512_sub_epi8(cp, c);
					_mm512_store_si512(cPos[k], cp);
					_mm512_store_si512(cNeg[k], cn);
				}
#endif
			}
		}
	}

	AccOp::R acc[4][4];
#if !defined(USE_VNNI)
	accumTile4U7_M2<OutSize>(acc, dotsum[0], dotsum[1], dotsum[2], dotsum[3], w.value_corner_down.weight,
							 w.value_corner_down.bias);
	if ((chunkMask[0] | chunkMask[1] | chunkMask[2] | chunkMask[3]) != 0) [[unlikely]]
		applySparseCorr64_4x64(acc, cPos, cNeg, chunkMask, w.value_corner_down.weight);
#else
	accumTile4U7<OutSize>(acc, dotsum[0], dotsum[1], dotsum[2], dotsum[3], w.value_corner_down.weight,
						  w.value_corner_down.bias);
#endif
	_mm512_store_si512(out0, pack4I32ToI8NoPerm(AccOp::toI32(acc[0][0]), AccOp::toI32(acc[0][1]),
												AccOp::toI32(acc[0][2]), AccOp::toI32(acc[0][3]), true));
	_mm512_store_si512(out1, pack4I32ToI8NoPerm(AccOp::toI32(acc[1][0]), AccOp::toI32(acc[1][1]),
												AccOp::toI32(acc[1][2]), AccOp::toI32(acc[1][3]), true));
	_mm512_store_si512(out2, pack4I32ToI8NoPerm(AccOp::toI32(acc[2][0]), AccOp::toI32(acc[2][1]),
												AccOp::toI32(acc[2][2]), AccOp::toI32(acc[2][3]), true));
	_mm512_store_si512(out3, pack4I32ToI8NoPerm(AccOp::toI32(acc[3][0]), AccOp::toI32(acc[3][1]),
												AccOp::toI32(acc[3][2]), AccOp::toI32(acc[3][3]), true));
}

NNUE_FORCE_INLINE void sumValueGroupsCrelu8(int8_t out[FeatureDim], const ValueSumType& valueSum) {
	__m512i g[4];
	NNUE_UNROLL
	for (int t = 0; t < 4; ++t) {
		const int off = t * 16;
		__m512i acc = _mm512_load_si512(valueSum.group[0][0].data() + off);
		acc = _mm512_add_epi32(acc, _mm512_load_si512(valueSum.group[0][1].data() + off));
		acc = _mm512_add_epi32(acc, _mm512_load_si512(valueSum.group[0][2].data() + off));
		acc = _mm512_add_epi32(acc, _mm512_load_si512(valueSum.group[1][0].data() + off));
		acc = _mm512_add_epi32(acc, _mm512_load_si512(valueSum.group[1][1].data() + off));
		acc = _mm512_add_epi32(acc, _mm512_load_si512(valueSum.group[1][2].data() + off));
		acc = _mm512_add_epi32(acc, _mm512_load_si512(valueSum.group[2][0].data() + off));
		acc = _mm512_add_epi32(acc, _mm512_load_si512(valueSum.group[2][1].data() + off));
		acc = _mm512_add_epi32(acc, _mm512_load_si512(valueSum.group[2][2].data() + off));
		g[t] = acc;
	}
	const __m512i p01 = _mm512_srai_epi16(_mm512_packs_epi32(g[0], g[1]), 8);
	const __m512i p23 = _mm512_srai_epi16(_mm512_packs_epi32(g[2], g[3]), 8);
	_mm512_store_si512(out, _mm512_packs_epi16(p01, p23));
}

NNUE_FORCE_INLINE void scorePolicy4(float* dst, __m512i a0, __m512i a1, __m512i a2, __m512i a3, __m512 outW,
									__m128 outBias4) {
	const __m512i zero = _mm512_setzero_si512();
	auto to128 = [&](__m512i a) -> __m128 {
		const __m512 f = _mm512_mul_ps(_mm512_cvtepi32_ps(_mm512_max_epi32(a, zero)), outW);
		const __m256 f8 = _mm256_add_ps(_mm512_castps512_ps256(f), _mm512_extractf32x8_ps(f, 1));
		return _mm_add_ps(_mm256_castps256_ps128(f8), _mm256_extractf128_ps(f8, 1));
	};
	__m128 r0 = to128(a0);
	__m128 r1 = to128(a1);
	__m128 r2 = to128(a2);
	__m128 r3 = to128(a3);
	_MM_TRANSPOSE4_PS(r0, r1, r2, r3);
	const __m128 s = _mm_add_ps(_mm_add_ps(r0, r2), _mm_add_ps(r1, r3));
	_mm_storeu_ps(dst, _mm_add_ps(s, outBias4));
}

NNUE_FORCE_INLINE void accumulateConvAndValue(const __m512i convWReg[9], int cx, int cy, __m512i oldFeats[2],
											  __m512i newFeats[2], std::array<int16_t, FeatDWConvDim>* deltaConv,
											  ValueSumType& valueSumNew) {
	const __m512i oldScaled = _mm512_slli_epi16(oldFeats[0], 2);
	const __m512i newScaled = _mm512_slli_epi16(newFeats[0], 2);
	const int outerBase = cy * OuterBoardDim + cx;
	for (int dy = 0, rowOff = outerBase; dy <= 2; ++dy, rowOff += OuterBoardDim) {
		for (int dx = 0; dx <= 2; ++dx) {
			const int wIdx = 8 - dy * 3 - dx;
			int16_t* convPtr = deltaConv[rowOff + dx].data();
			const __m512i delta = _mm512_sub_epi16(_mm512_mulhi_epi16(convWReg[wIdx], newScaled),
												   _mm512_mulhi_epi16(convWReg[wIdx], oldScaled));
			_mm512_store_si512(convPtr, _mm512_add_epi16(_mm512_load_si512(convPtr), delta));
		}
	}

	int32_t* vGroup = valueSumNew.group[GroupIndex15[cy]][GroupIndex15[cx]].data();
	const __m512i diff = _mm512_sub_epi16(newFeats[1], oldFeats[1]);
	const __m512i d0 = _mm512_cvtepi16_epi32(_mm512_castsi512_si256(diff));
	const __m512i d1 = _mm512_cvtepi16_epi32(_mm512_extracti64x4_epi64(diff, 1));
	_mm512_store_si512(vGroup + 32, _mm512_add_epi32(_mm512_load_si512(vGroup + 32), d0));
	_mm512_store_si512(vGroup + 48, _mm512_add_epi32(_mm512_load_si512(vGroup + 48), d1));
}

} // namespace

const char* isaName() {
#if defined(USE_VNNI)
	return "AVX512VNNI F/BW/DQ/VL native";
#else
	return "AVX512 F/BW/DQ native (VNNI off)";
#endif
}

void preprocessWeights(Weight& w) {
	for (int bucketIdx = 0; bucketIdx < NumHeadBucket; ++bucketIdx) {
		auto& b = w.buckets[bucketIdx];
		preprocessCreluInputCols<PolicyDim * 2, FeatureDim>(b.policy_pwconv_layer_l1.weight);
		transposeChunks<PolicyDim * 2, FeatureDim, 4>(b.policy_pwconv_layer_l1.weight);

		preprocessCreluInputCols<PolicyPWConvDim * PolicyDim + PolicyPWConvDim, PolicyDim * 2>(
			b.policy_pwconv_layer_l2.weight);
		transposeDynamicWeightRows<PolicyPWConvDim, PolicyDim, 2, PolicyDim * 2>(b.policy_pwconv_layer_l2.weight,
																				 b.policy_pwconv_layer_l2.bias);
		preprocessDynamicPack32<PolicyPWConvDim * PolicyDim, PolicyDim * 2>(b.policy_pwconv_layer_l2.weight,
																			b.policy_pwconv_layer_l2.bias);
		transposePolicyL2TwoTiles<PolicyDim * 2>(b.policy_pwconv_layer_l2.weight);

		auto prepStar = [](auto& sb, auto tileTag) {
			constexpr int TileOut = decltype(tileTag)::value;
			constexpr int Out = ValueDim;
			constexpr int In = sizeof(sb.value_corner_up1.weight) / (Out * 2);
			preprocessCreluInputCols<Out * 2, In>(sb.value_corner_up1.weight);
			preprocessCreluInputCols<Out * 2, In>(sb.value_corner_up2.weight);
			preprocessDot2InputCols<Out, Out>(sb.value_corner_down.weight);
			transposeTiles<Out * 2, In, TileOut, 4>(sb.value_corner_up1.weight);
			transposeTiles<Out * 2, In, TileOut, 4>(sb.value_corner_up2.weight);
			foldSignedPrebias<Out, Out>(sb.value_corner_down.weight, sb.value_corner_down.bias);
			transposeChunks<Out, Out, 4>(sb.value_corner_down.weight);
		};
		prepStar(b.value_corner, std::integral_constant<int, 64>{});
		prepStar(b.value_edge, std::integral_constant<int, 64>{});
		prepStar(b.value_center, std::integral_constant<int, 128>{});
		prepStar(b.value_quad, std::integral_constant<int, 64>{});

		preprocessCreluInputCols<ValueDim, FeatureDim + ValueDim * 4>(b.value_l1.weight);
		preprocessCreluInputCols<ValueDim, ValueDim>(b.value_l2.weight);
		preprocessCreluInputCols<4, ValueDim>(b.value_l3.weight);
		transposeChunks<ValueDim, FeatureDim + ValueDim * 4, 4>(b.value_l1.weight);
		transposeChunks<ValueDim, ValueDim, 4>(b.value_l2.weight);
	}
}

void accumInit(const Weight& w, const std::array<uint32_t, 4>* indexTable, std::array<int16_t, FeatureDim>* mapSum,
			   std::array<int16_t, FeatDWConvDim>* mapConv, ValueSumType& valueSum0) {
	const __m512i zero = _mm512_setzero_si512();
	for (int i = 0; i < OuterCells; ++i)
		std::memcpy(mapConv[i].data(), w.feature_dwconv_bias, sizeof(w.feature_dwconv_bias));
	std::memset(&valueSum0, 0, sizeof(valueSum0));

	__m512i convWReg[9];
	for (int k = 0; k < 9; ++k)
		convWReg[k] = _mm512_load_si512(w.feature_dwconv_weight[k]);

	for (int y = 0, innerIdx = 0; y < BoardDim; ++y) {
		for (int x = 0; x < BoardDim; ++x, ++innerIdx) {
			int16_t* ms = mapSum[innerIdx].data();
			__m512i sumLo = zero, sumHi = zero;
			for (int dir = 0; dir < 4; ++dir) {
				const int m = dir / 2;
				const int cb = w.mapping_index[m][indexTable[innerIdx][dir]];
				sumLo = _mm512_add_epi16(sumLo, _mm512_load_si512(w.codebook[m][cb] + 0));
				sumHi = _mm512_add_epi16(sumHi, _mm512_load_si512(w.codebook[m][cb] + 32));
			}
			_mm512_store_si512(ms + 0, sumLo);
			_mm512_store_si512(ms + 32, sumHi);

			const __m512i convIn = _mm512_slli_epi16(_mm512_max_epi16(sumLo, zero), 2);
			for (int dy = 0; dy <= 2; ++dy) {
				for (int dx = 0; dx <= 2; ++dx) {
					const int outerIdx = (y + dy) * OuterBoardDim + (x + dx);
					int16_t* dst = mapConv[outerIdx].data();
					_mm512_store_si512(dst, _mm512_add_epi16(_mm512_load_si512(dst),
															 _mm512_mulhi_epi16(convWReg[8 - dy * 3 - dx], convIn)));
				}
			}

			int32_t* vGroup = valueSum0.group[GroupIndex15[y]][GroupIndex15[x]].data();
			const __m512i featHi = _mm512_max_epi16(sumHi, zero);
			_mm512_store_si512(vGroup + 32, _mm512_add_epi32(_mm512_load_si512(vGroup + 32),
															 _mm512_cvtepi16_epi32(_mm512_castsi512_si256(featHi))));
			_mm512_store_si512(vGroup + 48,
							   _mm512_add_epi32(_mm512_load_si512(vGroup + 48),
												_mm512_cvtepi16_epi32(_mm512_extracti64x4_epi64(featHi, 1))));
		}
	}

	for (int y = 0, outerIdx = OuterBoardDim + 1; y < BoardDim; ++y, outerIdx += 2) {
		for (int x = 0; x < BoardDim; ++x, ++outerIdx) {
			int32_t* vGroup = valueSum0.group[GroupIndex15[y]][GroupIndex15[x]].data();
			const __m512i feat = _mm512_max_epi16(_mm512_load_si512(mapConv[outerIdx].data()), zero);
			_mm512_store_si512(vGroup + 0, _mm512_add_epi32(_mm512_load_si512(vGroup + 0),
															_mm512_cvtepi16_epi32(_mm512_castsi512_si256(feat))));
			_mm512_store_si512(vGroup + 16,
							   _mm512_add_epi32(_mm512_load_si512(vGroup + 16),
												_mm512_cvtepi16_epi32(_mm512_extracti64x4_epi64(feat, 1))));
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
		for (int b = 0; b < 2; ++b) {
			const int off = b * 32;
			const __m512i sum01 = _mm512_add_epi16(_mm512_load_si512(cb0 + off), _mm512_load_si512(cb1 + off));
			const __m512i sum23 = _mm512_add_epi16(_mm512_load_si512(cb2 + off), _mm512_load_si512(cb3 + off));
			_mm512_store_si512(dst + off, _mm512_add_epi16(sum01, sum23));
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
			for (int b = 0; b < 2; ++b) {
				const int off = b * 32;
				const __m512i oldV = _mm512_load_si512(oldSrc + off);
				const __m512i oldM = _mm512_load_si512(oldCb + off);
				const __m512i newM = _mm512_load_si512(newCb + off);
				_mm512_store_si512(newDst + off, _mm512_add_epi16(_mm512_sub_epi16(oldV, oldM), newM));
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
	const __m512i zero = _mm512_setzero_si512();
	for (int gi = 0; gi < ValueGroupGrid; ++gi)
		for (int gj = 0; gj < ValueGroupGrid; ++gj)
			for (int off = 0; off < FeatureDim; off += 16)
				_mm512_store_si512(valueSumNew.group[gi][gj].data() + off,
								   _mm512_load_si512(valueSumOld.group[gi][gj].data() + off));

	// Hoist all 9 depthwise conv weights into ZMM registers once per batch.
	__m512i convWReg[9];
	for (int k = 0; k < 9; ++k)
		convWReg[k] = _mm512_load_si512(w.feature_dwconv_weight[k]);

	for (int y = 0; y < BoardDim; ++y) {
		uint32_t bits = changedRows[y];
		while (bits) {
			const int x = std::countr_zero(bits);
			bits &= bits - 1;
			const int ij = y * BoardDim + x;
			const int16_t* oldSrc = mapSum[oldInner[ij]].data();
			const int16_t* newSrc = mapSum[newInner[ij]].data();
			__m512i oldFeats[2], newFeats[2];
			for (int b = 0; b < 2; ++b) {
				const int off = b * 32;
				oldFeats[b] = _mm512_max_epi16(_mm512_load_si512(oldSrc + off), zero);
				newFeats[b] = _mm512_max_epi16(_mm512_load_si512(newSrc + off), zero);
			}
			accumulateConvAndValue(convWReg, x, y, oldFeats, newFeats, deltaConv, valueSumNew);
		}
	}
}

int accumCommitGroups(const uint32_t groupMasks[NumValueGroups], int newMapConvIdx, const uint16_t* prevOuterTbl,
					  uint16_t* curOuterTbl, std::array<int16_t, FeatDWConvDim>* mapConv,
					  std::array<int16_t, FeatDWConvDim>* deltaConv, ValueSumType& valueSumNew) {
	const __m512i zero = _mm512_setzero_si512();

	for (int g = 0; g < NumValueGroups; ++g) {
		uint32_t mask = groupMasks[g];
		if (!mask)
			continue;

		int32_t* vGroup = valueSumNew.group[g / ValueGroupGrid][g % ValueGroupGrid].data();
		__m512i acc0 = _mm512_load_si512(vGroup + 0);
		__m512i acc1 = _mm512_load_si512(vGroup + 16);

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

			const __m512i oldF0 = _mm512_load_si512(mapConv[old0].data());
			const __m512i oldF1 = _mm512_load_si512(mapConv[old1].data());
			const __m512i delF0 = _mm512_load_si512(deltaConv[o0].data());
			const __m512i delF1 = _mm512_load_si512(deltaConv[o1].data());
			_mm512_store_si512(deltaConv[o0].data(), zero);
			_mm512_store_si512(deltaConv[o1].data(), zero);
			const __m512i newF0 = _mm512_add_epi16(oldF0, delF0);
			const __m512i newF1 = _mm512_add_epi16(oldF1, delF1);
			_mm512_store_si512(mapConv[newMapConvIdx].data(), newF0);
			_mm512_store_si512(mapConv[newMapConvIdx + 1].data(), newF1);
			const __m512i df0 = _mm512_sub_epi16(_mm512_max_epi16(newF0, zero), _mm512_max_epi16(oldF0, zero));
			const __m512i df1 = _mm512_sub_epi16(_mm512_max_epi16(newF1, zero), _mm512_max_epi16(oldF1, zero));
			acc0 = _mm512_add_epi32(acc0, _mm512_add_epi32(_mm512_cvtepi16_epi32(_mm512_castsi512_si256(df0)),
														   _mm512_cvtepi16_epi32(_mm512_castsi512_si256(df1))));
			acc1 = _mm512_add_epi32(acc1, _mm512_add_epi32(_mm512_cvtepi16_epi32(_mm512_extracti64x4_epi64(df0, 1)),
														   _mm512_cvtepi16_epi32(_mm512_extracti64x4_epi64(df1, 1))));
			newMapConvIdx += 2;
		}
		if (mask) {
			const int bit = std::countr_zero(mask);
			const int outerIdx = baseOuter + GroupBitToOuterOff[bit];
			const int oldMapConvIdx = prevOuterTbl[outerIdx];
			curOuterTbl[outerIdx] = static_cast<uint16_t>(newMapConvIdx);

			const __m512i oldF = _mm512_load_si512(mapConv[oldMapConvIdx].data());
			const __m512i delF = _mm512_load_si512(deltaConv[outerIdx].data());
			_mm512_store_si512(deltaConv[outerIdx].data(), zero);
			const __m512i newF = _mm512_add_epi16(oldF, delF);
			_mm512_store_si512(mapConv[newMapConvIdx].data(), newF);
			const __m512i df = _mm512_sub_epi16(_mm512_max_epi16(newF, zero), _mm512_max_epi16(oldF, zero));
			acc0 = _mm512_add_epi32(acc0, _mm512_cvtepi16_epi32(_mm512_castsi512_si256(df)));
			acc1 = _mm512_add_epi32(acc1, _mm512_cvtepi16_epi32(_mm512_extracti64x4_epi64(df, 1)));
			++newMapConvIdx;
		}

		_mm512_store_si512(vGroup + 0, acc0);
		_mm512_store_si512(vGroup + 16, acc1);
	}
	return newMapConvIdx;
}

std::tuple<float, float, float> evalValueHead(const ValueSumType& valueSum, const Weight::HeadBucket& bucket) {
	alignas(64) int8_t layer0[FeatureDim + ValueDim * 4];
	sumValueGroupsCrelu8(layer0, valueSum);

	alignas(64) int8_t group0[ValueGroupGrid][ValueGroupGrid][FeatureDim];
	for (int i = 0; i < ValueGroupGrid; ++i)
		for (int j = 0; j < ValueGroupGrid; ++j)
			creluI32ToI8NoPerm<FeatureDim, 5, true>(group0[i][j], valueSum.group[i][j].data());

	alignas(64) int8_t group1[ValueGroupGrid][ValueGroupGrid][ValueDim];
	starBlock4<ValueDim, FeatureDim>(group1[0][0], group1[0][2], group1[2][0], group1[2][2], group0[0][0], group0[0][2],
									 group0[2][0], group0[2][2], bucket.value_corner);
	starBlock4<ValueDim, FeatureDim>(group1[0][1], group1[1][0], group1[1][2], group1[2][1], group0[0][1], group0[1][0],
									 group0[1][2], group0[2][1], bucket.value_edge);
	starBlockFused(group1[1][1], group0[1][1], bucket.value_center);

	alignas(64) int8_t group2[2][2][ValueDim];
	{
		const __m512i v00 = _mm512_load_si512(group1[0][0]);
		const __m512i v01 = _mm512_load_si512(group1[0][1]);
		const __m512i v02 = _mm512_load_si512(group1[0][2]);
		const __m512i v10 = _mm512_load_si512(group1[1][0]);
		const __m512i v11 = _mm512_load_si512(group1[1][1]);
		const __m512i v12 = _mm512_load_si512(group1[1][2]);
		const __m512i v20 = _mm512_load_si512(group1[2][0]);
		const __m512i v21 = _mm512_load_si512(group1[2][1]);
		const __m512i v22 = _mm512_load_si512(group1[2][2]);

		const __m512i a01 = _mm512_avg_epu8(v00, v01);
		const __m512i a11 = _mm512_avg_epu8(v10, v11);
		const __m512i b01 = _mm512_avg_epu8(v01, v02);
		const __m512i b11 = _mm512_avg_epu8(v11, v12);
		const __m512i r00 = _mm512_avg_epu8(a01, a11);
		const __m512i r01 = _mm512_avg_epu8(b01, b11);
		const __m512i r10 = _mm512_avg_epu8(a11, _mm512_avg_epu8(v20, v21));
		const __m512i r11 = _mm512_avg_epu8(b11, _mm512_avg_epu8(v21, v22));
		_mm512_store_si512(group2[0][0], r00);
		_mm512_store_si512(group2[0][1], r01);
		_mm512_store_si512(group2[1][0], r10);
		_mm512_store_si512(group2[1][1], r11);
		starBlock4<ValueDim, ValueDim, !HasVnni>(layer0 + FeatureDim + 0 * ValueDim, layer0 + FeatureDim + 1 * ValueDim,
												 layer0 + FeatureDim + 2 * ValueDim, layer0 + FeatureDim + 3 * ValueDim,
												 group2[0][0], group2[0][1], group2[1][0], group2[1][1],
												 bucket.value_quad);
	}

	alignas(64) int8_t layer1[ValueDim];
	linearI8Crelu64<FeatureDim + ValueDim * 4, 7, false>(layer1, layer0, bucket.value_l1.weight, bucket.value_l1.bias);

	alignas(64) int8_t layer2[ValueDim];
	linearI8Crelu64<ValueDim, 7, false>(layer2, layer1, bucket.value_l2.weight, bucket.value_l2.bias);

	alignas(16) int32_t layer3i32[4];
	linearI8Out4(layer3i32, layer2, bucket.value_l3.weight, bucket.value_l3.bias);

	constexpr float scale = 1.0f / (128 * 128);
	return {layer3i32[0] * scale, layer3i32[1] * scale, layer3i32[2] * scale};
}

void evalPolicyHead(const ValueSumType& valueSum, const Weight::HeadBucket& bucket,
					const std::array<int16_t, FeatDWConvDim>* mapConv, const uint16_t* curOuterTbl,
					const int* candidates, int count, float* scores) {
	alignas(64) int8_t layer0[FeatureDim];
	sumValueGroupsCrelu8(layer0, valueSum);

	alignas(64) int8_t layer1[PolicyDim * 2];
	linearI8Crelu64<FeatureDim, 7, false>(layer1, layer0, bucket.policy_pwconv_layer_l1.weight,
										  bucket.policy_pwconv_layer_l1.bias);

	constexpr int NumChunks = (PolicyDim * 2) / 4; // 16
	constexpr int Tile0Out = 256;
	constexpr int Tile1Out = PolicyPWConvDim * PolicyDim + PolicyPWConvDim - Tile0Out; // 272
	const int8_t* l2W0 = bucket.policy_pwconv_layer_l2.weight;
	const int8_t* l2W1 = l2W0 + Tile0Out * (PolicyDim * 2);
	const int32_t* l2B = bucket.policy_pwconv_layer_l2.bias;

	// Compute the 33 int32 output batches in 2 contiguous tiles (16 + 17) and pack directly
	// into 16 register-resident int16 weight ZMMs + bias ZMM.
#if !defined(USE_VNNI)
	const int polL2Mode = checkM2M4Safe64(layer1);
#endif
	__m512i w0, w1, w2, w3, w4, w5, w6, w7, w8, w9, w10, w11, w12, w13, w14, w15;
	{
		AccOp::R acc[16];
		NNUE_UNROLL
		for (int t = 0; t < 16; ++t)
			acc[t] = AccOp::fromI32(_mm512_load_si512(l2B + t * 16));
		const int8_t* wp = l2W0;
#if !defined(USE_VNNI)
		const __m512i one16 = _mm512_set1_epi16(1);
		if (polL2Mode == 2) {
			for (int i = 0; i < 4; ++i) {
				int32_t p0, p1, p2, p3;
				std::memcpy(&p0, layer1 + i * 16 + 0, 4);
				std::memcpy(&p1, layer1 + i * 16 + 4, 4);
				std::memcpy(&p2, layer1 + i * 16 + 8, 4);
				std::memcpy(&p3, layer1 + i * 16 + 12, 4);
				const __m512i v0 = _mm512_set1_epi32(p0), v1 = _mm512_set1_epi32(p1);
				const __m512i v2 = _mm512_set1_epi32(p2), v3 = _mm512_set1_epi32(p3);
				NNUE_UNROLL
				for (int t = 0; t < 16; ++t) {
					const __m512i s01 =
						_mm512_add_epi16(_mm512_maddubs_epi16(v0, _mm512_load_si512(wp + 0 * Tile0Out * 4 + t * 64)),
										 _mm512_maddubs_epi16(v1, _mm512_load_si512(wp + 1 * Tile0Out * 4 + t * 64)));
					const __m512i s23 =
						_mm512_add_epi16(_mm512_maddubs_epi16(v2, _mm512_load_si512(wp + 2 * Tile0Out * 4 + t * 64)),
										 _mm512_maddubs_epi16(v3, _mm512_load_si512(wp + 3 * Tile0Out * 4 + t * 64)));
					AccOp::addI32(acc[t], _mm512_madd_epi16(_mm512_add_epi16(s01, s23), one16));
				}
				wp += Tile0Out * 16;
			}
		} else if (polL2Mode == 1) {
			for (int i = 0; i < 8; ++i) {
				int32_t pa, pb;
				std::memcpy(&pa, layer1 + i * 8 + 0, 4);
				std::memcpy(&pb, layer1 + i * 8 + 4, 4);
				const __m512i va = _mm512_set1_epi32(pa), vb = _mm512_set1_epi32(pb);
				NNUE_UNROLL
				for (int t = 0; t < 16; ++t) {
					const __m512i s =
						_mm512_add_epi16(_mm512_maddubs_epi16(va, _mm512_load_si512(wp + 0 * Tile0Out * 4 + t * 64)),
										 _mm512_maddubs_epi16(vb, _mm512_load_si512(wp + 1 * Tile0Out * 4 + t * 64)));
					AccOp::addI32(acc[t], _mm512_madd_epi16(s, one16));
				}
				wp += Tile0Out * 8;
			}
		} else
#endif
		{
			for (int i = 0; i < NumChunks; ++i) {
				int32_t packed;
				std::memcpy(&packed, layer1 + i * 4, sizeof(packed));
				const __m512i in0 = _mm512_set1_epi32(packed);
				NNUE_UNROLL
				for (int t = 0; t < 16; ++t)
					AccOp::dot4_u7i8(acc[t], in0, _mm512_load_si512(wp + t * 64));
				wp += Tile0Out * 4;
			}
		}
		w0 = _mm512_packs_epi32(AccOp::toI32(acc[0]), AccOp::toI32(acc[1]));
		w1 = _mm512_packs_epi32(AccOp::toI32(acc[2]), AccOp::toI32(acc[3]));
		w2 = _mm512_packs_epi32(AccOp::toI32(acc[4]), AccOp::toI32(acc[5]));
		w3 = _mm512_packs_epi32(AccOp::toI32(acc[6]), AccOp::toI32(acc[7]));
		w4 = _mm512_packs_epi32(AccOp::toI32(acc[8]), AccOp::toI32(acc[9]));
		w5 = _mm512_packs_epi32(AccOp::toI32(acc[10]), AccOp::toI32(acc[11]));
		w6 = _mm512_packs_epi32(AccOp::toI32(acc[12]), AccOp::toI32(acc[13]));
		w7 = _mm512_packs_epi32(AccOp::toI32(acc[14]), AccOp::toI32(acc[15]));
	}

	__m512i pwBias;
	{
		AccOp::R acc[17];
		NNUE_UNROLL
		for (int t = 0; t < 17; ++t)
			acc[t] = AccOp::fromI32(_mm512_load_si512(l2B + (16 + t) * 16));
		const int8_t* wp = l2W1;
#if !defined(USE_VNNI)
		const __m512i one16 = _mm512_set1_epi16(1);
		if (polL2Mode == 2) {
			for (int i = 0; i < 4; ++i) {
				int32_t p0, p1, p2, p3;
				std::memcpy(&p0, layer1 + i * 16 + 0, 4);
				std::memcpy(&p1, layer1 + i * 16 + 4, 4);
				std::memcpy(&p2, layer1 + i * 16 + 8, 4);
				std::memcpy(&p3, layer1 + i * 16 + 12, 4);
				const __m512i v0 = _mm512_set1_epi32(p0), v1 = _mm512_set1_epi32(p1);
				const __m512i v2 = _mm512_set1_epi32(p2), v3 = _mm512_set1_epi32(p3);
				NNUE_UNROLL
				for (int t = 0; t < 17; ++t) {
					const __m512i s01 =
						_mm512_add_epi16(_mm512_maddubs_epi16(v0, _mm512_load_si512(wp + 0 * Tile1Out * 4 + t * 64)),
										 _mm512_maddubs_epi16(v1, _mm512_load_si512(wp + 1 * Tile1Out * 4 + t * 64)));
					const __m512i s23 =
						_mm512_add_epi16(_mm512_maddubs_epi16(v2, _mm512_load_si512(wp + 2 * Tile1Out * 4 + t * 64)),
										 _mm512_maddubs_epi16(v3, _mm512_load_si512(wp + 3 * Tile1Out * 4 + t * 64)));
					AccOp::addI32(acc[t], _mm512_madd_epi16(_mm512_add_epi16(s01, s23), one16));
				}
				wp += Tile1Out * 16;
			}
		} else if (polL2Mode == 1) {
			for (int i = 0; i < 8; ++i) {
				int32_t pa, pb;
				std::memcpy(&pa, layer1 + i * 8 + 0, 4);
				std::memcpy(&pb, layer1 + i * 8 + 4, 4);
				const __m512i va = _mm512_set1_epi32(pa), vb = _mm512_set1_epi32(pb);
				NNUE_UNROLL
				for (int t = 0; t < 17; ++t) {
					const __m512i s =
						_mm512_add_epi16(_mm512_maddubs_epi16(va, _mm512_load_si512(wp + 0 * Tile1Out * 4 + t * 64)),
										 _mm512_maddubs_epi16(vb, _mm512_load_si512(wp + 1 * Tile1Out * 4 + t * 64)));
					AccOp::addI32(acc[t], _mm512_madd_epi16(s, one16));
				}
				wp += Tile1Out * 8;
			}
		} else
#endif
		{
			for (int i = 0; i < NumChunks; ++i) {
				int32_t packed;
				std::memcpy(&packed, layer1 + i * 4, sizeof(packed));
				const __m512i in0 = _mm512_set1_epi32(packed);
				NNUE_UNROLL
				for (int t = 0; t < 17; ++t)
					AccOp::dot4_u7i8(acc[t], in0, _mm512_load_si512(wp + t * 64));
				wp += Tile1Out * 4;
			}
		}
		w8 = _mm512_packs_epi32(AccOp::toI32(acc[0]), AccOp::toI32(acc[1]));
		w9 = _mm512_packs_epi32(AccOp::toI32(acc[2]), AccOp::toI32(acc[3]));
		w10 = _mm512_packs_epi32(AccOp::toI32(acc[4]), AccOp::toI32(acc[5]));
		w11 = _mm512_packs_epi32(AccOp::toI32(acc[6]), AccOp::toI32(acc[7]));
		w12 = _mm512_packs_epi32(AccOp::toI32(acc[8]), AccOp::toI32(acc[9]));
		w13 = _mm512_packs_epi32(AccOp::toI32(acc[10]), AccOp::toI32(acc[11]));
		w14 = _mm512_packs_epi32(AccOp::toI32(acc[12]), AccOp::toI32(acc[13]));
		w15 = _mm512_packs_epi32(AccOp::toI32(acc[14]), AccOp::toI32(acc[15]));
		pwBias = _mm512_slli_epi32(AccOp::toI32(acc[16]), 7);
	}

	const __m512 outW = _mm512_loadu_ps(bucket.policy_output_weight);
	const __m128 outBias4 = _mm_set1_ps(bucket.policy_output_bias);
	const __m512i zero = _mm512_setzero_si512();
	const AccOp::R biasAcc = AccOp::fromI32(pwBias);

	for (int i = 0; i < count; i += 4) {
		const int rem = std::min(4, count - i);
		const int16_t* p0 = mapConv[curOuterTbl[InnerToOuter[candidates[i + 0]]]].data();
		const int16_t* p1 = mapConv[curOuterTbl[InnerToOuter[candidates[i + (rem > 1 ? 1 : 0)]]]].data();
		const int16_t* p2 = mapConv[curOuterTbl[InnerToOuter[candidates[i + (rem > 2 ? 2 : 0)]]]].data();
		const int16_t* p3 = mapConv[curOuterTbl[InnerToOuter[candidates[i + (rem > 3 ? 3 : 0)]]]].data();
		if (i + 8 <= count) {
			prefetchLine(mapConv[curOuterTbl[InnerToOuter[candidates[i + 4]]]].data());
			prefetchLine(mapConv[curOuterTbl[InnerToOuter[candidates[i + 5]]]].data());
			prefetchLine(mapConv[curOuterTbl[InnerToOuter[candidates[i + 6]]]].data());
			prefetchLine(mapConv[curOuterTbl[InnerToOuter[candidates[i + 7]]]].data());
		}

		AccOp::R a0 = biasAcc, a1 = biasAcc, a2 = biasAcc, a3 = biasAcc;
		AccOp::R b0 = AccOp::fromI32(zero), b1 = b0, b2 = b0, b3 = b0;
		auto step = [&](int c, __m512i wc, AccOp::R& r0, AccOp::R& r1, AccOp::R& r2, AccOp::R& r3) {
			int32_t v0, v1, v2, v3;
			std::memcpy(&v0, p0 + c * 2, 4);
			std::memcpy(&v1, p1 + c * 2, 4);
			std::memcpy(&v2, p2 + c * 2, 4);
			std::memcpy(&v3, p3 + c * 2, 4);
			AccOp::dot2_i16(r0, _mm512_max_epi16(_mm512_set1_epi32(v0), zero), wc);
			AccOp::dot2_i16(r1, _mm512_max_epi16(_mm512_set1_epi32(v1), zero), wc);
			AccOp::dot2_i16(r2, _mm512_max_epi16(_mm512_set1_epi32(v2), zero), wc);
			AccOp::dot2_i16(r3, _mm512_max_epi16(_mm512_set1_epi32(v3), zero), wc);
		};
		step(0, w0, a0, a1, a2, a3);
		step(1, w1, b0, b1, b2, b3);
		step(2, w2, a0, a1, a2, a3);
		step(3, w3, b0, b1, b2, b3);
		step(4, w4, a0, a1, a2, a3);
		step(5, w5, b0, b1, b2, b3);
		step(6, w6, a0, a1, a2, a3);
		step(7, w7, b0, b1, b2, b3);
		step(8, w8, a0, a1, a2, a3);
		step(9, w9, b0, b1, b2, b3);
		step(10, w10, a0, a1, a2, a3);
		step(11, w11, b0, b1, b2, b3);
		step(12, w12, a0, a1, a2, a3);
		step(13, w13, b0, b1, b2, b3);
		step(14, w14, a0, a1, a2, a3);
		step(15, w15, b0, b1, b2, b3);
		const __m512i s0 = _mm512_add_epi32(AccOp::toI32(a0), AccOp::toI32(b0));
		const __m512i s1 = _mm512_add_epi32(AccOp::toI32(a1), AccOp::toI32(b1));
		const __m512i s2 = _mm512_add_epi32(AccOp::toI32(a2), AccOp::toI32(b2));
		const __m512i s3 = _mm512_add_epi32(AccOp::toI32(a3), AccOp::toI32(b3));

		if (rem == 4) {
			scorePolicy4(scores + i, s0, s1, s2, s3, outW, outBias4);
		} else {
			alignas(16) float tmp[4];
			scorePolicy4(tmp, s0, s1, s2, s3, outW, outBias4);
			for (int k = 0; k < rem; ++k)
				scores[i + k] = tmp[k];
		}
	}
}

#undef NNUE_FORCE_INLINE
#undef NNUE_UNROLL

} // namespace Momoku::NNUE::backend
