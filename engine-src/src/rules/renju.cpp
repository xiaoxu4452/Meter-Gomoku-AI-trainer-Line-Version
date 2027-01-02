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

#include "rules/renju.h"

#include <array>
#include <bit>
#include <bitset>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <optional>
#include <type_traits>

namespace {

constexpr std::array<int, 8> LINE_DEFENCE_OFFSETS{-4, -3, -2, -1, 1, 2, 3, 4};

inline uint8_t linePatternByte(Eval::LinePatternPair pair) noexcept {
	uint8_t byte;
	std::memcpy(&byte, &pair, sizeof(byte));
	return byte;
}

inline uint8_t packTypes(FType p1, FType p2) noexcept {
	return static_cast<uint8_t>(static_cast<uint8_t>(p1) | (static_cast<uint8_t>(p2) << 4));
}

struct PackedUnit {
	static_assert(std::endian::native == std::endian::little,
				  "PackedUnit assumes little-endian byte order matching Unit");
	static_assert(std::is_trivially_copyable_v<Unit> && sizeof(Unit) == sizeof(uint64_t) && offsetof(Unit, line) == 0 &&
				  offsetof(Unit, typePair) == 4 && offsetof(Unit, square) == 6);

	static constexpr int TYPE_PAIR_SHIFT = 32;
	static constexpr uint64_t UPPER_FIELDS_MASK = 0xFFFFFF0000000000ULL;

	uint64_t raw;

	static PackedUnit load(const Unit& u) noexcept {
		uint64_t bits;
		std::memcpy(&bits, &u, sizeof(bits));
		return {bits};
	}
	void store(Unit& u) const noexcept {
		std::memcpy(&u, &raw, sizeof(raw));
	}
	template <int Dir> uint8_t lineByte() const noexcept {
		return static_cast<uint8_t>((raw >> (Dir * 8)) & 0xFFu);
	}
	template <int Dir> uint32_t withLine(uint8_t newLineByte) const noexcept {
		constexpr int shift = Dir * 8;
		constexpr uint32_t mask = 0xFFu << shift;
		return (static_cast<uint32_t>(raw) & ~mask) | (static_cast<uint32_t>(newLineByte) << shift);
	}
	PackedUnit withUpdated(uint32_t newLines, uint8_t newTypePair) const noexcept {
		return {(raw & UPPER_FIELDS_MASK) | (static_cast<uint64_t>(newTypePair) << TYPE_PAIR_SHIFT) | newLines};
	}
};

template <typename Fn> constexpr void forEachDirection(Fn&& fn) {
	fn(std::integral_constant<int, 0>{});
	fn(std::integral_constant<int, 1>{});
	fn(std::integral_constant<int, 2>{});
	fn(std::integral_constant<int, 3>{});
}

constexpr bool remainsCombinedWin(FType type) noexcept {
	return type == TDH3 || type >= T4H3;
}

constexpr bool hasExactFiveThroughCenter11(uint32_t m) noexcept {
	const uint32_t run5 = m & (m >> 1) & (m >> 2) & (m >> 3) & (m >> 4);
	const uint32_t exact5 = run5 & ~(run5 << 1) & ~(run5 >> 1);
	return (exact5 & 0x3Eu) != 0;
}

int findRenjuB4CompletionSquares(const Position& pos, Piece opponent, Square attack, int direction, Square out[8]) {
	const uint64_t oppCode = static_cast<uint64_t>(opponent) + 1ULL;
	int count = 0;

	if (!ruleUsesExactFive(pos.rule(), opponent)) {
		const uint64_t code = pos.lineCode(attack, direction);
		uint32_t occ = 1U << 4;
		for (int bit = 0; bit < 8; ++bit) {
			const int idx = bit < 4 ? bit : bit + 1;
			if (((code >> (2 * idx)) & 0b11ULL) == oppCode)
				occ |= 1U << idx;
		}
		for (int bit = 0; bit < 8; ++bit) {
			const int idx = bit < 4 ? bit : bit + 1;
			if (((code >> (2 * idx)) & 0b11ULL) != C_Empty)
				continue;
			const uint32_t m = occ | (1U << idx);
			if ((m & (m >> 1) & (m >> 2) & (m >> 3) & (m >> 4)) != 0)
				out[count++] = Square(attack._sq + LINE_DEFENCE_OFFSETS[bit] * Direction4[direction]);
		}
		return count;
	}

	const uint64_t code = pos.lineCode11(attack, direction);
	uint32_t occ = 1U << 5;
	for (int idx = 0; idx < 11; ++idx) {
		if (idx == 5)
			continue;
		if (((code >> (2 * idx)) & 0b11ULL) == oppCode)
			occ |= 1U << idx;
	}
	for (int bit = 0; bit < 8; ++bit) {
		const int idx = bit < 4 ? (bit + 1) : (bit + 2);
		if (((code >> (2 * idx)) & 0b11ULL) != C_Empty)
			continue;
		if (hasExactFiveThroughCenter11(occ | (1U << idx)))
			out[count++] = Square(attack._sq + LINE_DEFENCE_OFFSETS[bit] * Direction4[direction]);
	}
	return count;
}

template <typename Emit> void collectB3CounterDefences(const Position& pos, Piece us, Square b4Pos, Emit&& emit) {
	for (int d = 0; d < 4; ++d) {
		for (int step : {-1, 1}) {
			for (int dist = 1; dist <= 4; ++dist) {
				const Square sq(b4Pos._sq + step * dist * Direction4[d]);
				if (pos.notin(sq))
					break;
				const Piece piece = pos[sq];
				if (piece == us)
					continue;
				if (piece == Empty) {
					if (pos.linePattern(us, sq, d) >= Eval::L_THREE_GAPPED)
						emit(sq);
					continue;
				}
				break;
			}
		}
	}
}

template <typename Callback> inline void forEachCandColSquare(const Position& pos, Callback&& callback) {
	const StateInfo& st = pos.st();
	if (st.range.x1 > st.range.x2 || st.range.y1 > st.range.y2)
		return;
	const uint16_t* const cols = pos.candCols();
	const uint32_t yMask = ((1U << (st.range.y2 - st.range.y1 + 1)) - 1U) << st.range.y1;
	for (int x = st.range.x1; x <= st.range.x2; ++x) {
		uint32_t bits = static_cast<uint32_t>(cols[x]) & yMask;
		while (bits) {
			const int y = std::countr_zero(bits);
			bits &= bits - 1;
			if (!callback(Square(x, y)))
				return;
		}
	}
}

} // namespace

