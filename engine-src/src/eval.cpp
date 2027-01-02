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

#include "eval.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <limits>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace Eval {

alignas(64) LinePatternPair LINE_TABLE[LINE_CODE_NB];
alignas(64) LinePatternPair LINE_TABLE_STANDARD[LINE_CODE_11_NB];
alignas(64) LinePatternPair LINE_TABLE_RENJU[LINE_CODE_11_NB];
alignas(64) CombEntry COMB_TABLE[LINE_PATTERN_NB][LINE_PATTERN_NB][LINE_PATTERN_NB][LINE_PATTERN_NB];
alignas(64) CombEntry COMB_TABLE_RENJU_BLACK[LINE_PATTERN_NB][LINE_PATTERN_NB][LINE_PATTERN_NB][LINE_PATTERN_NB];
alignas(64) std::array<Weight, COMB_NB> EMPTY_POINT_WEIGHTS;
alignas(64) std::array<PolicyWeightPair, COMB_NB> POLICY_WEIGHTS;

namespace {

constexpr std::string_view WEIGHT_FILE_MAGIC = "momoku-weight-table-v1";

struct PatternDefinition {
	LinePattern pattern;
	std::string_view shape;
};

// X is the player whose hypothetical stone occupies the centre; '_' is an
// empty cell. Opponent stones and the board wall match neither symbol. A
// direct scan is initialization-only and keeps the complete pattern language
// visible here, instead of hiding priority in an automaton.
constexpr PatternDefinition PATTERN_DEFINITIONS[] = {
	{L_TWO_SPLIT, "X___X"},
	{L_TWO_SPLIT, "_X__X"},
	{L_TWO_SPLIT, "X__X_"},
	{L_TWO_SPLIT, "X_X__"},
	{L_TWO_SPLIT, "_X_X_"},
	{L_TWO_SPLIT, "__X_X"},

	{L_TWO_ADJACENT, "___XX"},
	{L_TWO_ADJACENT, "__XX_"},
	{L_TWO_ADJACENT, "_XX__"},
	{L_TWO_ADJACENT, "XX___"},

	{L_OPEN_TWO_WIDE, "_X__X_"},

	{L_OPEN_TWO_SPLIT, "__X_X_"},
	{L_OPEN_TWO_SPLIT, "_X_X__"},

	{L_OPEN_TWO_ADJACENT, "_XX___"},
	{L_OPEN_TWO_ADJACENT, "__XX__"},
	{L_OPEN_TWO_ADJACENT, "___XX_"},

	{L_THREE_GAPPED, "X_X_X"},
	{L_THREE_GAPPED, "X__XX"},
	{L_THREE_GAPPED, "XX__X"},

	{L_THREE_SPLIT, "_X_XX"},
	{L_THREE_SPLIT, "XX_X_"},
	{L_THREE_SPLIT, "_XX_X"},
	{L_THREE_SPLIT, "X_XX_"},

	{L_THREE_STRAIGHT, "__XXX"},
	{L_THREE_STRAIGHT, "_XXX_"},
	{L_THREE_STRAIGHT, "XXX__"},

	{L_OPEN_THREE_SPLIT, "_X_XX_"},
	{L_OPEN_THREE_SPLIT, "_XX_X_"},

	{L_OPEN_THREE_STRAIGHT, "__XXX_"},
	{L_OPEN_THREE_STRAIGHT, "_XXX__"},

	{L_BLOCK_FOUR, "XXXX_"},
	{L_BLOCK_FOUR, "XXX_X"},
	{L_BLOCK_FOUR, "XX_XX"},
	{L_BLOCK_FOUR, "X_XXX"},
	{L_BLOCK_FOUR, "_XXXX"},

	{L_OPEN_FOUR, "_XXXX_"},
	{L_FIVE, "XXXXX"},

	{L_DOUBLE_FOUR, "XXX_X_XXX"},
	{L_DOUBLE_FOUR, "XX_XXX_XX"},
	{L_OVERLINE, "XXXXXX"},
};

constexpr std::array<int, LINE_PATTERN_NB> DEFAULT_LINE_WEIGHTS{
	0, 3, 4, 5, 6, 7, 14, 16, 19, 32, 38, 60, 100, 100, 100, 100,
};

std::array<Weight, COMB_NB> DEFAULT_EMPTY_POINT_WEIGHTS{};
std::array<PolicyWeightPair, COMB_NB> DEFAULT_POLICY_WEIGHTS{};
alignas(64) std::array<std::array<uint8_t, SIDE_NUM>, LINE_CODE_NB> LINE_DEFENCE_TABLE{};
alignas(64) std::array<std::array<uint8_t, SIDE_NUM>, LINE_CODE_11_NB> LINE_DEFENCE_TABLE_STANDARD{};
alignas(64) std::array<std::array<uint8_t, SIDE_NUM>, LINE_CODE_11_NB> LINE_DEFENCE_TABLE_RENJU{};

constexpr uint16_t compactLineCode(uint64_t code) {
	return static_cast<uint16_t>(((code >> 2) & 0xFF00ULL) | (code & 0x00FFULL));
}

constexpr bool matches(const std::array<PieceCode, 9>& line, PieceCode self, std::string_view shape, int offset) {
	for (size_t i = 0; i < shape.size(); ++i) {
		const PieceCode expected = shape[i] == 'X' ? self : C_Empty;
		if (line[offset + i] != expected)
			return false;
	}
	return true;
}

LinePattern classifyLine(const std::array<PieceCode, 9>& line, PieceCode self) {
	LinePattern result = L_NONE;
	for (const PatternDefinition& definition : PATTERN_DEFINITIONS) {
		for (int offset = 0; offset + static_cast<int>(definition.shape.size()) <= static_cast<int>(line.size());
			 ++offset) {
			if (matches(line, self, definition.shape, offset) && definition.pattern > result)
				result = definition.pattern;
		}
	}
	return result;
}

FType classifyComb(LinePattern a, LinePattern b, LinePattern c, LinePattern d) {
	int count[FTYPE_NUM]{};
	++count[lineThreat(a)];
	++count[lineThreat(b)];
	++count[lineThreat(c)];
	++count[lineThreat(d)];

	if (count[T5])
		return T5;
	if (count[TH4] || count[T4] >= 2)
		return TH4;
	if (count[T4] && count[TH3])
		return T4H3;
	if (count[T4])
		return T4;
	if (count[TH3] >= 2)
		return TDH3;
	if (count[TH3])
		return TH3;
	return TNone;
}

FType classifyCombRenjuBlack(LinePattern a, LinePattern b, LinePattern c, LinePattern d) {
	const LinePattern pats[4] = {a, b, c, d};
	int cntFive = 0;
	int cntOverline = 0;
	int cntFour = 0;
	int cntOpenFour = 0;
	int cntOpenThree = 0;
	for (LinePattern p : pats) {
		switch (p) {
		case L_FIVE:
			++cntFive;
			break;
		case L_OVERLINE:
		case L_DOUBLE_FOUR:
			++cntOverline;
			break;
		case L_OPEN_FOUR:
			++cntOpenFour;
			++cntFour;
			break;
		case L_BLOCK_FOUR:
			++cntFour;
			break;
		case L_OPEN_THREE_STRAIGHT:
		case L_OPEN_THREE_SPLIT:
			++cntOpenThree;
			break;
		default:
			break;
		}
	}

	// In Renju, an exact five overrides every forbidden condition (overline,
	// double-four, double-three) on perpendicular lines.
	if (cntFive >= 1)
		return T5;
	if (cntOverline >= 1 || cntFour >= 2 || cntOpenThree >= 2)
		return Forbid;
	if (cntOpenFour >= 1)
		return TH4;
	if (cntFour == 1 && cntOpenThree == 1)
		return T4H3;
	if (cntFour == 1)
		return T4;
	if (cntOpenThree == 1)
		return TH3;
	return TNone;
}

void sortFour(int& a, int& b, int& c, int& d) {
	if (a > b)
		std::swap(a, b);
	if (c > d)
		std::swap(c, d);
	if (a > c)
		std::swap(a, c);
	if (b > d)
		std::swap(b, d);
	if (b > c)
		std::swap(b, c);
}

void initializeLineTable() {
	for (int code = 0; code < LINE_CODE_NB; ++code) {
		std::array<PieceCode, 9> line{};
		for (int i = 0; i < 4; ++i)
			line[i] = static_cast<PieceCode>((code >> (2 * i)) & 0b11);
		for (int i = 4; i < 8; ++i)
			line[i + 1] = static_cast<PieceCode>((code >> (2 * i)) & 0b11);

		line[4] = C_P1;
		LINE_TABLE[code].p1 = classifyLine(line, C_P1);
		line[4] = C_P2;
		LINE_TABLE[code].p2 = classifyLine(line, C_P2);
	}
}

void initializeLineDefenceTable() {
	// LINE_TABLE must be complete first: every probe is just the original
	// eight-neighbour code with one empty cell replaced by a defender stone.
	for (uint32_t code = 0; code < LINE_CODE_NB; ++code) {
		for (Piece attacker : {P1, P2}) {
			if (lineThreat(LINE_TABLE[code][attacker]) < TH3)
				continue;

			const uint32_t defender = static_cast<uint32_t>((~attacker) + 1);
			uint8_t mask = 0;
			for (int bit = 0; bit < 8; ++bit) {
				const int shift = 2 * bit;
				if (((code >> shift) & 0b11U) != C_Empty)
					continue;

				const uint32_t defendedCode = code | (defender << shift);
				if (lineThreat(LINE_TABLE[defendedCode][attacker]) < TH3)
					mask |= static_cast<uint8_t>(1U << bit);
			}
			LINE_DEFENCE_TABLE[code][attacker] = mask;
		}
	}
}

// Inverse of Eval::detail::denseHalfCode11: reconstruct the unique 10-bit half-line
// encoding for a dense half index in [0, DENSE_HALF_11_NB).
template <bool NearAtLowBits> uint32_t rawHalfFromDense11(int code) {
	int visibleLen = 0;
	int blockSize = 1;
	while (code >= blockSize) {
		code -= blockSize;
		blockSize *= 3;
		++visibleLen;
	}
	assert(visibleLen <= HALF_LINE_LEN_11);

	uint32_t half = 0x3FFu; // wall (C_Invalid = 0b11) beyond visibleLen
	for (int k = 0; k < visibleLen; ++k, code /= 3) {
		const uint32_t cell = static_cast<uint32_t>(code % 3);
		const int shift = NearAtLowBits ? (2 * k) : (2 * (HALF_LINE_LEN_11 - 1 - k));
		half = (half & ~(0b11u << shift)) | (cell << shift);
	}
	return half;
}

// Exact-5 (Standard) 11-cell line classifier via memoized DP (matching Rapfi's
// standard pattern semantics):
//   - realLen >= 6 -> overline (S_OL -> projected to L_NONE: neither a win nor a threat)
//   - realLen == 5 -> exact five (S_F5 -> L_FIVE)
//   - fullLen <  5 -> dead (S_DEAD -> L_NONE)
//   - otherwise classify recursively by placing one more self stone at each empty
//     cell inside the unblocked span [start, end].
enum StdColor : uint8_t { SC_SELF = 0, SC_OPPO = 1, SC_EMPT = 2 };
enum StdPat : uint8_t {
	SP_DEAD = 0,
	SP_B2,
	SP_F2,
	SP_F2A,
	SP_F2B,
	SP_B3,
	SP_F3,
	SP_F3S,
	SP_B4,
	SP_F4,
	SP_F5,
	SP_DF4,
	SP_OL,
	SP_NB,
	SP_NIL = 0xFF
};

constexpr int LINE_LEN_11 = 2 * HALF_LINE_LEN_11 + 1;
constexpr size_t POW3_11 = 177147;

std::tuple<int, int, int, int> countLine11(const std::array<StdColor, LINE_LEN_11>& line) {
	constexpr int Mid = HALF_LINE_LEN_11;
	int realLen = 1;
	int fullLen = 1;
	int realInc = 1;
	int start = Mid;
	int end = Mid;

	for (int i = Mid - 1; i >= 0; --i) {
		if (line[i] == SC_SELF)
			realLen += realInc;
		else if (line[i] == SC_OPPO)
			break;
		else
			realInc = 0;
		++fullLen;
		start = i;
	}

	realInc = 1;
	for (int i = Mid + 1; i < LINE_LEN_11; ++i) {
		if (line[i] == SC_SELF)
			realLen += realInc;
		else if (line[i] == SC_OPPO)
			break;
		else
			realInc = 0;
		++fullLen;
		end = i;
	}
	return {realLen, fullLen, start, end};
}

std::array<StdColor, LINE_LEN_11> shiftLine11(const std::array<StdColor, LINE_LEN_11>& line, int center) {
	std::array<StdColor, LINE_LEN_11> shifted{};
	for (int j = 0; j < LINE_LEN_11; ++j) {
		const int idx = j + center - HALF_LINE_LEN_11;
		shifted[j] = (idx >= 0 && idx < LINE_LEN_11) ? line[idx] : SC_OPPO;
	}
	return shifted;
}

StdPat classifyStandardDP(std::vector<uint8_t>& memo, const std::array<StdColor, LINE_LEN_11>& line) {
	uint32_t key = 0;
	for (int i = 0; i < LINE_LEN_11; ++i)
		key = key * 3u + static_cast<uint32_t>(line[i]);
	if (memo[key] != SP_NIL)
		return static_cast<StdPat>(memo[key]);

	const auto [realLen, fullLen, start, end] = countLine11(line);
	StdPat pat = SP_DEAD;
	if (realLen >= 6) {
		pat = SP_OL;
	} else if (realLen == 5) {
		pat = SP_F5;
	} else if (fullLen < 5) {
		pat = SP_DEAD;
	} else {
		int cnt[SP_NB]{};
		for (int i = start; i <= end; ++i) {
			if (line[i] != SC_EMPT)
				continue;
			auto shifted = shiftLine11(line, i);
			shifted[HALF_LINE_LEN_11] = SC_SELF;
			++cnt[classifyStandardDP(memo, shifted)];
		}

		if (cnt[SP_F5] >= 2)
			pat = SP_F4;
		else if (cnt[SP_F5] == 1)
			pat = SP_B4;
		else if (cnt[SP_F4] >= 2)
			pat = SP_F3S;
		else if (cnt[SP_F4] == 1)
			pat = SP_F3;
		else if (cnt[SP_B4] >= 1)
			pat = SP_B3;
		else if (cnt[SP_F3S] + cnt[SP_F3] >= 4)
			pat = SP_F2B;
		else if (cnt[SP_F3S] + cnt[SP_F3] >= 3)
			pat = SP_F2A;
		else if (cnt[SP_F3S] + cnt[SP_F3] >= 1)
			pat = SP_F2;
		else if (cnt[SP_B3] >= 1)
			pat = SP_B2;
	}

	memo[key] = static_cast<uint8_t>(pat);
	return pat;
}

// Renju Black 11-cell DP (matching Rapfi's getPattern<RENJU, BLACK>):
//   - realLen >= 6 -> SP_OL (forbidden overline)
//   - realLen == 5 -> SP_F5 (exact five, wins and overrides forbidden)
//   - >= 2 F5 points with span < 5 -> SP_DF4 (in-line double-four, forbidden;
//     treated like SP_OL by parent DP states so it never upgrades a two-stone
//     line into an open three, while remaining distinguishable from realLen>=6
//     for White four-defence generation).
StdPat classifyRenjuBlackDP(std::vector<uint8_t>& memo, const std::array<StdColor, LINE_LEN_11>& line) {
	uint32_t key = 0;
	for (int i = 0; i < LINE_LEN_11; ++i)
		key = key * 3u + static_cast<uint32_t>(line[i]);
	if (memo[key] != SP_NIL)
		return static_cast<StdPat>(memo[key]);

	const auto [realLen, fullLen, start, end] = countLine11(line);
	StdPat pat = SP_DEAD;
	if (realLen >= 6) {
		pat = SP_OL;
	} else if (realLen == 5) {
		pat = SP_F5;
	} else if (fullLen < 5) {
		pat = SP_DEAD;
	} else {
		int cnt[SP_NB]{};
		int f5Idx[2]{};
		for (int i = start; i <= end; ++i) {
			if (line[i] != SC_EMPT)
				continue;
			auto shifted = shiftLine11(line, i);
			shifted[HALF_LINE_LEN_11] = SC_SELF;
			const StdPat slp = classifyRenjuBlackDP(memo, shifted);
			if (slp == SP_F5 && cnt[SP_F5] < 2)
				f5Idx[cnt[SP_F5]] = i;
			++cnt[slp];
		}

		if (cnt[SP_F5] >= 2) {
			// Two exact-5 completions spaced < 5 apart form an in-line double-four
			// (e.g. X_XX*XX_X, XXX_*_XXX), which is forbidden for Renju Black.
			pat = (cnt[SP_F5] >= 3 || (f5Idx[1] - f5Idx[0] < 5)) ? SP_DF4 : SP_F4;
		} else if (cnt[SP_F5] == 1) {
			pat = SP_B4;
		} else if (cnt[SP_F4] >= 2) {
			pat = SP_F3S;
		} else if (cnt[SP_F4] == 1) {
			pat = SP_F3;
		} else if (cnt[SP_B4] >= 1) {
			pat = SP_B3;
		} else if (cnt[SP_F3S] + cnt[SP_F3] >= 4) {
			pat = SP_F2B;
		} else if (cnt[SP_F3S] + cnt[SP_F3] >= 3) {
			pat = SP_F2A;
		} else if (cnt[SP_F3S] + cnt[SP_F3] >= 1) {
			pat = SP_F2;
		} else if (cnt[SP_B3] >= 1) {
			pat = SP_B2;
		}
	}

	memo[key] = static_cast<uint8_t>(pat);
	return pat;
}

// Renju White 11-cell Freestyle DP (matching Rapfi's getPattern<RENJU, WHITE>):
// White wins with 5 or more in a row and has no forbidden moves.
StdPat classifyFreestyle11DP(std::vector<uint8_t>& memo, const std::array<StdColor, LINE_LEN_11>& line) {
	uint32_t key = 0;
	for (int i = 0; i < LINE_LEN_11; ++i)
		key = key * 3u + static_cast<uint32_t>(line[i]);
	if (memo[key] != SP_NIL)
		return static_cast<StdPat>(memo[key]);

	const auto [realLen, fullLen, start, end] = countLine11(line);
	StdPat pat = SP_DEAD;
	if (realLen >= 5) {
		pat = SP_F5;
	} else if (fullLen < 5) {
		pat = SP_DEAD;
	} else {
		int cnt[SP_NB]{};
		for (int i = start; i <= end; ++i) {
			if (line[i] != SC_EMPT)
				continue;
			auto shifted = shiftLine11(line, i);
			shifted[HALF_LINE_LEN_11] = SC_SELF;
			++cnt[classifyFreestyle11DP(memo, shifted)];
		}

		if (cnt[SP_F5] >= 2)
			pat = SP_F4;
		else if (cnt[SP_F5] == 1)
			pat = SP_B4;
		else if (cnt[SP_F4] >= 2)
			pat = SP_F3S;
		else if (cnt[SP_F4] == 1)
			pat = SP_F3;
		else if (cnt[SP_B4] >= 1)
			pat = SP_B3;
		else if (cnt[SP_F3S] + cnt[SP_F3] >= 4)
			pat = SP_F2B;
		else if (cnt[SP_F3S] + cnt[SP_F3] >= 3)
			pat = SP_F2A;
		else if (cnt[SP_F3S] + cnt[SP_F3] >= 1)
			pat = SP_F2;
		else if (cnt[SP_B3] >= 1)
			pat = SP_B2;
	}

	memo[key] = static_cast<uint8_t>(pat);
	return pat;
}

constexpr LinePattern projectRenjuPattern(StdPat pat) {
	switch (pat) {
	case SP_OL:
		return L_OVERLINE;
	case SP_DF4:
		return L_DOUBLE_FOUR;
	case SP_F5:
		return L_FIVE;
	case SP_F4:
		return L_OPEN_FOUR;
	case SP_B4:
		return L_BLOCK_FOUR;
	case SP_F3S:
		return L_OPEN_THREE_STRAIGHT;
	case SP_F3:
		return L_OPEN_THREE_SPLIT;
	case SP_B3:
		return L_THREE_STRAIGHT;
	case SP_F2B:
		return L_OPEN_TWO_ADJACENT;
	case SP_F2A:
		return L_OPEN_TWO_SPLIT;
	case SP_F2:
		return L_OPEN_TWO_WIDE;
	case SP_B2:
		return L_TWO_ADJACENT;
	default:
		return L_NONE;
	}
}

constexpr bool isRenjuLineThreat(LinePattern pattern, Piece attacker) {
	if (attacker == P1 && (pattern == L_OVERLINE || pattern == L_DOUBLE_FOUR))
		return false;
	return lineThreat(pattern) >= TH3;
}

constexpr LinePattern projectStandardPattern(StdPat pat) {
	switch (pat) {
	case SP_OL:
		// In Standard Gomoku an overline neither wins nor creates any threat.
		return L_NONE;
	case SP_F5:
		return L_FIVE;
	case SP_F4:
		return L_OPEN_FOUR;
	case SP_B4:
		return L_BLOCK_FOUR;
	case SP_F3S:
		return L_OPEN_THREE_STRAIGHT;
	case SP_F3:
		return L_OPEN_THREE_SPLIT;
	case SP_B3:
		return L_THREE_STRAIGHT;
	case SP_F2B:
		return L_OPEN_TWO_ADJACENT;
	case SP_F2A:
		return L_OPEN_TWO_SPLIT;
	case SP_F2:
		return L_OPEN_TWO_WIDE;
	case SP_B2:
		return L_TWO_ADJACENT;
	default:
		return L_NONE;
	}
}

void initializeStandardLineTables() {
	std::vector<uint8_t> memo(POW3_11, SP_NIL);

	auto decodeRelative = [](uint64_t windowCode, PieceCode self) {
		std::array<StdColor, LINE_LEN_11> line{};
		for (int i = 0; i < LINE_LEN_11; ++i) {
			if (i == HALF_LINE_LEN_11) {
				line[i] = SC_SELF;
			} else {
				const PieceCode cell = static_cast<PieceCode>((windowCode >> (2 * i)) & 0b11ULL);
				line[i] = (cell == C_Empty) ? SC_EMPT : (cell == self ? SC_SELF : SC_OPPO);
			}
		}
		return line;
	};

	for (int lo = 0; lo < DENSE_HALF_11_NB; ++lo) {
		const uint64_t loHalf = rawHalfFromDense11<false>(lo);
		for (int hi = 0; hi < DENSE_HALF_11_NB; ++hi) {
			const uint64_t hiHalf = rawHalfFromDense11<true>(hi);
			const uint64_t windowCode = loHalf | (hiHalf << (2 * (HALF_LINE_LEN_11 + 1)));
			const uint32_t idx = static_cast<uint32_t>(lo) * DENSE_HALF_11_NB + static_cast<uint32_t>(hi);
			assert(idx == denseLineIndex11(windowCode));

			LINE_TABLE_STANDARD[idx].p1 =
				projectStandardPattern(classifyStandardDP(memo, decodeRelative(windowCode, C_P1)));
			LINE_TABLE_STANDARD[idx].p2 =
				projectStandardPattern(classifyStandardDP(memo, decodeRelative(windowCode, C_P2)));
		}
	}

	// Build exact-5 Standard defence masks: probe every empty neighbour cell and
	// mark those where a defender stone drops the attacker's threat below TH3.
	for (int lo = 0; lo < DENSE_HALF_11_NB; ++lo) {
		const uint64_t loHalf = rawHalfFromDense11<false>(lo);
		for (int hi = 0; hi < DENSE_HALF_11_NB; ++hi) {
			const uint64_t hiHalf = rawHalfFromDense11<true>(hi);
			const uint64_t windowCode = loHalf | (hiHalf << (2 * (HALF_LINE_LEN_11 + 1)));
			const uint32_t idx = static_cast<uint32_t>(lo) * DENSE_HALF_11_NB + static_cast<uint32_t>(hi);

			for (Piece attacker : {P1, P2}) {
				if (lineThreat(LINE_TABLE_STANDARD[idx][attacker]) < TH3)
					continue;

				const uint64_t defender = static_cast<uint64_t>((~attacker) + 1);
				uint32_t rawMask = 0;
				for (int bit = 0; bit < 2 * HALF_LINE_LEN_11; ++bit) {
					const int slot = bit < HALF_LINE_LEN_11 ? bit : bit + 1;
					const int shift = 2 * slot;
					if (((windowCode >> shift) & 0b11ULL) != C_Empty)
						continue;

					const uint64_t defendedCode = windowCode | (defender << shift);
					if (lineThreat(LINE_TABLE_STANDARD[denseLineIndex11(defendedCode)][attacker]) < TH3)
						rawMask |= 1u << bit;
				}
				// Outer ±5 defender stones can never weaken an exact-5 threat; shift to
				// the centered eight-neighbour layout (-4..-1, +1..+4).
				assert((rawMask & ~0x1FEu) == 0);
				LINE_DEFENCE_TABLE_STANDARD[idx][attacker] = static_cast<uint8_t>((rawMask >> 1) & 0xFFu);
			}
		}
	}
}

void initializeRenjuLineTables() {
	std::vector<uint8_t> memoBlack(POW3_11, SP_NIL);
	std::vector<uint8_t> memoWhite(POW3_11, SP_NIL);

	auto decodeRelative = [](uint64_t windowCode, PieceCode self) {
		std::array<StdColor, LINE_LEN_11> line{};
		for (int i = 0; i < LINE_LEN_11; ++i) {
			if (i == HALF_LINE_LEN_11) {
				line[i] = SC_SELF;
			} else {
				const PieceCode cell = static_cast<PieceCode>((windowCode >> (2 * i)) & 0b11ULL);
				line[i] = (cell == C_Empty) ? SC_EMPT : (cell == self ? SC_SELF : SC_OPPO);
			}
		}
		return line;
	};

	for (int lo = 0; lo < DENSE_HALF_11_NB; ++lo) {
		const uint64_t loHalf = rawHalfFromDense11<false>(lo);
		for (int hi = 0; hi < DENSE_HALF_11_NB; ++hi) {
			const uint64_t hiHalf = rawHalfFromDense11<true>(hi);
			const uint64_t windowCode = loHalf | (hiHalf << (2 * (HALF_LINE_LEN_11 + 1)));
			const uint32_t idx = static_cast<uint32_t>(lo) * DENSE_HALF_11_NB + static_cast<uint32_t>(hi);
			assert(idx == denseLineIndex11(windowCode));

			LINE_TABLE_RENJU[idx].p1 =
				projectRenjuPattern(classifyRenjuBlackDP(memoBlack, decodeRelative(windowCode, C_P1)));
			LINE_TABLE_RENJU[idx].p2 =
				projectRenjuPattern(classifyFreestyle11DP(memoWhite, decodeRelative(windowCode, C_P2)));
		}
	}

	// Build Renju defence masks: probe every empty neighbour cell and mark those
	// where a defender stone drops the attacker's legal threat below TH3.
	for (int lo = 0; lo < DENSE_HALF_11_NB; ++lo) {
		const uint64_t loHalf = rawHalfFromDense11<false>(lo);
		for (int hi = 0; hi < DENSE_HALF_11_NB; ++hi) {
			const uint64_t hiHalf = rawHalfFromDense11<true>(hi);
			const uint64_t windowCode = loHalf | (hiHalf << (2 * (HALF_LINE_LEN_11 + 1)));
			const uint32_t idx = static_cast<uint32_t>(lo) * DENSE_HALF_11_NB + static_cast<uint32_t>(hi);

			for (Piece attacker : {P1, P2}) {
				if (!isRenjuLineThreat(LINE_TABLE_RENJU[idx][attacker], attacker))
					continue;

				const uint64_t defender = static_cast<uint64_t>((~attacker) + 1);
				uint32_t rawMask = 0;
				for (int bit = 0; bit < 2 * HALF_LINE_LEN_11; ++bit) {
					const int slot = bit < HALF_LINE_LEN_11 ? bit : bit + 1;
					const int shift = 2 * slot;
					if (((windowCode >> shift) & 0b11ULL) != C_Empty)
						continue;

					const uint64_t defendedCode = windowCode | (defender << shift);
					if (!isRenjuLineThreat(LINE_TABLE_RENJU[denseLineIndex11(defendedCode)][attacker], attacker))
						rawMask |= 1u << bit;
				}
				assert((rawMask & ~0x1FEu) == 0);
				LINE_DEFENCE_TABLE_RENJU[idx][attacker] = static_cast<uint8_t>((rawMask >> 1) & 0xFFu);
			}
		}
	}
}

void initializeCombTable() {
	CombIndex index = 0;
	for (int a = 0; a < LINE_PATTERN_NB; ++a) {
		for (int b = a; b < LINE_PATTERN_NB; ++b) {
			for (int c = b; c < LINE_PATTERN_NB; ++c) {
				for (int d = c; d < LINE_PATTERN_NB; ++d) {
					const FType type = classifyComb(static_cast<LinePattern>(a), static_cast<LinePattern>(b),
													static_cast<LinePattern>(c), static_cast<LinePattern>(d));
					const FType renjuBlackType =
						classifyCombRenjuBlack(static_cast<LinePattern>(a), static_cast<LinePattern>(b),
											   static_cast<LinePattern>(c), static_cast<LinePattern>(d));
					const int value = std::clamp(DEFAULT_LINE_WEIGHTS[a] + DEFAULT_LINE_WEIGHTS[b] +
													 DEFAULT_LINE_WEIGHTS[c] + DEFAULT_LINE_WEIGHTS[d],
												 0, 255);
					CombEntry& entry = COMB_TABLE[a][b][c][d];
					entry.raw = static_cast<uint16_t>(index | (static_cast<uint16_t>(type) << COMB_INDEX_BITS));
					CombEntry& renjuEntry = COMB_TABLE_RENJU_BLACK[a][b][c][d];
					renjuEntry.raw =
						static_cast<uint16_t>(index | (static_cast<uint16_t>(renjuBlackType) << COMB_INDEX_BITS));
					DEFAULT_EMPTY_POINT_WEIGHTS[index] = static_cast<Weight>(value);
					DEFAULT_POLICY_WEIGHTS[index] = {static_cast<Weight>(value), static_cast<Weight>(value)};
					++index;
				}
			}
		}
	}
	assert(index == COMB_NB);

	for (int i = 0; i < LINE_PATTERN_NB; ++i) {
		for (int j = 0; j < LINE_PATTERN_NB; ++j) {
			for (int k = 0; k < LINE_PATTERN_NB; ++k) {
				for (int l = 0; l < LINE_PATTERN_NB; ++l) {
					int a = i, b = j, c = k, d = l;
					sortFour(a, b, c, d);
					COMB_TABLE[i][j][k][l] = COMB_TABLE[a][b][c][d];
					COMB_TABLE_RENJU_BLACK[i][j][k][l] = COMB_TABLE_RENJU_BLACK[a][b][c][d];
				}
			}
		}
	}
}

[[maybe_unused]] const bool INITIALIZED = [] {
	initializeLineTable();
	initializeLineDefenceTable();
	initializeStandardLineTables();
	initializeRenjuLineTables();
	initializeCombTable();
	EMPTY_POINT_WEIGHTS = DEFAULT_EMPTY_POINT_WEIGHTS;
	POLICY_WEIGHTS = DEFAULT_POLICY_WEIGHTS;
	return true;
}();

} // namespace

