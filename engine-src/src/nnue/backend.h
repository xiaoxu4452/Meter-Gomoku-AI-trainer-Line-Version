// SPDX-License-Identifier: GPL-3.0-only
//
// Copyright (C) 2024-2026 Momoku contributors
//
// This file is part of Momoku.

#pragma once

#include "network.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <tuple>

namespace Momoku::NNUE {

constexpr int BoardDim = 15;
constexpr int OuterBoardDim = BoardDim + 2;
constexpr int BoardCells = BoardDim * BoardDim;
constexpr int OuterCells = OuterBoardDim * OuterBoardDim;

struct alignas(64) ValueSumType {
	static constexpr int NGroup = 3;

	std::array<int32_t, FeatureDim> group[NGroup][NGroup];
};

static_assert(offsetof(ValueSumType, group) % 64 == 0);

constexpr int ValueGroupGrid = ValueSumType::NGroup;
constexpr int ValueGroupSpan = BoardDim / ValueGroupGrid;
constexpr int NumValueGroups = ValueGroupGrid * ValueGroupGrid;
constexpr int GroupCells = ValueGroupSpan * ValueGroupSpan;
constexpr int RayRadius = 5;
constexpr int ConvBoxRadius = RayRadius + 1;
constexpr int ConvBoxSpan = 2 * ConvBoxRadius + 1;

static_assert(BoardDim % ValueGroupGrid == 0);
static_assert(GroupCells <= 32);

inline constexpr std::array<int8_t, BoardDim> GroupIndex15 = {0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2};

// Cells in the 13x13 local delta box reachable by the 3x3 depthwise convolution
// of any cell along the 4 star rays of radius 5 around the move.
inline constexpr auto TouchedConvMask = []() {
	std::array<uint16_t, ConvBoxSpan> mask{};
	for (int ly = 0; ly < ConvBoxSpan; ++ly) {
		const int ry = ly - ConvBoxRadius;
		uint16_t m = 0;
		for (int lx = 0; lx < ConvBoxSpan; ++lx) {
			const int rx = lx - ConvBoxRadius;
			const int ax = rx < 0 ? -rx : rx;
			const int ay = ry < 0 ? -ry : ry;
			const int ad = (rx - ry) < 0 ? (ry - rx) : (rx - ry);
			const int as = (rx + ry) < 0 ? -(rx + ry) : (rx + ry);
			if (ax <= 1 || ay <= 1 || ad <= 2 || as <= 2)
				m |= uint16_t(1u << lx);
		}
		mask[ly] = m;
	}
	return mask;
}();

// Precomputed 25-bit reachability masks per 5x5 value-sum group for every 15x15 move square.
inline constexpr auto TouchedGroupMasks = []() {
	std::array<std::array<uint32_t, NumValueGroups>, BoardCells> tbl{};
	for (int y = 0; y < BoardDim; ++y) {
		for (int x = 0; x < BoardDim; ++x) {
			const int bx0 = x - RayRadius;
			const int by0 = y - RayRadius;
			for (int gi = 0; gi < ValueGroupGrid; ++gi) {
				for (int gj = 0; gj < ValueGroupGrid; ++gj) {
					uint32_t mask = 0;
					for (int dy = 0; dy < ValueGroupSpan; ++dy) {
						const int yi = gi * ValueGroupSpan + 1 + dy;
						const int ly = yi - by0;
						if (ly < 0 || ly >= ConvBoxSpan)
							continue;
						for (int dx = 0; dx < ValueGroupSpan; ++dx) {
							const int xi = gj * ValueGroupSpan + 1 + dx;
							const int lx = xi - bx0;
							if (lx < 0 || lx >= ConvBoxSpan)
								continue;
							if (TouchedConvMask[ly] & (1u << lx))
								mask |= (1u << (dy * ValueGroupSpan + dx));
						}
					}
					tbl[y * BoardDim + x][gi * ValueGroupGrid + gj] = mask;
				}
			}
		}
	}
	return tbl;
}();

inline constexpr auto GroupBitToOuterOff = []() {
	std::array<uint8_t, GroupCells> off{};
	for (int dy = 0; dy < ValueGroupSpan; ++dy)
		for (int dx = 0; dx < ValueGroupSpan; ++dx)
			off[dy * ValueGroupSpan + dx] = static_cast<uint8_t>(dy * OuterBoardDim + dx);
	return off;
}();

inline constexpr auto GroupBaseOuter = []() {
	std::array<int, NumValueGroups> base{};
	for (int gi = 0; gi < ValueGroupGrid; ++gi)
		for (int gj = 0; gj < ValueGroupGrid; ++gj)
			base[gi * ValueGroupGrid + gj] = (gi * ValueGroupSpan + 1) * OuterBoardDim + (gj * ValueGroupSpan + 1);
	return base;
}();

inline constexpr auto InnerToOuter = []() {
	std::array<uint16_t, BoardCells> lut{};
	for (int y = 0; y < BoardDim; ++y)
		for (int x = 0; x < BoardDim; ++x)
			lut[y * BoardDim + x] = static_cast<uint16_t>((y + 1) * OuterBoardDim + (x + 1));
	return lut;
}();

struct MapSumChange {
	uint16_t oldMapIdx;
	uint16_t oldCodebookIdx;
	uint16_t newCodebookIdx;
};

inline void prefetchLine(const void* ptr) noexcept {
#if defined(__GNUC__) || defined(__clang__)
	__builtin_prefetch(ptr, 0, 3);
#else
	(void)ptr;
#endif
}

inline void prefetchFeature(const int16_t* row) noexcept {
	for (size_t offset = 0; offset < FeatureDim * sizeof(*row); offset += 64)
		prefetchLine(reinterpret_cast<const char*>(row) + offset);
}

// Per-ISA operator kernel contract. Exactly one backend_*.cpp implements the
// active Momoku::NNUE::backend namespace at build time (zero dispatch overhead).
// Every backend shares the same mathematical contract and bit-exact IEEE-754
// reduction order as backend::scalar.
namespace backend {

const char* isaName();

void preprocessWeights(Weight& w);

void accumInit(const Weight& w, const std::array<uint32_t, 4>* indexTable, std::array<int16_t, FeatureDim>* mapSum,
			   std::array<int16_t, FeatDWConvDim>* mapConv, ValueSumType& valueSum0);

void accumUpdateMapSum(const Weight& w, int centerNewIdx, const uint16_t centerNewCb[4], const MapSumChange* changes,
					   int firstDiagonal, int changeCount, std::array<int16_t, FeatureDim>* mapSum);

void accumScatterBatch(const Weight& w, const uint16_t changedRows[BoardDim], const uint16_t* oldInner,
					   const uint16_t* newInner, const std::array<int16_t, FeatureDim>* mapSum,
					   std::array<int16_t, FeatDWConvDim>* deltaConv, const ValueSumType& valueSumOld,
					   ValueSumType& valueSumNew);

int accumCommitGroups(const uint32_t groupMasks[NumValueGroups], int newMapConvIdx, const uint16_t* prevOuterTbl,
					  uint16_t* curOuterTbl, std::array<int16_t, FeatDWConvDim>* mapConv,
					  std::array<int16_t, FeatDWConvDim>* deltaConv, ValueSumType& valueSumNew);

std::tuple<float, float, float> evalValueHead(const ValueSumType& valueSum, const Weight::HeadBucket& bucket);

void evalPolicyHead(const ValueSumType& valueSum, const Weight::HeadBucket& bucket,
					const std::array<int16_t, FeatDWConvDim>* mapConv, const uint16_t* curOuterTbl,
					const int* candidates, int count, float* scores);

// Pure C++ scalar reference implementation (linked into backend cross-checks
// and used as the active backend for SCALAR builds).
namespace scalar {

const char* isaName();
void preprocessWeights(Weight& w);
void accumInit(const Weight& w, const std::array<uint32_t, 4>* indexTable, std::array<int16_t, FeatureDim>* mapSum,
			   std::array<int16_t, FeatDWConvDim>* mapConv, ValueSumType& valueSum0);
void accumUpdateMapSum(const Weight& w, int centerNewIdx, const uint16_t centerNewCb[4], const MapSumChange* changes,
					   int firstDiagonal, int changeCount, std::array<int16_t, FeatureDim>* mapSum);
void accumScatterBatch(const Weight& w, const uint16_t changedRows[BoardDim], const uint16_t* oldInner,
					   const uint16_t* newInner, const std::array<int16_t, FeatureDim>* mapSum,
					   std::array<int16_t, FeatDWConvDim>* deltaConv, const ValueSumType& valueSumOld,
					   ValueSumType& valueSumNew);
int accumCommitGroups(const uint32_t groupMasks[NumValueGroups], int newMapConvIdx, const uint16_t* prevOuterTbl,
					  uint16_t* curOuterTbl, std::array<int16_t, FeatDWConvDim>* mapConv,
					  std::array<int16_t, FeatDWConvDim>* deltaConv, ValueSumType& valueSumNew);
std::tuple<float, float, float> evalValueHead(const ValueSumType& valueSum, const Weight::HeadBucket& bucket);
void evalPolicyHead(const ValueSumType& valueSum, const Weight::HeadBucket& bucket,
					const std::array<int16_t, FeatDWConvDim>* mapConv, const uint16_t* curOuterTbl,
					const int* candidates, int count, float* scores);

} // namespace scalar

} // namespace backend
} // namespace Momoku::NNUE
