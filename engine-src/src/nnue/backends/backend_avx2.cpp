// SPDX-License-Identifier: GPL-3.0-only
//
// Copyright (C) 2024-2026 Momoku contributors
//
// This file is part of Momoku.

// Native x86-64 AVX2/FMA (+ optional AVX-VNNI / AVX-VNNI-INT8) Mix9SVQ NNUE backend
// (256-bit YMM, zero-permute crelu/dot2, batched StarBlocks and policy, zero SIMDe).

#include "../backend.h"

#if !defined(__AVX2__) || (!defined(_MSC_VER) && !defined(__FMA__))
#error "backend_avx2.cpp requires native AVX2 and FMA (-mavx2 -mfma)"
#endif
#if defined(USE_VNNI_INT8) && !defined(_MSC_VER) && (!defined(__AVXVNNI__) || !defined(__AVXVNNIINT8__))
#error "AVX2VNNIINT8 requires native AVX-VNNI and AVX-VNNI-INT8 (-mavxvnni -mavxvnniint8)"
#elif defined(USE_VNNI) && !defined(_MSC_VER) && !defined(__AVXVNNI__)
#error "AVX2VNNI requires native AVX-VNNI (-mavxvnni)"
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

#if defined(USE_VNNI_INT8)
constexpr bool HasVnniInt8 = true;
#else
constexpr bool HasVnniInt8 = false;
#endif

// Shift signed int8 inputs by +128 (XOR 0x80) and fold -128 * row_sum(weight) into bias
// when AVX-VNNI lacks native signed-signed vpdpbssd.
constexpr bool UsePrebiasedSigned = HasVnni && !HasVnniInt8;

#if defined(__GNUC__) && !defined(__clang__)
struct AccOp {
#if defined(USE_VNNI)
	using R = int32_t __attribute__((vector_size(32)));
#else
	using R = uint32_t __attribute__((vector_size(32)));
#endif

	static NNUE_FORCE_INLINE R fromI32(__m256i v) {
		return reinterpret_cast<R>(v);
	}
	static NNUE_FORCE_INLINE __m256i toI32(R v) {
		return reinterpret_cast<__m256i>(v);
	}
	static NNUE_FORCE_INLINE void addI32(R& acc, __m256i v) {
		acc += reinterpret_cast<R>(v);
	}
	static NNUE_FORCE_INLINE void dot4_u7i8(R& acc, __m256i a, __m256i b) {
#if defined(USE_VNNI)
		acc = __builtin_ia32_vpdpbusd_v8si(acc, reinterpret_cast<R>(a), reinterpret_cast<R>(b));
#else
		__m256i prod = _mm256_maddubs_epi16(a, b);
		acc += reinterpret_cast<R>(_mm256_madd_epi16(prod, _mm256_set1_epi16(1)));
#endif
	}
	static NNUE_FORCE_INLINE void dot4_i8i8(R& acc, __m256i a, __m256i b) {
#if defined(USE_VNNI_INT8)
		acc = __builtin_ia32_vpdpbssd256(acc, reinterpret_cast<R>(a), reinterpret_cast<R>(b));
#elif defined(USE_VNNI)
		const __m256i hi = _mm256_set1_epi8(static_cast<char>(0x80));
		__m256i msb = _mm256_and_si256(a, hi);
		__m256i low7 = _mm256_andnot_si256(hi, a);
		acc = __builtin_ia32_vpdpbusd_v8si(acc, reinterpret_cast<R>(low7), reinterpret_cast<R>(b));
		R msbDot = __builtin_ia32_vpdpbusd_v8si(reinterpret_cast<R>(_mm256_setzero_si256()), reinterpret_cast<R>(msb),
												reinterpret_cast<R>(b));
		acc = reinterpret_cast<R>(_mm256_sub_epi32(reinterpret_cast<__m256i>(acc), reinterpret_cast<__m256i>(msbDot)));
#else
		const __m256i hi = _mm256_set1_epi8(static_cast<char>(0x80));
		const __m256i one = _mm256_set1_epi16(1);
		__m256i msb = _mm256_maddubs_epi16(_mm256_and_si256(a, hi), b);
		__m256i low7 = _mm256_maddubs_epi16(_mm256_andnot_si256(hi, a), b);
		acc += reinterpret_cast<R>(_mm256_madd_epi16(low7, one)) - reinterpret_cast<R>(_mm256_madd_epi16(msb, one));
#endif
	}
	static NNUE_FORCE_INLINE void dot2_i16(R& acc, __m256i a, __m256i b) {
#if defined(USE_VNNI)
		acc = __builtin_ia32_vpdpwssd_v8si(acc, reinterpret_cast<R>(a), reinterpret_cast<R>(b));
#else
		acc += reinterpret_cast<R>(_mm256_madd_epi16(a, b));
#endif
	}
};
#else
struct AccOp {
	using R = __m256i;

	static NNUE_FORCE_INLINE R fromI32(__m256i v) {
		return v;
	}
	static NNUE_FORCE_INLINE __m256i toI32(R v) {
		return v;
	}
	static NNUE_FORCE_INLINE void addI32(R& acc, __m256i v) {
		acc = _mm256_add_epi32(acc, v);
	}
	static NNUE_FORCE_INLINE void dot4_u7i8(R& acc, __m256i a, __m256i b) {
#if defined(USE_VNNI)
		acc = _mm256_dpbusd_avx_epi32(acc, a, b);
#else
		__m256i prod = _mm256_maddubs_epi16(a, b);
		acc = _mm256_add_epi32(acc, _mm256_madd_epi16(prod, _mm256_set1_epi16(1)));
#endif
	}
	static NNUE_FORCE_INLINE void dot4_i8i8(R& acc, __m256i a, __m256i b) {
#if defined(USE_VNNI_INT8)
		acc = _mm256_dpbssd_epi32(acc, a, b);
#elif defined(USE_VNNI)
		const __m256i hi = _mm256_set1_epi8(static_cast<char>(0x80));
		__m256i msb = _mm256_and_si256(a, hi);
		__m256i low7 = _mm256_andnot_si256(hi, a);
		acc = _mm256_dpbusd_avx_epi32(acc, low7, b);
		msb = _mm256_dpbusd_avx_epi32(_mm256_setzero_si256(), msb, b);
		acc = _mm256_sub_epi32(acc, msb);
#else
		const __m256i hi = _mm256_set1_epi8(static_cast<char>(0x80));
		const __m256i one = _mm256_set1_epi16(1);
		__m256i msb = _mm256_madd_epi16(_mm256_maddubs_epi16(_mm256_and_si256(a, hi), b), one);
		__m256i low7 = _mm256_madd_epi16(_mm256_maddubs_epi16(_mm256_andnot_si256(hi, a), b), one);
		acc = _mm256_add_epi32(acc, _mm256_sub_epi32(low7, msb));
#endif
	}
	static NNUE_FORCE_INLINE void dot2_i16(R& acc, __m256i a, __m256i b) {
#if defined(USE_VNNI)
		acc = _mm256_dpwssd_avx_epi32(acc, a, b);
#else
		acc = _mm256_add_epi32(acc, _mm256_madd_epi16(a, b));
#endif
	}
};
#endif

// Permute input columns to match unpermuted AVX2 packs_epi32 -> packs_epi16 crelu output.
// Single-block loop avoids GCC 15 multi-block SLP vectorization miscompilations.
template <int OutSize, int InSize> void preprocessCreluInputCols(int8_t weight[OutSize * InSize]) {
	constexpr int Block = 32;
	static_assert(InSize % Block == 0);
	int8_t buf[Block];
	for (int base = 0; base < OutSize * InSize; base += Block) {
		int8_t* blk = weight + base;
		for (int dst = 0; dst < Block; ++dst) {
			const int lane = dst >> 4;
			const int grp = (dst >> 2) & 3;
			const int elem = dst & 3;
			const int src = grp * 8 + lane * 4 + elem;
			buf[dst] = blk[src];
		}
		std::memcpy(blk, buf, Block);
	}
}

// Permute input columns of star-block down layer to match unpermuted crelu + dot2 output.
template <int OutSize, int InSize> void preprocessDot2InputCols(int8_t weight[OutSize * InSize]) {
	constexpr int Block = 32;
	static_assert(InSize % Block == 0);
	int8_t buf[Block];
	for (int base = 0; base < OutSize * InSize; base += Block) {
		int8_t* blk = weight + base;
		for (int wIdx = 0; wIdx < Block / 2; ++wIdx) {
			const int lane = wIdx >> 3;
			const int half = (wIdx >> 2) & 1;
			const int grp = wIdx & 3;
			const int p = half * 8 + grp * 2 + lane;
			buf[2 * wIdx + 0] = blk[2 * p + 0];
			buf[2 * wIdx + 1] = blk[2 * p + 1];
		}
		std::memcpy(blk, buf, Block);
	}
}

