// SPDX-License-Identifier: GPL-3.0-only
//
// Copyright (C) 2024-2026 Momoku contributors
//
// This file is part of Momoku.

// Pure C++20 reference backend for Mix9SVQ NNUE (zero SIMD intrinsics).
// Serves both as the active backend for SCALAR builds and as the
// golden numerical oracle for cross-checking every SIMD backend in unit tests.

#include "../backend.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>

namespace Momoku::NNUE::backend::scalar {
namespace {

constexpr int16_t wrapAdd16(int16_t a, int16_t b) noexcept {
	return static_cast<int16_t>(static_cast<uint16_t>(a) + static_cast<uint16_t>(b));
}

constexpr int16_t wrapSub16(int16_t a, int16_t b) noexcept {
	return static_cast<int16_t>(static_cast<uint16_t>(a) - static_cast<uint16_t>(b));
}

template <int Shift> constexpr int16_t wrapSlli16(int16_t a) noexcept {
	return static_cast<int16_t>(static_cast<uint16_t>(a) << Shift);
}

constexpr int16_t mulhi16(int16_t a, int16_t b) noexcept {
	return static_cast<int16_t>((static_cast<int32_t>(a) * static_cast<int32_t>(b)) >> 16);
}

constexpr int16_t clamp16(int32_t v) noexcept {
	return static_cast<int16_t>(std::clamp<int32_t>(v, -32768, 32767));
}

constexpr int8_t clamp8(int16_t v) noexcept {
	return static_cast<int8_t>(std::clamp<int16_t>(v, -128, 127));
}

constexpr int8_t avgU8(int8_t a, int8_t b) noexcept {
	return static_cast<int8_t>(
		(static_cast<uint32_t>(static_cast<uint8_t>(a)) + static_cast<uint32_t>(static_cast<uint8_t>(b)) + 1u) >> 1);
}

template <int Size, int Shift, bool NoReLU> void creluI32ToI8(int8_t out[Size], const int32_t in[Size]) noexcept {
	for (int i = 0; i < Size; ++i) {
		int16_t s16 = clamp16(in[i]);
		if constexpr (Shift > 0)
			s16 = static_cast<int16_t>(s16 >> Shift);
		int8_t s8 = clamp8(s16);
		if constexpr (!NoReLU)
			s8 = s8 > 0 ? s8 : int8_t(0);
		out[i] = s8;
	}
}

template <int OutSize, int InSize, bool SignedInput>
void linearI8(int32_t out[OutSize], const int8_t in[InSize], const int8_t weight[OutSize * InSize],
			  const int32_t bias[OutSize]) noexcept {
	for (int o = 0; o < OutSize; ++o) {
		uint32_t acc = static_cast<uint32_t>(bias[o]);
		const int8_t* row = weight + o * InSize;
		for (int k = 0; k < InSize; ++k) {
			const int32_t a =
				SignedInput ? static_cast<int32_t>(in[k]) : static_cast<int32_t>(static_cast<uint8_t>(in[k]));
			acc += static_cast<uint32_t>(a * static_cast<int32_t>(row[k]));
		}
		out[o] = static_cast<int32_t>(acc);
	}
}

template <int OutSize, int InSize>
void starBlockScalar(int8_t out[OutSize], const int8_t in[InSize], const StarBlockWeight<OutSize, InSize>& w) noexcept {
	int32_t upi32[OutSize * 2];
	int8_t up1[OutSize * 2];
	int8_t up2[OutSize * 2];

	linearI8<OutSize * 2, InSize, false>(upi32, in, w.value_corner_up1.weight, w.value_corner_up1.bias);
	creluI32ToI8<OutSize * 2, 7, false>(up1, upi32);

	linearI8<OutSize * 2, InSize, false>(upi32, in, w.value_corner_up2.weight, w.value_corner_up2.bias);
	creluI32ToI8<OutSize * 2, 7, true>(up2, upi32);

	int8_t dotsum[OutSize];
	for (int i = 0; i < OutSize; ++i) {
		const int32_t p0 = static_cast<int32_t>(static_cast<uint8_t>(up1[2 * i])) * static_cast<int32_t>(up2[2 * i]);
		const int32_t p1 =
			static_cast<int32_t>(static_cast<uint8_t>(up1[2 * i + 1])) * static_cast<int32_t>(up2[2 * i + 1]);
		const int16_t s16 = static_cast<int16_t>(clamp16(p0 + p1) >> 7);
		dotsum[i] = clamp8(s16);
	}

	int32_t downi32[OutSize];
	linearI8<OutSize, OutSize, true>(downi32, dotsum, w.value_corner_down.weight, w.value_corner_down.bias);
	creluI32ToI8<OutSize, 7, false>(out, downi32);
}

inline void sumValueGroups(int32_t global[FeatureDim], const ValueSumType& valueSum) noexcept {
	for (int c = 0; c < FeatureDim; ++c) {
		uint32_t sum = 0;
		for (int gi = 0; gi < ValueGroupGrid; ++gi)
			for (int gj = 0; gj < ValueGroupGrid; ++gj)
				sum += static_cast<uint32_t>(valueSum.group[gi][gj][c]);
		global[c] = static_cast<int32_t>(sum);
	}
}

// Unified IEEE-754 float reduction order: (L0 + L2) + (L1 + L3) after folding 16 -> 8 -> 4.
// Every SIMD backend reproduces this exact tree so policy logits match bit-for-bit across ISAs.
inline float scorePolicy16(const int32_t acc[PolicyPWConvDim], const float outW[PolicyPWConvDim],
						   float outBias) noexcept {
	float p[PolicyPWConvDim];
	for (int i = 0; i < PolicyPWConvDim; ++i)
		p[i] = static_cast<float>(acc[i] > 0 ? acc[i] : 0) * outW[i];
	float s8[8];
	for (int i = 0; i < 8; ++i)
		s8[i] = p[i] + p[i + 8];
	float s4[4];
	for (int i = 0; i < 4; ++i)
		s4[i] = s8[i] + s8[i + 4];
	return ((s4[0] + s4[2]) + (s4[1] + s4[3])) + outBias;
}

inline void accumulateConvAndValue(const Weight& w, int cx, int cy, const int16_t oldFeats[FeatureDim],
								   const int16_t newFeats[FeatureDim], std::array<int16_t, FeatDWConvDim>* deltaConv,
								   ValueSumType& valueSumNew) noexcept {
	int16_t oldScaled[FeatDWConvDim];
	int16_t newScaled[FeatDWConvDim];
	for (int c = 0; c < FeatDWConvDim; ++c) {
		oldScaled[c] = wrapSlli16<2>(oldFeats[c]);
		newScaled[c] = wrapSlli16<2>(newFeats[c]);
	}

	const int outerBase = cy * OuterBoardDim + cx;
	for (int dy = 0, rowOff = outerBase; dy <= 2; ++dy, rowOff += OuterBoardDim) {
		for (int dx = 0; dx <= 2; ++dx) {
			const int16_t* convW = w.feature_dwconv_weight[8 - dy * 3 - dx];
			int16_t* dst = deltaConv[rowOff + dx].data();
			for (int c = 0; c < FeatDWConvDim; ++c) {
				const int16_t d = wrapSub16(mulhi16(convW[c], newScaled[c]), mulhi16(convW[c], oldScaled[c]));
				dst[c] = wrapAdd16(dst[c], d);
			}
		}
	}

	int32_t* vGroup = valueSumNew.group[GroupIndex15[cy]][GroupIndex15[cx]].data();
	for (int c = FeatDWConvDim; c < FeatureDim; ++c) {
		const int16_t diff = wrapSub16(newFeats[c], oldFeats[c]);
		vGroup[c] = static_cast<int32_t>(static_cast<uint32_t>(vGroup[c]) + static_cast<uint32_t>(int32_t(diff)));
	}
}

} // namespace

const char* isaName() {
	return "SCALAR (pure C++ reference)";
}

void preprocessWeights(Weight&) {}

void accumInit(const Weight& w, const std::array<uint32_t, 4>* indexTable, std::array<int16_t, FeatureDim>* mapSum,
			   std::array<int16_t, FeatDWConvDim>* mapConv, ValueSumType& valueSum0) {
	for (int i = 0; i < OuterCells; ++i)
		std::memcpy(mapConv[i].data(), w.feature_dwconv_bias, sizeof(w.feature_dwconv_bias));
	std::memset(&valueSum0, 0, sizeof(valueSum0));

	for (int y = 0, innerIdx = 0; y < BoardDim; ++y) {
		for (int x = 0; x < BoardDim; ++x, ++innerIdx) {
			int16_t* ms = mapSum[innerIdx].data();
			std::memset(ms, 0, FeatureDim * sizeof(int16_t));
			for (int dir = 0; dir < 4; ++dir) {
				const int m = dir / 2;
				const int cb = w.mapping_index[m][indexTable[innerIdx][dir]];
				const int16_t* src = w.codebook[m][cb];
				for (int c = 0; c < FeatureDim; ++c)
					ms[c] = wrapAdd16(ms[c], src[c]);
			}

			int16_t convIn[FeatDWConvDim];
			for (int c = 0; c < FeatDWConvDim; ++c)
				convIn[c] = wrapSlli16<2>(ms[c] > 0 ? ms[c] : int16_t(0));
			for (int dy = 0; dy <= 2; ++dy) {
				for (int dx = 0; dx <= 2; ++dx) {
					const int outerIdx = (y + dy) * OuterBoardDim + (x + dx);
					const int16_t* convW = w.feature_dwconv_weight[8 - dy * 3 - dx];
					int16_t* dst = mapConv[outerIdx].data();
					for (int c = 0; c < FeatDWConvDim; ++c)
						dst[c] = wrapAdd16(dst[c], mulhi16(convW[c], convIn[c]));
				}
			}

			int32_t* vGroup = valueSum0.group[GroupIndex15[y]][GroupIndex15[x]].data();
			for (int c = FeatDWConvDim; c < FeatureDim; ++c) {
				const int16_t r = ms[c] > 0 ? ms[c] : int16_t(0);
				vGroup[c] = static_cast<int32_t>(static_cast<uint32_t>(vGroup[c]) + static_cast<uint32_t>(int32_t(r)));
			}
		}
	}

	for (int y = 0, outerIdx = OuterBoardDim + 1; y < BoardDim; ++y, outerIdx += 2) {
		for (int x = 0; x < BoardDim; ++x, ++outerIdx) {
			int32_t* vGroup = valueSum0.group[GroupIndex15[y]][GroupIndex15[x]].data();
			const int16_t* mc = mapConv[outerIdx].data();
			for (int c = 0; c < FeatDWConvDim; ++c) {
				const int16_t r = mc[c] > 0 ? mc[c] : int16_t(0);
				vGroup[c] = static_cast<int32_t>(static_cast<uint32_t>(vGroup[c]) + static_cast<uint32_t>(int32_t(r)));
			}
		}
	}
}

void accumUpdateMapSum(const Weight& w, int centerNewIdx, const uint16_t centerNewCb[4], const MapSumChange* changes,
					   int firstDiagonal, int changeCount, std::array<int16_t, FeatureDim>* mapSum) {
	// Center cell built directly from all 4 replacement codebook rows.
	{
		int16_t* newDst = mapSum[centerNewIdx].data();
		const int16_t* cb0 = w.codebook[0][centerNewCb[0]];
		const int16_t* cb1 = w.codebook[0][centerNewCb[1]];
		const int16_t* cb2 = w.codebook[1][centerNewCb[2]];
		const int16_t* cb3 = w.codebook[1][centerNewCb[3]];
		for (int c = 0; c < FeatureDim; ++c)
			newDst[c] = wrapAdd16(wrapAdd16(cb0[c], cb1[c]), wrapAdd16(cb2[c], cb3[c]));
	}

	const int firstRayRow = centerNewIdx + 1;
	auto applyRange = [&](int begin, int end, int mappingIdx) {
		const auto* const cbRows = w.codebook[mappingIdx];
		for (int i = begin; i < end; ++i) {
			const MapSumChange& ch = changes[i];
			const int16_t* oldCb = cbRows[ch.oldCodebookIdx];
			const int16_t* newCb = cbRows[ch.newCodebookIdx];
			const int16_t* oldSrc = mapSum[ch.oldMapIdx].data();
			int16_t* newDst = mapSum[firstRayRow + i].data();
			for (int c = 0; c < FeatureDim; ++c)
				newDst[c] = wrapAdd16(wrapSub16(oldSrc[c], oldCb[c]), newCb[c]);
		}
	};
	applyRange(0, firstDiagonal, 0);
	applyRange(firstDiagonal, changeCount, 1);
}

void accumScatterBatch(const Weight& w, const uint16_t changedRows[BoardDim], const uint16_t* oldInner,
					   const uint16_t* newInner, const std::array<int16_t, FeatureDim>* mapSum,
					   std::array<int16_t, FeatDWConvDim>* deltaConv, const ValueSumType& valueSumOld,
					   ValueSumType& valueSumNew) {
	valueSumNew = valueSumOld;
	for (int y = 0; y < BoardDim; ++y) {
		uint32_t bits = changedRows[y];
		while (bits) {
			const int x = std::countr_zero(bits);
			bits &= bits - 1;
			const int ij = y * BoardDim + x;
			const int16_t* oldSrc = mapSum[oldInner[ij]].data();
			const int16_t* newSrc = mapSum[newInner[ij]].data();
			int16_t oldFeats[FeatureDim];
			int16_t newFeats[FeatureDim];
			for (int c = 0; c < FeatureDim; ++c) {
				oldFeats[c] = oldSrc[c] > 0 ? oldSrc[c] : int16_t(0);
				newFeats[c] = newSrc[c] > 0 ? newSrc[c] : int16_t(0);
			}
			accumulateConvAndValue(w, x, y, oldFeats, newFeats, deltaConv, valueSumNew);
		}
	}
}

int accumCommitGroups(const uint32_t groupMasks[NumValueGroups], int newMapConvIdx, const uint16_t* prevOuterTbl,
					  uint16_t* curOuterTbl, std::array<int16_t, FeatDWConvDim>* mapConv,
					  std::array<int16_t, FeatDWConvDim>* deltaConv, ValueSumType& valueSumNew) {
	for (int g = 0; g < NumValueGroups; ++g) {
		uint32_t mask = groupMasks[g];
		if (!mask)
			continue;
		int32_t* vGroup = valueSumNew.group[g / ValueGroupGrid][g % ValueGroupGrid].data();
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
			for (int c = 0; c < FeatDWConvDim; ++c) {
				const int16_t oldF = oldRow[c];
				const int16_t delF = delRow[c];
				delRow[c] = 0;
				const int16_t newF = wrapAdd16(oldF, delF);
				newRow[c] = newF;
				const int16_t rNew = newF > 0 ? newF : int16_t(0);
				const int16_t rOld = oldF > 0 ? oldF : int16_t(0);
				const int16_t diff = wrapSub16(rNew, rOld);
				vGroup[c] =
					static_cast<int32_t>(static_cast<uint32_t>(vGroup[c]) + static_cast<uint32_t>(int32_t(diff)));
			}
			++newMapConvIdx;
		}
	}
	return newMapConvIdx;
}

