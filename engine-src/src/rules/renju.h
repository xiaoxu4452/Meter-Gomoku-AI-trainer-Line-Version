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

#include <array>
#include <cstdint>
#include <cstring>
#include <utility>

namespace RenjuDetail {

constexpr uint8_t whiteLineWeight(Eval::LinePattern pattern) noexcept {
	switch (Eval::lineThreat(pattern)) {
	case TH3:
		return 1;
	case T4:
		return 5;
	case TH4:
		return 10;
	case T5:
		return 41;
	default:
		return 0;
	}
}

// Additive threat encoding for Renju NNUE-mode make_move_impl<Rule::Renju, false>
// and RenjuRule's StoneProbe.
//
// For Renju Black (low 16 bits): {TH3=1, T4=5, TH4=21, OL/DF4=42, T5=200}.
//   - Max without T5: 4*42 = 168 < 200  => sum >= 200 iff T5
//   - >= 1 OL/DF4 or >= 2 TH4           => sum >= 42 -> Forbid
//   - 1 TH4 + >=1 T4 (26..36) or >=2 TH3 (23..24) -> Forbid; 1 TH4 + <=1 TH3 (21..22) -> TH4
//   - 0 TH4: >=2 T4 (10..20) or 1 T4 + >=2 TH3 (7..8) or >=2 TH3 (2..4) -> Forbid
//            1 T4 + 1 TH3 (6) -> T4H3, 1 T4 (5) -> T4, 1 TH3 (1) -> TH3, 0 -> TNone
// For Renju White (high 16 bits): exact Freestyle weights via WHITE_SUM_TO_FTYPE.
constexpr uint16_t blackLineWeight(Eval::LinePattern pattern) noexcept {
	switch (pattern) {
	case Eval::L_OPEN_THREE_SPLIT:
	case Eval::L_OPEN_THREE_STRAIGHT:
		return 1;
	case Eval::L_BLOCK_FOUR:
		return 5;
	case Eval::L_OPEN_FOUR:
		return 21;
	case Eval::L_DOUBLE_FOUR:
	case Eval::L_OVERLINE:
		return 42;
	case Eval::L_FIVE:
		return 200;
	default:
		return 0;
	}
}

alignas(64) inline constexpr std::array<uint32_t, 256> LINE_PAIR_THREAT_RENJU = []() {
	std::array<uint32_t, 256> tbl{};
	for (int b = 0; b < 256; ++b) {
		const uint32_t w1 = blackLineWeight(static_cast<Eval::LinePattern>(b & 0xF));
		const uint32_t w2 = whiteLineWeight(static_cast<Eval::LinePattern>(b >> 4));
		tbl[b] = w1 | (w2 << 16);
	}
	return tbl;
}();

alignas(64) inline constexpr std::array<FType, 201> RENJU_BLACK_SUM_TO_FTYPE = []() {
	std::array<FType, 201> tbl{};
	for (int sum = 0; sum <= 200; ++sum) {
		if (sum >= 200)
			tbl[sum] = T5;
		else if (sum >= 23)
			tbl[sum] = Forbid;
		else if (sum >= 21)
			tbl[sum] = TH4;
		else if (sum >= 7)
			tbl[sum] = Forbid;
		else if (sum == 6)
			tbl[sum] = T4H3;
		else if (sum == 5)
			tbl[sum] = T4;
		else if (sum >= 2)
			tbl[sum] = Forbid;
		else if (sum == 1)
			tbl[sum] = TH3;
		else
			tbl[sum] = TNone;
	}
	return tbl;
}();

alignas(64) inline constexpr std::array<FType, 165> RENJU_WHITE_SUM_TO_FTYPE = []() {
	std::array<FType, 165> tbl{};
	for (int sum = 0; sum < 165; ++sum) {
		if (sum >= 41)
			tbl[sum] = T5;
		else if (sum >= 10)
			tbl[sum] = TH4;
		else if (sum >= 6)
			tbl[sum] = T4H3;
		else if (sum == 5)
			tbl[sum] = T4;
		else if (sum >= 2)
			tbl[sum] = TDH3;
		else if (sum == 1)
			tbl[sum] = TH3;
		else
			tbl[sum] = TNone;
	}
	return tbl;
}();

static_assert(
	[]() {
		for (int a = 0; a < Eval::LINE_PATTERN_NB; ++a)
			for (int b = a; b < Eval::LINE_PATTERN_NB; ++b)
				for (int c = b; c < Eval::LINE_PATTERN_NB; ++c)
					for (int d = c; d < Eval::LINE_PATTERN_NB; ++d) {
						const Eval::LinePattern pats[4] = {
							static_cast<Eval::LinePattern>(a), static_cast<Eval::LinePattern>(b),
							static_cast<Eval::LinePattern>(c), static_cast<Eval::LinePattern>(d)};
						int c5 = 0, col = 0, cf4 = 0, c4 = 0, c3 = 0;
						for (Eval::LinePattern p : pats) {
							if (p == Eval::L_FIVE)
								++c5;
							else if (p == Eval::L_OVERLINE || p == Eval::L_DOUBLE_FOUR)
								++col;
							else if (p == Eval::L_OPEN_FOUR) {
								++cf4;
								++c4;
							} else if (p == Eval::L_BLOCK_FOUR)
								++c4;
							else if (p == Eval::L_OPEN_THREE_STRAIGHT || p == Eval::L_OPEN_THREE_SPLIT)
								++c3;
						}
						FType expectedBlack = TNone;
						if (c5)
							expectedBlack = T5;
						else if (col || c4 >= 2 || c3 >= 2)
							expectedBlack = Forbid;
						else if (cf4)
							expectedBlack = TH4;
						else if (c4 && c3)
							expectedBlack = T4H3;
						else if (c4)
							expectedBlack = T4;
						else if (c3)
							expectedBlack = TH3;

						const uint32_t sum = LINE_PAIR_THREAT_RENJU[a] + LINE_PAIR_THREAT_RENJU[b] +
											 LINE_PAIR_THREAT_RENJU[c] + LINE_PAIR_THREAT_RENJU[d];
						const uint32_t bSum = sum & 0xFFFFu;
						const FType actualBlack = RENJU_BLACK_SUM_TO_FTYPE[bSum < 200u ? bSum : 200u];
						if (actualBlack != expectedBlack)
							return false;

						// Verify exact bijection for masked TH4 (L_OPEN_FOUR + >=2 F3, no OL/DF4/B4/F5)
						// and masked T4H3 (L_BLOCK_FOUR + >=2 F3, no OL/DF4/F4/F5) candidates.
						const bool expectMaskedTH4 = (c5 == 0 && col == 0 && cf4 == 1 && c4 == 1 && c3 >= 2);
						const bool expectMaskedT4H3 = (c5 == 0 && col == 0 && cf4 == 0 && c4 == 1 && c3 >= 2);
						if ((bSum == 23u || bSum == 24u) != expectMaskedTH4)
							return false;
						if ((bSum == 7u || bSum == 8u) != expectMaskedT4H3)
							return false;

						int w5 = 0, wh4 = 0, w4 = 0, w3 = 0;
						for (Eval::LinePattern p : pats) {
							const FType lt = Eval::lineThreat(p);
							if (lt == T5)
								++w5;
							else if (lt == TH4)
								++wh4;
							else if (lt == T4)
								++w4;
							else if (lt == TH3)
								++w3;
						}
						FType expectedWhite = TNone;
						if (w5)
							expectedWhite = T5;
						else if (wh4 || w4 >= 2)
							expectedWhite = TH4;
						else if (w4 && w3)
							expectedWhite = T4H3;
						else if (w4)
							expectedWhite = T4;
						else if (w3 >= 2)
							expectedWhite = TDH3;
						else if (w3)
							expectedWhite = TH3;

						const uint32_t wSum = (LINE_PAIR_THREAT_RENJU[a << 4] + LINE_PAIR_THREAT_RENJU[b << 4] +
											   LINE_PAIR_THREAT_RENJU[c << 4] + LINE_PAIR_THREAT_RENJU[d << 4]) >>
											  16;
						if (wSum >= RENJU_WHITE_SUM_TO_FTYPE.size() || RENJU_WHITE_SUM_TO_FTYPE[wSum] != expectedWhite)
							return false;
					}
		return true;
	}(),
	"LINE_PAIR_THREAT_RENJU tables must match Renju Black and White classifications for every 4-line tuple");

} // namespace RenjuDetail

