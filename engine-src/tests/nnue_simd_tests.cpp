// SPDX-License-Identifier: GPL-3.0-only
//
// Copyright (C) 2024-2026 Momoku contributors
//
// This file is part of Momoku.

// Cross-backend bit-exact verification suite: tests every operator in the active
// Momoku::NNUE::backend implementation against the pure C++ backend::scalar oracle
// across realistic, sparse, extreme saturation, and wrapping-bias fixtures.

#include "nnue/backend.h"
#include "nnue/nnue_accumulator.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace nnue = Momoku::NNUE;
namespace act = Momoku::NNUE::backend;
namespace ref = Momoku::NNUE::backend::scalar;

namespace {

struct SplitMix64 {
	uint64_t state;
	explicit SplitMix64(uint64_t seed) : state(seed) {}
	uint64_t next() {
		uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
		z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
		z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
		return z ^ (z >> 31);
	}
	int32_t range(int32_t lo, int32_t hi) {
		return lo + static_cast<int32_t>(next() % static_cast<uint64_t>(hi - lo + 1));
	}
};

void check(bool cond, const std::string& msg) {
	if (!cond)
		throw std::runtime_error(msg);
}

bool floatBitsEqual(float a, float b) {
	uint32_t ua, ub;
	std::memcpy(&ua, &a, sizeof(ua));
	std::memcpy(&ub, &b, sizeof(ub));
	return ua == ub;
}

template <int OutSize, int InSize> void fillFC(nnue::FCWeight<OutSize, InSize>& fc, SplitMix64& rng, bool extreme) {
	for (int i = 0; i < OutSize * InSize; ++i) {
		if (extreme)
			fc.weight[i] = (i & 1) ? int8_t(-128) : int8_t(127);
		else
			fc.weight[i] = static_cast<int8_t>(rng.range(-128, 127));
	}
	for (int o = 0; o < OutSize; ++o) {
		if (extreme)
			fc.bias[o] = (o % 3 == 0) ? INT32_MIN : (o % 3 == 1 ? INT32_MAX : rng.range(-100000, 100000));
		else
			fc.bias[o] = rng.range(-65536, 65536);
	}
}

template <int OutSize, int InSize>
void fillStar(nnue::StarBlockWeight<OutSize, InSize>& sb, SplitMix64& rng, bool extreme) {
	fillFC(sb.value_corner_up1, rng, extreme);
	fillFC(sb.value_corner_up2, rng, extreme);
	fillFC(sb.value_corner_down, rng, extreme);
}

// Allocate synthetic Weight on heap (~17 MiB) with deterministic contents.
std::unique_ptr<nnue::Weight> makeSyntheticWeight(uint64_t seed, bool extreme) {
	auto w = std::make_unique<nnue::Weight>();
	std::memset(w.get(), 0, sizeof(nnue::Weight));
	SplitMix64 rng(seed);

	// Populate mapping_index into the first 512 codebook entries so every shape exercises rich features
	// without spending time filling all 65,536 unused rows.
	constexpr int ActiveRows = 512;
	for (int m = 0; m < 2; ++m) {
		for (int r = 0; r < ActiveRows; ++r) {
			for (int c = 0; c < nnue::FeatureDim; ++c)
				w->codebook[m][r][c] = static_cast<int16_t>(extreme ? rng.range(-2048, 2047) : rng.range(-512, 511));
		}
		for (int s = 0; s < nnue::ShapeNum; ++s)
			w->mapping_index[m][s] = static_cast<uint16_t>(rng.range(0, ActiveRows - 1));
	}

	for (int k = 0; k < 9; ++k)
		for (int c = 0; c < nnue::FeatDWConvDim; ++c)
			w->feature_dwconv_weight[k][c] = static_cast<int16_t>(rng.range(-16384, 16384));
	for (int c = 0; c < nnue::FeatDWConvDim; ++c)
		w->feature_dwconv_bias[c] = static_cast<int16_t>(rng.range(-2048, 2048));

	auto& b = w->buckets[0];
	fillFC(b.policy_pwconv_layer_l1, rng, extreme);
	fillFC(b.policy_pwconv_layer_l2, rng, extreme);
	fillStar(b.value_corner, rng, extreme);
	fillStar(b.value_edge, rng, extreme);
	fillStar(b.value_center, rng, extreme);
	fillStar(b.value_quad, rng, extreme);
	fillFC(b.value_l1, rng, extreme);
	fillFC(b.value_l2, rng, extreme);
	fillFC(b.value_l3, rng, extreme);
	for (int i = 0; i < 16; ++i)
		b.policy_output_weight[i] = static_cast<float>(rng.range(-500, 500)) * 0.001f;
	b.policy_output_bias = static_cast<float>(rng.range(-200, 200)) * 0.01f;
	return w;
}

// Mirror of Accumulator state allowing identical move sequences to drive both scalar and active backends.
struct DualState {
	std::array<uint32_t, 4> indexTable[7646];
	uint16_t verInnerRef[(nnue::BoardCells + 1) * nnue::BoardCells];
	uint16_t verOuterRef[(nnue::BoardCells + 1) * nnue::OuterCells];
	uint16_t verOuterAct[(nnue::BoardCells + 1) * nnue::OuterCells];
	uint16_t innerCnt[nnue::BoardCells + 1];
	uint16_t outerCnt[nnue::BoardCells + 1];