// Permute output rows of policy hyper-layer 2 so unpermuted _mm256_packs_epi32 yields linear int16 weights.
template <int DynamicSize, int HyperInSize> void preprocessDynamicPack32(int8_t* weight, int32_t* bias) {
	constexpr int Block = 16;
	static_assert(DynamicSize % Block == 0);
	using Row = std::array<int8_t, HyperInSize>;
	Row rowBuf[Block];
	int32_t biasBuf[Block];
	for (int base = 0; base < DynamicSize; base += Block) {
		for (int i = 0; i < Block; ++i) {
			const int half = i >> 3;
			const int lane = (i >> 2) & 1;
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

// Reorder policy L2 [528][64] into 8 full tiles of 64 outputs (8 YMMs) + 1 tail tile of 16 outputs (2 YMMs).
template <int InSize>
void transposePolicyL2Tiles(int8_t weight[(PolicyPWConvDim * PolicyDim + PolicyPWConvDim) * InSize]) {
	constexpr int OutSize = PolicyPWConvDim * PolicyDim + PolicyPWConvDim; // 528
	constexpr int MainOut = PolicyPWConvDim * PolicyDim;				   // 512 = 8 * 64
	constexpr int TailOut = PolicyPWConvDim;							   // 16
	constexpr int TileOut = 64;
	constexpr int ChunkSize = 4;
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

constexpr bool UsePrebiased64 = !HasVnni;

template <int OutSize, int InSize>
void foldSignedPrebias(const int8_t weight[OutSize * InSize], int32_t bias[OutSize]) {
	if constexpr (UsePrebiasedSigned || UsePrebiased64) {
		constexpr uint32_t Shift = UsePrebiasedSigned ? 128u : 64u;
		for (int o = 0; o < OutSize; ++o) {
			uint32_t rowSum = 0;
			for (int k = 0; k < InSize; ++k)
				rowSum += static_cast<uint32_t>(static_cast<int32_t>(weight[o * InSize + k]));
			bias[o] = static_cast<int32_t>(static_cast<uint32_t>(bias[o]) - rowSum * Shift);
		}
	}
}

template <int Size, int Shift, bool NoReLU>
NNUE_FORCE_INLINE void creluI32ToI8NoPerm(int8_t out[Size], const int32_t in[Size]) {
	static_assert(Size % 32 == 0);
	const __m256i zero = _mm256_setzero_si256();
	for (int i = 0; i < Size; i += 32) {
		__m256i v0 = _mm256_load_si256(reinterpret_cast<const __m256i*>(in + i + 0));
		__m256i v1 = _mm256_load_si256(reinterpret_cast<const __m256i*>(in + i + 8));
		__m256i v2 = _mm256_load_si256(reinterpret_cast<const __m256i*>(in + i + 16));
		__m256i v3 = _mm256_load_si256(reinterpret_cast<const __m256i*>(in + i + 24));
		__m256i p01 = _mm256_packs_epi32(v0, v1);
		__m256i p23 = _mm256_packs_epi32(v2, v3);
		if constexpr (Shift > 0) {
			p01 = _mm256_srai_epi16(p01, Shift);
			p23 = _mm256_srai_epi16(p23, Shift);
		}
		__m256i res = _mm256_packs_epi16(p01, p23);
		if constexpr (!NoReLU)
			res = _mm256_max_epi8(res, zero);
		_mm256_store_si256(reinterpret_cast<__m256i*>(out + i), res);
	}
}

NNUE_FORCE_INLINE __m256i pack4I32ToI8NoPerm(__m256i v0, __m256i v1, __m256i v2, __m256i v3, bool doRelu) {
	__m256i p01 = _mm256_srai_epi16(_mm256_packs_epi32(v0, v1), 7);
	__m256i p23 = _mm256_srai_epi16(_mm256_packs_epi32(v2, v3), 7);
	__m256i res = _mm256_packs_epi16(p01, p23);
	if (doRelu)
		res = _mm256_max_epi8(res, _mm256_setzero_si256());
	return res;
}

#if !defined(USE_VNNI)
NNUE_FORCE_INLINE int checkM2M4Safe64(const int8_t* in) {
	const __m256i ones = _mm256_set1_epi8(1);
	const __m256i maskHi = _mm256_set1_epi16(static_cast<short>(0xff00));
	const __m256i s0 = _mm256_maddubs_epi16(_mm256_load_si256(reinterpret_cast<const __m256i*>(in + 0)), ones);
	const __m256i s1 = _mm256_maddubs_epi16(_mm256_load_si256(reinterpret_cast<const __m256i*>(in + 32)), ones);
	const __m256i p0 = _mm256_add_epi16(s0, _mm256_srli_epi64(s0, 32));
	const __m256i p1 = _mm256_add_epi16(s1, _mm256_srli_epi64(s1, 32));
	if (!_mm256_testz_si256(_mm256_or_si256(p0, p1), maskHi))
		return 0;
	const __m256i q0 = _mm256_add_epi16(p0, _mm256_srli_si256(p0, 8));
	const __m256i q1 = _mm256_add_epi16(p1, _mm256_srli_si256(p1, 8));
	return _mm256_testz_si256(_mm256_or_si256(q0, q1), maskHi) ? 2 : 1;
}

NNUE_FORCE_INLINE bool isM2Safe4x64(const int8_t* in0, const int8_t* in1, const int8_t* in2, const int8_t* in3) {
	const __m256i ones = _mm256_set1_epi8(1);
	const __m256i maskHi = _mm256_set1_epi16(static_cast<short>(0xff00));
	auto pairOr = [&](const int8_t* p) {
		const __m256i s0 = _mm256_maddubs_epi16(_mm256_load_si256(reinterpret_cast<const __m256i*>(p + 0)), ones);
		const __m256i s1 = _mm256_maddubs_epi16(_mm256_load_si256(reinterpret_cast<const __m256i*>(p + 32)), ones);
		return _mm256_or_si256(_mm256_add_epi16(s0, _mm256_srli_epi64(s0, 32)),
							   _mm256_add_epi16(s1, _mm256_srli_epi64(s1, 32)));
	};
	const __m256i orAll =
		_mm256_or_si256(_mm256_or_si256(pairOr(in0), pairOr(in1)), _mm256_or_si256(pairOr(in2), pairOr(in3)));
	return _mm256_testz_si256(orAll, maskHi) != 0;
}

NNUE_FORCE_INLINE void accum64Block_M4(AccOp::R acc[8], const int8_t* in, const int8_t* wp) {
	const __m256i one16 = _mm256_set1_epi16(1);
	for (int i = 0; i < 4; ++i) {
		int32_t p0, p1, p2, p3;
		std::memcpy(&p0, in + i * 16 + 0, 4);
		std::memcpy(&p1, in + i * 16 + 4, 4);
		std::memcpy(&p2, in + i * 16 + 8, 4);
		std::memcpy(&p3, in + i * 16 + 12, 4);
		const __m256i v0 = _mm256_set1_epi32(p0), v1 = _mm256_set1_epi32(p1);
		const __m256i v2 = _mm256_set1_epi32(p2), v3 = _mm256_set1_epi32(p3);
		NNUE_UNROLL
		for (int t = 0; t < 8; ++t) {
			__m256i s = _mm256_add_epi16(
				_mm256_maddubs_epi16(v0, _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + 0 + t * 32))),
				_mm256_maddubs_epi16(v1, _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + 256 + t * 32))));
			s = _mm256_add_epi16(
				s, _mm256_maddubs_epi16(v2, _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + 512 + t * 32))));
			s = _mm256_add_epi16(
				s, _mm256_maddubs_epi16(v3, _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + 768 + t * 32))));
			AccOp::addI32(acc[t], _mm256_madd_epi16(s, one16));
		}
		wp += 1024;
	}
}

NNUE_FORCE_INLINE void accum64Block_M2(AccOp::R acc[8], const int8_t* in, const int8_t* wp) {
	const __m256i one16 = _mm256_set1_epi16(1);
	for (int i = 0; i < 8; ++i) {
		int32_t pa, pb;
		std::memcpy(&pa, in + i * 8 + 0, 4);
		std::memcpy(&pb, in + i * 8 + 4, 4);
		const __m256i va = _mm256_set1_epi32(pa), vb = _mm256_set1_epi32(pb);
		NNUE_UNROLL
		for (int t = 0; t < 8; ++t) {
			const __m256i s = _mm256_add_epi16(
				_mm256_maddubs_epi16(va, _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + 0 + t * 32))),
				_mm256_maddubs_epi16(vb, _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + 256 + t * 32))));
			AccOp::addI32(acc[t], _mm256_madd_epi16(s, one16));
		}
		wp += 512;
	}
}

NNUE_FORCE_INLINE void accum64Block_M1(AccOp::R acc[8], const int8_t* in, const int8_t* wp) {
	for (int i = 0; i < 16; ++i) {
		int32_t packed;
		std::memcpy(&packed, in + i * 4, 4);
		const __m256i in0 = _mm256_set1_epi32(packed);
		NNUE_UNROLL
		for (int t = 0; t < 8; ++t)
			AccOp::dot4_u7i8(acc[t], in0, _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + t * 32)));
		wp += 256;
	}
}
#endif

template <int InSize, int Shift, bool NoReLU>
NNUE_FORCE_INLINE void linearI8Crelu64(int8_t out[64], const int8_t in[InSize], const int8_t weight[64 * InSize],
									   const int32_t bias[64]) {
	static_assert(InSize % 64 == 0 && Shift == 7);
	AccOp::R acc[8];
	NNUE_UNROLL
	for (int t = 0; t < 8; ++t)
		acc[t] = AccOp::fromI32(_mm256_load_si256(reinterpret_cast<const __m256i*>(bias + t * 8)));

#if !defined(USE_VNNI)
	for (int blk = 0; blk < InSize; blk += 64) {
		const int8_t* inBlk = in + blk;
		const int8_t* wp = weight + blk * 64;
		const int mode = checkM2M4Safe64(inBlk);
		if (mode == 2) {
			accum64Block_M4(acc, inBlk, wp);
		} else if (mode == 1) {
			accum64Block_M2(acc, inBlk, wp);
		} else {
			accum64Block_M1(acc, inBlk, wp);
		}
	}
#else
	constexpr int NumChunks = InSize / 4;
	const int8_t* wp = weight;
	for (int i = 0; i < NumChunks; ++i) {
		int32_t packed;
		std::memcpy(&packed, in + i * 4, 4);
		const __m256i in0 = _mm256_set1_epi32(packed);
		NNUE_UNROLL
		for (int t = 0; t < 8; ++t)
			AccOp::dot4_u7i8(acc[t], in0, _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + t * 32)));
		wp += 256;
	}
