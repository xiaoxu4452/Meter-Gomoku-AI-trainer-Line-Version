// SPDX-License-Identifier: GPL-3.0-only
//
// Copyright (C) 2024-2026 Momoku contributors
//
// This file is part of Momoku.

// Native x86-64 SSSE3/SSE4.1 Mix9SVQ NNUE backend (128-bit XMM, zero SIMDe).

#include "../backend.h"

#if !defined(_MSC_VER) && (!defined(__SSSE3__) || !defined(__SSE4_1__))
#error "backend_sse41.cpp requires native SSSE3 and SSE4.1 (-msse4.1)"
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

#if defined(__GNUC__) && !defined(__clang__)
struct AccOp {
	using R = uint32_t __attribute__((vector_size(16)));

	static NNUE_FORCE_INLINE R fromI32(__m128i v) {
		return reinterpret_cast<R>(v);
	}
	static NNUE_FORCE_INLINE __m128i toI32(R v) {
		return reinterpret_cast<__m128i>(v);
	}
	static NNUE_FORCE_INLINE void dot4_u7i8(R& acc, __m128i a, __m128i b) {
		__m128i prod = _mm_maddubs_epi16(a, b);
		acc += reinterpret_cast<R>(_mm_madd_epi16(prod, _mm_set1_epi16(1)));
	}
	static NNUE_FORCE_INLINE void dot4_i8i8(R& acc, __m128i a, __m128i b) {
		const __m128i hi = _mm_set1_epi8(static_cast<char>(0x80));
		const __m128i one = _mm_set1_epi16(1);
		__m128i msb = _mm_maddubs_epi16(_mm_and_si128(a, hi), b);
		__m128i low7 = _mm_maddubs_epi16(_mm_andnot_si128(hi, a), b);
		acc += reinterpret_cast<R>(_mm_madd_epi16(low7, one)) - reinterpret_cast<R>(_mm_madd_epi16(msb, one));
	}
	static NNUE_FORCE_INLINE void dot2_i16(R& acc, __m128i a, __m128i b) {
		acc += reinterpret_cast<R>(_mm_madd_epi16(a, b));
	}
};
#else
struct AccOp {
	using R = __m128i;

	static NNUE_FORCE_INLINE R fromI32(__m128i v) {
		return v;
	}
	static NNUE_FORCE_INLINE __m128i toI32(R v) {
		return v;
	}
	static NNUE_FORCE_INLINE void dot4_u7i8(R& acc, __m128i a, __m128i b) {
		__m128i prod = _mm_maddubs_epi16(a, b);
		acc = _mm_add_epi32(acc, _mm_madd_epi16(prod, _mm_set1_epi16(1)));
	}
	static NNUE_FORCE_INLINE void dot4_i8i8(R& acc, __m128i a, __m128i b) {
		const __m128i hi = _mm_set1_epi8(static_cast<char>(0x80));
		const __m128i one = _mm_set1_epi16(1);
		__m128i msb = _mm_madd_epi16(_mm_maddubs_epi16(_mm_and_si128(a, hi), b), one);
		__m128i low7 = _mm_madd_epi16(_mm_maddubs_epi16(_mm_andnot_si128(hi, a), b), one);
		acc = _mm_add_epi32(acc, _mm_sub_epi32(low7, msb));
	}
	static NNUE_FORCE_INLINE void dot2_i16(R& acc, __m128i a, __m128i b) {
		acc = _mm_add_epi32(acc, _mm_madd_epi16(a, b));
	}
};
#endif