// Stack-local RAII probe that places a temporary stone (`P1` or `P2`) under
// Rule::Renju, incrementally updates empty neighbors' line/typePair caches within
// +-5, and restores every mutated cell bit-identically on scope exit without
// touching StateInfo, Zobrist keys, move history, or side-to-move.
struct RenjuRule::StoneProbe {
	const Position& pos;
	Square sq;
	Piece side;
	Unit saved[RESTORE_STRIDE_11];
	int savedCount = 0;

	StoneProbe(const Position& position, Square square, Piece piece) : pos(position), sq(square), side(piece) {
		assert(pos.rule_ == Rule::Renju && (side == P1 || side == P2) && !pos.notin(sq) && pos.content[sq] == Empty);
		pos.content[sq] = side;
		pos.or2Bits(static_cast<PieceCode>(side + 1), sq);

		constexpr int d = Eval::HALF_LINE_LEN_11;
		constexpr uint64_t WINDOW_CENTER_MASK = 0x3ULL << (2 * d);
		const int x = sq.abx(), y = sq.aby();
		const uint64_t code[4] = {(y - 2 * d) < 0 ? pos.codeLR[x] << 2 * (2 * d - y) : pos.codeLR[x] >> 2 * (y - 2 * d),
								  (x - 2 * d) < 0 ? pos.codeUD[y] << 2 * (2 * d - x) : pos.codeUD[y] >> 2 * (x - 2 * d),
								  (y - 2 * d) < 0 ? pos.codeMain[x - y + BOARD_LENGTH - 1] << 2 * (2 * d - y)
												  : pos.codeMain[x - y + BOARD_LENGTH - 1] >> 2 * (y - 2 * d),
								  (y - 2 * d) < 0 ? pos.codeVice[x + y] << 2 * (2 * d - y)
												  : pos.codeVice[x + y] >> 2 * (y - 2 * d)};

		forEachDirection([&](auto dirTag) {
			constexpr int Dir = dirTag.value;
			constexpr int step = Direction4[Dir];
			uint64_t c = code[Dir];
			int nposRaw = sq._sq - d * step;

			for (int j = -d; j <= d; c >>= 2, nposRaw += step, ++j) {
				if ((c & WINDOW_CENTER_MASK) != 0)
					continue;
				Square npos{nposRaw};
				Unit& v = pos.units[npos];
				const PackedUnit unit = PackedUnit::load(v);
				const uint8_t newLineByte = linePatternByte(Eval::decodeLineRenju(c));
				if (unit.lineByte<Dir>() == newLineByte)
					continue;

				unit.store(saved[savedCount++]);
				const uint32_t newLines = unit.withLine<Dir>(newLineByte);
				const auto [newP1Type, newP2Type] = RenjuRule::classifyThreatsFast(newLines);
				unit.withUpdated(newLines, packTypes(newP1Type, newP2Type)).store(v);
			}
		});
		assert(savedCount <= RESTORE_STRIDE_11);
	}

	~StoneProbe() {
		pos.content[sq] = Empty;
		pos.xor2Bits(static_cast<PieceCode>(side + 1), sq);
		for (int i = 0; i < savedCount; ++i) {
			const Unit& previous = saved[i];
			pos.units[previous.square] = previous;
		}
	}

	StoneProbe(const StoneProbe&) = delete;
	StoneProbe& operator=(const StoneProbe&) = delete;
};