// Self-contained Renju rule plugin.
// Isolates recursive forbidden-move detection, masked-threat validation,
// White forbidden-point kills / zugzwang wins, and Renju tactical defence
// generation away from Position, MovePicker, and Worker::search.
// All inline hooks short-circuit immediately when pos.rule() != Rule::Renju,
// preserving zero functional or runtime impact on Freestyle and Standard.
struct RenjuRule {
	struct SearchGuards {
		bool blockStaticPruning = false;
		bool blockReductionAndLmp = false;
		int minWinOffset = 2;
	};

	static inline std::pair<FType, FType> classifyThreatsFast(uint32_t packedLines) noexcept {
		const uint32_t sum = RenjuDetail::LINE_PAIR_THREAT_RENJU[packedLines & 0xFFu] +
							 RenjuDetail::LINE_PAIR_THREAT_RENJU[(packedLines >> 8) & 0xFFu] +
							 RenjuDetail::LINE_PAIR_THREAT_RENJU[(packedLines >> 16) & 0xFFu] +
							 RenjuDetail::LINE_PAIR_THREAT_RENJU[packedLines >> 24];
		const uint32_t bSum = sum & 0xFFFFu;
		return {RenjuDetail::RENJU_BLACK_SUM_TO_FTYPE[bSum < 200u ? bSum : 200u],
				RenjuDetail::RENJU_WHITE_SUM_TO_FTYPE[sum >> 16]};
	}