std::tuple<float, float, float> evalValueHead(const ValueSumType& valueSum, const Weight::HeadBucket& bucket) {
	int32_t globalSum[FeatureDim];
	sumValueGroups(globalSum, valueSum);

	int8_t layer0[FeatureDim + ValueDim * 4];
	creluI32ToI8<FeatureDim, 8, true>(layer0, globalSum);

	int8_t group0[ValueGroupGrid][ValueGroupGrid][FeatureDim];
	for (int i = 0; i < ValueGroupGrid; ++i)
		for (int j = 0; j < ValueGroupGrid; ++j)
			creluI32ToI8<FeatureDim, 5, true>(group0[i][j], valueSum.group[i][j].data());

	int8_t group1[ValueGroupGrid][ValueGroupGrid][ValueDim];
	starBlockScalar<ValueDim, FeatureDim>(group1[0][0], group0[0][0], bucket.value_corner);
	starBlockScalar<ValueDim, FeatureDim>(group1[0][2], group0[0][2], bucket.value_corner);
	starBlockScalar<ValueDim, FeatureDim>(group1[2][0], group0[2][0], bucket.value_corner);
	starBlockScalar<ValueDim, FeatureDim>(group1[2][2], group0[2][2], bucket.value_corner);

	starBlockScalar<ValueDim, FeatureDim>(group1[0][1], group0[0][1], bucket.value_edge);
	starBlockScalar<ValueDim, FeatureDim>(group1[1][0], group0[1][0], bucket.value_edge);
	starBlockScalar<ValueDim, FeatureDim>(group1[1][2], group0[1][2], bucket.value_edge);
	starBlockScalar<ValueDim, FeatureDim>(group1[2][1], group0[2][1], bucket.value_edge);

	starBlockScalar<ValueDim, FeatureDim>(group1[1][1], group0[1][1], bucket.value_center);

	int8_t group2[2][2][ValueDim];
	for (int c = 0; c < ValueDim; ++c) {
		group2[0][0][c] = avgU8(avgU8(group1[0][0][c], group1[0][1][c]), avgU8(group1[1][0][c], group1[1][1][c]));
		group2[0][1][c] = avgU8(avgU8(group1[0][1][c], group1[0][2][c]), avgU8(group1[1][1][c], group1[1][2][c]));
		group2[1][0][c] = avgU8(avgU8(group1[1][0][c], group1[1][1][c]), avgU8(group1[2][0][c], group1[2][1][c]));
		group2[1][1][c] = avgU8(avgU8(group1[1][1][c], group1[1][2][c]), avgU8(group1[2][1][c], group1[2][2][c]));
	}

	starBlockScalar<ValueDim, ValueDim>(layer0 + FeatureDim + 0 * ValueDim, group2[0][0], bucket.value_quad);
	starBlockScalar<ValueDim, ValueDim>(layer0 + FeatureDim + 1 * ValueDim, group2[0][1], bucket.value_quad);
	starBlockScalar<ValueDim, ValueDim>(layer0 + FeatureDim + 2 * ValueDim, group2[1][0], bucket.value_quad);
	starBlockScalar<ValueDim, ValueDim>(layer0 + FeatureDim + 3 * ValueDim, group2[1][1], bucket.value_quad);

	int32_t layer1i32[ValueDim];
	int8_t layer1[ValueDim];
	linearI8<ValueDim, FeatureDim + ValueDim * 4, false>(layer1i32, layer0, bucket.value_l1.weight,
														 bucket.value_l1.bias);
	creluI32ToI8<ValueDim, 7, false>(layer1, layer1i32);

	int32_t layer2i32[ValueDim];
	int8_t layer2[ValueDim];
	linearI8<ValueDim, ValueDim, false>(layer2i32, layer1, bucket.value_l2.weight, bucket.value_l2.bias);
	creluI32ToI8<ValueDim, 7, false>(layer2, layer2i32);

	int32_t layer3i32[4];
	linearI8<4, ValueDim, false>(layer3i32, layer2, bucket.value_l3.weight, bucket.value_l3.bias);

	constexpr float scale = 1.0f / (128 * 128);
	return {layer3i32[0] * scale, layer3i32[1] * scale, layer3i32[2] * scale};
}