#endif

	_mm256_store_si256(reinterpret_cast<__m256i*>(out + 0),
					   pack4I32ToI8NoPerm(AccOp::toI32(acc[0]), AccOp::toI32(acc[1]), AccOp::toI32(acc[2]),
										  AccOp::toI32(acc[3]), !NoReLU));
	_mm256_store_si256(reinterpret_cast<__m256i*>(out + 32),
					   pack4I32ToI8NoPerm(AccOp::toI32(acc[4]), AccOp::toI32(acc[5]), AccOp::toI32(acc[6]),
										  AccOp::toI32(acc[7]), !NoReLU));
}

inline void linearI8Out4(int32_t out[4], const int8_t in[ValueDim], const int8_t weight[4 * ValueDim],
						 const int32_t bias[4]) {
	AccOp::R s0 = AccOp::fromI32(_mm256_setzero_si256());
	AccOp::R s1 = s0, s2 = s0, s3 = s0;
	for (int j = 0; j < ValueDim; j += 32) {
		const __m256i inv = _mm256_load_si256(reinterpret_cast<const __m256i*>(in + j));
		AccOp::dot4_u7i8(s0, inv, _mm256_load_si256(reinterpret_cast<const __m256i*>(weight + 0 * ValueDim + j)));
		AccOp::dot4_u7i8(s1, inv, _mm256_load_si256(reinterpret_cast<const __m256i*>(weight + 1 * ValueDim + j)));
		AccOp::dot4_u7i8(s2, inv, _mm256_load_si256(reinterpret_cast<const __m256i*>(weight + 2 * ValueDim + j)));
		AccOp::dot4_u7i8(s3, inv, _mm256_load_si256(reinterpret_cast<const __m256i*>(weight + 3 * ValueDim + j)));
	}
	__m256i h01 = _mm256_hadd_epi32(AccOp::toI32(s0), AccOp::toI32(s1));
	__m256i h23 = _mm256_hadd_epi32(AccOp::toI32(s2), AccOp::toI32(s3));
	__m256i h = _mm256_hadd_epi32(h01, h23);
	__m128i res = _mm_add_epi32(_mm256_castsi256_si128(h), _mm256_extracti128_si256(h, 1));
	res = _mm_add_epi32(res, _mm_load_si128(reinterpret_cast<const __m128i*>(bias)));
	_mm_store_si128(reinterpret_cast<__m128i*>(out), res);
}

#if !defined(USE_VNNI)
template <int ScaleVal>
NNUE_FORCE_INLINE void applySparseCorr_1x64(AccOp::R acc[8], const int8_t cPos[64], const int8_t cNeg[64],
											uint32_t chunkMask, const int8_t* weight) {
	const __m256i zero = _mm256_setzero_si256();
	const __m256i scaleV = _mm256_set1_epi16(ScaleVal);
	__m256i corr[8] = {zero, zero, zero, zero, zero, zero, zero, zero};
	while (chunkMask) {
		const int ci = std::countr_zero(chunkMask);
		chunkMask &= chunkMask - 1;
		int32_t p32, n32;
		std::memcpy(&p32, cPos + ci * 4, 4);
		std::memcpy(&n32, cNeg + ci * 4, 4);
		const __m256i vp = _mm256_set1_epi32(p32), vn = _mm256_set1_epi32(n32);
		const int8_t* wp = weight + ci * 256;
		NNUE_UNROLL
		for (int t = 0; t < 8; ++t) {
			const __m256i wt = _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + t * 32));
			corr[t] =
				_mm256_add_epi16(corr[t], _mm256_sub_epi16(_mm256_maddubs_epi16(vp, wt), _mm256_maddubs_epi16(vn, wt)));
		}
	}
	NNUE_UNROLL
	for (int t = 0; t < 8; ++t)
		AccOp::addI32(acc[t], _mm256_madd_epi16(corr[t], scaleV));
}

template <int ScaleVal>
NNUE_FORCE_INLINE void applySparseCorr_4x16(AccOp::R acc[4][2], const int8_t cPos[4][64], const int8_t cNeg[4][64],
											const uint32_t chunkMask[4], const int8_t* wTile) {
	const __m256i zero = _mm256_setzero_si256();
	const __m256i scaleV = _mm256_set1_epi16(ScaleVal);
	NNUE_UNROLL
	for (int k = 0; k < 4; ++k) {
		uint32_t m = chunkMask[k];
		if (!m)
			continue;
		__m256i c0 = zero, c1 = zero;
		while (m) {
			const int ci = std::countr_zero(m);
			m &= m - 1;
			int32_t p32, n32;
			std::memcpy(&p32, cPos[k] + ci * 4, 4);
			std::memcpy(&n32, cNeg[k] + ci * 4, 4);
			const __m256i vp = _mm256_set1_epi32(p32), vn = _mm256_set1_epi32(n32);
			const int8_t* wp = wTile + ci * 64;
			const __m256i w0 = _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + 0));
			const __m256i w1 = _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + 32));
			c0 = _mm256_add_epi16(c0, _mm256_sub_epi16(_mm256_maddubs_epi16(vp, w0), _mm256_maddubs_epi16(vn, w0)));
			c1 = _mm256_add_epi16(c1, _mm256_sub_epi16(_mm256_maddubs_epi16(vp, w1), _mm256_maddubs_epi16(vn, w1)));
		}
		AccOp::addI32(acc[k][0], _mm256_madd_epi16(c0, scaleV));
		AccOp::addI32(acc[k][1], _mm256_madd_epi16(c1, scaleV));
	}
}

template <int InSize>
NNUE_FORCE_INLINE void accumTile4x16_M2(AccOp::R acc[4][2], const int8_t* in0, const int8_t* in1, const int8_t* in2,
										const int8_t* in3, const int8_t* wTile, const int32_t* biasTile) {
	static_assert(InSize % 8 == 0);
	constexpr int NumPairs = InSize / 8;
	const __m256i one16 = _mm256_set1_epi16(1);
	const AccOp::R b0 = AccOp::fromI32(_mm256_load_si256(reinterpret_cast<const __m256i*>(biasTile + 0)));
	const AccOp::R b1 = AccOp::fromI32(_mm256_load_si256(reinterpret_cast<const __m256i*>(biasTile + 8)));
	acc[0][0] = b0;
	acc[0][1] = b1;
	acc[1][0] = b0;
	acc[1][1] = b1;
	acc[2][0] = b0;
	acc[2][1] = b1;
	acc[3][0] = b0;
	acc[3][1] = b1;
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
		const __m256i w0a = _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + 0));
		const __m256i w1a = _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + 32));
		const __m256i w0b = _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + 64));
		const __m256i w1b = _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + 96));
		wp += 128;
		auto stepSample = [&](int k, int32_t pa, int32_t pb) {
			const __m256i va = _mm256_set1_epi32(pa), vb = _mm256_set1_epi32(pb);
			const __m256i s0 = _mm256_add_epi16(_mm256_maddubs_epi16(va, w0a), _mm256_maddubs_epi16(vb, w0b));
			const __m256i s1 = _mm256_add_epi16(_mm256_maddubs_epi16(va, w1a), _mm256_maddubs_epi16(vb, w1b));
			AccOp::addI32(acc[k][0], _mm256_madd_epi16(s0, one16));
			AccOp::addI32(acc[k][1], _mm256_madd_epi16(s1, one16));
		};
		stepSample(0, p0a, p0b);
		stepSample(1, p1a, p1b);
		stepSample(2, p2a, p2b);
		stepSample(3, p3a, p3b);
	}
}
#endif