	// Returns 1 if `packedLines` is a Renju Black masked-TH4 candidate (1 F4 + >=2 F3),
	// 2 if it is a masked-T4H3 candidate (1 B4 + >=2 F3), or 0 otherwise.
	// Only invoked on the cold path when old or new Black FType is Forbid.
	static inline uint8_t maskedCandKind(uint32_t packedLines) noexcept {
		const uint32_t sum = RenjuDetail::LINE_PAIR_THREAT_RENJU[packedLines & 0xFFu] +
							 RenjuDetail::LINE_PAIR_THREAT_RENJU[(packedLines >> 8) & 0xFFu] +
							 RenjuDetail::LINE_PAIR_THREAT_RENJU[(packedLines >> 16) & 0xFFu] +
							 RenjuDetail::LINE_PAIR_THREAT_RENJU[packedLines >> 24];
		const uint32_t bSum = sum & 0xFFFFu;
		if (bSum == 23u || bSum == 24u)
			return 1;
		if (bSum == 7u || bSum == 8u)
			return 2;
		return 0;
	}

	static inline uint8_t maskedCandKind(const Unit& u) noexcept {
		uint32_t packedLines = 0;
		std::memcpy(&packedLines, u.line, sizeof(packedLines));
		return maskedCandKind(packedLines);
	}

	// Core forbidden-move and masked-threat queries (used by Position).
	static bool isForbidden(const Position& pos, Square sq);
	static int countMaskedTH4(const Position& pos);
	static bool hasMaskedT4H3(const Position& pos);

	// Search & mate-detection hooks (used by search.cpp).
	static int checkMate(const Position& pos, int ply);

	static inline int minWinOffset(const Position& pos) noexcept {
		return (pos.rule() == Rule::Renju && pos.side_to_move() == P2) ? 1 : 2;
	}

	static inline bool needsEmptyWideExpand(const Position& pos, Square excludedMove, int moveCount) noexcept {
		return pos.rule() == Rule::Renju && pos.side_to_move() == P1 && excludedMove == Square::NONE && moveCount == 0;
	}

	static inline bool allowsFourThreeMateShortcut(const Position& pos, Piece us) noexcept {
		return pos.rule() != Rule::Renju || (us == P2 && !pos.st().cntT[Forbid][P1]);
	}

	static inline bool canAssumeNoOwnForcing(const Position& pos, Piece us) noexcept {
		return pos.rule() != Rule::Renju || us != P1 || !pos.st().cntT[Forbid][P1];
	}

	static inline bool isWhiteForbiddenPointKill(const Position& pos, Square sq) {
		return pos.rule() == Rule::Renju && isWhiteForbiddenPointKillImpl(pos, sq);
	}