template <int OutSize, int InSize, int ChunkSize, typename T> void transposeChunks(T weight[OutSize * InSize]) {
	static_assert(InSize % ChunkSize == 0);
	T scrambled[OutSize * InSize];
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

template <int Size, int Shift, bool NoReLU>
NNUE_FORCE_INLINE void creluI32ToI8(int8_t out[Size], const int32_t in[Size]) {
	static_assert(Size % 16 == 0);
	const __m128i zero = _mm_setzero_si128();
	for (int i = 0; i < Size; i += 16) {
		__m128i v0 = _mm_load_si128(reinterpret_cast<const __m128i*>(in + i + 0));
		__m128i v1 = _mm_load_si128(reinterpret_cast<const __m128i*>(in + i + 4));
		__m128i v2 = _mm_load_si128(reinterpret_cast<const __m128i*>(in + i + 8));
		__m128i v3 = _mm_load_si128(reinterpret_cast<const __m128i*>(in + i + 12));
		__m128i p01 = _mm_packs_epi32(v0, v1);
		__m128i p23 = _mm_packs_epi32(v2, v3);
		if constexpr (Shift > 0) {
			p01 = _mm_srai_epi16(p01, Shift);
			p23 = _mm_srai_epi16(p23, Shift);
		}
		__m128i res = _mm_packs_epi16(p01, p23);
		if constexpr (!NoReLU)
			res = _mm_max_epi8(res, zero);
		_mm_store_si128(reinterpret_cast<__m128i*>(out + i), res);
	}
}

template <int OutSize>
NNUE_FORCE_INLINE void dot2U7I8(int8_t out[OutSize], const int8_t u7[OutSize * 2], const int8_t i8[OutSize * 2]) {
	static_assert(OutSize % 16 == 0);
	for (int i = 0; i < OutSize; i += 16) {
		__m128i a0 = _mm_load_si128(reinterpret_cast<const __m128i*>(u7 + 2 * i + 0));
		__m128i a1 = _mm_load_si128(reinterpret_cast<const __m128i*>(u7 + 2 * i + 16));
		__m128i b0 = _mm_load_si128(reinterpret_cast<const __m128i*>(i8 + 2 * i + 0));
		__m128i b1 = _mm_load_si128(reinterpret_cast<const __m128i*>(i8 + 2 * i + 16));
		__m128i d0 = _mm_srai_epi16(_mm_maddubs_epi16(a0, b0), 7);
		__m128i d1 = _mm_srai_epi16(_mm_maddubs_epi16(a1, b1), 7);
		_mm_store_si128(reinterpret_cast<__m128i*>(out + i), _mm_packs_epi16(d0, d1));
	}
}

template <int OutSize, int InSize, bool SignedInput>
void linearI8(int32_t out[OutSize], const int8_t in[InSize], const int8_t weight[OutSize * InSize],
			  const int32_t bias[OutSize]) {
	static_assert(OutSize % 4 == 0 && InSize % 4 == 0);
	constexpr int NumChunks = InSize / 4;
	constexpr int OutBatches = OutSize / 4;
	constexpr int MaxAccRegs = 8;

	auto runTile = [&](int j0, auto tileTag) {
		constexpr int TileN = decltype(tileTag)::value;
		AccOp::R acc[TileN];
		for (int t = 0; t < TileN; ++t)
			acc[t] = AccOp::fromI32(_mm_load_si128(reinterpret_cast<const __m128i*>(bias + (j0 + t) * 4)));

		for (int i = 0; i < NumChunks; ++i) {
			int32_t packed;
			std::memcpy(&packed, in + i * 4, sizeof(packed));
			const __m128i in0 = _mm_set1_epi32(packed);
			const int8_t* wBase = weight + i * OutSize * 4;
			for (int t = 0; t < TileN; ++t) {
				const __m128i wt = _mm_load_si128(reinterpret_cast<const __m128i*>(wBase + (j0 + t) * 16));
				if constexpr (SignedInput)
					AccOp::dot4_i8i8(acc[t], in0, wt);
				else
					AccOp::dot4_u7i8(acc[t], in0, wt);
			}
		}

		for (int t = 0; t < TileN; ++t)
			_mm_store_si128(reinterpret_cast<__m128i*>(out + (j0 + t) * 4), AccOp::toI32(acc[t]));
	};

	if constexpr (OutBatches <= MaxAccRegs) {
		runTile(0, std::integral_constant<int, OutBatches>{});
	} else {
		constexpr int FullTiles = OutBatches / MaxAccRegs;
		constexpr int Tail = OutBatches % MaxAccRegs;
		for (int tile = 0; tile < FullTiles; ++tile)
			runTile(tile * MaxAccRegs, std::integral_constant<int, MaxAccRegs>{});
		if constexpr (Tail > 0)
			runTile(FullTiles * MaxAccRegs, std::integral_constant<int, Tail>{});
	}
}

template <int OutSize, int InSize>
void starBlock(int8_t out[OutSize], const int8_t in[InSize], const StarBlockWeight<OutSize, InSize>& w) {
	alignas(16) int32_t upi32[OutSize * 2];
	alignas(16) int8_t up1[OutSize * 2];
	alignas(16) int8_t up2[OutSize * 2];

	linearI8<OutSize * 2, InSize, false>(upi32, in, w.value_corner_up1.weight, w.value_corner_up1.bias);
	creluI32ToI8<OutSize * 2, 7, false>(up1, upi32);

	linearI8<OutSize * 2, InSize, false>(upi32, in, w.value_corner_up2.weight, w.value_corner_up2.bias);
	creluI32ToI8<OutSize * 2, 7, true>(up2, upi32);

	alignas(16) int8_t dotsum[OutSize];
	dot2U7I8<OutSize>(dotsum, up1, up2);

	alignas(16) int32_t downi32[OutSize];
	linearI8<OutSize, OutSize, true>(downi32, dotsum, w.value_corner_down.weight, w.value_corner_down.bias);
	creluI32ToI8<OutSize, 7, false>(out, downi32);
}

inline void sumValueGroups(int32_t global[FeatureDim], const ValueSumType& valueSum) {
	for (int off = 0; off < FeatureDim; off += 4) {
		__m128i acc = _mm_load_si128(reinterpret_cast<const __m128i*>(valueSum.group[0][0].data() + off));
		acc = _mm_add_epi32(acc, _mm_load_si128(reinterpret_cast<const __m128i*>(valueSum.group[0][1].data() + off)));
		acc = _mm_add_epi32(acc, _mm_load_si128(reinterpret_cast<const __m128i*>(valueSum.group[0][2].data() + off)));
		acc = _mm_add_epi32(acc, _mm_load_si128(reinterpret_cast<const __m128i*>(valueSum.group[1][0].data() + off)));
		acc = _mm_add_epi32(acc, _mm_load_si128(reinterpret_cast<const __m128i*>(valueSum.group[1][1].data() + off)));
		acc = _mm_add_epi32(acc, _mm_load_si128(reinterpret_cast<const __m128i*>(valueSum.group[1][2].data() + off)));
		acc = _mm_add_epi32(acc, _mm_load_si128(reinterpret_cast<const __m128i*>(valueSum.group[2][0].data() + off)));
		acc = _mm_add_epi32(acc, _mm_load_si128(reinterpret_cast<const __m128i*>(valueSum.group[2][1].data() + off)));
		acc = _mm_add_epi32(acc, _mm_load_si128(reinterpret_cast<const __m128i*>(valueSum.group[2][2].data() + off)));
		_mm_store_si128(reinterpret_cast<__m128i*>(global + off), acc);
	}
}

NNUE_FORCE_INLINE float scorePolicy16(__m128i a0, __m128i a1, __m128i a2, __m128i a3, const __m128 outW[4],
									  float outBias) {
	const __m128i zero = _mm_setzero_si128();
	const __m128 p0 = _mm_mul_ps(_mm_cvtepi32_ps(_mm_max_epi32(a0, zero)), outW[0]);
	const __m128 p1 = _mm_mul_ps(_mm_cvtepi32_ps(_mm_max_epi32(a1, zero)), outW[1]);
	const __m128 p2 = _mm_mul_ps(_mm_cvtepi32_ps(_mm_max_epi32(a2, zero)), outW[2]);
	const __m128 p3 = _mm_mul_ps(_mm_cvtepi32_ps(_mm_max_epi32(a3, zero)), outW[3]);
	// Exact IEEE-754 order matching scalar/AVX2/AVX512: s8 = (p0+p2, p1+p3), s4 = s8_lo + s8_hi,
	// final = ((s4[0] + s4[2]) + (s4[1] + s4[3])) + bias.
	const __m128 s4 = _mm_add_ps(_mm_add_ps(p0, p2), _mm_add_ps(p1, p3));
	const __m128 hi = _mm_movehl_ps(s4, s4);
	const __m128 pair = _mm_add_ps(s4, hi); // [s4[0]+s4[2], s4[1]+s4[3], ...]
	const __m128 shuf = _mm_shuffle_ps(pair, pair, _MM_SHUFFLE(1, 1, 1, 1));
	return _mm_cvtss_f32(_mm_add_ss(pair, shuf)) + outBias;
}

NNUE_FORCE_INLINE void accumulateConvAndValue(const Weight& w, int cx, int cy, __m128i oldFeats[8], __m128i newFeats[8],
											  std::array<int16_t, FeatDWConvDim>* deltaConv,
											  ValueSumType& valueSumNew) {
	for (int b = 0; b < 4; ++b) {
		oldFeats[b] = _mm_slli_epi16(oldFeats[b], 2);
		newFeats[b] = _mm_slli_epi16(newFeats[b], 2);
	}
	const int outerBase = cy * OuterBoardDim + cx;
	for (int dy = 0, rowOff = outerBase; dy <= 2; ++dy, rowOff += OuterBoardDim) {
		for (int dx = 0; dx <= 2; ++dx) {
			const int16_t* convWeightBase = w.feature_dwconv_weight[8 - dy * 3 - dx];
			int16_t* convPtr = deltaConv[rowOff + dx].data();
			for (int b = 0; b < 4; ++b) {
				const __m128i convW = _mm_load_si128(reinterpret_cast<const __m128i*>(convWeightBase + b * 8));
				const __m128i delta =
					_mm_sub_epi16(_mm_mulhi_epi16(convW, newFeats[b]), _mm_mulhi_epi16(convW, oldFeats[b]));
				__m128i* dst = reinterpret_cast<__m128i*>(convPtr + b * 8);
				_mm_store_si128(dst, _mm_add_epi16(_mm_load_si128(dst), delta));
			}
		}
	}

	int32_t* vGroup = valueSumNew.group[GroupIndex15[cy]][GroupIndex15[cx]].data();
	for (int b = 4; b < 8; ++b) {
		const __m128i diff = _mm_sub_epi16(newFeats[b], oldFeats[b]);
		const __m128i d0 = _mm_cvtepi16_epi32(diff);
		const __m128i d1 = _mm_cvtepi16_epi32(_mm_srli_si128(diff, 8));
		__m128i* p0 = reinterpret_cast<__m128i*>(vGroup + (2 * b + 0) * 4);
		__m128i* p1 = reinterpret_cast<__m128i*>(vGroup + (2 * b + 1) * 4);
		_mm_store_si128(p0, _mm_add_epi32(_mm_load_si128(p0), d0));
		_mm_store_si128(p1, _mm_add_epi32(_mm_load_si128(p1), d1));
	}
}

} // namespace