void starBlockFused(int8_t out[ValueDim], const int8_t in[FeatureDim], const StarBlockWeight<ValueDim, FeatureDim>& w) {
	constexpr int TileBytes64 = 64 * FeatureDim;
	alignas(32) int8_t up1[128];
	linearI8Crelu64<FeatureDim, 7, false>(up1 + 0, in, w.value_corner_up1.weight + 0 * TileBytes64,
										  w.value_corner_up1.bias + 0);
	linearI8Crelu64<FeatureDim, 7, false>(up1 + 64, in, w.value_corner_up1.weight + 1 * TileBytes64,
										  w.value_corner_up1.bias + 64);

	alignas(32) int8_t dotsum[ValueDim];
#if !defined(USE_VNNI)
	alignas(32) int8_t cPos[ValueDim];
	alignas(32) int8_t cNeg[ValueDim];
	uint32_t chunkMask = 0;
	const __m256i zero = _mm256_setzero_si256();
	const __m256i bias64 = _mm256_set1_epi8(64);
	const __m256i mask7f = _mm256_set1_epi8(0x7f);
	const __m256i mask80 = _mm256_set1_epi8(static_cast<char>(0x80));
	const __m256i one8 = _mm256_set1_epi8(1);
#endif
	[[maybe_unused]] const __m256i signFlip = _mm256_set1_epi8(static_cast<char>(0x80));
	for (int half = 0; half < 2; ++half) {
		alignas(32) int8_t u2[64];
		linearI8Crelu64<FeatureDim, 7, true>(u2, in, w.value_corner_up2.weight + half * TileBytes64,
											 w.value_corner_up2.bias + half * 64);
		const __m256i d0 = _mm256_srai_epi16(
			_mm256_maddubs_epi16(_mm256_load_si256(reinterpret_cast<const __m256i*>(up1 + half * 64 + 0)),
								 _mm256_load_si256(reinterpret_cast<const __m256i*>(u2 + 0))),
			7);
		const __m256i d1 = _mm256_srai_epi16(
			_mm256_maddubs_epi16(_mm256_load_si256(reinterpret_cast<const __m256i*>(up1 + half * 64 + 32)),
								 _mm256_load_si256(reinterpret_cast<const __m256i*>(u2 + 32))),
			7);
		__m256i ds = _mm256_packs_epi16(d0, d1);
		if constexpr (UsePrebiasedSigned) {
			ds = _mm256_xor_si256(ds, signFlip);
			_mm256_store_si256(reinterpret_cast<__m256i*>(dotsum + half * 32), ds);
		} else if constexpr (UsePrebiased64) {
#if !defined(USE_VNNI)
			const __m256i sh = _mm256_add_epi8(ds, bias64);
			_mm256_store_si256(reinterpret_cast<__m256i*>(dotsum + half * 32), _mm256_and_si256(sh, mask7f));
			const __m256i bad = _mm256_and_si256(sh, mask80);
			const uint32_t m8 =
				static_cast<uint32_t>(~_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(bad, zero)))) & 0xffu;
			if (m8 != 0) [[unlikely]] {
				chunkMask |= (m8 << (half * 8));
				const __m256i bad1 = _mm256_and_si256(_mm256_srli_epi16(bad, 7), one8);
				const __m256i dsNeg = _mm256_and_si256(_mm256_srli_epi16(_mm256_and_si256(ds, mask80), 7), one8);
				const __m256i cn = _mm256_and_si256(bad1, dsNeg);
				const __m256i cp = _mm256_andnot_si256(dsNeg, bad1);
				_mm256_store_si256(reinterpret_cast<__m256i*>(cPos + half * 32), cp);
				_mm256_store_si256(reinterpret_cast<__m256i*>(cNeg + half * 32), cn);
			}
#endif
		} else {
			_mm256_store_si256(reinterpret_cast<__m256i*>(dotsum + half * 32), ds);
		}
	}

	if constexpr (UsePrebiasedSigned) {
		linearI8Crelu64<ValueDim, 7, false>(out, dotsum, w.value_corner_down.weight, w.value_corner_down.bias);
	} else if constexpr (HasVnniInt8) {
		AccOp::R acc[8];
		NNUE_UNROLL
		for (int t = 0; t < 8; ++t)
			acc[t] =
				AccOp::fromI32(_mm256_load_si256(reinterpret_cast<const __m256i*>(w.value_corner_down.bias + t * 8)));
		const int8_t* wp = w.value_corner_down.weight;
		for (int i = 0; i < ValueDim / 4; ++i) {
			int32_t packed;
			std::memcpy(&packed, dotsum + i * 4, 4);
			const __m256i in0 = _mm256_set1_epi32(packed);
			NNUE_UNROLL
			for (int t = 0; t < 8; ++t)
				AccOp::dot4_i8i8(acc[t], in0, _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + t * 32)));
			wp += 256;
		}
		_mm256_store_si256(reinterpret_cast<__m256i*>(out + 0),
						   pack4I32ToI8NoPerm(AccOp::toI32(acc[0]), AccOp::toI32(acc[1]), AccOp::toI32(acc[2]),
											  AccOp::toI32(acc[3]), true));
		_mm256_store_si256(reinterpret_cast<__m256i*>(out + 32),
						   pack4I32ToI8NoPerm(AccOp::toI32(acc[4]), AccOp::toI32(acc[5]), AccOp::toI32(acc[6]),
											  AccOp::toI32(acc[7]), true));
	} else {
#if !defined(USE_VNNI)
		AccOp::R acc[8];
		NNUE_UNROLL
		for (int t = 0; t < 8; ++t)
			acc[t] =
				AccOp::fromI32(_mm256_load_si256(reinterpret_cast<const __m256i*>(w.value_corner_down.bias + t * 8)));
		accum64Block_M1(acc, dotsum, w.value_corner_down.weight);
		if (chunkMask != 0) [[unlikely]]
			applySparseCorr_1x64<128>(acc, cPos, cNeg, chunkMask, w.value_corner_down.weight);
		_mm256_store_si256(reinterpret_cast<__m256i*>(out + 0),
						   pack4I32ToI8NoPerm(AccOp::toI32(acc[0]), AccOp::toI32(acc[1]), AccOp::toI32(acc[2]),
											  AccOp::toI32(acc[3]), true));
		_mm256_store_si256(reinterpret_cast<__m256i*>(out + 32),
						   pack4I32ToI8NoPerm(AccOp::toI32(acc[4]), AccOp::toI32(acc[5]), AccOp::toI32(acc[6]),
											  AccOp::toI32(acc[7]), true));
#endif
	}
}

template <int InSize, bool SignedInput = false>
NNUE_FORCE_INLINE void accumTile4x16(AccOp::R acc[4][2], const int8_t* in0, const int8_t* in1, const int8_t* in2,
									 const int8_t* in3, const int8_t* wTile, const int32_t* biasTile) {
	constexpr int NumChunks = InSize / 4;
	const AccOp::R b0 = AccOp::fromI32(_mm256_load_si256(reinterpret_cast<const __m256i*>(biasTile + 0)));
	const AccOp::R b1 = AccOp::fromI32(_mm256_load_si256(reinterpret_cast<const __m256i*>(biasTile + 8)));
	acc[0][0] = b0;
	acc[0][1] = b1;
	acc[1][0] = b0;
	acc[1][1] = b1;
	acc[2][0] = b0;
	acc[2][1] = b1;
	acc[3][0] = b0;
	acc[3][1] = b1;
	const int8_t* wp = wTile;
	for (int i = 0; i < NumChunks; ++i) {
		int32_t p0, p1, p2, p3;
		std::memcpy(&p0, in0 + i * 4, 4);
		std::memcpy(&p1, in1 + i * 4, 4);
		std::memcpy(&p2, in2 + i * 4, 4);
		std::memcpy(&p3, in3 + i * 4, 4);
		const __m256i v0 = _mm256_set1_epi32(p0), v1 = _mm256_set1_epi32(p1);
		const __m256i v2 = _mm256_set1_epi32(p2), v3 = _mm256_set1_epi32(p3);
		const __m256i w0 = _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + 0));
		const __m256i w1 = _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + 32));
		wp += 64;
		if constexpr (SignedInput && HasVnniInt8) {
			AccOp::dot4_i8i8(acc[0][0], v0, w0);
			AccOp::dot4_i8i8(acc[1][0], v1, w0);
			AccOp::dot4_i8i8(acc[2][0], v2, w0);
			AccOp::dot4_i8i8(acc[3][0], v3, w0);
			AccOp::dot4_i8i8(acc[0][1], v0, w1);
			AccOp::dot4_i8i8(acc[1][1], v1, w1);
			AccOp::dot4_i8i8(acc[2][1], v2, w1);
			AccOp::dot4_i8i8(acc[3][1], v3, w1);
		} else {
			AccOp::dot4_u7i8(acc[0][0], v0, w0);
			AccOp::dot4_u7i8(acc[1][0], v1, w0);
			AccOp::dot4_u7i8(acc[2][0], v2, w0);
			AccOp::dot4_u7i8(acc[3][0], v3, w0);
			AccOp::dot4_u7i8(acc[0][1], v0, w1);
			AccOp::dot4_u7i8(acc[1][1], v1, w1);
			AccOp::dot4_u7i8(acc[2][1], v2, w1);
			AccOp::dot4_u7i8(acc[3][1], v3, w1);
		}
	}
}