	static inline Square findWhiteZugzwangWin(const Position& pos) {
		return (pos.rule() == Rule::Renju && pos.side_to_move() == P2) ? findWhiteZugzwangWinImpl(pos) : Square::NONE;
	}

	static inline Square findWhiteForbiddenPointWin(const Position& pos) {
		return pos.rule() == Rule::Renju ? findWhiteForbiddenPointWinImpl(pos) : Square::NONE;
	}

	static inline SearchGuards searchGuards(const Position& pos, int opT) {
		if (pos.rule() != Rule::Renju)
			return {};
		const Piece us = pos.side_to_move();
		const Piece op = ~us;
		const bool opForbidKill = !opT && op == P2 && findWhiteForbiddenPointWinImpl(pos) != Square::NONE;
		const bool zugzwang =
			us == P2 && (pos.gameSize() * pos.gameSize() - pos.cntMove()) <= pos.st().cntT[Forbid][P1] + 1;
		return {opForbidKill || zugzwang, zugzwang, us == P2 ? 1 : 2};
	}

	// Move-generation and tactical-defence hooks (used by move.cpp / search.cpp).
	static inline bool hasForbiddenMoves(const Position& pos) noexcept {
		return pos.rule() == Rule::Renju && pos.side_to_move() == P1;
	}

	static inline bool isWhiteMaskedTH4Defence(const Position& pos, Square move) {
		return pos.rule() == Rule::Renju && pos.side_to_move() == P2 && isWhiteMaskedTH4DefenceImpl(pos, move);
	}

	static inline int collectWhiteMaskedTH4Defences(const Position& pos, Square out[MAX_MOVE]) {
		if (pos.rule() != Rule::Renju || pos.side_to_move() != P2 || pos.st().cntT[TH4][P1] > 0)
			return 0;
		return collectWhiteMaskedTH4DefencesImpl(pos, out);
	}

	static inline int collectFullBoardLegalFallback(const Position& pos, Square ttMove, bool excludeCand,
													Square out[MAX_MOVE]) {
		if (pos.rule() != Rule::Renju || pos.side_to_move() != P1 || pos.full())
			return 0;
		return collectFullBoardLegalFallbackImpl(pos, ttMove, excludeCand, out);
	}

	// Returns -1 when no unneutralized opponent T4H3 exists (fall back to full candidates),
	// otherwise returns the number of unique legal defence moves written to `out`.
	static int collectT4H3Defence(const Position& pos, Square out[MAX_MOVE]);

	// Exposed for targeted unit testing of post-attack counter-four neutralization.
	static bool counterFourNeutralizesT4H3(const Position& pos, Piece attacker, Square attack, Square b4Square);

  private:
	struct StoneProbe;

	static bool hasNoBlackLegalMove(const Position& pos);
	static bool isSoleT5BlockForbidden(const Position& pos);
	static bool counterFourActiveAfterAttack(const Position& pos, Piece attacker, Square b4Square,
											 Square& attackerWinSq);
	static bool validateBlackT4H3(const Position& pos, Square attack, Square b4Square, int f3Dir, uint8_t defenceMask,
								  Square extraOut[3], int& extraCount, bool& neutralizedByCounterFour,
								  bool* usedMaskedFlex4 = nullptr);
	static int collectWhiteRecursiveT4H3Defences(const Position& pos, Square attack, Square b4Square,
												 const int f3Dirs[4], int f3Count, bool isMaskedAttack,
												 bool checkMaskedFlex4, Square out[MAX_MOVE]);
	static int collectCounterActivationDefences(const Position& pos, Piece opponent, Square attack, Square b4Square,
												Square out[MAX_MOVE]);
	static bool isWhiteMaskedTH4DefenceImpl(const Position& pos, Square move);
	static int collectWhiteMaskedTH4DefencesImpl(const Position& pos, Square out[MAX_MOVE]);
	static int collectFullBoardLegalFallbackImpl(const Position& pos, Square ttMove, bool excludeCand,
												 Square out[MAX_MOVE]);
	static Square findWhiteZugzwangWinImpl(const Position& pos);
	static bool isWhiteForbiddenPointKillImpl(const Position& pos, Square sq);
	static Square findWhiteForbiddenPointWinImpl(const Position& pos);
};