LinePatternPair decodeLine(uint64_t code) {
	// Runtime callers provide a nine-cell 2-bit window. Remove the unused
	// centre slot to address the dense eight-neighbour table.
	return LINE_TABLE[compactLineCode(code)];
}

uint8_t lineDefenceMask(uint64_t code, Piece attacker) {
	assert(attacker == P1 || attacker == P2);
	return LINE_DEFENCE_TABLE[compactLineCode(code)][attacker];
}

uint8_t lineDefenceMaskStandard(uint64_t code, Piece attacker) {
	assert(attacker == P1 || attacker == P2);
	return LINE_DEFENCE_TABLE_STANDARD[denseLineIndex11(code)][attacker];
}

uint8_t lineDefenceMaskRenju(uint64_t code, Piece attacker) {
	assert(attacker == P1 || attacker == P2);
	return LINE_DEFENCE_TABLE_RENJU[denseLineIndex11(code)][attacker];
}

std::string_view weightTableKindName(WeightTableKind kind) {
	return kind == WeightTableKind::EmptyPoint ? "eval" : "policy";
}

bool loadWeightTable(WeightTableKind kind, const std::filesystem::path& path, std::string& error) {
	std::ifstream input(path);
	if (!input) {
		error = "cannot open weight table '" + path.string() + "'";
		return false;
	}

	std::string magic;
	std::string fileKind;
	size_t count = 0;
	if (!(input >> magic >> fileKind >> count) || magic != WEIGHT_FILE_MAGIC) {
		error = "invalid weight table header in '" + path.string() + "'";
		return false;
	}
	if (fileKind != weightTableKindName(kind)) {
		error = "weight table kind is '" + fileKind + "', expected '" + std::string(weightTableKindName(kind)) + "'";
		return false;
	}
	if (count != COMB_NB) {
		error = "weight table has " + std::to_string(count) + " entries, expected " + std::to_string(COMB_NB);
		return false;
	}

	auto readWeight = [&](Weight& destination, size_t index, std::string_view channel) {
		int64_t value = 0;
		if (!(input >> value)) {
			error = "weight table ended at entry " + std::to_string(index) + std::string(channel);
			return false;
		}
		if (value < std::numeric_limits<Weight>::min() || value > std::numeric_limits<Weight>::max()) {
			error = "weight table entry " + std::to_string(index) + std::string(channel) + " is outside int16 range";
			return false;
		}
		destination = static_cast<Weight>(value);
		return true;
	};

	std::array<Weight, COMB_NB> loadedEval{};
	std::array<PolicyWeightPair, COMB_NB> loadedPolicy{};
	for (size_t index = 0; index < COMB_NB; ++index) {
		if (kind == WeightTableKind::EmptyPoint) {
			if (!readWeight(loadedEval[index], index, ""))
				return false;
		} else if (!readWeight(loadedPolicy[index].self, index, " self") ||
				   !readWeight(loadedPolicy[index].opponent, index, " opponent")) {
			return false;
		}
	}

	std::string trailing;
	if (input >> trailing) {
		error = "weight table contains trailing data after entry " + std::to_string(COMB_NB - 1);
		return false;
	}

	if (kind == WeightTableKind::EmptyPoint)
		EMPTY_POINT_WEIGHTS = loadedEval;
	else
		POLICY_WEIGHTS = loadedPolicy;
	error.clear();
	return true;
}

void resetWeightTable(WeightTableKind kind) {
	if (kind == WeightTableKind::EmptyPoint)
		EMPTY_POINT_WEIGHTS = DEFAULT_EMPTY_POINT_WEIGHTS;
	else
		POLICY_WEIGHTS = DEFAULT_POLICY_WEIGHTS;
}

} // namespace Eval