const char* isaName() {
	return "SSE4.1 native";
}

void preprocessWeights(Weight& w) {
	for (int bucketIdx = 0; bucketIdx < NumHeadBucket; ++bucketIdx) {
		auto& b = w.buckets[bucketIdx];
		transposeChunks<PolicyDim * 2, FeatureDim, 4>(b.policy_pwconv_layer_l1.weight);
		transposeDynamicWeightRows<PolicyPWConvDim, PolicyDim, 2, PolicyDim * 2>(b.policy_pwconv_layer_l2.weight,
																				 b.policy_pwconv_layer_l2.bias);
		transposeChunks<PolicyPWConvDim * PolicyDim + PolicyPWConvDim, PolicyDim * 2, 4>(
			b.policy_pwconv_layer_l2.weight);

		auto prepStar = [](auto& sb) {
			constexpr int Out = ValueDim;
			constexpr int In = sizeof(sb.value_corner_up1.weight) / (Out * 2);
			transposeChunks<Out * 2, In, 4>(sb.value_corner_up1.weight);
			transposeChunks<Out * 2, In, 4>(sb.value_corner_up2.weight);
			transposeChunks<Out, Out, 4>(sb.value_corner_down.weight);
		};
		prepStar(b.value_corner);
		prepStar(b.value_edge);
		prepStar(b.value_center);
		prepStar(b.value_quad);

		transposeChunks<ValueDim, FeatureDim + ValueDim * 4, 4>(b.value_l1.weight);
		transposeChunks<ValueDim, ValueDim, 4>(b.value_l2.weight);
		transposeChunks<4, ValueDim, 4>(b.value_l3.weight);
	}
}