bool RenjuRule::isForbidden(const Position& pos, Square sq) {
	if (pos.rule_ != Rule::Renju || pos.notin(sq) || pos.content[sq] != Empty)
		return false;
	if (pos.type(P1, sq) != Forbid)
		return false;

	int winByFour = 0;
	for (int dir = 0; dir < 4; ++dir) {
		const Eval::LinePattern p = pos.units[sq].line[dir].p1;
		// Overline or in-line double-four is unconditionally forbidden (exact-5
		// already overrides Forbid in COMB_TABLE_RENJU_BLACK).
		if (p == Eval::L_OVERLINE || p == Eval::L_DOUBLE_FOUR)
			return true;
		if (p == Eval::L_BLOCK_FOUR || p == Eval::L_OPEN_FOUR) {
			if (++winByFour >= 2)
				return true;
		}
	}

	// Remaining candidate forbidden case: double-three. Place Black at `sq` via a
	// stack-local RAII probe and count directions whose open three can extend to a
	// legal (non-forbidden) open four or exact five. `units[sq]` stays frozen at its
	// pre-placement patterns throughout the probe because the neighbor walk skips j==0.
	StoneProbe probe(pos, sq, P1);

	constexpr int MaxFindDist = 4;
	int winByThree = 0;

	for (int dir = 0; dir < 4; ++dir) {
		const Eval::LinePattern p = pos.units[sq].line[dir].p1;
		if (p != Eval::L_OPEN_THREE_SPLIT && p != Eval::L_OPEN_THREE_STRAIGHT)
			continue;

		bool validThree = false;
		for (int sign : {-1, 1}) {
			int posiRaw = sq._sq;
			for (int i = 0; i < MaxFindDist; ++i) {
				posiRaw += sign * Direction4[dir];
				Square posi{posiRaw};
				const Piece piece = pos.content[posi];
				if (piece == Empty) {
					const FType pt = pos.type(P1, posi);
					const Eval::LinePattern lp = pos.units[posi].line[dir].p1;
					if (pt == TH4 || lp == Eval::L_FIVE ||
						(pt == Forbid && lp == Eval::L_OPEN_FOUR && !isForbidden(pos, posi))) {
						validThree = true;
					}
					break;
				}
				if (piece != P1)
					break;
			}
			if (validThree)
				break;
		}

		if (validThree && ++winByThree >= 2)
			return true;
	}

	return false;
}

int RenjuRule::countMaskedTH4(const Position& pos) {
	if (!pos.st().cntMaskedTH4Cand)
		return 0;
	int masked = 0;
	forEachCandColSquare(pos, [&](Square sq) {
		if (pos.type(P1, sq) != Forbid)
			return true;
		if (maskedCandKind(pos.units[sq]) == 1 && !isForbidden(pos, sq))
			++masked;
		return true;
	});
	return masked;
}

bool RenjuRule::hasMaskedT4H3(const Position& pos) {
	if (!pos.st().cntMaskedT4H3Cand)
		return false;
	bool found = false;
	forEachCandColSquare(pos, [&](Square sq) {
		if (pos.type(P1, sq) != Forbid)
			return true;
		if (maskedCandKind(pos.units[sq]) == 2 && !isForbidden(pos, sq)) {
			found = true;
			return false;
		}
		return true;
	});
	return found;
}

bool RenjuRule::hasNoBlackLegalMove(const Position& pos) {
	if (pos.rule_ != Rule::Renju || pos._side_to_move != P1)
		return false;
	const int remaining = pos._gameSize * pos._gameSize - pos._cntMove;
	if (remaining <= 0 || pos.st().cntT[Forbid][P1] < remaining)
		return false;
	for (int x = 0; x < pos._gameSize; ++x) {
		for (int y = 0; y < pos._gameSize; ++y) {
			const Square sq(x, y);
			if (pos[sq] == Empty && !isForbidden(pos, sq))
				return false;
		}
	}
	return true;
}

bool RenjuRule::isSoleT5BlockForbidden(const Position& pos) {
	const StateInfo& st = pos.st();
	const Piece op = ~pos._side_to_move;
	Square defSq = Square::NONE;
	if (!pos.notin(st.T5Square) && pos[st.T5Square] == Empty && pos.type(op, st.T5Square) == T5) {
		defSq = st.T5Square;
	} else {
		for (int i = st.range.x1; i <= st.range.x2 && defSq == Square::NONE; ++i) {
			for (int j = st.range.y1; j <= st.range.y2; ++j) {
				if (Square sq(i, j); pos.content[sq] == Empty && pos.type(op, sq) == T5) {
					defSq = sq;
					break;
				}
			}
		}
	}
	return defSq != Square::NONE && isForbidden(pos, defSq);
}