template <int OutSize, int InSize, bool AllowM2 = false>
void starBlock4(int8_t* out0, int8_t* out1, int8_t* out2, int8_t* out3, const int8_t* in0, const int8_t* in1,
				const int8_t* in2, const int8_t* in3, const StarBlockWeight<OutSize, InSize>& w) {
	static_assert(OutSize == 64 && InSize == 64);
	const __m256i zero = _mm256_setzero_si256();
	[[maybe_unused]] const __m256i signFlip = _mm256_set1_epi8(static_cast<char>(0x80));
	constexpr int TileBytes16 = 16 * InSize;
	alignas(32) int8_t up1[4][128];
	alignas(32) int8_t dotsum[4][64];

#if !defined(USE_VNNI)
	const bool useM2 = AllowM2 && isM2Safe4x64(in0, in1, in2, in3);
#endif
	auto runUpTile = [&](AccOp::R a[4][2], const int8_t* wTile, const int32_t* bTile) {
#if !defined(USE_VNNI)
		if constexpr (AllowM2) {
			if (useM2) [[likely]] {
				accumTile4x16_M2<InSize>(a, in0, in1, in2, in3, wTile, bTile);
				return;
			}
		}
#endif
		accumTile4x16<InSize>(a, in0, in1, in2, in3, wTile, bTile);
	};

	for (int pair = 0; pair < 4; ++pair) {
		const int t0 = pair * 2, t1 = pair * 2 + 1;
		AccOp::R a[4][2];
		__m256i p01[4];
		runUpTile(a, w.value_corner_up1.weight + t0 * TileBytes16, w.value_corner_up1.bias + t0 * 16);
		NNUE_UNROLL
		for (int k = 0; k < 4; ++k)
			p01[k] = _mm256_srai_epi16(_mm256_packs_epi32(AccOp::toI32(a[k][0]), AccOp::toI32(a[k][1])), 7);
		runUpTile(a, w.value_corner_up1.weight + t1 * TileBytes16, w.value_corner_up1.bias + t1 * 16);
		NNUE_UNROLL
		for (int k = 0; k < 4; ++k) {
			const __m256i p23 = _mm256_srai_epi16(_mm256_packs_epi32(AccOp::toI32(a[k][0]), AccOp::toI32(a[k][1])), 7);
			_mm256_store_si256(reinterpret_cast<__m256i*>(up1[k] + pair * 32),
							   _mm256_max_epi8(_mm256_packs_epi16(p01[k], p23), zero));
		}
	}

#if !defined(USE_VNNI)
	alignas(32) int8_t cPos[4][64];
	alignas(32) int8_t cNeg[4][64];
	uint32_t chunkMask[4] = {0, 0, 0, 0};
	const __m256i bias64 = _mm256_set1_epi8(64);
	const __m256i mask7f = _mm256_set1_epi8(0x7f);
	const __m256i mask80 = _mm256_set1_epi8(static_cast<char>(0x80));
	const __m256i one8 = _mm256_set1_epi8(1);
#endif

	for (int half = 0; half < 2; ++half) {
		__m256i d0[4];
		for (int sub = 0; sub < 2; ++sub) {
			const int pair = half * 2 + sub;
			const int t0 = pair * 2, t1 = pair * 2 + 1;
			AccOp::R a[4][2];
			__m256i p01[4];
			runUpTile(a, w.value_corner_up2.weight + t0 * TileBytes16, w.value_corner_up2.bias + t0 * 16);
			NNUE_UNROLL
			for (int k = 0; k < 4; ++k)
				p01[k] = _mm256_srai_epi16(_mm256_packs_epi32(AccOp::toI32(a[k][0]), AccOp::toI32(a[k][1])), 7);
			runUpTile(a, w.value_corner_up2.weight + t1 * TileBytes16, w.value_corner_up2.bias + t1 * 16);
			NNUE_UNROLL
			for (int k = 0; k < 4; ++k) {
				const __m256i p23 =
					_mm256_srai_epi16(_mm256_packs_epi32(AccOp::toI32(a[k][0]), AccOp::toI32(a[k][1])), 7);
				const __m256i u2 = _mm256_packs_epi16(p01[k], p23);
				const __m256i d = _mm256_srai_epi16(
					_mm256_maddubs_epi16(_mm256_load_si256(reinterpret_cast<const __m256i*>(up1[k] + pair * 32)), u2),
					7);
				if (sub == 0) {
					d0[k] = d;
				} else {
					__m256i ds = _mm256_packs_epi16(d0[k], d);
					if constexpr (UsePrebiasedSigned) {
						ds = _mm256_xor_si256(ds, signFlip);
						_mm256_store_si256(reinterpret_cast<__m256i*>(dotsum[k] + half * 32), ds);
					} else if constexpr (UsePrebiased64) {
#if !defined(USE_VNNI)
						const __m256i sh = _mm256_add_epi8(ds, bias64);
						_mm256_store_si256(reinterpret_cast<__m256i*>(dotsum[k] + half * 32),
										   _mm256_and_si256(sh, mask7f));
						const __m256i bad = _mm256_and_si256(sh, mask80);
						const uint32_t m8 = static_cast<uint32_t>(~_mm256_movemask_ps(
												_mm256_castsi256_ps(_mm256_cmpeq_epi32(bad, zero)))) &
											0xffu;
						if (m8 != 0) [[unlikely]] {
							chunkMask[k] |= (m8 << (half * 8));
							const __m256i bad1 = _mm256_and_si256(_mm256_srli_epi16(bad, 7), one8);
							const __m256i dsNeg =
								_mm256_and_si256(_mm256_srli_epi16(_mm256_and_si256(ds, mask80), 7), one8);
							const __m256i cn = _mm256_and_si256(bad1, dsNeg);
							const __m256i cp = _mm256_andnot_si256(dsNeg, bad1);
							_mm256_store_si256(reinterpret_cast<__m256i*>(cPos[k] + half * 32), cp);
							_mm256_store_si256(reinterpret_cast<__m256i*>(cNeg[k] + half * 32), cn);
						}
#endif
					} else {
						_mm256_store_si256(reinterpret_cast<__m256i*>(dotsum[k] + half * 32), ds);
					}
				}
			}
		}
	}

	int8_t* const outs[4] = {out0, out1, out2, out3};
#if !defined(USE_VNNI)
	const uint32_t anyCorr = chunkMask[0] | chunkMask[1] | chunkMask[2] | chunkMask[3];
#endif
	for (int pair = 0; pair < 2; ++pair) {
		const int t0 = pair * 2, t1 = pair * 2 + 1;
		AccOp::R a[4][2];
		__m256i p01[4];
#if !defined(USE_VNNI)
		accumTile4x16<OutSize>(a, dotsum[0], dotsum[1], dotsum[2], dotsum[3],
							   w.value_corner_down.weight + t0 * TileBytes16, w.value_corner_down.bias + t0 * 16);
		if (anyCorr != 0) [[unlikely]]
			applySparseCorr_4x16<128>(a, cPos, cNeg, chunkMask, w.value_corner_down.weight + t0 * TileBytes16);
#else
		accumTile4x16<OutSize, true>(a, dotsum[0], dotsum[1], dotsum[2], dotsum[3],
									 w.value_corner_down.weight + t0 * TileBytes16, w.value_corner_down.bias + t0 * 16);
#endif
		NNUE_UNROLL
		for (int k = 0; k < 4; ++k)
			p01[k] = _mm256_srai_epi16(_mm256_packs_epi32(AccOp::toI32(a[k][0]), AccOp::toI32(a[k][1])), 7);
#if !defined(USE_VNNI)
		accumTile4x16<OutSize>(a, dotsum[0], dotsum[1], dotsum[2], dotsum[3],
							   w.value_corner_down.weight + t1 * TileBytes16, w.value_corner_down.bias + t1 * 16);
		if (anyCorr != 0) [[unlikely]]
			applySparseCorr_4x16<128>(a, cPos, cNeg, chunkMask, w.value_corner_down.weight + t1 * TileBytes16);
#else
		accumTile4x16<OutSize, true>(a, dotsum[0], dotsum[1], dotsum[2], dotsum[3],
									 w.value_corner_down.weight + t1 * TileBytes16, w.value_corner_down.bias + t1 * 16);
#endif
		NNUE_UNROLL
		for (int k = 0; k < 4; ++k) {
			const __m256i p23 = _mm256_srai_epi16(_mm256_packs_epi32(AccOp::toI32(a[k][0]), AccOp::toI32(a[k][1])), 7);
			_mm256_store_si256(reinterpret_cast<__m256i*>(outs[k] + pair * 32),
							   _mm256_max_epi8(_mm256_packs_epi16(p01[k], p23), zero));
		}
	}
}

NNUE_FORCE_INLINE void sumValueGroupsCrelu8(int8_t out[FeatureDim], const ValueSumType& valueSum) {
	__m256i g[8];
	NNUE_UNROLL
	for (int t = 0; t < 8; ++t) {
		const int off = t * 8;
		__m256i acc = _mm256_load_si256(reinterpret_cast<const __m256i*>(valueSum.group[0][0].data() + off));
		acc = _mm256_add_epi32(acc,
							   _mm256_load_si256(reinterpret_cast<const __m256i*>(valueSum.group[0][1].data() + off)));
		acc = _mm256_add_epi32(acc,
							   _mm256_load_si256(reinterpret_cast<const __m256i*>(valueSum.group[0][2].data() + off)));
		acc = _mm256_add_epi32(acc,
							   _mm256_load_si256(reinterpret_cast<const __m256i*>(valueSum.group[1][0].data() + off)));
		acc = _mm256_add_epi32(acc,
							   _mm256_load_si256(reinterpret_cast<const __m256i*>(valueSum.group[1][1].data() + off)));
		acc = _mm256_add_epi32(acc,
							   _mm256_load_si256(reinterpret_cast<const __m256i*>(valueSum.group[1][2].data() + off)));
		acc = _mm256_add_epi32(acc,
							   _mm256_load_si256(reinterpret_cast<const __m256i*>(valueSum.group[2][0].data() + off)));
		acc = _mm256_add_epi32(acc,
							   _mm256_load_si256(reinterpret_cast<const __m256i*>(valueSum.group[2][1].data() + off)));
		acc = _mm256_add_epi32(acc,
							   _mm256_load_si256(reinterpret_cast<const __m256i*>(valueSum.group[2][2].data() + off)));
		g[t] = acc;
	}
	_mm256_store_si256(reinterpret_cast<__m256i*>(out + 0),
					   _mm256_packs_epi16(_mm256_srai_epi16(_mm256_packs_epi32(g[0], g[1]), 8),
										  _mm256_srai_epi16(_mm256_packs_epi32(g[2], g[3]), 8)));
	_mm256_store_si256(reinterpret_cast<__m256i*>(out + 32),
					   _mm256_packs_epi16(_mm256_srai_epi16(_mm256_packs_epi32(g[4], g[5]), 8),
										  _mm256_srai_epi16(_mm256_packs_epi32(g[6], g[7]), 8)));
}

// 4-candidate transposed IEEE-754 policy scorer matching scalar/SSE/AVX512 bit-for-bit:
// s8 = p[0..7] + p[8..15], s4 = s8[0..3] + s8[4..7], final = ((s4[0]+s4[2]) + (s4[1]+s4[3])) + bias.
NNUE_FORCE_INLINE void scorePolicy4(float* dst, __m256i a0lo, __m256i a0hi, __m256i a1lo, __m256i a1hi, __m256i a2lo,
									__m256i a2hi, __m256i a3lo, __m256i a3hi, __m256 wLo, __m256 wHi, __m128 bias4) {
	const __m256i zero = _mm256_setzero_si256();
	auto to128 = [&](__m256i lo, __m256i hi) -> __m128 {
		const __m256 pLo = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_max_epi32(lo, zero)), wLo);
		const __m256 pHi = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_max_epi32(hi, zero)), wHi);
		const __m256 s8 = _mm256_add_ps(pLo, pHi);
		return _mm_add_ps(_mm256_castps256_ps128(s8), _mm256_extractf128_ps(s8, 1));
	};
	__m128 r0 = to128(a0lo, a0hi);
	__m128 r1 = to128(a1lo, a1hi);
	__m128 r2 = to128(a2lo, a2hi);
	__m128 r3 = to128(a3lo, a3hi);
	_MM_TRANSPOSE4_PS(r0, r1, r2, r3);
	const __m128 s = _mm_add_ps(_mm_add_ps(r0, r2), _mm_add_ps(r1, r3));
	_mm_storeu_ps(dst, _mm_add_ps(s, bias4));
}