	alignas(64) std::array<int16_t, nnue::FeatureDim> mapSumRef[7646];
	alignas(64) std::array<int16_t, nnue::FeatureDim> mapSumAct[7646];
	alignas(64) std::array<int16_t, nnue::FeatDWConvDim> mapConvRef[23699];
	alignas(64) std::array<int16_t, nnue::FeatDWConvDim> mapConvAct[23699];
	alignas(64) std::array<int16_t, nnue::FeatDWConvDim> deltaConvRef[nnue::OuterCells];
	alignas(64) std::array<int16_t, nnue::FeatDWConvDim> deltaConvAct[nnue::OuterCells];
	nnue::ValueSumType valSumRef[nnue::BoardCells + 1];
	nnue::ValueSumType valSumAct[nnue::BoardCells + 1];
	int ver = 0;

	void init(const nnue::Weight& wRef, const nnue::Weight& wAct) {
		ver = 0;
		innerCnt[0] = nnue::BoardCells;
		outerCnt[0] = nnue::OuterCells;
		std::iota(verInnerRef, verInnerRef + nnue::BoardCells, uint16_t(0));
		std::iota(verOuterRef, verOuterRef + nnue::OuterCells, uint16_t(0));
		std::iota(verOuterAct, verOuterAct + nnue::OuterCells, uint16_t(0));
		std::memset(deltaConvRef, 0, sizeof(deltaConvRef));
		std::memset(deltaConvAct, 0, sizeof(deltaConvAct));

		// Seed realistic distinct shape codes across all 225 cells.
		SplitMix64 rng(0xCAFEBABE12345678ULL);
		for (int i = 0; i < nnue::BoardCells; ++i)
			for (int d = 0; d < 4; ++d)
				indexTable[i][d] = static_cast<uint32_t>(rng.range(0, 100000));

		ref::accumInit(wRef, indexTable, mapSumRef, mapConvRef, valSumRef[0]);
		act::accumInit(wAct, indexTable, mapSumAct, mapConvAct, valSumAct[0]);

		check(std::memcmp(mapSumRef, mapSumAct, nnue::BoardCells * sizeof(mapSumRef[0])) == 0,
			  "accumInit mapSum mismatch");
		check(std::memcmp(mapConvRef, mapConvAct, nnue::OuterCells * sizeof(mapConvRef[0])) == 0,
			  "accumInit mapConv mismatch");
		check(std::memcmp(&valSumRef[0], &valSumAct[0], sizeof(nnue::ValueSumType)) == 0,
			  "accumInit valueSum mismatch");
	}