void evalPolicyHead(const ValueSumType& valueSum, const Weight::HeadBucket& bucket,
					const std::array<int16_t, FeatDWConvDim>* mapConv, const uint16_t* curOuterTbl,
					const int* candidates, int count, float* scores) {
	int32_t globalSum[FeatureDim];
	sumValueGroups(globalSum, valueSum);

	int8_t layer0[FeatureDim];
	creluI32ToI8<FeatureDim, 8, true>(layer0, globalSum);

	int32_t layer1i32[PolicyDim * 2];
	int8_t layer1[PolicyDim * 2];
	linearI8<PolicyDim * 2, FeatureDim, false>(layer1i32, layer0, bucket.policy_pwconv_layer_l1.weight,
											   bucket.policy_pwconv_layer_l1.bias);
	creluI32ToI8<PolicyDim * 2, 7, false>(layer1, layer1i32);

	constexpr int DynWSize = PolicyPWConvDim * PolicyDim;
	int32_t layer2i32[DynWSize + PolicyPWConvDim];
	linearI8<DynWSize + PolicyPWConvDim, PolicyDim * 2, false>(layer2i32, layer1, bucket.policy_pwconv_layer_l2.weight,
															   bucket.policy_pwconv_layer_l2.bias);

	int16_t pwconvW[DynWSize];
	for (int i = 0; i < DynWSize; ++i)
		pwconvW[i] = clamp16(layer2i32[i]);

	int32_t pwconvB[PolicyPWConvDim];
	for (int o = 0; o < PolicyPWConvDim; ++o)
		pwconvB[o] = static_cast<int32_t>(static_cast<uint32_t>(layer2i32[DynWSize + o]) << 7);

	for (int idx = 0; idx < count; ++idx) {
		const int outerIdx = InnerToOuter[candidates[idx]];
		const int16_t* feat = mapConv[curOuterTbl[outerIdx]].data();
		int32_t acc[PolicyPWConvDim];
		for (int o = 0; o < PolicyPWConvDim; ++o) {
			uint32_t sum = static_cast<uint32_t>(pwconvB[o]);
			const int16_t* row = pwconvW + o * PolicyDim;
			for (int k = 0; k < PolicyDim; ++k) {
				const int32_t x = feat[k] > 0 ? int32_t(feat[k]) : 0;
				sum += static_cast<uint32_t>(x * int32_t(row[k]));
			}
			acc[o] = static_cast<int32_t>(sum);
		}
		scores[idx] = scorePolicy16(acc, bucket.policy_output_weight, bucket.policy_output_bias);
	}
}

} // namespace Momoku::NNUE::backend::scalar