NNUE_FORCE_INLINE void accumulateConvAndValue(const Weight& w, int cx, int cy, __m256i oldFeats[4], __m256i newFeats[4],
											  std::array<int16_t, FeatDWConvDim>* deltaConv,
											  ValueSumType& valueSumNew) {
	for (int b = 0; b < 2; ++b) {
		oldFeats[b] = _mm256_slli_epi16(oldFeats[b], 2);
		newFeats[b] = _mm256_slli_epi16(newFeats[b], 2);
	}
	const int outerBase = cy * OuterBoardDim + cx;
	for (int dy = 0, rowOff = outerBase; dy <= 2; ++dy, rowOff += OuterBoardDim) {
		for (int dx = 0; dx <= 2; ++dx) {
			const int16_t* convWeightBase = w.feature_dwconv_weight[8 - dy * 3 - dx];
			int16_t* convPtr = deltaConv[rowOff + dx].data();
			for (int b = 0; b < 2; ++b) {
				const __m256i convW = _mm256_load_si256(reinterpret_cast<const __m256i*>(convWeightBase + b * 16));
				const __m256i delta =
					_mm256_sub_epi16(_mm256_mulhi_epi16(convW, newFeats[b]), _mm256_mulhi_epi16(convW, oldFeats[b]));
				__m256i* dst = reinterpret_cast<__m256i*>(convPtr + b * 16);
				_mm256_store_si256(dst, _mm256_add_epi16(_mm256_load_si256(dst), delta));
			}
		}
	}

	int32_t* vGroup = valueSumNew.group[GroupIndex15[cy]][GroupIndex15[cx]].data();
	for (int b = 2; b < 4; ++b) {
		const __m256i diff = _mm256_sub_epi16(newFeats[b], oldFeats[b]);
		const __m256i d0 = _mm256_cvtepi16_epi32(_mm256_castsi256_si128(diff));
		const __m256i d1 = _mm256_cvtepi16_epi32(_mm256_extracti128_si256(diff, 1));
		__m256i* p0 = reinterpret_cast<__m256i*>(vGroup + (2 * b + 0) * 8);
		__m256i* p1 = reinterpret_cast<__m256i*>(vGroup + (2 * b + 1) * 8);
		_mm256_store_si256(p0, _mm256_add_epi32(_mm256_load_si256(p0), d0));
		_mm256_store_si256(p1, _mm256_add_epi32(_mm256_load_si256(p1), d1));
	}
}

} // namespace

const char* isaName() {
#if defined(USE_VNNI_INT8)
	return "AVX2VNNIINT8 AVX2/FMA/AVX-VNNI/AVX-VNNI-INT8 native";
#elif defined(USE_VNNI)
	return "AVX2VNNI AVX2/FMA/AVX-VNNI native";
#else
	return "AVX2/FMA native (VNNI off)";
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
		transposePolicyL2Tiles<PolicyDim * 2>(b.policy_pwconv_layer_l2.weight);

		constexpr int Star4UpTile = HasVnni ? 16 : 16;
		constexpr int Star4DownTile = 16;
		constexpr int CenterDownTile = 64;
		auto prepStar = [](auto& sb, auto upTileTag, auto downTileTag) {
			constexpr int UpTile = decltype(upTileTag)::value;
			constexpr int DownTile = decltype(downTileTag)::value;
			constexpr int Out = ValueDim;
			constexpr int In = sizeof(sb.value_corner_up1.weight) / (Out * 2);
			preprocessCreluInputCols<Out * 2, In>(sb.value_corner_up1.weight);
			preprocessCreluInputCols<Out * 2, In>(sb.value_corner_up2.weight);
			preprocessDot2InputCols<Out, Out>(sb.value_corner_down.weight);
			transposeTiles<Out * 2, In, UpTile, 4>(sb.value_corner_up1.weight);
			transposeTiles<Out * 2, In, UpTile, 4>(sb.value_corner_up2.weight);
			foldSignedPrebias<Out, Out>(sb.value_corner_down.weight, sb.value_corner_down.bias);
			transposeTiles<Out, Out, DownTile, 4>(sb.value_corner_down.weight);
		};
		prepStar(b.value_corner, std::integral_constant<int, Star4UpTile>{},
				 std::integral_constant<int, Star4DownTile>{});
		prepStar(b.value_edge, std::integral_constant<int, Star4UpTile>{},
				 std::integral_constant<int, Star4DownTile>{});
		prepStar(b.value_center, std::integral_constant<int, 64>{}, std::integral_constant<int, CenterDownTile>{});
		prepStar(b.value_quad, std::integral_constant<int, Star4UpTile>{},
				 std::integral_constant<int, Star4DownTile>{});

		preprocessCreluInputCols<ValueDim, FeatureDim + ValueDim * 4>(b.value_l1.weight);
		preprocessCreluInputCols<ValueDim, ValueDim>(b.value_l2.weight);
		preprocessCreluInputCols<4, ValueDim>(b.value_l3.weight);
		transposeChunks<ValueDim, FeatureDim + ValueDim * 4, 4>(b.value_l1.weight);
		transposeChunks<ValueDim, ValueDim, 4>(b.value_l2.weight);
		// value_l3 (OutSize=4) stays row-major for the 4-row hsum4 dot kernel.
	}
}

