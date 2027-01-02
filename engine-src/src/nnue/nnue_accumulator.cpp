/*
 *  Rapfi, a Gomoku/Renju playing engine supporting piskvork protocol.
 *  Copyright (C) 2022  Rapfi developers
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "nnue_accumulator.h"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <numeric>

namespace Momoku::NNUE {

/// Init the line-shape codes of all cells for an empty board (version 0).
void Accumulator::initIndexTable() {
	constexpr int length = 11; // length of line shape
	constexpr int half = length / 2;

	auto get_border_encoding = [=](int left, int right) -> uint32_t {
		assert(0 <= left && left <= half);
		assert(0 <= right && right <= half);

		if (left == half && right == half)
			return 0;
		else if (right == half) {
			uint32_t code = 2 * Power3[length];
			int left_dist = half - left;
			for (int i = 1; i < left_dist; i++)
				code += 1 * Power3[length - i];
			return code;
		} else {
			uint32_t code = 1 * Power3[length];
			int left_dist = half - left;
			int right_dist = half - right;
			int right_twos = std::min(left_dist, right_dist);
			int left_twos = std::min(left_dist, right_dist - 1);

			for (int i = 0; i < right_twos; i++)
				code += 2 * Power3[i];
			for (int i = 0; i < left_twos; i++)
				code += 2 * Power3[length - 1 - i];

			for (int i = right_twos; i < right_dist - 1; i++)
				code += 1 * Power3[i];
			for (int i = left_twos; i < left_dist - 1; i++)
				code += 1 * Power3[length - 1 - i];

			return code;
		}
	};

	for (int y = 0; y < boardSize; y++)
		for (int x = 0; x < boardSize; x++) {
			auto& idxs = indexTable[y * boardSize + x];
			int distx0 = std::min(x, half);
			int distx1 = std::min(boardSize - 1 - x, half);
			int disty0 = std::min(y, half);
			int disty1 = std::min(boardSize - 1 - y, half);

			idxs[0] = get_border_encoding(distx0, distx1);
			idxs[1] = get_border_encoding(disty0, disty1);
			idxs[2] = get_border_encoding(std::min(distx0, disty1), std::min(distx1, disty0));
			idxs[3] = get_border_encoding(std::min(distx0, disty0), std::min(distx1, disty1));

			assert(idxs[0] < ShapeNum);
			assert(idxs[1] < ShapeNum);
			assert(idxs[2] < ShapeNum);
			assert(idxs[3] < ShapeNum);
		}
}

Accumulator::Accumulator(const Weight& w) {
	versionChangeNumTable[0] = {cells, outerCells};
	pending[0] = {0, 0, 0};
	deferred[0] = false;
	siblingUsed[0] = false;
	std::iota(versionInnerIndexTable, versionInnerIndexTable + cells, 0);
	std::iota(versionOuterIndexTable, versionOuterIndexTable + outerCells, 0);
	initIndexTable();
	std::memset(deltaConv, 0, sizeof(deltaConv));
	backend::accumInit(w, indexTable, mapSum, mapConv, valueSumTable[0]);
}

void Accumulator::move(const Weight& w, int pieceColor, int x, int y) {
	assert(pieceColor == 0 || pieceColor == 1);
	assert(currentVersion >= 0 && currentVersion < cells);

	// Merge consecutive queued moves into one deferred convolution/pooling batch.
	// Once undo() exposes a deferred prefix again for a sibling continuation,
	// materialize that prefix once so wide sibling loops do not repeat its conv.
	int base = currentVersion;
	if (deferred[currentVersion]) {
		const int ancestor = pending[currentVersion].base;
		const int length = currentVersion - ancestor;
		if (!siblingUsed[currentVersion] && length < maxBatchMoves) {
			siblingUsed[currentVersion] = true;
			base = ancestor;
		} else {
			finish(w);
			base = currentVersion;
		}
	}

	// Copy inner version map to the next ply (outer map is copied only on finish()).
	uint16_t* const inner = versionInnerIndexTable + (currentVersion + 1) * cells;
	std::copy_n(inner - cells, cells, inner);

	const int dPower3 = pieceColor + 1;
	const int boardSizeSub1 = boardSize - 1;
	const int centerInnerIdx = boardSize * y + x;
	const int centerOldIdx = inner[centerInnerIdx];
	const int centerNewIdx = versionChangeNumTable[currentVersion].inner;
	const int firstRayRow = centerNewIdx + 1;

	// Update center cell (x, y) once across all 4 directions.
	uint16_t centerNewCb[4];
	for (int dir = 0; dir < 4; ++dir) {
		const uint32_t oldShape = indexTable[centerOldIdx][dir];
		const uint32_t newShape = oldShape + dPower3 * Power3[5];
		assert(newShape < ShapeNum);
		indexTable[centerNewIdx][dir] = newShape;
		const uint16_t cbIdx = w.mapping_index[dir / 2][newShape];
		centerNewCb[dir] = cbIdx;
		prefetchFeature(w.codebook[dir / 2][cbIdx]);
	}
	inner[centerInnerIdx] = static_cast<uint16_t>(centerNewIdx);

	// Emit axial rays (mappingIdx=0) before diagonal rays (mappingIdx=1) with zero
	// inner bounds checks. Destination row is implicit: firstRayRow + i.
	MapSumChange changeTable[4 * 10];
	int changeCount = 0;
	const int west = std::min(RayRadius, x);
	const int north = std::min(RayRadius, y);
	const int east = std::min(RayRadius, boardSizeSub1 - x);
	const int south = std::min(RayRadius, boardSizeSub1 - y);

	auto updateLine = [&](int dir, int stride, int left, int right) {
		const int mappingIdx = dir / 2;
		const uint16_t* const mapIdxRow = w.mapping_index[mappingIdx];
		const auto* const cbRows = w.codebook[mappingIdx];
		for (int dist = -left; dist <= right; ++dist) {
			if (dist == 0)
				continue;
			const int innerIdx = centerInnerIdx + dist * stride;
			const int oldIdx = inner[innerIdx];
			const int newMapIdx = firstRayRow + changeCount;
			const uint32_t oldShape = indexTable[oldIdx][dir];
			indexTable[newMapIdx] = indexTable[oldIdx];
			const uint32_t newShape = indexTable[newMapIdx][dir] = oldShape + dPower3 * Power3[dist + RayRadius];
			assert(newShape < ShapeNum);

			const uint16_t oldCb = mapIdxRow[oldShape];
			const uint16_t newCb = mapIdxRow[newShape];
			prefetchFeature(cbRows[oldCb]);
			prefetchFeature(cbRows[newCb]);

			inner[innerIdx] = static_cast<uint16_t>(newMapIdx);
			changeTable[changeCount++] = {static_cast<uint16_t>(oldIdx), oldCb, newCb};
		}
	};

	updateLine(0, 1, west, east);
	updateLine(1, boardSize, north, south);
	const int firstDiagonal = changeCount;
	updateLine(2, 1 - boardSize, std::min(west, south), std::min(east, north));
	updateLine(3, 1 + boardSize, std::min(west, north), std::min(east, south));

	backend::accumUpdateMapSum(w, centerNewIdx, centerNewCb, changeTable, firstDiagonal, changeCount, mapSum);

	++currentVersion;
	assert(firstRayRow + changeCount <= 7646);
	versionChangeNumTable[currentVersion] = {static_cast<uint16_t>(firstRayRow + changeCount), 0};
	pending[currentVersion] = {static_cast<uint16_t>(base), static_cast<int8_t>(x), static_cast<int8_t>(y)};
	deferred[currentVersion] = true;
	siblingUsed[currentVersion] = false;
}

void Accumulator::finish(const Weight& w) {
	if (!deferred[currentVersion])
		return;

	const int base = pending[currentVersion].base;
	assert(!deferred[base]);

	// Compute the bitmask union of all changed 4-ray cells and all touched 5x5 conv groups
	// across the deferred batch [base + 1 .. currentVersion].
	static_assert(BoardDim + 2 * RayRadius <= 32);
	uint32_t padded[BoardDim + 2 * RayRadius]{};
	uint32_t mergedMasks[NumValueGroups]{};
	for (int v = base + 1; v <= currentVersion; ++v) {
		const int px = pending[v].x;
		const int py = pending[v].y;
		const uint32_t bit = 1u << px;
		uint32_t* const row = padded + py + RayRadius;
		row[0] |= (bit * 0x7ffu) >> RayRadius;
		for (int d = 1; d <= RayRadius; ++d) {
			const uint32_t mask = bit | (bit >> d) | (bit << d);
			row[-d] |= mask;
			row[d] |= mask;
		}
		const auto& gm = TouchedGroupMasks[py * boardSize + px];
		for (int g = 0; g < NumValueGroups; ++g)
			mergedMasks[g] |= gm[g];
	}

	uint16_t changedRows[BoardDim];
	constexpr uint32_t RowMask = (1u << BoardDim) - 1u;
	for (int y = 0; y < BoardDim; ++y)
		changedRows[y] = static_cast<uint16_t>(padded[y + RayRadius] & RowMask);

	const uint16_t* const oldInner = versionInnerIndexTable + base * cells;
	const uint16_t* const newInner = versionInnerIndexTable + currentVersion * cells;
	backend::accumScatterBatch(w, changedRows, oldInner, newInner, mapSum, deltaConv, valueSumTable[base],
							   valueSumTable[currentVersion]);

	const uint16_t* const prevOuter = versionOuterIndexTable + base * outerCells;
	uint16_t* const curOuter = versionOuterIndexTable + currentVersion * outerCells;
	std::copy_n(prevOuter, outerCells, curOuter);
	const int newMapConvIdx = backend::accumCommitGroups(mergedMasks, versionChangeNumTable[base].outer, prevOuter,
														 curOuter, mapConv, deltaConv, valueSumTable[currentVersion]);
	assert(newMapConvIdx <= 23699);
	versionChangeNumTable[currentVersion].outer = static_cast<uint16_t>(newMapConvIdx);
	deferred[currentVersion] = false;
}

} // namespace Momoku::NNUE