#ifdef MOMOKU_NNUE_ACTIVE_BACKEND_SCALAR
namespace Momoku::NNUE::backend {

const char* isaName() {
	return scalar::isaName();
}
void preprocessWeights(Weight& w) {
	scalar::preprocessWeights(w);
}
void accumInit(const Weight& w, const std::array<uint32_t, 4>* indexTable, std::array<int16_t, FeatureDim>* mapSum,
			   std::array<int16_t, FeatDWConvDim>* mapConv, ValueSumType& valueSum0) {
	scalar::accumInit(w, indexTable, mapSum, mapConv, valueSum0);
}
void accumUpdateMapSum(const Weight& w, int centerNewIdx, const uint16_t centerNewCb[4], const MapSumChange* changes,
					   int firstDiagonal, int changeCount, std::array<int16_t, FeatureDim>* mapSum) {
	scalar::accumUpdateMapSum(w, centerNewIdx, centerNewCb, changes, firstDiagonal, changeCount, mapSum);
}
void accumScatterBatch(const Weight& w, const uint16_t changedRows[BoardDim], const uint16_t* oldInner,
					   const uint16_t* newInner, const std::array<int16_t, FeatureDim>* mapSum,
					   std::array<int16_t, FeatDWConvDim>* deltaConv, const ValueSumType& valueSumOld,
					   ValueSumType& valueSumNew) {
	scalar::accumScatterBatch(w, changedRows, oldInner, newInner, mapSum, deltaConv, valueSumOld, valueSumNew);
}
int accumCommitGroups(const uint32_t groupMasks[NumValueGroups], int newMapConvIdx, const uint16_t* prevOuterTbl,
					  uint16_t* curOuterTbl, std::array<int16_t, FeatDWConvDim>* mapConv,
					  std::array<int16_t, FeatDWConvDim>* deltaConv, ValueSumType& valueSumNew) {
	return scalar::accumCommitGroups(groupMasks, newMapConvIdx, prevOuterTbl, curOuterTbl, mapConv, deltaConv,
									 valueSumNew);
}
std::tuple<float, float, float> evalValueHead(const ValueSumType& valueSum, const Weight::HeadBucket& bucket) {
	return scalar::evalValueHead(valueSum, bucket);
}
void evalPolicyHead(const ValueSumType& valueSum, const Weight::HeadBucket& bucket,
					const std::array<int16_t, FeatDWConvDim>* mapConv, const uint16_t* curOuterTbl,
					const int* candidates, int count, float* scores) {
	scalar::evalPolicyHead(valueSum, bucket, mapConv, curOuterTbl, candidates, count, scores);
}

} // namespace Momoku::NNUE::backend
#endif