int RenjuRule::checkMate(const Position& pos, int ply) {
	const Piece us = pos._side_to_move, op = ~us;
	const StateInfo& st = pos.st();

	if (st.cntT[T5][us])
		return mate_in(ply);

	if (hasNoBlackLegalMove(pos))
		return mated_in(ply);

	const int op5 = st.cntT[T5][op];
	if (op5) {
		if (op5 > 1)
			return mated_in(ply + 1);
		if (us == P1 && isSoleT5BlockForbidden(pos))
			return mated_in(ply + 1);
		return VALUE_ZERO;
	}

	if (us == P2 && findWhiteZugzwangWinImpl(pos) != Square::NONE)
		return mate_in(ply + 1);

	if (pos.effectiveTH4Count(us) > 0 || (us == P2 && findWhiteForbiddenPointWinImpl(pos) != Square::NONE))
		return mate_in(ply + 2);

	// In Renju, Black's T4H3 can fail if its open-four follow-up is forbidden,
	// and White's TDH3/T4H3 can be interrupted if Black holds a false-forbidden
	// counter-four (tracked under cntT[Forbid][P1]).
	if ((st.cntT[TDH3][us] || st.cntT[T4H3][us]) && !st.cntT[T4][op] && !st.cntT[T4H3][op] && !st.cntT[TH4][op] &&
		us == P2 && !st.cntT[Forbid][P1]) {
		return mate_in(ply + 4);
	}

	return VALUE_ZERO;
}

bool RenjuRule::counterFourActiveAfterAttack(const Position& pos, Piece attacker, Square b4Square,
											 Square& attackerWinSq) {
	attackerWinSq = Square::NONE;
	if (b4Square == Square::NONE || pos.notin(b4Square) || pos.content[b4Square] != Empty)
		return false;
	const Piece defender = ~attacker;
	if (!pos.hasLegalFourOrHigherThreat(defender, b4Square))
		return false;
	if (pos.type(defender, b4Square) == T5)
		return true;

	StoneProbe replyProbe(pos, b4Square, defender);
	Square soleF5 = Square::NONE;
	int f5Count = 0;
	for (int d = 0; d < 4 && f5Count < 2; ++d) {
		const int step = Direction4[d];
		for (int k = -4; k <= 4; ++k) {
			if (k == 0)
				continue;
			Square sq{b4Square._sq + k * step};
			if (pos.notin(sq) || pos.content[sq] != Empty)
				continue;
			if (pos.type(defender, sq) == T5) {
				if (sq != soleF5) {
					soleF5 = sq;
					++f5Count;
					if (f5Count >= 2)
						break;
				}
			}
		}
	}
	if (f5Count == 0)
		return false;
	if (f5Count >= 2)
		return true;

	if (attacker == P1 && isForbidden(pos, soleF5))
		return true;
	if (pos.type(attacker, soleF5) == T5 || pos.hasEffectiveTH4(attacker, soleF5)) {
		attackerWinSq = soleF5;
		return false;
	}
	if (attacker == P2 && isWhiteForbiddenPointKillImpl(pos, soleF5)) {
		attackerWinSq = soleF5;
		return false;
	}
	return true;
}

bool RenjuRule::validateBlackT4H3(const Position& pos, Square attack, Square b4Square, int f3Dir, uint8_t defenceMask,
								  Square extraOut[3], int& extraCount, bool& neutralizedByCounterFour,
								  bool* usedMaskedFlex4) {
	extraCount = 0;
	neutralizedByCounterFour = false;
	if (usedMaskedFlex4)
		*usedMaskedFlex4 = false;
	if (pos.rule_ != Rule::Renju || pos.notin(attack) || pos.content[attack] != Empty)
		return false;

	StoneProbe attackProbe(pos, attack, P1);
	Square counterRefutationSq = Square::NONE;
	if (b4Square != Square::NONE && b4Square != attack && !pos.notin(b4Square) && pos.content[b4Square] == Empty) {
		if (counterFourActiveAfterAttack(pos, P1, b4Square, counterRefutationSq)) {
			neutralizedByCounterFour = true;
			return true;
		}
	}
	std::optional<StoneProbe> replyProbe;
	if (b4Square != Square::NONE && b4Square != attack && !pos.notin(b4Square) && pos.content[b4Square] == Empty)
		replyProbe.emplace(pos, b4Square, P2);

	bool hasPlainFlex4 = counterRefutationSq != Square::NONE;
	bool hasMaskedFlex4 = false;
	for (int sign : {-1, 1}) {
		int posiRaw = attack._sq;
		for (int i = 0; i < 4; ++i) {
			posiRaw += sign * Direction4[f3Dir];
			Square posi{posiRaw};
			const Piece piece = pos.content[posi];
			if (piece == Empty) {
				const FType pt = pos.type(P1, posi);
				const Eval::LinePattern lp = pos.units[posi].line[f3Dir].p1;
				if (pt == TH4)
					hasPlainFlex4 = true;
				else if (pt == Forbid && lp == Eval::L_OPEN_FOUR && !isForbidden(pos, posi))
					hasMaskedFlex4 = true;
				break;
			}
			if (piece != P1)
				break;
		}
		if (hasPlainFlex4)
			break;
	}
	if (!hasPlainFlex4 && !hasMaskedFlex4)
		return false;
	if (usedMaskedFlex4 && ((!hasPlainFlex4 && hasMaskedFlex4) ||
							(counterRefutationSq != Square::NONE && pos.type(P1, counterRefutationSq) == Forbid)))
		*usedMaskedFlex4 = true;

	Square leftRenjuDefence = Square::NONE;
	Square rightRenjuDefence = Square::NONE;
	bool foundLeftForbidden = false;
	bool foundRightForbidden = false;

	bool prevFound = false;
	int posiRaw = attack._sq;
	for (int i = 0; i < 4; ++i) {
		posiRaw -= Direction4[f3Dir];
		Square posi{posiRaw};
		if ((defenceMask >> (3 - i)) & 1U) {
			prevFound = true;
			if (isForbidden(pos, posi))
				foundLeftForbidden = true;
		} else if (prevFound && !pos.notin(posi) && pos.content[posi] == Empty) {
			leftRenjuDefence = posi;
			prevFound = false;
		}
	}

	prevFound = false;
	posiRaw = attack._sq;
	for (int i = 0; i < 4; ++i) {
		posiRaw += Direction4[f3Dir];
		Square posi{posiRaw};
		if ((defenceMask >> (4 + i)) & 1U) {
			prevFound = true;
			if (isForbidden(pos, posi))
				foundRightForbidden = true;
		} else if (prevFound && !pos.notin(posi) && pos.content[posi] == Empty) {
			rightRenjuDefence = posi;
			prevFound = false;
		}
	}

	if (foundLeftForbidden && rightRenjuDefence != Square::NONE)
		extraOut[extraCount++] = rightRenjuDefence;
	if (foundRightForbidden && leftRenjuDefence != Square::NONE)
		extraOut[extraCount++] = leftRenjuDefence;
	if (counterRefutationSq != Square::NONE && !pos.notin(counterRefutationSq) &&
		pos.content[counterRefutationSq] == Empty)
		extraOut[extraCount++] = counterRefutationSq;

	return true;
}

