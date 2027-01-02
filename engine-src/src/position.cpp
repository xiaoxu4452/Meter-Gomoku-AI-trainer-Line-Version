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

#include "position.h"
#include "misc.h"
#include "rules/renju.h"

#include <bit>
#include <cstddef>
#include <cstring>
#include <type_traits>
#include <utility>

uint64_t Zobrist[SIDE_NUM][BOARD_LENGTH * BOARD_LENGTH];

namespace {

// Per-square column bitmask for SQUARE2_LINE3 (LINE3 U KNIGHT): 4-direction rays of
// distance 1..3 plus the 8 knight offsets (+-1,+-2) / (+-2,+-1), bounded to
// [0..RULE_BOARD_SIZE-1]. Combined with StateInfo::range (CAND_RANGE = 3), this yields
// unclipped SQUARE2_LINE3, covering outer dist=3 collinear rays and knight moves while
// excluding non-collinear dist=3 corners and dist=4 squares.
alignas(32) uint16_t S2L3_COL_MASK[RULE_BOARD_SIZE * RULE_BOARD_SIZE][16] = {};

// Per-square column bitmask for SQUARE3_LINE4 (Box(+-3) U LINE4): used on demand at
// root, deep PV, and losing-defense fallback nodes without adding state to StateInfo
// or per-move overhead to Position::make_move().
alignas(32) uint16_t S3L4_COL_MASK[RULE_BOARD_SIZE * RULE_BOARD_SIZE][16] = {};

[[maybe_unused]] const bool S3L4_COL_MASK_INIT = [] {
	static constexpr int rayDx[8] = {1, -1, 0, 0, 1, -1, 1, -1};
	static constexpr int rayDy[8] = {0, 0, 1, -1, 1, -1, -1, 1};
	for (int x = 0; x < RULE_BOARD_SIZE; ++x) {
		for (int y = 0; y < RULE_BOARD_SIZE; ++y) {
			uint16_t* mask = S3L4_COL_MASK[x * RULE_BOARD_SIZE + y];
			for (int dx = -3; dx <= 3; ++dx) {
				for (int dy = -3; dy <= 3; ++dy) {
					if (dx == 0 && dy == 0)
						continue;
					const int nx = x + dx, ny = y + dy;
					if (nx >= 0 && nx < RULE_BOARD_SIZE && ny >= 0 && ny < RULE_BOARD_SIZE)
						mask[nx] |= static_cast<uint16_t>(1U << ny);
				}
			}
			for (int dir = 0; dir < 8; ++dir) {
				const int nx = x + rayDx[dir] * 4;
				const int ny = y + rayDy[dir] * 4;
				if (nx >= 0 && nx < RULE_BOARD_SIZE && ny >= 0 && ny < RULE_BOARD_SIZE)
					mask[nx] |= static_cast<uint16_t>(1U << ny);
			}
		}
	}
	return true;
}();

// Per-square column bitmask for SQUARE4_LINE5 (Box(+-4) U LINE5): long-range vision
// used by strong evaluation at the root so distant advantage points are evaluated
// instead of being silently missed by the compact two-cell candidate geometry.
alignas(32) uint16_t S4L5_COL_MASK[RULE_BOARD_SIZE * RULE_BOARD_SIZE][16] = {};

[[maybe_unused]] const bool S4L5_COL_MASK_INIT = [] {
	static constexpr int rayDx[8] = {1, -1, 0, 0, 1, -1, 1, -1};
	static constexpr int rayDy[8] = {0, 0, 1, -1, 1, -1, -1, 1};
	for (int x = 0; x < RULE_BOARD_SIZE; ++x) {
		for (int y = 0; y < RULE_BOARD_SIZE; ++y) {
			uint16_t* mask = S4L5_COL_MASK[x * RULE_BOARD_SIZE + y];
			for (int dx = -4; dx <= 4; ++dx) {
				for (int dy = -4; dy <= 4; ++dy) {
					if (dx == 0 && dy == 0)
						continue;
					const int nx = x + dx, ny = y + dy;
					if (nx >= 0 && nx < RULE_BOARD_SIZE && ny >= 0 && ny < RULE_BOARD_SIZE)
						mask[nx] |= static_cast<uint16_t>(1U << ny);
				}
			}
			for (int dir = 0; dir < 8; ++dir) {
				const int nx = x + rayDx[dir] * 5;
				const int ny = y + rayDy[dir] * 5;
				if (nx >= 0 && nx < RULE_BOARD_SIZE && ny >= 0 && ny < RULE_BOARD_SIZE)
					mask[nx] |= static_cast<uint16_t>(1U << ny);
			}
		}
	}
	return true;
}();

[[maybe_unused]] const bool S2L3_COL_MASK_INIT = [] {
	static constexpr int rayDx[8] = {1, -1, 0, 0, 1, -1, 1, -1};
	static constexpr int rayDy[8] = {0, 0, 1, -1, 1, -1, -1, 1};
	static constexpr int knightDx[8] = {1, 1, -1, -1, 2, 2, -2, -2};
	static constexpr int knightDy[8] = {2, -2, 2, -2, 1, -1, 1, -1};
	for (int x = 0; x < RULE_BOARD_SIZE; ++x) {
		for (int y = 0; y < RULE_BOARD_SIZE; ++y) {
			uint16_t* mask = S2L3_COL_MASK[x * RULE_BOARD_SIZE + y];
			for (int dir = 0; dir < 8; ++dir) {
				for (int dist = 1; dist <= 3; ++dist) {
					const int nx = x + rayDx[dir] * dist;
					const int ny = y + rayDy[dir] * dist;
					if (nx >= 0 && nx < RULE_BOARD_SIZE && ny >= 0 && ny < RULE_BOARD_SIZE)
						mask[nx] |= static_cast<uint16_t>(1U << ny);
				}
			}
			for (int k = 0; k < 8; ++k) {
				const int nx = x + knightDx[k];
				const int ny = y + knightDy[k];
				if (nx >= 0 && nx < RULE_BOARD_SIZE && ny >= 0 && ny < RULE_BOARD_SIZE)
					mask[nx] |= static_cast<uint16_t>(1U << ny);
			}
		}
	}
	return true;
}();

inline void addEmptyPoint(StateInfo& st, Eval::CombEntry p1, Eval::CombEntry p2) {
	st.valueP1 += Eval::emptyPointWeight(p1.index());
	st.cntT[p1.type()][P1]++;
	st.valueP1 -= Eval::emptyPointWeight(p2.index());
	st.cntT[p2.type()][P2]++;
}

inline void replaceThreats(StateInfo& st, FType oldP1, FType oldP2, FType newP1, FType newP2) {
	if (oldP1 != newP1) {
		st.cntT[oldP1][P1]--;
		st.cntT[newP1][P1]++;
	}
	if (oldP2 != newP2) {
		st.cntT[oldP2][P2]--;
		st.cntT[newP2][P2]++;
	}
}

inline void updateRenjuMaskedCand(StateInfo& st, uint8_t oldKind, uint8_t newKind) noexcept {
	if (newKind != oldKind) {
		if (oldKind == 1)
			st.cntMaskedTH4Cand--;
		else if (oldKind == 2)
			st.cntMaskedT4H3Cand--;
		if (newKind == 1)
			st.cntMaskedTH4Cand++;
		else if (newKind == 2)
			st.cntMaskedT4H3Cand++;
	}
}

constexpr uint8_t packTypes(FType p1, FType p2) {
	return static_cast<uint8_t>(p1 | (p2 << 4));
}

// Additive threat encoding for NNUE-mode make_move_impl<false>.
//
// In NNUE mode we only need each cell's rule-level FType (not classical CombIndex),
// which depends solely on the unordered multiset of threats across the 4 directions.
// Assigning weights {TNone=0, TH3=1, T4=5, TH4=10, T5=41} separates every 4-line
// combination without collision:
//   - 4 lines without T5 sum to at most 4*10 = 40 < 41  => sum >= 41 iff T5
//   - <=1 T4 and no TH4 sum to at most 5 + 3*1 = 8 < 10 => 10..40 iff TH4 / double-T4
//   - 0 T4 sums to at most 4*1 = 4 < 6                  => 6..8 iff T4H3, 5 iff T4, 2..4 iff TDH3
// The maximum 4-line sum (4*41 = 164 < 256) fits in one byte with zero carry from
// the P1 (low byte) lane into the P2 (high byte) lane, allowing both players to be
// summed in parallel via four lookups into a 512 B L1-resident table (replacing two
// random probes into the 128 KiB COMB_TABLE).
constexpr uint8_t lineThreatWeight(Eval::LinePattern pattern) {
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

alignas(64) constexpr std::array<uint16_t, 256> LINE_PAIR_THREAT = []() {
	std::array<uint16_t, 256> tbl{};
	for (int b = 0; b < 256; ++b) {
		const uint8_t w1 = lineThreatWeight(static_cast<Eval::LinePattern>(b & 0xF));
		const uint8_t w2 = lineThreatWeight(static_cast<Eval::LinePattern>(b >> 4));
		tbl[b] = static_cast<uint16_t>(w1 | (static_cast<uint16_t>(w2) << 8));
	}
	return tbl;
}();

alignas(64) constexpr std::array<FType, 165> SUM_TO_FTYPE = []() {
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

// Compile-time proof that LINE_PAIR_THREAT + SUM_TO_FTYPE matches the exact
// rule-level FType classification for every unordered 4-line combination.
static_assert(
	[]() {
		for (int a = 0; a < Eval::LINE_PATTERN_NB; ++a)
			for (int b = a; b < Eval::LINE_PATTERN_NB; ++b)
				for (int c = b; c < Eval::LINE_PATTERN_NB; ++c)
					for (int d = c; d < Eval::LINE_PATTERN_NB; ++d) {
						int cnt[FTYPE_NUM]{};
						++cnt[Eval::lineThreat(static_cast<Eval::LinePattern>(a))];
						++cnt[Eval::lineThreat(static_cast<Eval::LinePattern>(b))];
						++cnt[Eval::lineThreat(static_cast<Eval::LinePattern>(c))];
						++cnt[Eval::lineThreat(static_cast<Eval::LinePattern>(d))];
						FType expected = TNone;
						if (cnt[T5])
							expected = T5;
						else if (cnt[TH4] || cnt[T4] >= 2)
							expected = TH4;
						else if (cnt[T4] && cnt[TH3])
							expected = T4H3;
						else if (cnt[T4])
							expected = T4;
						else if (cnt[TH3] >= 2)
							expected = TDH3;
						else if (cnt[TH3])
							expected = TH3;
						const uint16_t sum = LINE_PAIR_THREAT[a | (d << 4)] + LINE_PAIR_THREAT[b | (c << 4)] +
											 LINE_PAIR_THREAT[c | (b << 4)] + LINE_PAIR_THREAT[d | (a << 4)];
						if (SUM_TO_FTYPE[sum & 0xFF] != expected || SUM_TO_FTYPE[sum >> 8] != expected)
							return false;
					}
		return true;
	}(),
	"LINE_PAIR_THREAT / SUM_TO_FTYPE must match rule-level FType classification for every 4-line combination");

inline uint8_t linePatternByte(Eval::LinePatternPair pair) {
	uint8_t byte;
	std::memcpy(&byte, &pair, sizeof(byte));
	return byte;
}

inline std::pair<FType, FType> classifyThreatsFast(uint32_t packedLines) {
	const uint16_t sum = LINE_PAIR_THREAT[packedLines & 0xFFu] + LINE_PAIR_THREAT[(packedLines >> 8) & 0xFFu] +
						 LINE_PAIR_THREAT[(packedLines >> 16) & 0xFFu] + LINE_PAIR_THREAT[packedLines >> 24];
	return {SUM_TO_FTYPE[sum & 0xFFu], SUM_TO_FTYPE[sum >> 8]};
}

// Single-register view of the 8-byte Unit layout on little-endian targets:
//   bits [ 0..31] : line[0..3] (four LinePatternPair bytes)
//   bits [32..39] : typePair   (P1 FType in low nibble, P2 FType in high nibble)
//   bits [40..63] : padding + square (preserved across make_move updates)
//
// Loading Unit once into a 64-bit register lets us test oldLine == newLine,
// journal the original Unit for undo, update line[Dir] + typePair, and write
// back once without triggering 1B->4B store-to-load forwarding (STLF) stalls.
struct PackedUnit {
	static_assert(std::endian::native == std::endian::little,
				  "PackedUnit assumes little-endian byte order matching Unit");
	static_assert(std::is_trivially_copyable_v<Unit> && sizeof(Unit) == sizeof(uint64_t) && offsetof(Unit, line) == 0 &&
				  offsetof(Unit, typePair) == 4 && offsetof(Unit, square) == 6);

	static constexpr int TYPE_PAIR_SHIFT = 32;
	static constexpr uint64_t UPPER_FIELDS_MASK = 0xFFFFFF0000000000ULL;

	uint64_t raw;

	static PackedUnit load(const Unit& u) {
		uint64_t bits;
		std::memcpy(&bits, &u, sizeof(bits));
		return {bits};
	}
	void store(Unit& u) const {
		std::memcpy(&u, &raw, sizeof(raw));
	}
	template <int Dir> uint8_t lineByte() const {
		return static_cast<uint8_t>((raw >> (Dir * 8)) & 0xFFu);
	}
	uint8_t typePair() const {
		return static_cast<uint8_t>((raw >> TYPE_PAIR_SHIFT) & 0xFFu);
	}
	FType moverType(Piece side) const {
		const uint8_t tp = typePair();
		return static_cast<FType>(side == P1 ? tp & 0xF : tp >> 4);
	}
	template <int Dir> uint32_t withLine(uint8_t newLineByte) const {
		constexpr int shift = Dir * 8;
		constexpr uint32_t mask = 0xFFu << shift;
		return (static_cast<uint32_t>(raw) & ~mask) | (static_cast<uint32_t>(newLineByte) << shift);
	}
	PackedUnit withUpdated(uint32_t newLines, uint8_t newTypePair) const {
		return {(raw & UPPER_FIELDS_MASK) | (static_cast<uint64_t>(newTypePair) << TYPE_PAIR_SHIFT) | newLines};
	}
};

// Statically unroll the 4 board directions so direction strides and Unit byte
// shifts become compile-time immediates in make_move_impl.
template <typename Fn> constexpr void forEachDirection(Fn&& fn) {
	fn(std::integral_constant<int, 0>{});
	fn(std::integral_constant<int, 1>{});
	fn(std::integral_constant<int, 2>{});
	fn(std::integral_constant<int, 3>{});
}

} // namespace

bool init = []() -> bool {
	PRNG rng(1070372);
	for (int i = 0; i < 2; i++) {
		for (int j = 0; j < BOARD_LENGTH * BOARD_LENGTH; j++) {
			Zobrist[i][j] = rng.rand<uint64_t>();
		}
	}
	return true;
}();

void Position::or2Bits(PieceCode k, Square sq) const {
	int x = sq.abx(), y = sq.aby();
	codeLR[x] |= k << 2 * y;
	codeUD[y] |= k << 2 * x;
	codeMain[x - y + BOARD_LENGTH - 1] |= k << 2 * y;
	codeVice[x + y] |= k << 2 * y;
}

void Position::xor2Bits(PieceCode k, Square sq) const {
	int x = sq.abx(), y = sq.aby();
	codeLR[x] ^= k << 2 * y;
	codeUD[y] ^= k << 2 * x;
	codeMain[x - y + BOARD_LENGTH - 1] ^= k << 2 * y;
	codeVice[x + y] ^= k << 2 * y;
}

void Position::and2Bits(PieceCode k, Square sq) {
	int x = sq.abx(), y = sq.aby();
	uint64_t t = k | (~0ULL - 3);
	uint64_t u = t << 2 * x;
	u |= (1ULL << (2 * x)) - 1;
	uint64_t v = t << 2 * y;
	v |= (1ULL << (2 * y)) - 1;
	codeLR[x] &= v;
	codeUD[y] &= u;
	codeMain[x - y + BOARD_LENGTH - 1] &= v;
	codeVice[x + y] &= v;
}

uint64_t Position::lineCode(Square sq, int direction) const {
	assert(!notin(sq));
	assert(direction >= 0 && direction < 4);

	const int x = sq.abx(), y = sq.aby();
	uint64_t code = 0;
	int coordinate = y;
	switch (direction) {
	case 0:
		code = codeLR[x];
		break;
	case 1:
		code = codeUD[y];
		coordinate = x;
		break;
	case 2:
		code = codeMain[x - y + BOARD_LENGTH - 1];
		break;
	case 3:
		code = codeVice[x + y];
		break;
	}

	assert(coordinate >= Eval::HALF_LINE_LEN);
	return code >> (2 * (coordinate - Eval::HALF_LINE_LEN));
}

uint64_t Position::lineCode11(Square sq, int direction) const {
	assert(!notin(sq));
	assert(direction >= 0 && direction < 4);

	const int x = sq.abx(), y = sq.aby();
	uint64_t code = 0;
	int coordinate = y;
	switch (direction) {
	case 0:
		code = codeLR[x];
		break;
	case 1:
		code = codeUD[y];
		coordinate = x;
		break;
	case 2:
		code = codeMain[x - y + BOARD_LENGTH - 1];
		break;
	case 3:
		code = codeVice[x + y];
		break;
	}

	assert(coordinate >= Eval::HALF_LINE_LEN_11);
	return code >> (2 * (coordinate - Eval::HALF_LINE_LEN_11));
}

template <Rule R> void Position::initUnits() {
	StateInfo& st = _st[_cntMove];
	for (Square sq{0}; sq < BOARD_SIZE; ++sq) {
		if (!notin(sq)) {
			Unit& v = units[sq];
			v.square = static_cast<uint16_t>(sq._sq);

			for (int i = 0; i < 4; ++i) {
				if constexpr (R == Rule::Freestyle)
					v.line[i] = Eval::decodeLine(lineCode(sq, i));
				else if constexpr (R == Rule::Standard)
					v.line[i] = Eval::decodeLineStandard(lineCode11(sq, i));
				else
					v.line[i] = Eval::decodeLineRenju(lineCode11(sq, i));
			}
			const auto pair = (R == Rule::Renju) ? v.combPairRenju() : v.combPair();
			addEmptyPoint(st, pair[P1], pair[P2]);
			v.typePair = packTypes(pair[P1].type(), pair[P2].type());
		}
	}
}

// set empty board
Position::Position(int gameSize, bool maintainClassicalEval, Rule rule)
	: maintainClassicalEval_(maintainClassicalEval), rule_(rule),
	  restoreStride_(rule == Rule::Freestyle ? RESTORE_STRIDE_FREESTYLE : RESTORE_STRIDE_11) {
	assert(gameSize == RULE_BOARD_SIZE);
	assert(rule == Rule::Freestyle || rule == Rule::Standard || rule == Rule::Renju);
	(void)gameSize;
	_gameSize = RULE_BOARD_SIZE;

	_cntMove = 0;
	_side_to_move = P1;

	const size_t plySlots = static_cast<size_t>(_gameSize * _gameSize + 1);
	moveRestore = new Unit[plySlots * restoreStride_]{};
	_st = new StateInfo[plySlots]{};
	_st[0].key = StateInfo::INITIAL_KEY ^ ruleZobristSalt(rule_);

	for (Square sq{0}; sq < BOARD_SIZE; ++sq) {

		if (notin(sq)) {
			content[sq] = Invalid;
			or2Bits(C_Invalid, sq);
		} else {
			content[sq] = Empty;
			and2Bits(C_Empty, sq);
		}
	}
	if (rule_ == Rule::Freestyle)
		initUnits<Rule::Freestyle>();
	else if (rule_ == Rule::Standard)
		initUnits<Rule::Standard>();
	else
		initUnits<Rule::Renju>();
}

Position::Position(const Position& cpos) {
	_gameSize = cpos._gameSize;
	_cntMove = cpos._cntMove;
	_side_to_move = cpos._side_to_move;
	maintainClassicalEval_ = cpos.maintainClassicalEval_;
	rule_ = cpos.rule_;
	restoreStride_ = cpos.restoreStride_;

	std::memcpy(codeLR, cpos.codeLR, sizeof(codeLR));
	std::memcpy(codeUD, cpos.codeUD, sizeof(codeUD));
	std::memcpy(codeMain, cpos.codeMain, sizeof(codeMain));
	std::memcpy(codeVice, cpos.codeVice, sizeof(codeVice));

	std::memcpy(content, cpos.content, sizeof(content));
	std::memcpy(units, cpos.units, sizeof(units));

	const size_t plySlots = static_cast<size_t>(_gameSize * _gameSize + 1);
	moveRestore = new Unit[plySlots * restoreStride_]{};
	_st = new StateInfo[plySlots]{};
	std::memcpy(moveRestore, cpos.moveRestore, plySlots * restoreStride_ * sizeof(Unit));
	std::memcpy(_st, cpos._st, plySlots * sizeof(StateInfo));
}

Position& Position::operator=(const Position& cpos) {
	if (this == &cpos)
		return *this;

	const size_t plySlots = static_cast<size_t>(cpos._gameSize * cpos._gameSize + 1);
	if (_gameSize != cpos._gameSize || restoreStride_ != cpos.restoreStride_) {
		delete[] moveRestore;
		delete[] _st;
		_gameSize = cpos._gameSize;
		restoreStride_ = cpos.restoreStride_;
		moveRestore = new Unit[plySlots * restoreStride_]{};
		_st = new StateInfo[plySlots]{};
	}

	_cntMove = cpos._cntMove;
	_side_to_move = cpos._side_to_move;
	maintainClassicalEval_ = cpos.maintainClassicalEval_;
	rule_ = cpos.rule_;

	std::memcpy(codeLR, cpos.codeLR, sizeof(codeLR));
	std::memcpy(codeUD, cpos.codeUD, sizeof(codeUD));
	std::memcpy(codeMain, cpos.codeMain, sizeof(codeMain));
	std::memcpy(codeVice, cpos.codeVice, sizeof(codeVice));

	std::memcpy(content, cpos.content, sizeof(content));
	std::memcpy(units, cpos.units, sizeof(units));
	std::memcpy(moveRestore, cpos.moveRestore, plySlots * restoreStride_ * sizeof(Unit));
	std::memcpy(_st, cpos._st, plySlots * sizeof(StateInfo));

	return *this;
}

constexpr static int imax(int a, int b) {
	int diff = a - b;
	int dsgn = diff >> 31;
	return a - (diff & dsgn);
}

constexpr static int imin(int a, int b) {
	int diff = a - b;
	int dsgn = diff >> 31;
	return b + (diff & dsgn);
}

constexpr static void updateRange(Range& rg, const Range& _rg, Square sq, int length) {
	int x = sq.x(), y = sq.y();
	rg.x1 = imin(_rg.x1, x - CAND_RANGE);
	rg.x1 = imax(0, rg.x1);
	rg.y1 = imin(_rg.y1, y - CAND_RANGE);
	rg.y1 = imax(0, rg.y1);
	rg.x2 = imax(_rg.x2, x + CAND_RANGE);
	rg.x2 = imin(rg.x2, length - 1);
	rg.y2 = imax(_rg.y2, y + CAND_RANGE);
	rg.y2 = imin(rg.y2, length - 1);
}

void Position::make_move(Square sq) {
	if (rule_ == Rule::Freestyle) {
		if (maintainClassicalEval_)
			make_move_impl<Rule::Freestyle, true>(sq);
		else
			make_move_impl<Rule::Freestyle, false>(sq);
	} else if (rule_ == Rule::Standard) {
		if (maintainClassicalEval_)
			make_move_impl<Rule::Standard, true>(sq);
		else
			make_move_impl<Rule::Standard, false>(sq);
	} else {
		if (maintainClassicalEval_)
			make_move_impl<Rule::Renju, true>(sq);
		else
			make_move_impl<Rule::Renju, false>(sq);
	}
}

template <Rule R, bool MaintainClassicalEval> void Position::make_move_impl(Square sq) {
	assert(_cntMove < _gameSize * _gameSize);
	assert(!notin(sq));
	assert(content[sq] == Empty);

	const StateInfo& previous = _st[_cntMove];
	StateInfo& next = _st[_cntMove + 1];
	std::memcpy(next.cntT, previous.cntT, sizeof(next.cntT));
	if constexpr (MaintainClassicalEval)
		next.valueP1 = previous.valueP1;
	next.T5Square = previous.T5Square;
	if constexpr (R == Rule::Renju) {
		next.cntMaskedTH4Cand = previous.cntMaskedTH4Cand;
		next.cntMaskedT4H3Cand = previous.cntMaskedT4H3Cand;
	}
	next.key = previous.key ^ Zobrist[_side_to_move][sq];
	updateRange(next.range, previous.range, sq, _gameSize);

	// Update candidate and occupancy bitmasks from prevOcc first, then patch column sx
	// afterwards so the 16-column loop stays free of STLF stalls and auto-vectorizes.
	const int sx = sq.x(), sy = sq.y();
	const uint16_t bitMask = static_cast<uint16_t>(1U << sy);
	const uint16_t* __restrict prevOcc = previous.occCol;
	const uint16_t* __restrict prevCand = previous.candCol;
	const uint16_t* __restrict candMask = S2L3_COL_MASK[sx * RULE_BOARD_SIZE + sy];
	uint16_t* __restrict nextOcc = next.occCol;
	uint16_t* __restrict nextCand = next.candCol;
	for (int col = 0; col < 16; ++col) {
		nextCand[col] = static_cast<uint16_t>((prevCand[col] | candMask[col]) & ~prevOcc[col]);
		nextOcc[col] = prevOcc[col];
	}
	nextCand[sx] &= static_cast<uint16_t>(~bitMask);
	nextOcc[sx] |= bitMask;

	constexpr int d = (R == Rule::Freestyle) ? Eval::HALF_LINE_LEN : Eval::HALF_LINE_LEN_11;
	constexpr int RestoreStride = (R == Rule::Freestyle) ? RESTORE_STRIDE_FREESTYLE : RESTORE_STRIDE_11;
	Unit* restore = moveRestore + static_cast<size_t>(_cntMove) * RestoreStride;
	int restoreIndex = 0;

	_cntMove++;

	StateInfo& st = _st[_cntMove];
	st.move = sq;

	content[sq] = _side_to_move;
	or2Bits(static_cast<PieceCode>(_side_to_move + 1), sq);

	if constexpr (MaintainClassicalEval) {
		const auto placedPair = units[sq].combPair();
		st.valueP1 -= Eval::emptyPointWeight(placedPair[P1].index());
		st.valueP1 += Eval::emptyPointWeight(placedPair[P2].index());
	}
	const FType placedP1Type = type(P1, sq);
	st.cntT[placedP1Type][P1]--;
	st.cntT[type(P2, sq)][P2]--;
	if constexpr (R == Rule::Renju) {
		[[unlikely]] if (placedP1Type == Forbid)
			updateRenjuMaskedCand(st, RenjuRule::maskedCandKind(units[sq]), 0);
	}

	int x = sq.abx(), y = sq.aby();
	uint64_t code[4] = {(y - 2 * d) < 0 ? codeLR[x] << 2 * (2 * d - y) : codeLR[x] >> 2 * (y - 2 * d),
						(x - 2 * d) < 0 ? codeUD[y] << 2 * (2 * d - x) : codeUD[y] >> 2 * (x - 2 * d),
						(y - 2 * d) < 0 ? codeMain[x - y + BOARD_LENGTH - 1] << 2 * (2 * d - y)
										: codeMain[x - y + BOARD_LENGTH - 1] >> 2 * (y - 2 * d),
						(y - 2 * d) < 0 ? codeVice[x + y] << 2 * (2 * d - y) : codeVice[x + y] >> 2 * (y - 2 * d)};

	// In each (2*d+1)-cell sliding window (offsets -d..+d, 2 bits/cell), bits
	// [2*d+1 : 2*d] carry the 2-bit PieceCode of the center cell npos (C_Empty == 0).
	// Any non-zero value filters out occupied cells (including j == 0) and walls.
	constexpr uint64_t WINDOW_CENTER_MASK = 0x3ULL << (2 * d);

	auto decodeWindow = [](uint64_t window) -> Eval::LinePatternPair {
		if constexpr (R == Rule::Freestyle)
			return Eval::decodeLine(window);
		else if constexpr (R == Rule::Standard)
			return Eval::decodeLineStandard(window);
		else
			return Eval::decodeLineRenju(window);
	};

	forEachDirection([&](auto dirTag) {
		constexpr int Dir = dirTag.value;
		constexpr int step = Direction4[Dir];
		uint64_t c = code[Dir];
		int nposRaw = sq._sq - d * step;

		for (int j = -d; j <= d; c >>= 2, nposRaw += step, j++) {
			if ((c & WINDOW_CENTER_MASK) != 0) {
				assert(j == 0 || content[Square{nposRaw}] != Empty);
				continue;
			}

			Square npos{nposRaw};
			assert(j != 0 && content[npos] == Empty);

			Unit& v = units[npos];
			if constexpr (MaintainClassicalEval) {
				const Eval::LinePatternPair oldLine = v.line[Dir];
				const Eval::LinePatternPair newLine = decodeWindow(c);
				if (oldLine == newLine) {
					const uint8_t typePair = v.typePair;
					const FType moverType = static_cast<FType>(_side_to_move == P1 ? typePair & 0xF : typePair >> 4);
					if (moverType == T5)
						st.T5Square = npos;
					continue;
				}

				// Only journal neighbors whose line pattern actually changed, shrinking undo().
				restore[restoreIndex++] = v;
				const uint8_t oldMaskedKind = (R == Rule::Renju && static_cast<FType>(v.typePair & 0xF) == Forbid)
												  ? RenjuRule::maskedCandKind(v)
												  : 0;
				v.line[Dir] = newLine;

				// COMB_TABLE is direction-order independent: keep the changed direction last
				// so old and new combinations share a single 16-entry row lookup.
				constexpr int d1 = (Dir + 1) & 3;
				constexpr int d2 = (Dir + 2) & 3;
				constexpr int d3 = (Dir + 3) & 3;
				const Eval::CombEntry* rowP1 =
					(R == Rule::Renju) ? Eval::combineRowRenjuBlack(v.line[d1][P1], v.line[d2][P1], v.line[d3][P1])
									   : Eval::combineRow(v.line[d1][P1], v.line[d2][P1], v.line[d3][P1]);
				const Eval::CombEntry* rowP2 = Eval::combineRow(v.line[d1][P2], v.line[d2][P2], v.line[d3][P2]);
				const Eval::CombEntry newP1 = rowP1[newLine[P1]];
				const Eval::CombEntry newP2 = rowP2[newLine[P2]];
				const Eval::CombEntry oldP1 = rowP1[oldLine[P1]];
				const Eval::CombEntry oldP2 = rowP2[oldLine[P2]];
				st.valueP1 += Eval::emptyPointWeight(newP1.index()) - Eval::emptyPointWeight(oldP1.index()) +
							  Eval::emptyPointWeight(oldP2.index()) - Eval::emptyPointWeight(newP2.index());

				const uint8_t oldTypePair = v.typePair;
				const uint8_t newTypePair = packTypes(newP1.type(), newP2.type());
				if (newTypePair != oldTypePair) {
					replaceThreats(st, static_cast<FType>(oldTypePair & 0xF), static_cast<FType>(oldTypePair >> 4),
								   newP1.type(), newP2.type());
					v.typePair = newTypePair;
				}
				if constexpr (R == Rule::Renju) {
					const uint8_t newMaskedKind = (newP1.type() == Forbid) ? RenjuRule::maskedCandKind(v) : 0;
					[[unlikely]] if (newMaskedKind != oldMaskedKind)
						updateRenjuMaskedCand(st, oldMaskedKind, newMaskedKind);
				}
				if ((_side_to_move == P1 ? newP1.type() : newP2.type()) == T5)
					st.T5Square = npos;
			} else {
				// Load the 8-byte Unit once into a register so check, journaling, threat
				// re-classification, and write-back stay free of STLF stalls.
				const PackedUnit unit = PackedUnit::load(v);
				const uint8_t newLineByte = linePatternByte(decodeWindow(c));
				if (unit.lineByte<Dir>() == newLineByte) {
					if (unit.moverType(_side_to_move) == T5)
						st.T5Square = npos;
					continue;
				}

				// Only journal neighbors whose line pattern actually changed, shrinking undo().
				unit.store(restore[restoreIndex++]);
				const uint32_t newLines = unit.withLine<Dir>(newLineByte);
				const auto [newP1Type, newP2Type] =
					(R == Rule::Renju) ? RenjuRule::classifyThreatsFast(newLines) : classifyThreatsFast(newLines);

				const uint8_t oldTypePair = unit.typePair();
				const uint8_t newTypePair = packTypes(newP1Type, newP2Type);
				if (newTypePair != oldTypePair)
					replaceThreats(st, static_cast<FType>(oldTypePair & 0xF), static_cast<FType>(oldTypePair >> 4),
								   newP1Type, newP2Type);
				if constexpr (R == Rule::Renju) {
					const FType oldP1Type = static_cast<FType>(oldTypePair & 0xF);
					[[unlikely]] if (oldP1Type == Forbid || newP1Type == Forbid) {
						const uint8_t oldMaskedKind =
							(oldP1Type == Forbid) ? RenjuRule::maskedCandKind(static_cast<uint32_t>(unit.raw)) : 0;
						const uint8_t newMaskedKind = (newP1Type == Forbid) ? RenjuRule::maskedCandKind(newLines) : 0;
						updateRenjuMaskedCand(st, oldMaskedKind, newMaskedKind);
					}
				}

				unit.withUpdated(newLines, newTypePair).store(v);
				if ((_side_to_move == P1 ? newP1Type : newP2Type) == T5)
					st.T5Square = npos;
			}
		}
	});
	assert(restoreIndex <= RestoreStride);
	st.restoredNeighbors = static_cast<uint8_t>(restoreIndex);
	_side_to_move = ~_side_to_move;

#ifndef NDEBUG
	// T5Square is a single-slot witness cache populated by make_move_impl whenever
	// the move just played transitions the opponent's T5 count from 0 to 1. If the
	// opponent already held a T5 before this move (e.g. an un-terminated human
	// blunder or random board fixture), T5Square may be stale and consumers fall
	// back to scanning st.range.
	const Piece us = _side_to_move;
	const Piece opponent = ~us;
	if (previous.cntT[T5][opponent] == 0 && st.cntT[T5][us] == 0 && st.cntT[T5][opponent] == 1) {
		assert(!notin(st.T5Square) && content[st.T5Square] == Empty && type(opponent, st.T5Square) == T5);
	}
#endif
}

void Position::undo() {

	assert(_cntMove >= 1);

	_side_to_move = ~_side_to_move;
	const int count = _st[_cntMove].restoredNeighbors;
	Square sq = _st[_cntMove].move;

	content[sq] = Empty;
	xor2Bits(static_cast<PieceCode>(_side_to_move + 1), sq);

	_cntMove--;

	const size_t offset = rule_ == Rule::Freestyle ? (static_cast<size_t>(_cntMove) * RESTORE_STRIDE_FREESTYLE)
												   : (static_cast<size_t>(_cntMove) * RESTORE_STRIDE_11);
	const Unit* restore = moveRestore + offset;
	for (int i = 0; i < count; ++i) {
		const Unit& previous = restore[i];
		units[previous.square] = previous;
	}
}

bool Position::isForbidden(Square sq) const {
	return RenjuRule::isForbidden(*this, sq);
}

int Position::countRenjuMaskedTH4() const {
	return RenjuRule::countMaskedTH4(*this);
}

bool Position::hasRenjuMaskedT4H3() const {
	return RenjuRule::hasMaskedT4H3(*this);
}

void Position::apply_candidate_expansion(const std::bitset<BOARD_SIZE>& mask) {
	if (mask.none())
		return;

	StateInfo& st = _st[_cntMove];
	Key expansionKey = 0;

	for (int x = 0; x < _gameSize; ++x) {
		for (int y = 0; y < _gameSize; ++y) {
			Square sq(x, y);
			if (!mask.test(sq._sq))
				continue;

			st.range.x1 = std::min(st.range.x1, x);
			st.range.y1 = std::min(st.range.y1, y);
			st.range.x2 = std::max(st.range.x2, x);
			st.range.y2 = std::max(st.range.y2, y);

			if (content[sq] == Empty)
				st.candCol[x] |= static_cast<uint16_t>(1U << y);

			// Mix a deterministic per-cell hash of the canonical expanded region
			// into the root Zobrist key. All descendants inherit it via make_move
			// at zero per-node cost, isolating TT entries across different candidate sets.
			uint64_t z = static_cast<uint64_t>(x * RULE_BOARD_SIZE + y + 1) * 0x9e3779b97f4a7c15ULL;
			z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
			z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
			expansionKey ^= z ^ (z >> 31);
		}
	}

	st.key ^= expansionKey;
}

void Position::computeVisionCandCols(uint16_t outCols[16]) const {
	const StateInfo& st = _st[_cntMove];
	for (int col = 0; col < 16; ++col)
		outCols[col] = st.candCol[col];
	for (int i = 0; i < _cntMove; ++i) {
		const Square s = _st[i + 1].move;
		const uint16_t* __restrict m = S4L5_COL_MASK[s.x() * RULE_BOARD_SIZE + s.y()];
		for (int col = 0; col < 16; ++col)
			outCols[col] |= m[col];
	}
	for (int col = 0; col < 16; ++col)
		outCols[col] &= static_cast<uint16_t>(~st.occCol[col]);
}

void Position::computeWideCandCols(uint16_t outCols[16]) const {
	const StateInfo& st = _st[_cntMove];
	for (int col = 0; col < 16; ++col)
		outCols[col] = st.candCol[col];
	for (int i = 0; i < _cntMove; ++i) {
		const Square s = _st[i + 1].move;
		const uint16_t* __restrict m = S3L4_COL_MASK[s.x() * RULE_BOARD_SIZE + s.y()];
		for (int col = 0; col < 16; ++col)
			outCols[col] |= m[col];
	}
	for (int col = 0; col < 16; ++col)
		outCols[col] &= static_cast<uint16_t>(~st.occCol[col]);
}