	void move(const nnue::Weight& wRef, const nnue::Weight& wAct, int pieceColor, int x, int y) {
		const int inBasePrev = ver * nnue::BoardCells;
		const int outBasePrev = ver * nnue::OuterCells;
		const int inBase = inBasePrev + nnue::BoardCells;
		const int outBase = outBasePrev + nnue::OuterCells;
		std::copy_n(verInnerRef + inBasePrev, nnue::BoardCells, verInnerRef + inBase);
		std::copy_n(verOuterRef + outBasePrev, nnue::OuterCells, verOuterRef + outBase);
		std::copy_n(verOuterAct + outBasePrev, nnue::OuterCells, verOuterAct + outBase);

		const int dPower3 = pieceColor + 1;
		const int centerInnerIdx = nnue::BoardDim * y + x;
		const int centerOldIdx = verInnerRef[inBase + centerInnerIdx];
		const int centerNewIdx = innerCnt[ver];
		const int firstRayRow = centerNewIdx + 1;
		uint16_t centerNewCb[4];
		indexTable[centerNewIdx] = indexTable[centerOldIdx];
		for (int dir = 0; dir < 4; ++dir) {
			const uint32_t oldShape = indexTable[centerOldIdx][dir];
			const uint32_t newShape = oldShape + dPower3 * nnue::Power3[5];
			indexTable[centerNewIdx][dir] = newShape;
			centerNewCb[dir] = wRef.mapping_index[dir / 2][newShape];
		}
		verInnerRef[inBase + centerInnerIdx] = static_cast<uint16_t>(centerNewIdx);

		nnue::MapSumChange changes[40];
		int changeCount = 0;
		int firstDiagonal = 0;
		uint16_t changedRows[nnue::BoardDim]{};
		changedRows[y] |= static_cast<uint16_t>(1u << x);
		for (int dir = 0; dir < 4; ++dir) {
			if (dir == 2)
				firstDiagonal = changeCount;
			const int m = dir / 2;
			for (int dist = -nnue::RayRadius; dist <= nnue::RayRadius; ++dist) {
				if (dist == 0)
					continue;
				const int xi = x + dist * nnue::DX[dir];
				const int yi = y + dist * nnue::DY[dir];
				if (xi < 0 || xi >= nnue::BoardDim || yi < 0 || yi >= nnue::BoardDim)
					continue;
				const int innerIdx = nnue::BoardDim * yi + xi;
				const int oldIdx = verInnerRef[inBase + innerIdx];
				const int newMapIdx = firstRayRow + changeCount;
				const uint32_t oldShape = indexTable[oldIdx][dir];
				indexTable[newMapIdx] = indexTable[oldIdx];
				const uint32_t newShape = indexTable[newMapIdx][dir] = oldShape + dPower3 * nnue::Power3[dist + 5];
				verInnerRef[inBase + innerIdx] = static_cast<uint16_t>(newMapIdx);
				changedRows[yi] |= static_cast<uint16_t>(1u << xi);
				changes[changeCount++] = {static_cast<uint16_t>(oldIdx), wRef.mapping_index[m][oldShape],
										  wRef.mapping_index[m][newShape]};
			}
		}
		const int newMapEnd = firstRayRow + changeCount;

		ref::accumUpdateMapSum(wRef, centerNewIdx, centerNewCb, changes, firstDiagonal, changeCount, mapSumRef);
		act::accumUpdateMapSum(wAct, centerNewIdx, centerNewCb, changes, firstDiagonal, changeCount, mapSumAct);
		check(std::memcmp(mapSumRef + innerCnt[ver], mapSumAct + innerCnt[ver],
						  (newMapEnd - innerCnt[ver]) * sizeof(mapSumRef[0])) == 0,
			  "accumUpdateMapSum mapSum mismatch");

		ref::accumScatterBatch(wRef, changedRows, verInnerRef + inBasePrev, verInnerRef + inBase, mapSumRef,
							   deltaConvRef, valSumRef[ver], valSumRef[ver + 1]);
		act::accumScatterBatch(wAct, changedRows, verInnerRef + inBasePrev, verInnerRef + inBase, mapSumAct,
							   deltaConvAct, valSumAct[ver], valSumAct[ver + 1]);

		const auto& gMasks = nnue::TouchedGroupMasks[centerInnerIdx];
		const int newOuterRef =
			ref::accumCommitGroups(gMasks.data(), outerCnt[ver], verOuterRef + outBasePrev, verOuterRef + outBase,
								   mapConvRef, deltaConvRef, valSumRef[ver + 1]);
		const int newOuterAct =
			act::accumCommitGroups(gMasks.data(), outerCnt[ver], verOuterAct + outBasePrev, verOuterAct + outBase,
								   mapConvAct, deltaConvAct, valSumAct[ver + 1]);

		check(newOuterRef == newOuterAct, "accumCommitGroups newMapConvIdx mismatch");
		check(std::memcmp(verOuterRef + outBase, verOuterAct + outBase, nnue::OuterCells * sizeof(uint16_t)) == 0,
			  "accumCommitGroups curOuterTbl mismatch");
		check(std::memcmp(mapConvRef + outerCnt[ver], mapConvAct + outerCnt[ver],
						  (newOuterRef - outerCnt[ver]) * sizeof(mapConvRef[0])) == 0,
			  "accumCommitGroups mapConv mismatch");
		check(std::memcmp(&valSumRef[ver + 1], &valSumAct[ver + 1], sizeof(nnue::ValueSumType)) == 0,
			  "move valueSum mismatch");

		// Verify every interior deltaConv cell was cleared back to zero on read.
		for (int ry = 1; ry <= nnue::BoardDim; ++ry) {
			for (int rx = 1; rx <= nnue::BoardDim; ++rx) {
				const int o = ry * nnue::OuterBoardDim + rx;
				for (int c = 0; c < nnue::FeatDWConvDim; ++c)
					check(deltaConvAct[o][c] == 0, "active backend leaked non-zero interior deltaConv");
			}
		}

		++ver;
		innerCnt[ver] = static_cast<uint16_t>(newMapEnd);
		outerCnt[ver] = static_cast<uint16_t>(newOuterRef);
	}