void accumInit(const Weight& w, const std::array<uint32_t, 4>* indexTable, std::array<int16_t, FeatureDim>* mapSum,
			   std::array<int16_t, FeatDWConvDim>* mapConv, ValueSumType& valueSum0) {
	const __m128i zero = _mm_setzero_si128();
	for (int i = 0; i < OuterCells; ++i)
		std::memcpy(mapConv[i].data(), w.feature_dwconv_bias, sizeof(w.feature_dwconv_bias));
	std::memset(&valueSum0, 0, sizeof(valueSum0));

	for (int y = 0, innerIdx = 0; y < BoardDim; ++y) {
		for (int x = 0; x < BoardDim; ++x, ++innerIdx) {
			int16_t* ms = mapSum[innerIdx].data();
			for (int b = 0; b < 8; ++b) {
				__m128i sum = zero;
				for (int dir = 0; dir < 4; ++dir) {
					const int m = dir / 2;
					const int cb = w.mapping_index[m][indexTable[innerIdx][dir]];
					sum =
						_mm_add_epi16(sum, _mm_load_si128(reinterpret_cast<const __m128i*>(w.codebook[m][cb] + b * 8)));
				}
				_mm_store_si128(reinterpret_cast<__m128i*>(ms + b * 8), sum);
			}

			for (int b = 0; b < 4; ++b) {
				__m128i feat = _mm_slli_epi16(
					_mm_max_epi16(_mm_load_si128(reinterpret_cast<const __m128i*>(ms + b * 8)), zero), 2);
				for (int dy = 0; dy <= 2; ++dy) {
					for (int dx = 0; dx <= 2; ++dx) {
						const int outerIdx = (y + dy) * OuterBoardDim + (x + dx);
						const __m128i convW = _mm_load_si128(
							reinterpret_cast<const __m128i*>(w.feature_dwconv_weight[8 - dy * 3 - dx] + b * 8));
						__m128i* dst = reinterpret_cast<__m128i*>(mapConv[outerIdx].data() + b * 8);
						_mm_store_si128(dst, _mm_add_epi16(_mm_load_si128(dst), _mm_mulhi_epi16(convW, feat)));
					}
				}
			}

			int32_t* vGroup = valueSum0.group[GroupIndex15[y]][GroupIndex15[x]].data();
			for (int b = 4; b < 8; ++b) {
				const __m128i feat = _mm_max_epi16(_mm_load_si128(reinterpret_cast<const __m128i*>(ms + b * 8)), zero);
				__m128i* p0 = reinterpret_cast<__m128i*>(vGroup + (2 * b + 0) * 4);
				__m128i* p1 = reinterpret_cast<__m128i*>(vGroup + (2 * b + 1) * 4);
				_mm_store_si128(p0, _mm_add_epi32(_mm_load_si128(p0), _mm_cvtepi16_epi32(feat)));
				_mm_store_si128(p1, _mm_add_epi32(_mm_load_si128(p1), _mm_cvtepi16_epi32(_mm_srli_si128(feat, 8))));
			}
		}
	}

	for (int y = 0, outerIdx = OuterBoardDim + 1; y < BoardDim; ++y, outerIdx += 2) {
		for (int x = 0; x < BoardDim; ++x, ++outerIdx) {
			int32_t* vGroup = valueSum0.group[GroupIndex15[y]][GroupIndex15[x]].data();
			for (int b = 0; b < 4; ++b) {
				const __m128i feat = _mm_max_epi16(
					_mm_load_si128(reinterpret_cast<const __m128i*>(mapConv[outerIdx].data() + b * 8)), zero);
				__m128i* p0 = reinterpret_cast<__m128i*>(vGroup + (2 * b + 0) * 4);
				__m128i* p1 = reinterpret_cast<__m128i*>(vGroup + (2 * b + 1) * 4);
				_mm_store_si128(p0, _mm_add_epi32(_mm_load_si128(p0), _mm_cvtepi16_epi32(feat)));
				_mm_store_si128(p1, _mm_add_epi32(_mm_load_si128(p1), _mm_cvtepi16_epi32(_mm_srli_si128(feat, 8))));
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
			const __m128i sum01 = _mm_add_epi16(_mm_load_si128(reinterpret_cast<const __m128i*>(cb0 + off)),
												_mm_load_si128(reinterpret_cast<const __m128i*>(cb1 + off)));
			const __m128i sum23 = _mm_add_epi16(_mm_load_si128(reinterpret_cast<const __m128i*>(cb2 + off)),
												_mm_load_si128(reinterpret_cast<const __m128i*>(cb3 + off)));
			_mm_store_si128(reinterpret_cast<__m128i*>(dst + off), _mm_add_epi16(sum01, sum23));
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
				const __m128i oldV = _mm_load_si128(reinterpret_cast<const __m128i*>(oldSrc + off));
				const __m128i oldM = _mm_load_si128(reinterpret_cast<const __m128i*>(oldCb + off));
				const __m128i newM = _mm_load_si128(reinterpret_cast<const __m128i*>(newCb + off));
				_mm_store_si128(reinterpret_cast<__m128i*>(newDst + off),
								_mm_add_epi16(_mm_sub_epi16(oldV, oldM), newM));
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
	const __m128i zero = _mm_setzero_si128();
	for (int gi = 0; gi < ValueGroupGrid; ++gi)
		for (int gj = 0; gj < ValueGroupGrid; ++gj)
			for (int off = 0; off < FeatureDim; off += 4)
				_mm_store_si128(
					reinterpret_cast<__m128i*>(valueSumNew.group[gi][gj].data() + off),
					_mm_load_si128(reinterpret_cast<const __m128i*>(valueSumOld.group[gi][gj].data() + off)));

	for (int y = 0; y < BoardDim; ++y) {
		uint32_t bits = changedRows[y];
		while (bits) {
			const int x = std::countr_zero(bits);
			bits &= bits - 1;
			const int ij = y * BoardDim + x;
			const int16_t* oldSrc = mapSum[oldInner[ij]].data();
			const int16_t* newSrc = mapSum[newInner[ij]].data();
			__m128i oldFeats[8], newFeats[8];
			for (int b = 0; b < 8; ++b) {
				const int off = b * 8;
				oldFeats[b] = _mm_max_epi16(_mm_load_si128(reinterpret_cast<const __m128i*>(oldSrc + off)), zero);
				newFeats[b] = _mm_max_epi16(_mm_load_si128(reinterpret_cast<const __m128i*>(newSrc + off)), zero);
			}
			accumulateConvAndValue(w, x, y, oldFeats, newFeats, deltaConv, valueSumNew);
		}
	}
}

int accumCommitGroups(const uint32_t groupMasks[NumValueGroups], int newMapConvIdx, const uint16_t* prevOuterTbl,
					  uint16_t* curOuterTbl, std::array<int16_t, FeatDWConvDim>* mapConv,
					  std::array<int16_t, FeatDWConvDim>* deltaConv, ValueSumType& valueSumNew) {
	const __m128i zero = _mm_setzero_si128();

	for (int g = 0; g < NumValueGroups; ++g) {
		uint32_t mask = groupMasks[g];
		if (!mask)
			continue;

		int32_t* vGroup = valueSumNew.group[g / ValueGroupGrid][g % ValueGroupGrid].data();
		__m128i acc[8];
		for (int t = 0; t < 8; ++t)
			acc[t] = _mm_load_si128(reinterpret_cast<const __m128i*>(vGroup + t * 4));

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
				const __m128i oldF0 = _mm_load_si128(reinterpret_cast<const __m128i*>(mapConv[old0].data() + off));
				const __m128i oldF1 = _mm_load_si128(reinterpret_cast<const __m128i*>(mapConv[old1].data() + off));
				const __m128i delF0 = _mm_load_si128(reinterpret_cast<const __m128i*>(deltaConv[o0].data() + off));
				const __m128i delF1 = _mm_load_si128(reinterpret_cast<const __m128i*>(deltaConv[o1].data() + off));
				_mm_store_si128(reinterpret_cast<__m128i*>(deltaConv[o0].data() + off), zero);
				_mm_store_si128(reinterpret_cast<__m128i*>(deltaConv[o1].data() + off), zero);
				const __m128i newF0 = _mm_add_epi16(oldF0, delF0);
				const __m128i newF1 = _mm_add_epi16(oldF1, delF1);
				_mm_store_si128(reinterpret_cast<__m128i*>(mapConv[newMapConvIdx].data() + off), newF0);
				_mm_store_si128(reinterpret_cast<__m128i*>(mapConv[newMapConvIdx + 1].data() + off), newF1);
				const __m128i df0 = _mm_sub_epi16(_mm_max_epi16(newF0, zero), _mm_max_epi16(oldF0, zero));
				const __m128i df1 = _mm_sub_epi16(_mm_max_epi16(newF1, zero), _mm_max_epi16(oldF1, zero));
				acc[2 * b + 0] =
					_mm_add_epi32(acc[2 * b + 0], _mm_add_epi32(_mm_cvtepi16_epi32(df0), _mm_cvtepi16_epi32(df1)));
				acc[2 * b + 1] =
					_mm_add_epi32(acc[2 * b + 1], _mm_add_epi32(_mm_cvtepi16_epi32(_mm_srli_si128(df0, 8)),
																_mm_cvtepi16_epi32(_mm_srli_si128(df1, 8))));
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
				const __m128i oldF =
					_mm_load_si128(reinterpret_cast<const __m128i*>(mapConv[oldMapConvIdx].data() + off));
				const __m128i delF = _mm_load_si128(reinterpret_cast<const __m128i*>(deltaConv[outerIdx].data() + off));
				_mm_store_si128(reinterpret_cast<__m128i*>(deltaConv[outerIdx].data() + off), zero);
				const __m128i newF = _mm_add_epi16(oldF, delF);
				_mm_store_si128(reinterpret_cast<__m128i*>(mapConv[newMapConvIdx].data() + off), newF);
				const __m128i df = _mm_sub_epi16(_mm_max_epi16(newF, zero), _mm_max_epi16(oldF, zero));
				acc[2 * b + 0] = _mm_add_epi32(acc[2 * b + 0], _mm_cvtepi16_epi32(df));
				acc[2 * b + 1] = _mm_add_epi32(acc[2 * b + 1], _mm_cvtepi16_epi32(_mm_srli_si128(df, 8)));
			}
			++newMapConvIdx;
		}

		for (int t = 0; t < 8; ++t)
			_mm_store_si128(reinterpret_cast<__m128i*>(vGroup + t * 4), acc[t]);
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
	starBlock<ValueDim, FeatureDim>(group1[0][0], group0[0][0], bucket.value_corner);
	starBlock<ValueDim, FeatureDim>(group1[0][2], group0[0][2], bucket.value_corner);
	starBlock<ValueDim, FeatureDim>(group1[2][0], group0[2][0], bucket.value_corner);
	starBlock<ValueDim, FeatureDim>(group1[2][2], group0[2][2], bucket.value_corner);

	starBlock<ValueDim, FeatureDim>(group1[0][1], group0[0][1], bucket.value_edge);
	starBlock<ValueDim, FeatureDim>(group1[1][0], group0[1][0], bucket.value_edge);
	starBlock<ValueDim, FeatureDim>(group1[1][2], group0[1][2], bucket.value_edge);
	starBlock<ValueDim, FeatureDim>(group1[2][1], group0[2][1], bucket.value_edge);

	starBlock<ValueDim, FeatureDim>(group1[1][1], group0[1][1], bucket.value_center);

	alignas(16) int8_t group2[2][2][ValueDim];
	for (int off = 0; off < ValueDim; off += 16) {
		const __m128i v00 = _mm_load_si128(reinterpret_cast<const __m128i*>(group1[0][0] + off));
		const __m128i v01 = _mm_load_si128(reinterpret_cast<const __m128i*>(group1[0][1] + off));
		const __m128i v02 = _mm_load_si128(reinterpret_cast<const __m128i*>(group1[0][2] + off));
		const __m128i v10 = _mm_load_si128(reinterpret_cast<const __m128i*>(group1[1][0] + off));
		const __m128i v11 = _mm_load_si128(reinterpret_cast<const __m128i*>(group1[1][1] + off));
		const __m128i v12 = _mm_load_si128(reinterpret_cast<const __m128i*>(group1[1][2] + off));
		const __m128i v20 = _mm_load_si128(reinterpret_cast<const __m128i*>(group1[2][0] + off));
		const __m128i v21 = _mm_load_si128(reinterpret_cast<const __m128i*>(group1[2][1] + off));
		const __m128i v22 = _mm_load_si128(reinterpret_cast<const __m128i*>(group1[2][2] + off));

		const __m128i a01 = _mm_avg_epu8(v00, v01);
		const __m128i a11 = _mm_avg_epu8(v10, v11);
		const __m128i b01 = _mm_avg_epu8(v01, v02);
		const __m128i b11 = _mm_avg_epu8(v11, v12);
		_mm_store_si128(reinterpret_cast<__m128i*>(group2[0][0] + off), _mm_avg_epu8(a01, a11));
		_mm_store_si128(reinterpret_cast<__m128i*>(group2[0][1] + off), _mm_avg_epu8(b01, b11));
		_mm_store_si128(reinterpret_cast<__m128i*>(group2[1][0] + off), _mm_avg_epu8(a11, _mm_avg_epu8(v20, v21)));
		_mm_store_si128(reinterpret_cast<__m128i*>(group2[1][1] + off), _mm_avg_epu8(b11, _mm_avg_epu8(v21, v22)));
	}

	starBlock<ValueDim, ValueDim>(layer0 + FeatureDim + 0 * ValueDim, group2[0][0], bucket.value_quad);
	starBlock<ValueDim, ValueDim>(layer0 + FeatureDim + 1 * ValueDim, group2[0][1], bucket.value_quad);
	starBlock<ValueDim, ValueDim>(layer0 + FeatureDim + 2 * ValueDim, group2[1][0], bucket.value_quad);
	starBlock<ValueDim, ValueDim>(layer0 + FeatureDim + 3 * ValueDim, group2[1][1], bucket.value_quad);

	alignas(16) int32_t layer1i32[ValueDim];
	alignas(16) int8_t layer1[ValueDim];
	linearI8<ValueDim, FeatureDim + ValueDim * 4, false>(layer1i32, layer0, bucket.value_l1.weight,
														 bucket.value_l1.bias);
	creluI32ToI8<ValueDim, 7, false>(layer1, layer1i32);

	alignas(16) int32_t layer2i32[ValueDim];
	alignas(16) int8_t layer2[ValueDim];
	linearI8<ValueDim, ValueDim, false>(layer2i32, layer1, bucket.value_l2.weight, bucket.value_l2.bias);
	creluI32ToI8<ValueDim, 7, false>(layer2, layer2i32);

	alignas(16) int32_t layer3i32[4];
	linearI8<4, ValueDim, false>(layer3i32, layer2, bucket.value_l3.weight, bucket.value_l3.bias);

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

	alignas(16) int32_t layer1i32[PolicyDim * 2];
	alignas(16) int8_t layer1[PolicyDim * 2];
	linearI8<PolicyDim * 2, FeatureDim, false>(layer1i32, layer0, bucket.policy_pwconv_layer_l1.weight,
											   bucket.policy_pwconv_layer_l1.bias);
	creluI32ToI8<PolicyDim * 2, 7, false>(layer1, layer1i32);

	constexpr int DynWSize = PolicyPWConvDim * PolicyDim;
	alignas(16) int32_t layer2i32[DynWSize + PolicyPWConvDim];
	alignas(16) int16_t pwconvW[DynWSize];
	linearI8<DynWSize + PolicyPWConvDim, PolicyDim * 2, false>(layer2i32, layer1, bucket.policy_pwconv_layer_l2.weight,
															   bucket.policy_pwconv_layer_l2.bias);
	for (int i = 0; i < DynWSize; i += 8) {
		__m128i lo = _mm_load_si128(reinterpret_cast<const __m128i*>(layer2i32 + i + 0));
		__m128i hi = _mm_load_si128(reinterpret_cast<const __m128i*>(layer2i32 + i + 4));
		_mm_store_si128(reinterpret_cast<__m128i*>(pwconvW + i), _mm_packs_epi32(lo, hi));
	}

	const AccOp::R b0 =
		AccOp::fromI32(_mm_slli_epi32(_mm_load_si128(reinterpret_cast<const __m128i*>(layer2i32 + DynWSize + 0)), 7));
	const AccOp::R b1 =
		AccOp::fromI32(_mm_slli_epi32(_mm_load_si128(reinterpret_cast<const __m128i*>(layer2i32 + DynWSize + 4)), 7));
	const AccOp::R b2 =
		AccOp::fromI32(_mm_slli_epi32(_mm_load_si128(reinterpret_cast<const __m128i*>(layer2i32 + DynWSize + 8)), 7));
	const AccOp::R b3 =
		AccOp::fromI32(_mm_slli_epi32(_mm_load_si128(reinterpret_cast<const __m128i*>(layer2i32 + DynWSize + 12)), 7));

	__m128 outW[4];
	for (int t = 0; t < 4; ++t)
		outW[t] = _mm_loadu_ps(bucket.policy_output_weight + t * 4);
	const float outBias = bucket.policy_output_bias;
	const __m128i zero = _mm_setzero_si128();

	// 2-way batched policy scoring: 8 accumulator XMMs fit cleanly in 16 XMM registers,
	// halving dynamic-weight loads relative to 1-by-1 evaluation.
	int i = 0;
	for (; i + 1 < count; i += 2) {
		const int16_t* p0 = mapConv[curOuterTbl[InnerToOuter[candidates[i + 0]]]].data();
		const int16_t* p1 = mapConv[curOuterTbl[InnerToOuter[candidates[i + 1]]]].data();

		AccOp::R a00 = b0, a01 = b1, a02 = b2, a03 = b3;
		AccOp::R a10 = b0, a11 = b1, a12 = b2, a13 = b3;
		for (int c = 0; c < PolicyDim / 2; ++c) {
			int32_t v0, v1;
			std::memcpy(&v0, p0 + c * 2, 4);
			std::memcpy(&v1, p1 + c * 2, 4);
			const __m128i in0 = _mm_max_epi16(_mm_set1_epi32(v0), zero);
			const __m128i in1 = _mm_max_epi16(_mm_set1_epi32(v1), zero);
			const int16_t* wBase = pwconvW + c * PolicyPWConvDim * 2;
			const __m128i w0 = _mm_load_si128(reinterpret_cast<const __m128i*>(wBase + 0));
			const __m128i w1 = _mm_load_si128(reinterpret_cast<const __m128i*>(wBase + 8));
			const __m128i w2 = _mm_load_si128(reinterpret_cast<const __m128i*>(wBase + 16));
			const __m128i w3 = _mm_load_si128(reinterpret_cast<const __m128i*>(wBase + 24));
			AccOp::dot2_i16(a00, in0, w0);
			AccOp::dot2_i16(a10, in1, w0);
			AccOp::dot2_i16(a01, in0, w1);
			AccOp::dot2_i16(a11, in1, w1);
			AccOp::dot2_i16(a02, in0, w2);
			AccOp::dot2_i16(a12, in1, w2);
			AccOp::dot2_i16(a03, in0, w3);
			AccOp::dot2_i16(a13, in1, w3);
		}
		scores[i + 0] =
			scorePolicy16(AccOp::toI32(a00), AccOp::toI32(a01), AccOp::toI32(a02), AccOp::toI32(a03), outW, outBias);
		scores[i + 1] =
			scorePolicy16(AccOp::toI32(a10), AccOp::toI32(a11), AccOp::toI32(a12), AccOp::toI32(a13), outW, outBias);
	}
	if (i < count) {
		const int16_t* p0 = mapConv[curOuterTbl[InnerToOuter[candidates[i]]]].data();
		AccOp::R a0 = b0, a1 = b1, a2 = b2, a3 = b3;
		for (int c = 0; c < PolicyDim / 2; ++c) {
			int32_t v0;
			std::memcpy(&v0, p0 + c * 2, 4);
			const __m128i in0 = _mm_max_epi16(_mm_set1_epi32(v0), zero);
			const int16_t* wBase = pwconvW + c * PolicyPWConvDim * 2;
			AccOp::dot2_i16(a0, in0, _mm_load_si128(reinterpret_cast<const __m128i*>(wBase + 0)));
			AccOp::dot2_i16(a1, in0, _mm_load_si128(reinterpret_cast<const __m128i*>(wBase + 8)));
			AccOp::dot2_i16(a2, in0, _mm_load_si128(reinterpret_cast<const __m128i*>(wBase + 16)));
			AccOp::dot2_i16(a3, in0, _mm_load_si128(reinterpret_cast<const __m128i*>(wBase + 24)));
		}
		scores[i] =
			scorePolicy16(AccOp::toI32(a0), AccOp::toI32(a1), AccOp::toI32(a2), AccOp::toI32(a3), outW, outBias);
	}
}

#undef NNUE_FORCE_INLINE

} // namespace Momoku::NNUE::backend
