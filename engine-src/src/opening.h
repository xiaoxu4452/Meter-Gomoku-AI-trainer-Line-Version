// SPDX-License-Identifier: GPL-3.0-only
//
// Copyright (C) 2024-2026 Momoku contributors
//
// This file is part of Momoku.
//
// Momoku is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 3 of the License.
//
// Momoku is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with Momoku. If not, see <https://www.gnu.org/licenses/>.

#pragma once

#include "position.h"

#include <algorithm>
#include <bitset>
#include <vector>

// Opening rule & border-candidate helpers modeled on Rapfi's Opening module:
//   - ply 0 (Swap1): play the canonical 15x15 equilibrium square:
//       * Freestyle / Standard: (c, 1) = (7, 1)
//       * Renju: (c, 2) = (7, 2) (Black forbidden moves shift equilibrium one ring inward)
//   - ply 1+ (all modes): expand border/corner root candidates so White can refute edge openings
//             (e.g. (0, 0), (7, 1), or (7, 2)) instead of being trapped inside CAND_RANGE = 2, and mix the
//             canonical expanded-area hash into the root Zobrist key to isolate TT entries.
//   - ply 1 (when swapable): swap only if at least one full iteration completed with score < 0.
namespace Opening {

constexpr bool isNearBorder(int boardSize, Square sq, int dist) {
	const int x = sq.x();
	const int y = sq.y();
	const int hi = boardSize - 1 - dist;
	return x <= dist || y <= dist || x >= hi || y >= hi;
}

inline Square swap1BalanceMove(int boardSize, Rule rule = Rule::Freestyle) {
	const int c = boardSize / 2;
	if (boardSize >= 13)
		return Square(c, rule == Rule::Renju ? 2 : 1);
	return Square(c, c);
}

inline bool shouldSwap1(const Position& pos, Depth completedDepth, Value completedRootScore) {
	return pos.cntMove() == 1 && completedDepth >= 1 && is_valid(completedRootScore) &&
		   completedRootScore > -VALUE_INFINITE && completedRootScore < VALUE_ZERO;
}

inline void markExpansionBox(std::bitset<BOARD_SIZE>& mask, int boardSize, Square center, int radius) {
	if (radius < 0)
		return;
	const int x1 = std::max(0, center.x() - radius);
	const int y1 = std::max(0, center.y() - radius);
	const int x2 = std::min(boardSize - 1, center.x() + radius);
	const int y2 = std::min(boardSize - 1, center.y() + radius);
	for (int x = x1; x <= x2; ++x) {
		for (int y = y1; y <= y2; ++y)
			mask.set(Square(x, y)._sq);
	}
}

inline void expandBorderCandidates(Position& pos, const std::vector<Square>& seq) {
	const int boardSize = pos.gameSize();
	const Square center(boardSize / 2, boardSize / 2);
	std::bitset<BOARD_SIZE> mask;
	for (Square sq : seq) {
		if (isNearBorder(boardSize, sq, 0)) {
			markExpansionBox(mask, boardSize, sq, 4);
			markExpansionBox(mask, boardSize, center, 1);
		} else if (isNearBorder(boardSize, sq, 2)) {
			markExpansionBox(mask, boardSize, sq, 3);
		} else {
			break;
		}
	}
	pos.apply_candidate_expansion(mask);
}

inline void expandSwap1Candidates(Position& pos, const std::vector<Square>& seq) {
	expandBorderCandidates(pos, seq);
}

} // namespace Opening