bool RenjuRule::isWhiteMaskedTH4DefenceImpl(const Position& pos, Square move) {
	if (pos.notin(move) || pos.content[move] != Empty)
		return false;
	const StateInfo& st = pos.st();
	if (st.cntT[TH4][P1] > 0 || !st.cntMaskedTH4Cand)
		return false;

	Square masked[16]{};
	int maskedCount = 0;
	bool overflow = false;
	forEachCandColSquare(pos, [&](Square sq) {
		if (pos.type(P1, sq) != Forbid)
			return true;
		if (maskedCandKind(pos.units[sq]) == 1 && !isForbidden(pos, sq)) {
			if (maskedCount < 16)
				masked[maskedCount++] = sq;
			else {
				overflow = true;
				return false;
			}
		}
		return true;
	});
	if (overflow)
		return true;
	if (maskedCount == 0)
		return false;

	StoneProbe probe(pos, move, P2);
	for (int i = 0; i < maskedCount; ++i) {
		if (masked[i] != move && pos.hasEffectiveTH4(P1, masked[i]))
			return false;
	}
	return true;
}

int RenjuRule::collectWhiteMaskedTH4DefencesImpl(const Position& pos, Square out[MAX_MOVE]) {
	const StateInfo& st = pos.st();
	if (st.cntT[TH4][P1] > 0 || !st.cntMaskedTH4Cand)
		return 0;

	Square masked[16]{};
	int maskedCount = 0;
	bool overflow = false;
	forEachCandColSquare(pos, [&](Square sq) {
		if (pos.type(P1, sq) != Forbid)
			return true;
		if (maskedCandKind(pos.units[sq]) == 1 && !isForbidden(pos, sq)) {
			if (maskedCount < 16)
				masked[maskedCount++] = sq;
			else
				overflow = true;
		}
		return true;
	});
	if (maskedCount == 0 && !overflow)
		return 0;

	int outCount = 0;
	for (int x = 0; x < pos._gameSize; ++x) {
		for (int y = 0; y < pos._gameSize; ++y) {
			Square sq(x, y);
			if (pos.content[sq] != Empty || pos.hasLegalFourOrHigherThreat(P2, sq) || pos.hasFourOrHigherThreat(P1, sq))
				continue;
			if (overflow) {
				out[outCount++] = sq;
				continue;
			}
			StoneProbe probe(pos, sq, P2);
			bool allNeutralized = true;
			for (int i = 0; i < maskedCount; ++i) {
				if (masked[i] != sq && pos.hasEffectiveTH4(P1, masked[i])) {
					allNeutralized = false;
					break;
				}
			}
			if (allNeutralized)
				out[outCount++] = sq;
		}
	}
	return outCount;
}