	void verifyEval(const nnue::Weight& wRef, const nnue::Weight& wAct, const char* label) const {
		const auto [w0, l0, d0] = ref::evalValueHead(valSumRef[ver], wRef.buckets[0]);
		const auto [w1, l1, d1] = act::evalValueHead(valSumAct[ver], wAct.buckets[0]);
		check(floatBitsEqual(w0, w1) && floatBitsEqual(l0, l1) && floatBitsEqual(d0, d1),
			  std::string("evalValueHead mismatch in ") + label);

		const uint16_t* tblRef = verOuterRef + ver * nnue::OuterCells;
		const uint16_t* tblAct = verOuterAct + ver * nnue::OuterCells;
		constexpr std::array<int, 10> counts{1, 2, 3, 4, 5, 7, 8, 13, 17, 225};
		std::array<int, 225> cands;
		for (int i = 0; i < 225; ++i)
			cands[i] = (i * 37 + ver * 13) % 225;
		std::array<float, 225> scRef{}, scAct{};
		for (int cnt : counts) {
			ref::evalPolicyHead(valSumRef[ver], wRef.buckets[0], mapConvRef, tblRef, cands.data(), cnt, scRef.data());
			act::evalPolicyHead(valSumAct[ver], wAct.buckets[0], mapConvAct, tblAct, cands.data(), cnt, scAct.data());
			for (int i = 0; i < cnt; ++i) {
				check(floatBitsEqual(scRef[i], scAct[i]), std::string("evalPolicyHead mismatch in ") + label +
															  " count=" + std::to_string(cnt) +
															  " idx=" + std::to_string(i));
			}
		}
	}
};

void runFixture(uint64_t seed, bool extreme, const char* label) {
	auto wRef = makeSyntheticWeight(seed, extreme);
	auto wAct = std::make_unique<nnue::Weight>(*wRef);
	ref::preprocessWeights(*wRef);
	act::preprocessWeights(*wAct);

	auto state = std::make_unique<DualState>();
	state->init(*wRef, *wAct);
	state->verifyEval(*wRef, *wAct, label);

	// Exercise corners, edges, center, diagonal clusters, and full 3x3 group coverage.
	constexpr std::array<std::pair<int, int>, 24> moves{{
		{7, 7}, {0, 0}, {14, 14}, {0, 14}, {14, 0},	 {7, 0}, {0, 7},   {14, 7}, {7, 14}, {6, 6}, {8, 8},  {6, 8},
		{8, 6}, {5, 5}, {9, 9},	  {4, 5},  {10, 10}, {1, 1}, {13, 13}, {2, 12}, {12, 2}, {3, 7}, {11, 7}, {7, 3},
	}};
	for (size_t i = 0; i < moves.size(); ++i) {
		state->move(*wRef, *wAct, static_cast<int>(i & 1), moves[i].first, moves[i].second);
		if (i == 0 || i == 4 || i == 11 || i == moves.size() - 1)
			state->verifyEval(*wRef, *wAct, label);
	}
}

void testZeroAndImpulseEdges() {
	auto wRef = std::make_unique<nnue::Weight>();
	std::memset(wRef.get(), 0, sizeof(nnue::Weight));
	auto& b = wRef->buckets[0];

	// Edge case: INT32_MIN/INT32_MAX bias wrapping boundaries with zero inputs & single non-zero weights.
	for (int o = 0; o < nnue::ValueDim; ++o) {
		b.value_corner.value_corner_down.weight[o * nnue::ValueDim + (o % nnue::ValueDim)] = (o & 1) ? -1 : 1;
		b.value_corner.value_corner_down.bias[o] = (o & 1) ? INT32_MAX : INT32_MIN;
	}
	b.value_l3.weight[4] = 1;
	b.value_l3.bias[0] = 1234;
	b.value_l3.bias[1] = -5678;
	b.value_l3.bias[2] = 9012;
	b.policy_pwconv_layer_l2.bias[0] = 17;
	b.policy_pwconv_layer_l2.bias[nnue::PolicyPWConvDim * nnue::PolicyDim + 0] = 5;
	b.policy_output_weight[0] = 0.25f;
	b.policy_output_bias = -0.125f;

	auto wAct = std::make_unique<nnue::Weight>(*wRef);
	ref::preprocessWeights(*wRef);
	act::preprocessWeights(*wAct);

	auto state = std::make_unique<DualState>();
	state->init(*wRef, *wAct);
	state->verifyEval(*wRef, *wAct, "zero/impulse boundary");
}

void testMulhi16MinMinBoundary() {
	auto wRef = std::make_unique<nnue::Weight>();
	std::memset(wRef.get(), 0, sizeof(nnue::Weight));

	// Exercise the saturating (INT16_MIN, INT16_MIN) depthwise-conv corner case:
	// 8192 << 2 wraps to INT16_MIN (-32768), which differs from q15mulr_sat by 1 if unguarded.
	for (int k = 0; k < 9; ++k) {
		wRef->feature_dwconv_weight[k][0] = INT16_MIN;
		wRef->feature_dwconv_weight[k][1] = INT16_MIN;
		wRef->feature_dwconv_weight[k][2] = 32767;
	}
	for (int s = 0; s < nnue::ShapeNum; ++s)
		wRef->mapping_index[0][s] = static_cast<uint16_t>(s & 1);
	wRef->codebook[0][0][0] = 4096;
	wRef->codebook[0][1][0] = 4096; // dir 0 + dir 1 == 8192 -> (8192 << 2) == INT16_MIN
	wRef->codebook[0][0][1] = 0;
	wRef->codebook[0][1][1] = 8192; // toggles between 0 and INT16_MIN on move
	wRef->codebook[0][1][2] = 8192; // INT16_MIN * 32767

	auto wAct = std::make_unique<nnue::Weight>(*wRef);
	ref::preprocessWeights(*wRef);
	act::preprocessWeights(*wAct);

	auto state = std::make_unique<DualState>();
	state->init(*wRef, *wAct);
	state->move(*wRef, *wAct, 0, 7, 7);
	state->move(*wRef, *wAct, 1, 7, 8);
	state->verifyEval(*wRef, *wAct, "mulhi16 INT16_MIN boundary");
}

// Verify isolated single-regime depthwise-conv feature transitions (0 -> f and f -> 0) with all
// other channels zeroed so fast-path (f <= 8191) and fallback-guard (f == 8192, 16384, 32767)
// regimes cannot mask one another inside accumulateConv's unified 0xE000 check.
void testAccumConvFeatureBoundary(int16_t featVal, const char* label) {
	auto wRef = std::make_unique<nnue::Weight>();
	std::memset(wRef.get(), 0, sizeof(nnue::Weight));
	constexpr std::array<int16_t, 5> kProbeWeights = {INT16_MIN, 32767, -16385, -1, 1};
	for (int k = 0; k < 9; ++k)
		for (int c = 0; c < static_cast<int>(kProbeWeights.size()); ++c)
			wRef->feature_dwconv_weight[k][c] = kProbeWeights[c];

	auto wAct = std::make_unique<nnue::Weight>(*wRef);
	ref::preprocessWeights(*wRef);
	act::preprocessWeights(*wAct);

	alignas(64) std::array<int16_t, nnue::FeatureDim> mapSum[2]{};
	for (int c = 0; c < static_cast<int>(kProbeWeights.size()); ++c)
		mapSum[1][c] = featVal;

	uint16_t changedRows[nnue::BoardDim]{};
	changedRows[7] = static_cast<uint16_t>(1u << 7);
	uint16_t innerZero[nnue::BoardCells]{};
	uint16_t innerOne[nnue::BoardCells]{};
	innerOne[7 * nnue::BoardDim + 7] = 1;

	auto runDirection = [&](const uint16_t* oldInner, const uint16_t* newInner, const char* dirTag) {
		alignas(64) std::array<int16_t, nnue::FeatDWConvDim> deltaRef[nnue::OuterCells]{};
		alignas(64) std::array<int16_t, nnue::FeatDWConvDim> deltaAct[nnue::OuterCells]{};
		nnue::ValueSumType vsOld{}, vsRef{}, vsAct{};
		ref::accumScatterBatch(*wRef, changedRows, oldInner, newInner, mapSum, deltaRef, vsOld, vsRef);
		act::accumScatterBatch(*wAct, changedRows, oldInner, newInner, mapSum, deltaAct, vsOld, vsAct);
		check(std::memcmp(deltaRef, deltaAct, sizeof(deltaRef)) == 0,
			  std::string(label) + " (" + dirTag + ") deltaConv mismatch");
		check(std::memcmp(&vsRef, &vsAct, sizeof(vsRef)) == 0,
			  std::string(label) + " (" + dirTag + ") valueSum mismatch");
	};

	runDirection(innerZero, innerOne, "0->f");
	runDirection(innerOne, innerZero, "f->0");
}

void testBatchedAccumulatorEquivalence() {
	auto w = makeSyntheticWeight(0xABCDEF0123456789ULL, false);
	act::preprocessWeights(*w);

	auto single = std::make_unique<nnue::Accumulator>(*w);
	auto batched = std::make_unique<nnue::Accumulator>(*w);

	std::array<int, 225> allCands;
	std::iota(allCands.begin(), allCands.end(), 0);
	std::array<float, 225> polSingle{}, polBatched{};

	auto verifyEqual = [&](const char* step) {
		const auto [w0, l0, d0] = single->evaluateValue(*w);
		const auto [w1, l1, d1] = batched->evaluateValue(*w);
		check(floatBitsEqual(w0, w1) && floatBitsEqual(l0, l1) && floatBitsEqual(d0, d1),
			  std::string("batched Accumulator value mismatch at ") + step);
		single->evaluatePolicy(*w, allCands.data(), 225, polSingle.data());
		batched->evaluatePolicy(*w, allCands.data(), 225, polBatched.data());
		for (int i = 0; i < 225; ++i) {
			check(floatBitsEqual(polSingle[i], polBatched[i]),
				  std::string("batched Accumulator policy mismatch at ") + step + " sq=" + std::to_string(i));
		}
	};

	// Generate a deterministic shuffle of all 225 board cells so moves are always distinct.
	std::vector<int> perm(225);
	std::iota(perm.begin(), perm.end(), 0);
	SplitMix64 rng(0x55AA33CC77EE1199ULL);
	for (int i = 224; i > 0; --i)
		std::swap(perm[i], perm[rng.range(0, i)]);

	int cursor = 0;
	auto pushBatch = [&](int count, const char* label) {
		for (int i = 0; i < count; ++i) {
			const int sq = perm[cursor++];
			const int color = (cursor - 1) & 1;
			single->move(*w, color, sq % 15, sq / 15);
			single->finish(*w);
			batched->move(*w, color, sq % 15, sq / 15);
		}
		batched->finish(*w);
		verifyEqual(label);
	};

	// 1. Batches of length 1, 2, 3, 5, and 7 (> maxBatchMoves=5 triggers intermediate auto-finish).
	pushBatch(1, "batch-1");
	pushBatch(2, "batch-2");
	pushBatch(3, "batch-3");
	pushBatch(5, "batch-5");
	pushBatch(7, "batch-7-overflow");

	// 2. Undo directly onto a deferred intermediate ancestor without pushing a new move, then finish & eval.
	//    After pushBatch(7) (11 -> auto-finish at 16 -> finish at 18), undoing 4 moves lands on
	//    version 14, which is genuinely deferred while preserving move color parity.
	for (int i = 0; i < 4; ++i) {
		single->undo();
		batched->undo();
		--cursor;
	}
	check(batched->isDeferred(), "expected version 14 to remain deferred after undo");
	batched->finish(*w);
	check(!batched->isDeferred(), "expected finish() to materialize deferred ancestor");
	verifyEqual("undo-to-deferred-ancestor");

	// 3. Sibling branching across a deferred multi-move prefix (exercises siblingUsed prefix sharing).
	const int baseCursor = cursor;
	for (int i = 0; i < 3; ++i) {
		const int sq = perm[cursor++];
		single->move(*w, i & 1, sq % 15, sq / 15);
		single->finish(*w);
		batched->move(*w, i & 1, sq % 15, sq / 15);
	}
	// Branch 4 different siblings off a 2-move deferred prefix (undo 1 -> push 2 moves).
	for (int s = 0; s < 4; ++s) {
		single->undo();
		batched->undo();
		const int sqA = perm[baseCursor + 10 + 2 * s];
		const int sqB = perm[baseCursor + 11 + 2 * s];
		single->move(*w, 0, sqA % 15, sqA / 15);
		single->finish(*w);
		single->move(*w, 1, sqB % 15, sqB / 15);
		single->finish(*w);
		batched->move(*w, 0, sqA % 15, sqA / 15);
		batched->move(*w, 1, sqB % 15, sqB / 15);
		batched->finish(*w);
		verifyEqual(("sibling-branch-" + std::to_string(s)).c_str());
		single->undo();
		batched->undo();
	}

	// 4. Rewind to root and fill the entire 225-square board in mixed batch sizes to verify capacities.
	while (cursor > 1) {
		single->undo();
		batched->undo();
		--cursor;
	}
	single->undo();
	batched->undo();
	cursor = 0;
	for (int sqIdx = 0; sqIdx < 225; ++sqIdx) {
		const int sq = perm[sqIdx];
		single->move(*w, sqIdx & 1, sq % 15, sq / 15);
		single->finish(*w);
		batched->move(*w, sqIdx & 1, sq % 15, sq / 15);
		if ((sqIdx % 3) == 2 || sqIdx == 224) {
			batched->finish(*w);
			if (sqIdx == 44 || sqIdx == 134 || sqIdx == 224)
				verifyEqual(("full-board-" + std::to_string(sqIdx)).c_str());
		}
	}
}

} // namespace

int main() {
	try {
		const char* name = act::isaName();
		check(name && name[0] != '\0', "backend::isaName() must be non-empty");
		testZeroAndImpulseEdges();
		testMulhi16MinMinBoundary();
		testAccumConvFeatureBoundary(8191, "conv fast-path upper boundary f=8191");
		testAccumConvFeatureBoundary(8192, "conv fallback bit-13 boundary f=8192");
		testAccumConvFeatureBoundary(16384, "conv fallback wrap boundary f=16384");
		testAccumConvFeatureBoundary(32767, "conv fallback INT16_MAX boundary f=32767");
		runFixture(0x1122334455667788ULL, false, "realistic-random");
		runFixture(0x8877665544332211ULL, true, "extreme-signed-saturation");
		testBatchedAccumulatorEquivalence();
		std::cout << "NNUE backend [" << name << "] matches scalar oracle bit-for-bit across all 7 operators\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