void accumInit(const Weight& w, const std::array<uint32_t, 4>* indexTable, std::array<int16_t, FeatureDim>* mapSum,
			   std::array<int16_t, FeatDWConvDim>* mapConv, ValueSumType& valueSum0) {
	const __m256i zero = _mm256_setzero_si256();
	for (int i = 0; i < OuterCells; ++i)
		std::memcpy(mapConv[i].data(), w.feature_dwconv_bias, sizeof(w.feature_dwconv_bias));
	std::memset(&valueSum0, 0, sizeof(valueSum0));

	for (int y = 0, innerIdx = 0; y < BoardDim; ++y) {
		for (int x = 0; x < BoardDim; ++x, ++innerIdx) {
			int16_t* ms = mapSum[innerIdx].data();
			for (int b = 0; b < 4; ++b) {
				__m256i sum = zero;
				for (int dir = 0; dir < 4; ++dir) {
					const int m = dir / 2;
					const int cb = w.mapping_index[m][indexTable[innerIdx][dir]];
					sum = _mm256_add_epi16(
						sum, _mm256_load_si256(reinterpret_cast<const __m256i*>(w.codebook[m][cb] + b * 16)));
				}
				_mm256_store_si256(reinterpret_cast<__m256i*>(ms + b * 16), sum);
			}

			for (int b = 0; b < 2; ++b) {
				__m256i feat = _mm256_slli_epi16(
					_mm256_max_epi16(_mm256_load_si256(reinterpret_cast<const __m256i*>(ms + b * 16)), zero), 2);
				for (int dy = 0; dy <= 2; ++dy) {
					for (int dx = 0; dx <= 2; ++dx) {
						const int outerIdx = (y + dy) * OuterBoardDim + (x + dx);
						const __m256i convW = _mm256_load_si256(
							reinterpret_cast<const __m256i*>(w.feature_dwconv_weight[8 - dy * 3 - dx] + b * 16));
						__m256i* dst = reinterpret_cast<__m256i*>(mapConv[outerIdx].data() + b * 16);
						_mm256_store_si256(dst,
										   _mm256_add_epi16(_mm256_load_si256(dst), _mm256_mulhi_epi16(convW, feat)));
					}
				}
			}

			int32_t* vGroup = valueSum0.group[GroupIndex15[y]][GroupIndex15[x]].data();
			for (int b = 2; b < 4; ++b) {
				const __m256i feat =
					_mm256_max_epi16(_mm256_load_si256(reinterpret_cast<const __m256i*>(ms + b * 16)), zero);
				__m256i* p0 = reinterpret_cast<__m256i*>(vGroup + (2 * b + 0) * 8);
				__m256i* p1 = reinterpret_cast<__m256i*>(vGroup + (2 * b + 1) * 8);
				_mm256_store_si256(
					p0, _mm256_add_epi32(_mm256_load_si256(p0), _mm256_cvtepi16_epi32(_mm256_castsi256_si128(feat))));
				_mm256_store_si256(p1, _mm256_add_epi32(_mm256_load_si256(p1),
														_mm256_cvtepi16_epi32(_mm256_extracti128_si256(feat, 1))));
			}
		}
	}

	for (int y = 0, outerIdx = OuterBoardDim + 1; y < BoardDim; ++y, outerIdx += 2) {
		for (int x = 0; x < BoardDim; ++x, ++outerIdx) {
			int32_t* vGroup = valueSum0.group[GroupIndex15[y]][GroupIndex15[x]].data();
			for (int b = 0; b < 2; ++b) {
				const __m256i feat = _mm256_max_epi16(
					_mm256_load_si256(reinterpret_cast<const __m256i*>(mapConv[outerIdx].data() + b * 16)), zero);
				__m256i* p0 = reinterpret_cast<__m256i*>(vGroup + (2 * b + 0) * 8);
				__m256i* p1 = reinterpret_cast<__m256i*>(vGroup + (2 * b + 1) * 8);
				_mm256_store_si256(
					p0, _mm256_add_epi32(_mm256_load_si256(p0), _mm256_cvtepi16_epi32(_mm256_castsi256_si128(feat))));
				_mm256_store_si256(p1, _mm256_add_epi32(_mm256_load_si256(p1),
														_mm256_cvtepi16_epi32(_mm256_extracti128_si256(feat, 1))));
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
		for (int b = 0; b < 4; ++b) {
			const int off = b * 16;
			const __m256i sum01 = _mm256_add_epi16(_mm256_load_si256(reinterpret_cast<const __m256i*>(cb0 + off)),
												   _mm256_load_si256(reinterpret_cast<const __m256i*>(cb1 + off)));
			const __m256i sum23 = _mm256_add_epi16(_mm256_load_si256(reinterpret_cast<const __m256i*>(cb2 + off)),
												   _mm256_load_si256(reinterpret_cast<const __m256i*>(cb3 + off)));
			_mm256_store_si256(reinterpret_cast<__m256i*>(dst + off), _mm256_add_epi16(sum01, sum23));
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
			for (int b = 0; b < 4; ++b) {
				const int off = b * 16;
				const __m256i oldV = _mm256_load_si256(reinterpret_cast<const __m256i*>(oldSrc + off));
				const __m256i oldM = _mm256_load_si256(reinterpret_cast<const __m256i*>(oldCb + off));
				const __m256i newM = _mm256_load_si256(reinterpret_cast<const __m256i*>(newCb + off));
				_mm256_store_si256(reinterpret_cast<__m256i*>(newDst + off),
								   _mm256_add_epi16(_mm256_sub_epi16(oldV, oldM), newM));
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
	const __m256i zero = _mm256_setzero_si256();
	for (int gi = 0; gi < ValueGroupGrid; ++gi)
		for (int gj = 0; gj < ValueGroupGrid; ++gj)
			for (int off = 0; off < FeatureDim; off += 8)
				_mm256_store_si256(
					reinterpret_cast<__m256i*>(valueSumNew.group[gi][gj].data() + off),
					_mm256_load_si256(reinterpret_cast<const __m256i*>(valueSumOld.group[gi][gj].data() + off)));

	for (int y = 0; y < BoardDim; ++y) {
		uint32_t bits = changedRows[y];
		while (bits) {
			const int x = std::countr_zero(bits);
			bits &= bits - 1;
			const int ij = y * BoardDim + x;
			const int16_t* oldSrc = mapSum[oldInner[ij]].data();
			const int16_t* newSrc = mapSum[newInner[ij]].data();
			__m256i oldFeats[4], newFeats[4];
			for (int b = 0; b < 4; ++b) {
				const int off = b * 16;
				oldFeats[b] = _mm256_max_epi16(_mm256_load_si256(reinterpret_cast<const __m256i*>(oldSrc + off)), zero);
				newFeats[b] = _mm256_max_epi16(_mm256_load_si256(reinterpret_cast<const __m256i*>(newSrc + off)), zero);
			}
			accumulateConvAndValue(w, x, y, oldFeats, newFeats, deltaConv, valueSumNew);
		}
	}
}

int accumCommitGroups(const uint32_t groupMasks[NumValueGroups], int newMapConvIdx, const uint16_t* prevOuterTbl,
					  uint16_t* curOuterTbl, std::array<int16_t, FeatDWConvDim>* mapConv,
					  std::array<int16_t, FeatDWConvDim>* deltaConv, ValueSumType& valueSumNew) {
	const __m256i zero = _mm256_setzero_si256();

	for (int g = 0; g < NumValueGroups; ++g) {
		uint32_t mask = groupMasks[g];
		if (!mask)
			continue;

		int32_t* vGroup = valueSumNew.group[g / ValueGroupGrid][g % ValueGroupGrid].data();
		__m256i acc[4];
		for (int t = 0; t < 4; ++t)
			acc[t] = _mm256_load_si256(reinterpret_cast<const __m256i*>(vGroup + t * 8));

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
			for (int b = 0; b < 2; ++b) {
				const int off = b * 16;
				const __m256i oldF0 = _mm256_load_si256(reinterpret_cast<const __m256i*>(mapConv[old0].data() + off));
				const __m256i oldF1 = _mm256_load_si256(reinterpret_cast<const __m256i*>(mapConv[old1].data() + off));
				const __m256i delF0 = _mm256_load_si256(reinterpret_cast<const __m256i*>(deltaConv[o0].data() + off));
				const __m256i delF1 = _mm256_load_si256(reinterpret_cast<const __m256i*>(deltaConv[o1].data() + off));
				_mm256_store_si256(reinterpret_cast<__m256i*>(deltaConv[o0].data() + off), zero);
				_mm256_store_si256(reinterpret_cast<__m256i*>(deltaConv[o1].data() + off), zero);
				const __m256i newF0 = _mm256_add_epi16(oldF0, delF0);
				const __m256i newF1 = _mm256_add_epi16(oldF1, delF1);
				_mm256_store_si256(reinterpret_cast<__m256i*>(mapConv[newMapConvIdx].data() + off), newF0);
				_mm256_store_si256(reinterpret_cast<__m256i*>(mapConv[newMapConvIdx + 1].data() + off), newF1);
				const __m256i df0 = _mm256_sub_epi16(_mm256_max_epi16(newF0, zero), _mm256_max_epi16(oldF0, zero));
				const __m256i df1 = _mm256_sub_epi16(_mm256_max_epi16(newF1, zero), _mm256_max_epi16(oldF1, zero));
				acc[2 * b + 0] = _mm256_add_epi32(acc[2 * b + 0],
												  _mm256_add_epi32(_mm256_cvtepi16_epi32(_mm256_castsi256_si128(df0)),
																   _mm256_cvtepi16_epi32(_mm256_castsi256_si128(df1))));
				acc[2 * b + 1] = _mm256_add_epi32(
					acc[2 * b + 1], _mm256_add_epi32(_mm256_cvtepi16_epi32(_mm256_extracti128_si256(df0, 1)),
													 _mm256_cvtepi16_epi32(_mm256_extracti128_si256(df1, 1))));
			}
			newMapConvIdx += 2;
		}
		if (mask) {
			const int bit = std::countr_zero(mask);
			const int outerIdx = baseOuter + GroupBitToOuterOff[bit];
			const int oldMapConvIdx = prevOuterTbl[outerIdx];
			curOuterTbl[outerIdx] = static_cast<uint16_t>(newMapConvIdx);
			for (int b = 0; b < 2; ++b) {
				const int off = b * 16;
				const __m256i oldF =
					_mm256_load_si256(reinterpret_cast<const __m256i*>(mapConv[oldMapConvIdx].data() + off));
				const __m256i delF =
					_mm256_load_si256(reinterpret_cast<const __m256i*>(deltaConv[outerIdx].data() + off));
				_mm256_store_si256(reinterpret_cast<__m256i*>(deltaConv[outerIdx].data() + off), zero);
				const __m256i newF = _mm256_add_epi16(oldF, delF);
				_mm256_store_si256(reinterpret_cast<__m256i*>(mapConv[newMapConvIdx].data() + off), newF);
				const __m256i df = _mm256_sub_epi16(_mm256_max_epi16(newF, zero), _mm256_max_epi16(oldF, zero));
				acc[2 * b + 0] = _mm256_add_epi32(acc[2 * b + 0], _mm256_cvtepi16_epi32(_mm256_castsi256_si128(df)));
				acc[2 * b + 1] =
					_mm256_add_epi32(acc[2 * b + 1], _mm256_cvtepi16_epi32(_mm256_extracti128_si256(df, 1)));
			}
			++newMapConvIdx;
		}

		for (int t = 0; t < 4; ++t)
			_mm256_store_si256(reinterpret_cast<__m256i*>(vGroup + t * 8), acc[t]);
	}
	return newMapConvIdx;
}

std::tuple<float, float, float> evalValueHead(const ValueSumType& valueSum, const Weight::HeadBucket& bucket) {
	alignas(32) int8_t layer0[FeatureDim + ValueDim * 4];
	sumValueGroupsCrelu8(layer0, valueSum);

	alignas(32) int8_t group0[ValueGroupGrid][ValueGroupGrid][FeatureDim];
	for (int i = 0; i < ValueGroupGrid; ++i)
		for (int j = 0; j < ValueGroupGrid; ++j)
			creluI32ToI8NoPerm<FeatureDim, 5, true>(group0[i][j], valueSum.group[i][j].data());

	alignas(32) int8_t group1[ValueGroupGrid][ValueGroupGrid][ValueDim];
	starBlock4<ValueDim, FeatureDim, !HasVnni>(group1[0][0], group1[0][2], group1[2][0], group1[2][2], group0[0][0],
											   group0[0][2], group0[2][0], group0[2][2], bucket.value_corner);
	starBlock4<ValueDim, FeatureDim, !HasVnni>(group1[0][1], group1[1][0], group1[1][2], group1[2][1], group0[0][1],
											   group0[1][0], group0[1][2], group0[2][1], bucket.value_edge);
	starBlockFused(group1[1][1], group0[1][1], bucket.value_center);

	alignas(32) int8_t group2[2][2][ValueDim];
	for (int off = 0; off < ValueDim; off += 32) {
		const __m256i v00 = _mm256_load_si256(reinterpret_cast<const __m256i*>(group1[0][0] + off));
		const __m256i v01 = _mm256_load_si256(reinterpret_cast<const __m256i*>(group1[0][1] + off));
		const __m256i v02 = _mm256_load_si256(reinterpret_cast<const __m256i*>(group1[0][2] + off));
		const __m256i v10 = _mm256_load_si256(reinterpret_cast<const __m256i*>(group1[1][0] + off));
		const __m256i v11 = _mm256_load_si256(reinterpret_cast<const __m256i*>(group1[1][1] + off));
		const __m256i v12 = _mm256_load_si256(reinterpret_cast<const __m256i*>(group1[1][2] + off));
		const __m256i v20 = _mm256_load_si256(reinterpret_cast<const __m256i*>(group1[2][0] + off));
		const __m256i v21 = _mm256_load_si256(reinterpret_cast<const __m256i*>(group1[2][1] + off));
		const __m256i v22 = _mm256_load_si256(reinterpret_cast<const __m256i*>(group1[2][2] + off));

		const __m256i a01 = _mm256_avg_epu8(v00, v01);
		const __m256i a11 = _mm256_avg_epu8(v10, v11);
		const __m256i b01 = _mm256_avg_epu8(v01, v02);
		const __m256i b11 = _mm256_avg_epu8(v11, v12);
		_mm256_store_si256(reinterpret_cast<__m256i*>(group2[0][0] + off), _mm256_avg_epu8(a01, a11));
		_mm256_store_si256(reinterpret_cast<__m256i*>(group2[0][1] + off), _mm256_avg_epu8(b01, b11));
		_mm256_store_si256(reinterpret_cast<__m256i*>(group2[1][0] + off),
						   _mm256_avg_epu8(a11, _mm256_avg_epu8(v20, v21)));
		_mm256_store_si256(reinterpret_cast<__m256i*>(group2[1][1] + off),
						   _mm256_avg_epu8(b11, _mm256_avg_epu8(v21, v22)));
	}
	starBlock4<ValueDim, ValueDim, !HasVnni>(layer0 + FeatureDim + 0 * ValueDim, layer0 + FeatureDim + 1 * ValueDim,
											 layer0 + FeatureDim + 2 * ValueDim, layer0 + FeatureDim + 3 * ValueDim,
											 group2[0][0], group2[0][1], group2[1][0], group2[1][1], bucket.value_quad);

	alignas(32) int8_t layer1[ValueDim];
	linearI8Crelu64<FeatureDim + ValueDim * 4, 7, false>(layer1, layer0, bucket.value_l1.weight, bucket.value_l1.bias);

	alignas(32) int8_t layer2[ValueDim];
	linearI8Crelu64<ValueDim, 7, false>(layer2, layer1, bucket.value_l2.weight, bucket.value_l2.bias);

	alignas(16) int32_t layer3i32[4];
	linearI8Out4(layer3i32, layer2, bucket.value_l3.weight, bucket.value_l3.bias);

	constexpr float scale = 1.0f / (128 * 128);
	return {layer3i32[0] * scale, layer3i32[1] * scale, layer3i32[2] * scale};
}

void evalPolicyHead(const ValueSumType& valueSum, const Weight::HeadBucket& bucket,
					const std::array<int16_t, FeatDWConvDim>* mapConv, const uint16_t* curOuterTbl,
					const int* candidates, int count, float* scores) {
	alignas(32) int8_t layer0[FeatureDim];
	sumValueGroupsCrelu8(layer0, valueSum);

	alignas(32) int8_t layer1[PolicyDim * 2];
	linearI8Crelu64<FeatureDim, 7, false>(layer1, layer0, bucket.policy_pwconv_layer_l1.weight,
										  bucket.policy_pwconv_layer_l1.bias);

	// Fused tile-major L2 hyper-layer: 8 contiguous 64-output tiles packed directly to int16 pwconvW,
	// plus 16-output tail tile directly into bLo/bHi (zero 2.1 KB layer2i32 stack buffer).
	constexpr int DynWSize = PolicyPWConvDim * PolicyDim; // 512
	constexpr int NumChunks = (PolicyDim * 2) / 4;		  // 16
	alignas(32) int16_t pwconvW[DynWSize];
	const int8_t* l2W = bucket.policy_pwconv_layer_l2.weight;
	const int32_t* l2B = bucket.policy_pwconv_layer_l2.bias;

#if !defined(USE_VNNI)
	const int polL2Mode = checkM2M4Safe64(layer1);
#endif
	for (int tile = 0; tile < DynWSize / 64; ++tile) {
		AccOp::R acc[8];
		NNUE_UNROLL
		for (int t = 0; t < 8; ++t)
			acc[t] = AccOp::fromI32(_mm256_load_si256(reinterpret_cast<const __m256i*>(l2B + tile * 64 + t * 8)));
		const int8_t* wp = l2W + tile * 64 * (PolicyDim * 2);
#if !defined(USE_VNNI)
		if (polL2Mode == 2) {
			accum64Block_M4(acc, layer1, wp);
		} else if (polL2Mode == 1) {
			accum64Block_M2(acc, layer1, wp);
		} else {
			accum64Block_M1(acc, layer1, wp);
		}
#else
		for (int i = 0; i < NumChunks; ++i) {
			int32_t packed;
			std::memcpy(&packed, layer1 + i * 4, 4);
			const __m256i in0 = _mm256_set1_epi32(packed);
			NNUE_UNROLL
			for (int t = 0; t < 8; ++t)
				AccOp::dot4_u7i8(acc[t], in0, _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + t * 32)));
			wp += 256;
		}
#endif
		NNUE_UNROLL
		for (int t = 0; t < 4; ++t)
			_mm256_store_si256(reinterpret_cast<__m256i*>(pwconvW + tile * 64 + t * 16),
							   _mm256_packs_epi32(AccOp::toI32(acc[2 * t]), AccOp::toI32(acc[2 * t + 1])));
	}

	AccOp::R bAcc0 = AccOp::fromI32(_mm256_load_si256(reinterpret_cast<const __m256i*>(l2B + DynWSize + 0)));
	AccOp::R bAcc1 = AccOp::fromI32(_mm256_load_si256(reinterpret_cast<const __m256i*>(l2B + DynWSize + 8)));
	{
		const int8_t* wp = l2W + DynWSize * (PolicyDim * 2);
		for (int i = 0; i < NumChunks; ++i) {
			int32_t packed;
			std::memcpy(&packed, layer1 + i * 4, 4);
			const __m256i in0 = _mm256_set1_epi32(packed);
			AccOp::dot4_u7i8(bAcc0, in0, _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + 0)));
			AccOp::dot4_u7i8(bAcc1, in0, _mm256_load_si256(reinterpret_cast<const __m256i*>(wp + 32)));
			wp += 64;
		}
	}
	const AccOp::R bLo = AccOp::fromI32(_mm256_slli_epi32(AccOp::toI32(bAcc0), 7));
	const AccOp::R bHi = AccOp::fromI32(_mm256_slli_epi32(AccOp::toI32(bAcc1), 7));

	const __m256 outWLo = _mm256_loadu_ps(bucket.policy_output_weight + 0);
	const __m256 outWHi = _mm256_loadu_ps(bucket.policy_output_weight + 8);
	const __m128 outBias4 = _mm_set1_ps(bucket.policy_output_bias);
	const __m256i zero = _mm256_setzero_si256();

	// 4-way batched policy scoring: 8 accumulator YMMs fit cleanly in 16 YMM registers.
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

		AccOp::R a0lo = bLo, a0hi = bHi;
		AccOp::R a1lo = bLo, a1hi = bHi;
		AccOp::R a2lo = bLo, a2hi = bHi;
		AccOp::R a3lo = bLo, a3hi = bHi;

		for (int c = 0; c < PolicyDim / 2; ++c) {
			int32_t v0, v1, v2, v3;
			std::memcpy(&v0, p0 + c * 2, 4);
			std::memcpy(&v1, p1 + c * 2, 4);
			std::memcpy(&v2, p2 + c * 2, 4);
			std::memcpy(&v3, p3 + c * 2, 4);
			const __m256i in0 = _mm256_max_epi16(_mm256_set1_epi32(v0), zero);
			const __m256i in1 = _mm256_max_epi16(_mm256_set1_epi32(v1), zero);
			const __m256i in2 = _mm256_max_epi16(_mm256_set1_epi32(v2), zero);
			const __m256i in3 = _mm256_max_epi16(_mm256_set1_epi32(v3), zero);

			const int16_t* wBase = pwconvW + c * PolicyPWConvDim * 2;
			const __m256i wLo = _mm256_load_si256(reinterpret_cast<const __m256i*>(wBase + 0));
			const __m256i wHi = _mm256_load_si256(reinterpret_cast<const __m256i*>(wBase + 16));

			AccOp::dot2_i16(a0lo, in0, wLo);
			AccOp::dot2_i16(a1lo, in1, wLo);
			AccOp::dot2_i16(a2lo, in2, wLo);
			AccOp::dot2_i16(a3lo, in3, wLo);
			AccOp::dot2_i16(a0hi, in0, wHi);
			AccOp::dot2_i16(a1hi, in1, wHi);
			AccOp::dot2_i16(a2hi, in2, wHi);
			AccOp::dot2_i16(a3hi, in3, wHi);
		}

		if (rem == 4) {
			scorePolicy4(scores + i, AccOp::toI32(a0lo), AccOp::toI32(a0hi), AccOp::toI32(a1lo), AccOp::toI32(a1hi),
						 AccOp::toI32(a2lo), AccOp::toI32(a2hi), AccOp::toI32(a3lo), AccOp::toI32(a3hi), outWLo, outWHi,
						 outBias4);
		} else {
			alignas(16) float tmp[4];
			scorePolicy4(tmp, AccOp::toI32(a0lo), AccOp::toI32(a0hi), AccOp::toI32(a1lo), AccOp::toI32(a1hi),
						 AccOp::toI32(a2lo), AccOp::toI32(a2hi), AccOp::toI32(a3lo), AccOp::toI32(a3hi), outWLo, outWHi,
						 outBias4);
			for (int k = 0; k < rem; ++k)
				scores[i + k] = tmp[k];
		}
	}
}

#undef NNUE_FORCE_INLINE
#undef NNUE_UNROLL

} // namespace Momoku::NNUE::backend