int RenjuRule::collectWhiteRecursiveT4H3Defences(const Position& pos, Square attack, Square b4Square,
												 const int f3Dirs[4], int f3Count, bool isMaskedAttack,
												 bool checkMaskedFlex4, Square out[MAX_MOVE]) {
	if (pos.rule_ != Rule::Renju || pos.notin(attack) || pos.content[attack] != Empty)
		return 0;

	int outCount = 0;
	for (int x = 0; x < pos._gameSize; ++x) {
		for (int y = 0; y < pos._gameSize; ++y) {
			Square wSq(x, y);
			if (pos.content[wSq] != Empty || wSq == attack)
				continue;
			StoneProbe probe(pos, wSq, P2);
			if (isMaskedAttack && isForbidden(pos, attack)) {
				out[outCount++] = wSq;
				continue;
			}
			if (checkMaskedFlex4 && f3Count > 0) {
				if (b4Square != Square::NONE && wSq == b4Square) {
					out[outCount++] = wSq;
					continue;
				}
				bool anyStillValid = false;
				for (int fi = 0; fi < f3Count; ++fi) {
					Square dummyExtra[3]{};
					int dummyCnt = 0;
					bool dummyNeut = false;
					const bool valid =
						validateBlackT4H3(pos, attack, b4Square, f3Dirs[fi], 0, dummyExtra, dummyCnt, dummyNeut);
					if (dummyNeut) {
						anyStillValid = false;
						break;
					}
					if (valid) {
						anyStillValid = true;
						break;
					}
				}
				if (!anyStillValid)
					out[outCount++] = wSq;
			}
		}
	}
	return outCount;
}

int RenjuRule::collectCounterActivationDefences(const Position& pos, Piece opponent, Square attack, Square b4Square,
												Square out[MAX_MOVE]) {
	if (pos.rule_ != Rule::Renju || pos.notin(attack) || pos.content[attack] != Empty || b4Square == Square::NONE ||
		b4Square == attack || pos.notin(b4Square) || pos.content[b4Square] != Empty)
		return 0;

	const Piece defender = ~opponent;
	int outCount = 0;
	for (int x = 0; x < pos._gameSize; ++x) {
		for (int y = 0; y < pos._gameSize; ++y) {
			Square prepSq(x, y);
			if (pos.content[prepSq] != Empty || prepSq == attack || prepSq == b4Square)
				continue;
			if (defender == P1 && isForbidden(pos, prepSq))
				continue;
			StoneProbe prepProbe(pos, prepSq, defender);
			if (counterFourNeutralizesT4H3(pos, opponent, attack, b4Square))
				out[outCount++] = prepSq;
		}
	}
	return outCount;
}

bool RenjuRule::counterFourNeutralizesT4H3(const Position& pos, Piece attacker, Square attack, Square b4Square) {
	if (pos.rule_ != Rule::Renju || pos.notin(attack) || pos.content[attack] != Empty || b4Square == Square::NONE ||
		b4Square == attack || pos.notin(b4Square) || pos.content[b4Square] != Empty)
		return false;
	// Placing an attacker stone at `attack` can never upgrade the defender's
	// threat at `b4Square` from < T4 (non-Forbid) to >= T4, so short-circuit
	// before constructing StoneProbe.
	const Piece defender = ~attacker;
	const FType defType = pos.type(defender, b4Square);
	if (defType < T4 && !(defender == P1 && defType == Forbid))
		return false;
	StoneProbe attackProbe(pos, attack, attacker);
	Square unusedWinSq = Square::NONE;
	return counterFourActiveAfterAttack(pos, attacker, b4Square, unusedWinSq);
}

int RenjuRule::collectFullBoardLegalFallbackImpl(const Position& pos, Square ttMove, bool excludeCand,
												 Square out[MAX_MOVE]) {
	int outCount = 0;
	for (int x = 0; x < pos._gameSize; ++x) {
		for (int y = 0; y < pos._gameSize; ++y) {
			const Square sq(x, y);
			if (pos[sq] == Empty && sq != ttMove && (!excludeCand || !pos.cand(sq)) && !isForbidden(pos, sq))
				out[outCount++] = sq;
		}
	}
	return outCount;
}

int RenjuRule::collectT4H3Defence(const Position& pos, Square out[MAX_MOVE]) {
	const Piece us = pos._side_to_move, opponent = ~us;
	const StateInfo& state = pos.st();
	std::bitset<BOARD_SIZE> emitted;
	bool hasUnneutralizedT4H3 = false;
	int emittedCount = 0;

	auto append = [&](Square square) {
		assert(!pos.notin(square) && pos.content[square] == Empty);
		if (!pos.isLegalMove(square))
			return;
		if (!emitted.test(square._sq)) {
			emitted.set(square._sq);
			out[emittedCount++] = square;
		}
	};

	forEachCandColSquare(pos, [&](Square attack) {
		const FType atkType = pos.type(opponent, attack);
		const bool isMaskedBlack = opponent == P1 && state.cntMaskedT4H3Cand > 0 && atkType == Forbid;
		if (atkType != T4H3 && !isMaskedBlack)
			return true;

		std::array<Eval::LinePattern, 4> patterns{};
		int b4Dir = -1;
		int f3Dirs[4]{};
		int f3Count = 0;
		int b4DirsCount = 0;
		bool hardForbid = false;
		Square b4Squares[8]{};
		int b4Count = 0;
		for (int direction = 0; direction < 4; ++direction) {
			patterns[direction] = pos.linePattern(opponent, attack, direction);
			if (isMaskedBlack &&
				(patterns[direction] == Eval::L_OVERLINE || patterns[direction] == Eval::L_DOUBLE_FOUR ||
				 patterns[direction] == Eval::L_OPEN_FOUR)) {
				hardForbid = true;
				break;
			}
			const FType lt = Eval::lineThreat(patterns[direction]);
			if (lt == T4) {
				++b4DirsCount;
				b4Dir = direction;
				b4Count = findRenjuB4CompletionSquares(pos, opponent, attack, direction, b4Squares);
			} else if (lt == TH3) {
				f3Dirs[f3Count++] = direction;
			}
		}
		if (isMaskedBlack && (hardForbid || b4DirsCount != 1 || f3Count < 2 || isForbidden(pos, attack)))
			return true;

		Square renjuExtraDefences[12]{};
		int renjuExtraCount = 0;
		int validF3Dirs[4]{};
		int validF3Count = 0;
		bool anyUsedMaskedFlex4 = false;
		const Square b4Square = b4Count == 1 ? b4Squares[0] : Square::NONE;
		if (opponent == P1) {
			if (f3Count == 0)
				return true;
			bool attackNeutralized = false;
			for (int fi = 0; fi < f3Count; ++fi) {
				const int f3Dir = f3Dirs[fi];
				const uint8_t f3Mask = Eval::lineDefenceMaskRenju(pos.lineCode11(attack, f3Dir), opponent);
				Square extraTmp[3]{};
				int extraTmpCount = 0;
				bool neutralizedByCounterFour = false;
				bool usedMaskedFlex4 = false;
				const bool valid = validateBlackT4H3(pos, attack, b4Square, f3Dir, f3Mask, extraTmp, extraTmpCount,
													 neutralizedByCounterFour, &usedMaskedFlex4);
				if (neutralizedByCounterFour) {
					attackNeutralized = true;
					break;
				}
				if (valid) {
					validF3Dirs[validF3Count++] = f3Dir;
					anyUsedMaskedFlex4 = anyUsedMaskedFlex4 || usedMaskedFlex4;
					for (int ei = 0; ei < extraTmpCount && renjuExtraCount < 12; ++ei)
						renjuExtraDefences[renjuExtraCount++] = extraTmp[ei];
				} else {
					patterns[f3Dir] = Eval::L_NONE;
				}
			}
			if (attackNeutralized || validF3Count == 0)
				return true;
		} else if (b4Square != Square::NONE && counterFourNeutralizesT4H3(pos, P2, attack, b4Square)) {
			return true;
		}

		hasUnneutralizedT4H3 = true;

		append(attack);
		for (int i = 0; i < renjuExtraCount; ++i)
			append(renjuExtraDefences[i]);
		if (opponent == P1 && (isMaskedBlack || anyUsedMaskedFlex4)) {
			Square recDefs[MAX_MOVE]{};
			const int recCnt = collectWhiteRecursiveT4H3Defences(pos, attack, b4Square, validF3Dirs, validF3Count,
																 isMaskedBlack, anyUsedMaskedFlex4, recDefs);
			for (int i = 0; i < recCnt; ++i)
				append(recDefs[i]);
		}
		if (b4Count == 1 &&
			(pos.hasFourOrHigherThreat(us, b4Square) || (us == P1 && pos.type(P1, b4Square) == Forbid))) {
			Square recDefs[MAX_MOVE]{};
			const int recCnt = collectCounterActivationDefences(pos, opponent, attack, b4Square, recDefs);
			for (int i = 0; i < recCnt; ++i)
				append(recDefs[i]);
		}

		if (b4Count == 1)
			collectB3CounterDefences(pos, us, b4Squares[0], append);

		for (int direction = 0; direction < 4; ++direction) {
			const FType lineType = Eval::lineThreat(patterns[direction]);
			if (lineType != TH3 && lineType != T4)
				continue;

			auto reduced = patterns;
			reduced[direction] = Eval::L_NONE;
			const FType reducedType =
				opponent == P1 ? Eval::combineRenjuBlack(reduced[0], reduced[1], reduced[2], reduced[3]).type()
							   : Eval::combine(reduced[0], reduced[1], reduced[2], reduced[3]).type();
			if (remainsCombinedWin(reducedType))
				continue;

			const uint8_t mask = Eval::lineDefenceMaskRenju(pos.lineCode11(attack, direction), opponent);
			for (int bit = 0; bit < 8; ++bit) {
				if (mask & (1U << bit))
					append(Square(attack._sq + LINE_DEFENCE_OFFSETS[bit] * Direction4[direction]));
			}
			if (direction == b4Dir) {
				for (int i = 0; i < b4Count; ++i)
					append(b4Squares[i]);
			}
		}
		return true;
	});

	if (!hasUnneutralizedT4H3)
		return -1;

	const bool hasOwnForcing = state.cntT[T4][us] || state.cntT[T4H3][us] || state.cntT[TH4][us] ||
							   state.cntT[T5][us] || (us == P1 && state.cntT[Forbid][P1]);
	if (hasOwnForcing) {
		forEachCandColSquare(pos, [&](Square square) {
			if (pos.hasLegalFourOrHigherThreat(us, square))
				append(square);
			return true;
		});
	}
	return emittedCount;
}

Square RenjuRule::findWhiteZugzwangWinImpl(const Position& pos) {
	const int remaining = pos._gameSize * pos._gameSize - pos._cntMove;
	if (remaining < 2 || pos.st().cntT[Forbid][P1] < remaining - 1)
		return Square::NONE;
	for (int x = 0; x < pos._gameSize; ++x) {
		for (int y = 0; y < pos._gameSize; ++y) {
			Square sq(x, y);
			if (pos.content[sq] != Empty)
				continue;
			StoneProbe probe(pos, sq, P2);
			bool blackHasLegal = false;
			for (int bx = 0; bx < pos._gameSize && !blackHasLegal; ++bx) {
				for (int by = 0; by < pos._gameSize; ++by) {
					Square bsq(bx, by);
					if (pos.content[bsq] == Empty && !isForbidden(pos, bsq)) {
						blackHasLegal = true;
						break;
					}
				}
			}
			if (!blackHasLegal)
				return sq;
		}
	}
	return Square::NONE;
}

bool RenjuRule::isWhiteForbiddenPointKillImpl(const Position& pos, Square sq) {
	if (pos.notin(sq) || pos.content[sq] != Empty || !pos.hasFourOrHigherThreat(P2, sq))
		return false;
	if (pos.type(P2, sq) == T5)
		return false;
	StoneProbe probe(pos, sq, P2);
	Square wF5 = Square::NONE;
	int wF5Count = 0;
	for (int d = 0; d < 4 && wF5Count < 2; ++d) {
		const int step = Direction4[d];
		for (int k = -4; k <= 4; ++k) {
			if (k == 0)
				continue;
			Square f5{sq._sq + k * step};
			if (pos.notin(f5) || pos.content[f5] != Empty)
				continue;
			if (pos.type(P2, f5) == T5 && f5 != wF5) {
				wF5 = f5;
				++wF5Count;
				if (wF5Count >= 2)
					break;
			}
		}
	}
	return wF5Count >= 2 || (wF5Count == 1 && isForbidden(pos, wF5));
}

Square RenjuRule::findWhiteForbiddenPointWinImpl(const Position& pos) {
	const StateInfo& st = pos.st();
	if (st.cntT[T5][P2] || st.cntT[T5][P1] || st.cntT[Forbid][P1] == 0)
		return Square::NONE;
	if (!st.cntT[T4][P2] && !st.cntT[T4H3][P2] && !st.cntT[TH4][P2])
		return Square::NONE;

	Square found = Square::NONE;
	forEachCandColSquare(pos, [&](Square sq) {
		const FType wt = pos.type(P2, sq);
		if (wt < T4)
			return true;

		if (wt == TH4) {
			// A White TH4 creates >=2 White T5 squares, so isWhiteForbiddenPointKillImpl
			// is guaranteed true whenever any Black Forbid square lies within +-4.
			for (int d = 0; d < 4; ++d) {
				const int step = Direction4[d];
				for (int k = -4; k <= 4; ++k) {
					if (k == 0)
						continue;
					Square q{sq._sq + k * step};
					if (!pos.notin(q) && pos.content[q] == Empty && pos.type(P1, q) == Forbid) {
						found = sq;
						return false;
					}
				}
			}
			return true;
		}

		// For White T4 / T4H3 (exactly one L_BLOCK_FOUR direction), find the unique
		// White T5 completion square directly via the 9-cell bitmask before probing.
		// Placing White at `sq` can never turn a non-Forbid square into a Black Forbid
		// square, so `pos.type(P1, f5) == Forbid` is an exact pre-filter that skips
		// >99% of StoneProbe constructions.
		int b4Dir = -1;
		for (int d = 0; d < 4; ++d) {
			if (pos.units[sq].line[d].p2 == Eval::L_BLOCK_FOUR) {
				b4Dir = d;
				break;
			}
		}
		if (b4Dir < 0)
			return true;

		Square f5s[8]{};
		const int f5Count = findRenjuB4CompletionSquares(pos, P2, sq, b4Dir, f5s);
		if (f5Count == 1) {
			const Square f5 = f5s[0];
			if (pos.type(P1, f5) != Forbid)
				return true;
			StoneProbe probe(pos, sq, P2);
			if (isForbidden(pos, f5)) {
				found = sq;
				return false;
			}
			return true;
		}
		if (f5Count >= 2) {
			found = sq;
			return false;
		}
		return true;
	});
	return found;
}
