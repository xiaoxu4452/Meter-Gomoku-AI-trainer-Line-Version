// SPDX-License-Identifier: GPL-3.0-only
//
// Copyright (C) 2024-2026 Momoku contributors
//
// This file is part of Momoku.

#include "move.h"
#include "position.h"
#include "rules/renju.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

extern uint64_t Zobrist[SIDE_NUM][BOARD_LENGTH * BOARD_LENGTH];

namespace {

static_assert(RULE_BOARD_SIZE * RULE_BOARD_SIZE <= std::numeric_limits<uint8_t>::max(),
			  "The 15x15 rule must fit StateInfo::cntT.");

struct PositionSnapshot {
	int gameSize = 0;
	int moveCount = 0;
	Piece sideToMove = Empty;
	std::array<uint64_t, BOARD_LENGTH> codeLR{};
	std::array<uint64_t, BOARD_LENGTH> codeUD{};
	std::array<uint64_t, 2 * BOARD_LENGTH - 1> codeMain{};
	std::array<uint64_t, 2 * BOARD_LENGTH - 1> codeVice{};
	std::array<Piece, BOARD_SIZE> content{};
	std::array<uint8_t, BOARD_SIZE> candidates{};
	std::array<Unit, BOARD_SIZE> units{};
	std::array<uint8_t, BOARD_SIZE> typePairs{};
	StateInfo state{};
};

class TestFailure : public std::runtime_error {
  public:
	explicit TestFailure(const std::string& message) : std::runtime_error(message) {}
};

void check(bool condition, const std::string& message) {
	if (!condition)
		throw TestFailure(message);
}

int raw_index(Square square) {
	return static_cast<int>(square);
}

std::string square_name(Square square) {
	return "(" + std::to_string(square.x()) + "," + std::to_string(square.y()) + ")";
}

uint64_t piece_code(Piece piece) {
	switch (piece) {
	case P1:
		return C_P1;
	case P2:
		return C_P2;
	case Empty:
		return C_Empty;
	case Invalid:
		return C_Invalid;
	}
	throw TestFailure("unknown piece code");
}

bool same_unit(const Unit& lhs, const Unit& rhs) {
	if (lhs.typePair != rhs.typePair || lhs.square != rhs.square)
		return false;
	for (int direction = 0; direction < 4; ++direction) {
		if (lhs.line[direction].p1 != rhs.line[direction].p1 || lhs.line[direction].p2 != rhs.line[direction].p2)
			return false;
	}
	return true;
}

bool same_state(const StateInfo& lhs, const StateInfo& rhs) {
	for (int type = 0; type < FTYPE_NUM; ++type)
		for (int side = P1; side < SIDE_NUM; ++side)
			if (lhs.cntT[type][side] != rhs.cntT[type][side])
				return false;

	for (int col = 0; col < 16; ++col)
		if (lhs.candCol[col] != rhs.candCol[col] || lhs.occCol[col] != rhs.occCol[col])
			return false;

	return lhs.valueP1 == rhs.valueP1 && lhs.T5Square == rhs.T5Square &&
		   lhs.restoredNeighbors == rhs.restoredNeighbors && lhs.move == rhs.move && lhs.key == rhs.key &&
		   lhs.range.x1 == rhs.range.x1 && lhs.range.y1 == rhs.range.y1 && lhs.range.x2 == rhs.range.x2 &&
		   lhs.range.y2 == rhs.range.y2;
}

} // namespace

class PositionTestAccess {
  public:
	static PositionSnapshot snapshot(const Position& position) {
		PositionSnapshot result;
		result.gameSize = position._gameSize;
		result.moveCount = position._cntMove;
		result.sideToMove = position._side_to_move;

		std::copy(std::begin(position.codeLR), std::end(position.codeLR), result.codeLR.begin());
		std::copy(std::begin(position.codeUD), std::end(position.codeUD), result.codeUD.begin());
		std::copy(std::begin(position.codeMain), std::end(position.codeMain), result.codeMain.begin());
		std::copy(std::begin(position.codeVice), std::end(position.codeVice), result.codeVice.begin());
		std::copy(std::begin(position.content), std::end(position.content), result.content.begin());
		for (int x = 0; x < position._gameSize; ++x)
			for (int y = 0; y < position._gameSize; ++y)
				result.candidates[raw_index(Square(x, y))] = position.cand(Square(x, y)) ? 1 : 0;
		std::copy(std::begin(position.units), std::end(position.units), result.units.begin());
		for (int raw = 0; raw < BOARD_SIZE; ++raw)
			result.typePairs[raw] = position.units[raw].typePair;
		result.state = position._st[position._cntMove];
		return result;
	}

	static const Unit& unit_at(const Position& position, int x, int y) {
		return position.units[raw_index(Square(x, y))];
	}

	static void set_t5_square(Position& position, Square square) {
		position._st[position._cntMove].T5Square = square;
	}

	static int previous_t5_count(const Position& position, Piece side) {
		return position._cntMove > 0 ? position._st[position._cntMove - 1].cntT[T5][side] : 0;
	}
};

namespace {

class ReferenceBoard {
  public:
	explicit ReferenceBoard(int boardSize = RULE_BOARD_SIZE) : size_(boardSize), cells_(boardSize * boardSize, Empty) {}

	int size() const {
		return size_;
	}
	int move_count() const {
		return static_cast<int>(history_.size());
	}
	Piece side_to_move() const {
		return sideToMove_;
	}
	const std::vector<Square>& history() const {
		return history_;
	}

	Piece at(int x, int y) const {
		if (x < 0 || y < 0 || x >= size_ || y >= size_)
			return Invalid;
		return cells_[index(x, y)];
	}

	void play(Square square) {
		check(square.x() >= 0 && square.y() >= 0 && square.x() < size_ && square.y() < size_,
			  "reference move outside board " + square_name(square));
		check(at(square.x(), square.y()) == Empty, "reference move on occupied square " + square_name(square));
		cells_[index(square.x(), square.y())] = sideToMove_;
		history_.push_back(square);
		sideToMove_ = ~sideToMove_;
	}

	void undo() {
		check(!history_.empty(), "reference undo on empty history");
		sideToMove_ = ~sideToMove_;
		const Square square = history_.back();
		cells_[index(square.x(), square.y())] = Empty;
		history_.pop_back();
	}

	std::vector<Square> empty_squares() const {
		std::vector<Square> result;
		result.reserve(size_ * size_ - static_cast<int>(history_.size()));
		for (int x = 0; x < size_; ++x)
			for (int y = 0; y < size_; ++y)
				if (at(x, y) == Empty)
					result.emplace_back(x, y);
		return result;
	}

  private:
	int index(int x, int y) const {
		return x * size_ + y;
	}

	int size_;
	std::vector<Piece> cells_;
	std::vector<Square> history_;
	Piece sideToMove_ = P1;
};

struct ReferenceDerived {
	std::array<uint64_t, BOARD_LENGTH> codeLR{};
	std::array<uint64_t, BOARD_LENGTH> codeUD{};
	std::array<uint64_t, 2 * BOARD_LENGTH - 1> codeMain{};
	std::array<uint64_t, 2 * BOARD_LENGTH - 1> codeVice{};
	std::array<Piece, BOARD_SIZE> content{};
	std::array<uint16_t, BOARD_SIZE> candidates{};
	std::array<uint8_t, BOARD_SIZE> typePairs{};
	std::array<std::array<int, SIDE_NUM>, FTYPE_NUM> typeCount{};
	int64_t valueP1 = 0;
	Key key = 5211314;
	Range range{};
};

Piece internal_at(const ReferenceBoard& board, int absoluteX, int absoluteY) {
	return board.at(absoluteX - BOARD_BOUNDARY, absoluteY - BOARD_BOUNDARY);
}

int internal_index(int x, int y) {
	return ((x + BOARD_BOUNDARY) << 5) | (y + BOARD_BOUNDARY);
}

Eval::LinePatternPair reference_line(const ReferenceBoard& board, int x, int y, int dx, int dy) {
	uint64_t code = 0;
	for (int offset = -4; offset <= 4; ++offset) {
		if (offset == 0)
			continue;

		// decodeLine() receives a nine-cell window with the candidate square
		// still occupying bits 8..9. It removes that center slot internally.
		const int packedIndex = offset + 4;
		code |= piece_code(board.at(x + offset * dx, y + offset * dy)) << (2 * packedIndex);
	}
	return Eval::decodeLine(code);
}

ReferenceDerived derive(const ReferenceBoard& board) {
	ReferenceDerived result;

	for (int absoluteX = 0; absoluteX < BOARD_LENGTH; ++absoluteX) {
		for (int absoluteY = 0; absoluteY < BOARD_LENGTH; ++absoluteY) {
			const Piece piece = internal_at(board, absoluteX, absoluteY);
			const uint64_t code = piece_code(piece);
			const int raw = (absoluteX << 5) | absoluteY;
			result.content[raw] = piece;
			result.codeLR[absoluteX] |= code << (2 * absoluteY);
			result.codeUD[absoluteY] |= code << (2 * absoluteX);
			result.codeMain[absoluteX - absoluteY + BOARD_LENGTH - 1] |= code << (2 * absoluteY);
			result.codeVice[absoluteX + absoluteY] |= code << (2 * absoluteY);
		}
	}

	constexpr std::array<std::array<int, 2>, 4> directions{{{{0, 1}}, {{1, 0}}, {{1, 1}}, {{-1, 1}}}};
	constexpr std::array<std::array<int, 2>, 8> knightOffsets{
		{{{1, 2}}, {{1, -2}}, {{-1, 2}}, {{-1, -2}}, {{2, 1}}, {{2, -1}}, {{-2, 1}}, {{-2, -1}}}};
	for (int x = 0; x < board.size(); ++x) {
		for (int y = 0; y < board.size(); ++y) {
			const Piece piece = board.at(x, y);
			if (piece == Empty)
				continue;

			for (const auto& direction : directions) {
				for (int offset = -3; offset <= 3; ++offset) {
					if (offset == 0)
						continue;
					const int targetX = x + offset * direction[0];
					const int targetY = y + offset * direction[1];
					if (board.at(targetX, targetY) == Empty)
						result.candidates[internal_index(targetX, targetY)] = 1;
				}
			}
			for (const auto& offset : knightOffsets) {
				const int targetX = x + offset[0];
				const int targetY = y + offset[1];
				if (board.at(targetX, targetY) == Empty)
					result.candidates[internal_index(targetX, targetY)] = 1;
			}
		}
	}

	for (size_t ply = 0; ply < board.history().size(); ++ply) {
		Square mutableMove = board.history()[ply];
		const Square& move = mutableMove;
		const Piece side = ply % 2 == 0 ? P1 : P2;
		result.key ^= Zobrist[side][raw_index(mutableMove)];

		result.range.x1 = std::max(0, std::min(result.range.x1, move.x() - CAND_RANGE));
		result.range.y1 = std::max(0, std::min(result.range.y1, move.y() - CAND_RANGE));
		result.range.x2 = std::min(board.size() - 1, std::max(result.range.x2, move.x() + CAND_RANGE));
		result.range.y2 = std::min(board.size() - 1, std::max(result.range.y2, move.y() + CAND_RANGE));
	}

	for (int x = 0; x < board.size(); ++x) {
		for (int y = 0; y < board.size(); ++y) {
			if (board.at(x, y) != Empty)
				continue;

			const Eval::LinePatternPair lines[4] = {
				reference_line(board, x, y, 0, 1),
				reference_line(board, x, y, 1, 0),
				reference_line(board, x, y, 1, 1),
				reference_line(board, x, y, -1, 1),
			};

			const Eval::CombEntry p1 = Eval::combine(lines[0][P1], lines[1][P1], lines[2][P1], lines[3][P1]);
			const Eval::CombEntry p2 = Eval::combine(lines[0][P2], lines[1][P2], lines[2][P2], lines[3][P2]);
			result.valueP1 += Eval::emptyPointWeight(p1.index()) - Eval::emptyPointWeight(p2.index());
			++result.typeCount[p1.type()][P1];
			++result.typeCount[p2.type()][P2];
			const int raw = internal_index(x, y);
			result.typePairs[raw] = static_cast<uint8_t>(p1.type() | (p2.type() << 4));
		}
	}

	return result;
}

void check_snapshot_equal(const PositionSnapshot& actual, const PositionSnapshot& expected, std::string_view context) {
	const std::string prefix(context);
	check(actual.gameSize == expected.gameSize, prefix + ": game size changed after undo");
	check(actual.moveCount == expected.moveCount, prefix + ": move count changed after undo");
	check(actual.sideToMove == expected.sideToMove, prefix + ": side to move changed after undo");
	check(actual.codeLR == expected.codeLR, prefix + ": horizontal code changed after undo");
	check(actual.codeUD == expected.codeUD, prefix + ": vertical code changed after undo");
	check(actual.codeMain == expected.codeMain, prefix + ": main diagonal code changed after undo");
	check(actual.codeVice == expected.codeVice, prefix + ": anti diagonal code changed after undo");
	check(actual.content == expected.content, prefix + ": board content changed after undo");
	check(actual.candidates == expected.candidates, prefix + ": candidate cache changed after undo");
	check(actual.typePairs == expected.typePairs, prefix + ": tactical-type cache changed after undo");
	check(same_state(actual.state, expected.state), prefix + ": StateInfo changed after undo");
	for (int raw = 0; raw < BOARD_SIZE; ++raw)
		check(same_unit(actual.units[raw], expected.units[raw]),
			  prefix + ": Unit changed after undo at raw " + std::to_string(raw));
}

void validate_position(const Position& position, const ReferenceBoard& board, std::string_view context) {
	const PositionSnapshot snapshot = PositionTestAccess::snapshot(position);
	const ReferenceDerived expected = derive(board);
	const std::string prefix(context);

	check(position.gameSize() == RULE_BOARD_SIZE, prefix + ": wrong rule board size");
	check(position.cntMove() == board.move_count(), prefix + ": wrong move count");
	check(position.side_to_move() == board.side_to_move(), prefix + ": wrong side to move");
	check(snapshot.content == expected.content, prefix + ": content differs from reference board");
	check(snapshot.codeLR == expected.codeLR, prefix + ": horizontal packed code differs from reference");
	check(snapshot.codeUD == expected.codeUD, prefix + ": vertical packed code differs from reference");
	check(snapshot.codeMain == expected.codeMain, prefix + ": main diagonal packed code differs from reference");
	check(snapshot.codeVice == expected.codeVice, prefix + ": anti diagonal packed code differs from reference");
	check(position.key() == expected.key, prefix + ": Zobrist key differs from replay reference");
	check(snapshot.state.range.x1 == expected.range.x1 && snapshot.state.range.y1 == expected.range.y1 &&
			  snapshot.state.range.x2 == expected.range.x2 && snapshot.state.range.y2 == expected.range.y2,
		  prefix + ": candidate range differs from reference");
	check(snapshot.state.valueP1 == expected.valueP1, prefix + ": incremental evaluation differs from full scan");
	check(expected.valueP1 >= std::numeric_limits<int32_t>::min() &&
			  expected.valueP1 <= std::numeric_limits<int32_t>::max(),
		  prefix + ": reference evaluation exceeds StateInfo::valueP1 range");

	for (int type = 0; type < FTYPE_NUM; ++type) {
		for (int side = P1; side < SIDE_NUM; ++side) {
			check(snapshot.state.cntT[type][side] == expected.typeCount[type][side],
				  prefix + ": threat count differs for type " + std::to_string(type) + ", side " +
					  std::to_string(side));
		}
	}

	for (int x = 0; x < board.size(); ++x) {
		for (int y = 0; y < board.size(); ++y) {
			const Square square(x, y);
			const int raw = raw_index(square);
			if (board.at(x, y) != Empty)
				continue;

			const Eval::LinePatternPair lines[4] = {
				reference_line(board, x, y, 0, 1),
				reference_line(board, x, y, 1, 0),
				reference_line(board, x, y, 1, 1),
				reference_line(board, x, y, -1, 1),
			};
			const Eval::CombEntry expectedP1 = Eval::combine(lines[0][P1], lines[1][P1], lines[2][P1], lines[3][P1]);
			const Eval::CombEntry expectedP2 = Eval::combine(lines[0][P2], lines[1][P2], lines[2][P2], lines[3][P2]);
			const auto actualPair = snapshot.units[raw].combPair();

			check(snapshot.units[raw].line[0].p1 == lines[0].p1 && snapshot.units[raw].line[0].p2 == lines[0].p2 &&
					  snapshot.units[raw].line[1].p1 == lines[1].p1 && snapshot.units[raw].line[1].p2 == lines[1].p2 &&
					  snapshot.units[raw].line[2].p1 == lines[2].p1 && snapshot.units[raw].line[2].p2 == lines[2].p2 &&
					  snapshot.units[raw].line[3].p1 == lines[3].p1 && snapshot.units[raw].line[3].p2 == lines[3].p2,
				  prefix + ": per-square line cache differs at " + square_name(square));
			check(actualPair[P1].raw == expectedP1.raw && actualPair[P2].raw == expectedP2.raw,
				  prefix + ": combined pair lookup differs at " + square_name(square));
			check(position.type(P1, square) == expectedP1.type() &&
					  position.value(P1, square) == Eval::emptyPointWeight(expectedP1.index()),
				  prefix + ": P1 evaluation differs at " + square_name(square));
			check(position.type(P2, square) == expectedP2.type() &&
					  position.value(P2, square) == Eval::emptyPointWeight(expectedP2.index()),
				  prefix + ": P2 evaluation differs at " + square_name(square));
			check(snapshot.typePairs[raw] == expected.typePairs[raw],
				  prefix + ": tactical-type cache differs at " + square_name(square));
			check(snapshot.candidates[raw] == expected.candidates[raw],
				  prefix + ": candidate count differs at " + square_name(square));
		}
	}

	const Piece opponent = ~position.side_to_move();
	// T5Square is a single-slot witness cache populated when the move just played
	// transitions the opponent's T5 count from 0 to 1. If the opponent already
	// held a T5 before this move (e.g. an un-terminated human blunder or random
	// round-trip sequence), T5Square may remain stale and consumers scan st.range.
	const Piece us = position.side_to_move();
	if (PositionTestAccess::previous_t5_count(position, opponent) == 0 && snapshot.state.cntT[T5][us] == 0 &&
		snapshot.state.cntT[T5][opponent] == 1) {
		const Square cached = snapshot.state.T5Square;
		check(!position.notin(cached) && position[cached] == Empty && position.type(opponent, cached) == T5,
			  prefix + ": T5 cache is not a valid opponent winning point");
	}
}

uint64_t swap_colors(uint64_t code) {
	uint64_t result = 0;
	for (int index = 0; index < 8; ++index) {
		uint64_t cell = (code >> (2 * index)) & 0x3;
		if (cell == C_P1)
			cell = C_P2;
		else if (cell == C_P2)
			cell = C_P1;
		result |= cell << (2 * index);
	}
	return result;
}

uint64_t expand_line_code(uint64_t compactCode) {
	return (compactCode & 0x00FFULL) | ((compactCode & 0xFF00ULL) << 2);
}

uint64_t line_code(std::string_view shape) {
	check(shape.size() == 9, "line-pattern fixture must contain nine cells");
	uint64_t code = 0;
	for (size_t index = 0; index < shape.size(); ++index) {
		PieceCode piece = C_Empty;
		if (shape[index] == 'X')
			piece = C_P1;
		else if (shape[index] == 'O')
			piece = C_P2;
		else
			check(shape[index] == '_', "unknown line-pattern fixture symbol");
		code |= static_cast<uint64_t>(piece) << (2 * index);
	}
	return code;
}

void test_eval_line_pattern_contract() {
	constexpr std::array<std::pair<std::string_view, Eval::LinePattern>, Eval::LINE_PATTERN_NB> fixtures{{
		{"____X____", Eval::L_NONE},
		{"X___X____", Eval::L_TWO_SPLIT},
		{"___XXO___", Eval::L_TWO_ADJACENT},
		{"_X__X____", Eval::L_OPEN_TWO_WIDE},
		{"__X_X____", Eval::L_OPEN_TWO_SPLIT},
		{"___XX____", Eval::L_OPEN_TWO_ADJACENT},
		{"X_X_X____", Eval::L_THREE_GAPPED},
		{"_X_XXO___", Eval::L_THREE_SPLIT},
		{"__XXXO___", Eval::L_THREE_STRAIGHT},
		{"_X_XX____", Eval::L_OPEN_THREE_SPLIT},
		{"__XXX____", Eval::L_OPEN_THREE_STRAIGHT},
		{"OXXXX____", Eval::L_BLOCK_FOUR},
		{"_XXXX____", Eval::L_OPEN_FOUR},
		{"XXXXX____", Eval::L_FIVE},
		{"XXX_X_XXX", Eval::L_DOUBLE_FOUR},
		{"XXXXXX___", Eval::L_OVERLINE},
	}};

	for (const auto& [shape, expected] : fixtures) {
		const Eval::LinePattern actual = Eval::decodeLine(line_code(shape)).p1;
		check(actual == expected, "line-pattern fixture '" + std::string(shape) + "' classified as " +
									  std::to_string(actual) + ", expected " + std::to_string(expected));
	}
}

void test_eval_lookup_color_symmetry() {
	check(Eval::decodeLine(0).p1 == Eval::L_NONE && Eval::decodeLine(0).p2 == Eval::L_NONE,
		  "empty line must have no pattern");

	uint64_t legacySignature = 1469598103934665603ULL;
	for (uint64_t code = 0; code < Eval::LINE_CODE_NB; ++code) {
		const Eval::LinePatternPair normal = Eval::LINE_TABLE[code];
		const Eval::LinePatternPair swapped = Eval::LINE_TABLE[swap_colors(code)];
		check(normal.p1 == swapped.p2 && normal.p2 == swapped.p1,
			  "evaluation lookup violates color symmetry at code " + std::to_string(code));
		legacySignature ^= std::bit_cast<uint8_t>(normal);
		legacySignature *= 1099511628211ULL;
	}
	check(legacySignature == 0xdf59da632af9be39ULL,
		  "readable line matcher no longer reproduces the legacy 65536-entry table");
}

void test_line_defence_lookup_contract() {
	for (uint32_t code = 0; code < Eval::LINE_CODE_NB; ++code) {
		const uint64_t rawCode = expand_line_code(code);
		for (Piece attacker : {P1, P2}) {
			uint8_t expected = 0;
			if (Eval::lineThreat(Eval::LINE_TABLE[code][attacker]) >= TH3) {
				const uint32_t defender = static_cast<uint32_t>((~attacker) + 1);
				for (int bit = 0; bit < 8; ++bit) {
					const int shift = 2 * bit;
					if (((code >> shift) & 0b11U) == C_Empty &&
						Eval::lineThreat(Eval::LINE_TABLE[code | (defender << shift)][attacker]) < TH3)
						expected |= static_cast<uint8_t>(1U << bit);
				}
			}

			const uint8_t actual = Eval::lineDefenceMask(rawCode, attacker);
			check(actual == expected, "line-defence LUT mismatch at code " + std::to_string(code));
			check(actual == Eval::lineDefenceMask(expand_line_code(swap_colors(code)), ~attacker),
				  "line-defence LUT violates color symmetry at code " + std::to_string(code));
		}
	}
}

void test_comb_index_contract() {
	std::array<bool, Eval::COMB_NB> seen{};
	int uniqueCount = 0;

	for (int a = 0; a < Eval::LINE_PATTERN_NB; ++a) {
		for (int b = a; b < Eval::LINE_PATTERN_NB; ++b) {
			for (int c = b; c < Eval::LINE_PATTERN_NB; ++c) {
				for (int d = c; d < Eval::LINE_PATTERN_NB; ++d) {
					std::array<int, 4> permutation{a, b, c, d};
					const Eval::CombEntry expected =
						Eval::combine(static_cast<Eval::LinePattern>(a), static_cast<Eval::LinePattern>(b),
									  static_cast<Eval::LinePattern>(c), static_cast<Eval::LinePattern>(d));
					check(expected.index() < Eval::COMB_NB, "comb index is outside the dense table");
					check(!seen[expected.index()], "two unordered line combinations share a comb index");
					seen[expected.index()] = true;
					++uniqueCount;

					do {
						const Eval::CombEntry actual = Eval::combine(static_cast<Eval::LinePattern>(permutation[0]),
																	 static_cast<Eval::LinePattern>(permutation[1]),
																	 static_cast<Eval::LinePattern>(permutation[2]),
																	 static_cast<Eval::LinePattern>(permutation[3]));
						check(actual.raw == expected.raw, "comb index or threat type depends on direction order");
					} while (std::next_permutation(permutation.begin(), permutation.end()));
				}
			}
		}
	}

	check(uniqueCount == Eval::COMB_NB && std::all_of(seen.begin(), seen.end(), [](bool value) { return value; }),
		  "comb indices are not dense");
	check(Eval::combine(Eval::L_BLOCK_FOUR, Eval::L_BLOCK_FOUR, Eval::L_NONE, Eval::L_NONE).type() == TH4,
		  "two block fours must combine into TH4");
	check(Eval::combine(Eval::L_BLOCK_FOUR, Eval::L_OPEN_THREE_SPLIT, Eval::L_NONE, Eval::L_NONE).type() == T4H3,
		  "block-four plus open-three must combine into T4H3");
	check(Eval::combine(Eval::L_OPEN_THREE_SPLIT, Eval::L_OPEN_THREE_STRAIGHT, Eval::L_NONE, Eval::L_NONE).type() ==
			  TDH3,
		  "two open threes must combine into TDH3");
	check(Eval::combine(Eval::L_FIVE, Eval::L_DOUBLE_FOUR, Eval::L_NONE, Eval::L_NONE).type() == T5,
		  "a five must dominate every weaker line pattern");

	uint64_t legacySignature = 1469598103934665603ULL;
	for (int a = 0; a < Eval::LINE_PATTERN_NB; ++a) {
		for (int b = 0; b < Eval::LINE_PATTERN_NB; ++b) {
			for (int c = 0; c < Eval::LINE_PATTERN_NB; ++c) {
				for (int d = 0; d < Eval::LINE_PATTERN_NB; ++d) {
					const Eval::CombEntry entry =
						Eval::combine(static_cast<Eval::LinePattern>(a), static_cast<Eval::LinePattern>(b),
									  static_cast<Eval::LinePattern>(c), static_cast<Eval::LinePattern>(d));
					const uint64_t legacyEntry = static_cast<uint64_t>(entry.type()) |
												 (static_cast<uint64_t>(Eval::emptyPointWeight(entry.index())) << 8);
					legacySignature ^= legacyEntry;
					legacySignature *= 1099511628211ULL;
				}
			}
		}
	}
	check(legacySignature == 0x91fc8d3828af6f6bULL, "comb threat/value lookup no longer reproduces the legacy table");
}

void write_weight_fixture(const std::filesystem::path& path, std::string_view kind, int base) {
	std::ofstream output(path);
	check(static_cast<bool>(output), "cannot create temporary weight table");
	output << "momoku-weight-table-v1 " << kind << ' ' << Eval::COMB_NB << '\n';
	for (int index = 0; index < Eval::COMB_NB; ++index) {
		output << base + index % 97;
		if (kind == "policy")
			output << ' ' << base + 1000 + index % 97;
		output << '\n';
	}
	check(static_cast<bool>(output), "cannot write temporary weight table");
}

void test_independent_weight_tables() {
	const auto parent = std::filesystem::temp_directory_path();
	std::random_device random;
	std::filesystem::path tempDirectory;
	do {
		tempDirectory = parent / ("momoku-weight-test-" + std::to_string(random()));
	} while (!std::filesystem::create_directory(tempDirectory));
	struct Cleanup {
		std::filesystem::path directory;
		~Cleanup() {
			std::error_code error;
			std::filesystem::remove_all(directory, error);
		}
	} cleanup{tempDirectory};
	const auto evalPath = tempDirectory / "eval.txt";
	const auto policyPath = tempDirectory / "policy.txt";
	const auto truncatedPath = tempDirectory / "truncated.txt";

	Eval::resetWeightTable(Eval::WeightTableKind::EmptyPoint);
	Eval::resetWeightTable(Eval::WeightTableKind::Policy);
	const auto defaultEval = Eval::EMPTY_POINT_WEIGHTS;
	const auto defaultPolicy = Eval::POLICY_WEIGHTS;

	write_weight_fixture(evalPath, "eval", -1000);
	write_weight_fixture(policyPath, "policy", 2000);
	std::string error;
	const bool evalLoaded = Eval::loadWeightTable(Eval::WeightTableKind::EmptyPoint, evalPath, error);
	check(evalLoaded, "valid eval weight table failed to load: " + error);
	check(Eval::EMPTY_POINT_WEIGHTS[0] == -1000 && Eval::EMPTY_POINT_WEIGHTS[96] == -904,
		  "eval weight table loaded incorrect values");
	check(Eval::POLICY_WEIGHTS == defaultPolicy, "loading eval weights modified policy weights");

	{
		std::ofstream output(truncatedPath);
		output << "momoku-weight-table-v1 eval " << Eval::COMB_NB << "\n1\n2\n";
	}
	const auto loadedEval = Eval::EMPTY_POINT_WEIGHTS;
	check(!Eval::loadWeightTable(Eval::WeightTableKind::EmptyPoint, truncatedPath, error),
		  "truncated eval table unexpectedly loaded");
	check(Eval::EMPTY_POINT_WEIGHTS == loadedEval, "failed eval load partially modified the live table");

	{
		std::ofstream output(truncatedPath);
		output << "momoku-weight-table-v1 eval " << Eval::COMB_NB << "\n40000\n";
	}
	check(!Eval::loadWeightTable(Eval::WeightTableKind::EmptyPoint, truncatedPath, error),
		  "out-of-range eval weight unexpectedly loaded");
	check(Eval::EMPTY_POINT_WEIGHTS == loadedEval, "out-of-range eval load modified the live table");

	write_weight_fixture(truncatedPath, "eval", 0);
	{
		std::ofstream output(truncatedPath, std::ios::app);
		output << "trailing-data\n";
	}
	check(!Eval::loadWeightTable(Eval::WeightTableKind::EmptyPoint, truncatedPath, error),
		  "eval table with trailing data unexpectedly loaded");
	check(Eval::EMPTY_POINT_WEIGHTS == loadedEval, "trailing-data eval load modified the live table");

	const bool policyLoaded = Eval::loadWeightTable(Eval::WeightTableKind::Policy, policyPath, error);
	check(policyLoaded, "valid policy weight table failed to load: " + error);
	check(Eval::POLICY_WEIGHTS[0] == Eval::PolicyWeightPair{2000, 3000} &&
			  Eval::POLICY_WEIGHTS[96] == Eval::PolicyWeightPair{2096, 3096},
		  "policy weight table loaded incorrect values");
	check(Eval::EMPTY_POINT_WEIGHTS == loadedEval, "loading policy weights modified eval weights");
	Position weightedPosition(RULE_BOARD_SIZE);
	const Square centre(RULE_BOARD_SIZE / 2, RULE_BOARD_SIZE / 2);
	check(weightedPosition.value(P1, centre) == -1000 &&
			  weightedPosition.policy(P1, centre) == Eval::PolicyWeightPair{2000, 3000} &&
			  weightedPosition.policyScore(P1, centre) == 5000,
		  "Position does not query eval and policy through independent tables");
	check(!Eval::loadWeightTable(Eval::WeightTableKind::EmptyPoint, policyPath, error),
		  "policy table unexpectedly loaded as an eval table");
	check(Eval::EMPTY_POINT_WEIGHTS == loadedEval, "wrong-kind table load modified eval weights");

	Eval::resetWeightTable(Eval::WeightTableKind::EmptyPoint);
	Eval::resetWeightTable(Eval::WeightTableKind::Policy);
	check(Eval::EMPTY_POINT_WEIGHTS == defaultEval && Eval::POLICY_WEIGHTS == defaultPolicy,
		  "reset did not restore internal default weight tables");
}

void test_straight_three_four_points() {
	Position position(RULE_BOARD_SIZE);
	ReferenceBoard board;
	const std::array<Square, 5> sequence{
		Square(5, 7), Square(0, 0), Square(6, 7), Square(0, 1), Square(7, 7),
	};

	for (Square move : sequence) {
		position.make_move(move);
		board.play(move);
	}

	validate_position(position, board, "straight three");
	check(position.type(P1, Square(4, 7)) == TH4, "fixture did not create the expected P1 TH4 point");
	check(position.type(P1, Square(3, 7)) == T4, "fixture did not create the expected P1 T4 witness");
	check(position.st().cntT[TH4][P1] > 0, "fixture has no P1 TH4 threat");
	check(position.st().cntT[T4][P1] > 0, "P1 TH4 threat has no counted T4 witness");
}

void test_open_four_with_four_three_companions() {
	// Position reached during consecutive protocol searches.
	const std::array<Square, 13> sequence{{
		{7, 7},
		{8, 8},
		{6, 7},
		{7, 9},
		{7, 6},
		{5, 8},
		{9, 8},
		{9, 7},
		{6, 10},
		{6, 8},
		{5, 7},
		{7, 8},
		{4, 8},
	}};
	Position position(RULE_BOARD_SIZE);
	ReferenceBoard board;
	for (Square move : sequence) {
		position.make_move(move);
		board.play(move);
	}
	validate_position(position, board, "open four with four-three companions");
	check(position.type(P1, Square(4, 7)) == TH4, "expected an open four at (4,7)");
	check(position.type(P1, Square(3, 7)) == T4H3 && position.type(P1, Square(8, 7)) == T4H3,
		  "both companion squares should be four-threes");
	check(position.st().cntT[T4][P1] == 0, "unexpected plain four in the protocol position");
}

void validate_candidate_contract(const Position& position, std::string_view context);

void run_round_trip(uint32_t seed, int moveCount) {
	Position position(RULE_BOARD_SIZE);
	ReferenceBoard board;
	std::mt19937 rng(seed);
	std::vector<PositionSnapshot> snapshots;
	snapshots.push_back(PositionTestAccess::snapshot(position));
	validate_position(position, board, "initial seed " + std::to_string(seed));

	validate_candidate_contract(position, "initial candidate contract, seed " + std::to_string(seed));

	for (int ply = 0; ply < moveCount; ++ply) {
		std::vector<Square> legal = board.empty_squares();
		check(!legal.empty(), "test requested more moves than fit on the board");
		const Square move = legal[std::uniform_int_distribution<size_t>(0, legal.size() - 1)(rng)];
		position.make_move(move);
		board.play(move);
		validate_position(position, board, "after ply " + std::to_string(ply + 1) + ", seed " + std::to_string(seed));
		validate_candidate_contract(position, "candidate contract after ply " + std::to_string(ply + 1) + ", seed " +
												  std::to_string(seed));
		snapshots.push_back(PositionTestAccess::snapshot(position));
	}

	for (int ply = moveCount; ply > 0; --ply) {
		position.undo();
		board.undo();
		check_snapshot_equal(PositionTestAccess::snapshot(position), snapshots[ply - 1],
							 "after undo to ply " + std::to_string(ply - 1) + ", seed " + std::to_string(seed));
		validate_position(position, board,
						  "validated undo to ply " + std::to_string(ply - 1) + ", seed " + std::to_string(seed));
		validate_candidate_contract(position, "candidate contract after undo to ply " + std::to_string(ply - 1) +
												  ", seed " + std::to_string(seed));
	}
}

void check_eval_modes(const Position& classical, const Position& skipped, std::string_view context) {
	auto expected = PositionTestAccess::snapshot(classical);
	const auto actual = PositionTestAccess::snapshot(skipped);
	check(actual.state.valueP1 == 0, "disabled classical evaluation was updated");
	// Only the unused global sum may differ. All search-visible state must match.
	expected.state.valueP1 = 0;
	check_snapshot_equal(actual, expected, context);
	check(genRootMove(classical) == genRootMove(skipped), "disabling classical evaluation changed root moves");
	for (int x = 0; x < RULE_BOARD_SIZE; ++x)
		for (int y = 0; y < RULE_BOARD_SIZE; ++y) {
			const Square square(x, y);
			if (classical[square] != Empty)
				continue;
			for (Piece side : {P1, P2})
				check(classical.policyScore(side, square) == skipped.policyScore(side, square),
					  "disabling classical evaluation changed policy scores");
		}
}

void check_eval_mode_copies(const Position& classical, const Position& skipped, Square move) {
	Position classicalCopy(classical);
	Position skippedCopy(skipped);
	// Assign over the opposite mode, including its existing state history.
	Position classicalAssigned(skipped);
	Position skippedAssigned(classical);
	classicalAssigned = classical;
	skippedAssigned = skipped;
	for (Position* position : {&classicalCopy, &skippedCopy, &classicalAssigned, &skippedAssigned})
		position->make_move(move);
	check_eval_modes(classicalCopy, skippedCopy, "copy constructor, continued move");
	check_eval_modes(classicalAssigned, skippedAssigned, "assignment, continued move");
	check_snapshot_equal(PositionTestAccess::snapshot(classicalAssigned), PositionTestAccess::snapshot(classicalCopy),
						 "classical assignment mode");
	for (Position* position : {&classicalCopy, &skippedCopy, &classicalAssigned, &skippedAssigned})
		position->undo();
	check_snapshot_equal(PositionTestAccess::snapshot(classicalAssigned), PositionTestAccess::snapshot(classical),
						 "classical assignment undo");
	check_snapshot_equal(PositionTestAccess::snapshot(skippedAssigned), PositionTestAccess::snapshot(skipped),
						 "skipped assignment undo");
}

void test_optional_classical_eval() {
	Position classical;
	Position skipped(RULE_BOARD_SIZE, false);
	ReferenceBoard board;
	std::mt19937 rng(0xC0FFEEU);
	std::vector<PositionSnapshot> snapshots{PositionTestAccess::snapshot(skipped)};
	check_eval_modes(classical, skipped, "empty board");
	bool sawNonzeroEval = false;
	for (int ply = 0; ply < RULE_BOARD_SIZE * RULE_BOARD_SIZE; ++ply) {
		const auto legal = board.empty_squares();
		const Square move = legal[std::uniform_int_distribution<size_t>(0, legal.size() - 1)(rng)];
		if (ply % 32 == 0)
			check_eval_mode_copies(classical, skipped, move);
		classical.make_move(move);
		skipped.make_move(move);
		board.play(move);
		sawNonzeroEval |= classical.st().valueP1 != 0;
		check_eval_modes(classical, skipped, "paired make_move");
		snapshots.push_back(PositionTestAccess::snapshot(skipped));
	}
	check(sawNonzeroEval, "fixture never distinguished the evaluation modes");
	for (int ply = RULE_BOARD_SIZE * RULE_BOARD_SIZE; ply > 0; --ply) {
		classical.undo();
		skipped.undo();
		board.undo();
		check_eval_modes(classical, skipped, "paired undo");
		check_snapshot_equal(PositionTestAccess::snapshot(skipped), snapshots[ply - 1], "skipped round trip");
		// Reuse a state slot for a different branch before continuing the unwind.
		const auto legal = board.empty_squares();
		const Square branch = legal[std::uniform_int_distribution<size_t>(0, legal.size() - 1)(rng)];
		classical.make_move(branch);
		skipped.make_move(branch);
		check_eval_modes(classical, skipped, "alternate branch");
		classical.undo();
		skipped.undo();
	}
}

std::set<int> move_set(const std::vector<Square>& moves) {
	std::set<int> result;
	for (Square move : moves)
		result.insert(raw_index(move));
	return result;
}

bool is_in_square3_line4(const Position& position, Square square) {
	if (position.cand(square))
		return true;
	const int x = square.x();
	const int y = square.y();
	for (int i = 0; i < position.cntMove(); ++i) {
		const Square stone = position.moveAt(i);
		const int dx = std::abs(x - stone.x());
		const int dy = std::abs(y - stone.y());
		if (std::max(dx, dy) <= 3)
			return true;
		if ((dx == 0 && dy == 4) || (dy == 0 && dx == 4) || (dx == 4 && dy == 4))
			return true;
	}
	return false;
}

std::vector<Square> expected_candidate_moves(const Position& position, bool wide = false) {
	const StateInfo& state = position.st();
	const Piece us = position.side_to_move();
	const Piece opponent = ~us;
	std::vector<Square> expected;

	if (position.cntMove() == 0) {
		expected.emplace_back(RULE_BOARD_SIZE / 2, RULE_BOARD_SIZE / 2);
		return expected;
	}

	auto collect = [&](auto predicate) {
		for (int x = state.range.x1; x <= state.range.x2; ++x) {
			for (int y = state.range.y1; y <= state.range.y2; ++y) {
				const Square square(x, y);
				if (position[square] == Empty && predicate(square))
					expected.push_back(square);
			}
		}
	};
	auto collectNormal = [&]() {
		if (!wide) {
			collect([&](Square square) { return position.cand(square); });
			return;
		}
		for (int x = 0; x < position.gameSize(); ++x) {
			for (int y = 0; y < position.gameSize(); ++y) {
				const Square square(x, y);
				if (position[square] == Empty && is_in_square3_line4(position, square))
					expected.push_back(square);
			}
		}
	};

	if (state.cntT[T5][us]) {
		collect([&](Square square) { return position.type(us, square) == T5; });
	} else if (state.cntT[T5][opponent]) {
		const Square cached = state.T5Square;
		if (!position.notin(cached) && position[cached] == Empty && position.type(opponent, cached) == T5)
			expected.push_back(cached);
		else
			collect([&](Square square) { return position.type(opponent, square) == T5; });
	} else if (state.cntT[TH4][us]) {
		collect([&](Square square) { return position.type(us, square) == TH4; });
	} else if (state.cntT[TH4][opponent]) {
		collect(
			[&](Square square) { return position.type(us, square) >= T4 || position.type(opponent, square) >= T4; });
	} else if (state.cntT[T4H3][opponent]) {
		expected = genT4H3Defence(position);
		if (expected.empty())
			collectNormal();
	} else {
		collectNormal();
	}

	return expected;
}

void validate_candidate_contract(const Position& position, std::string_view context) {
	const std::string prefix(context);
	const std::vector<Square> expectedCompact = expected_candidate_moves(position, false);
	const std::vector<Square> expectedWide = expected_candidate_moves(position, true);
	const std::vector<Square> rootMoves = genRootMove(position);

	MovePicker compactPicker(P_main, position, nullptr, nullptr, Square::NONE, nullptr, 0, nullptr, nullptr, false);
	std::vector<Square> compactMoves;
	for (Square move = compactPicker.nextMove(); move != Square::NONE; move = compactPicker.nextMove())
		compactMoves.push_back(move);

	std::vector<Square> fallbackMoves;
	if (compactPicker.tryExpandWide()) {
		for (Square move = compactPicker.nextMove(); move != Square::NONE; move = compactPicker.nextMove())
			fallbackMoves.push_back(move);
	}
	check(!compactPicker.tryExpandWide(), prefix + ": tryExpandWide() must be idempotent");

	MovePicker widePicker(P_main, position, nullptr, nullptr, Square::NONE, nullptr, 0, nullptr, nullptr, true);
	std::vector<Square> wideMoves;
	for (Square move = widePicker.nextMove(); move != Square::NONE; move = widePicker.nextMove())
		wideMoves.push_back(move);

	for (const Square move : rootMoves) {
		check(!position.notin(move) && position[move] == Empty,
			  prefix + ": root generator returned invalid move " + square_name(move));
	}
	for (const Square move : compactMoves) {
		check(!position.notin(move) && position[move] == Empty,
			  prefix + ": compact MovePicker returned invalid move " + square_name(move));
	}
	for (const Square move : wideMoves) {
		check(!position.notin(move) && position[move] == Empty,
			  prefix + ": wide MovePicker returned invalid move " + square_name(move));
	}

	const std::set<int> expectedCompactSet = move_set(expectedCompact);
	const std::set<int> expectedWideSet = move_set(expectedWide);
	const std::set<int> rootSet = move_set(rootMoves);
	const std::set<int> compactSet = move_set(compactMoves);
	const std::set<int> wideSet = move_set(wideMoves);
	const std::set<int> fallbackSet = move_set(fallbackMoves);

	check(rootSet.size() == rootMoves.size(), prefix + ": root generator returned duplicate moves");
	check(compactSet.size() == compactMoves.size(), prefix + ": compact MovePicker returned duplicate moves");
	check(wideSet.size() == wideMoves.size(), prefix + ": wide MovePicker returned duplicate moves");
	check(fallbackSet.size() == fallbackMoves.size(), prefix + ": tryExpandWide() returned duplicate moves");
	check(rootSet == expectedWideSet, prefix + ": root candidate set violates SQUARE3_LINE4 contract");
	check(wideSet == expectedWideSet, prefix + ": wide MovePicker violates SQUARE3_LINE4 contract");
	check(compactSet == expectedCompactSet, prefix + ": compact MovePicker violates SQUARE2_LINE3 contract");

	std::set<int> unionSet = compactSet;
	for (int sq : fallbackSet) {
		check(!compactSet.contains(sq), prefix + ": tryExpandWide() overlapped with compact SQUARE2_LINE3 set");
		unionSet.insert(sq);
	}
	check(unionSet == expectedWideSet, prefix + ": compact U tryExpandWide() must equal SQUARE3_LINE4");
}

void test_opponent_t4h3_defence_generation() {
	const std::vector<Square> sequence{
		Square(3, 7), Square(4, 7), Square(0, 0), Square(5, 7), Square(2, 4),
		Square(6, 7), Square(4, 1), Square(7, 6), Square(6, 5), Square(7, 8),
	};
	Position position(RULE_BOARD_SIZE);
	for (Square move : sequence)
		position.make_move(move);

	const Square attack(7, 7);
	const std::vector<Square> expected{attack, Square(8, 7), Square(7, 5), Square(7, 9)};
	check(position.side_to_move() == P1, "T4H3 defence fixture must leave P1 to move");
	check(position.type(P2, attack) == T4H3, "opponent attack point is not T4H3");
	check(position.linePattern(P2, attack, 0) == Eval::L_OPEN_THREE_STRAIGHT,
		  "T4H3 fixture horizontal line is not a straight open three");
	check(position.linePattern(P2, attack, 1) == Eval::L_BLOCK_FOUR, "T4H3 fixture vertical line is not a block four");
	check(position.st().cntT[T5][P1] == 0 && position.st().cntT[T5][P2] == 0 && position.st().cntT[TH4][P1] == 0 &&
			  position.st().cntT[TH4][P2] == 0,
		  "a higher-priority threat masks the T4H3 defence fixture");

	const uint8_t horizontalMask = Eval::lineDefenceMask(position.lineCode(attack, 0), P2);
	const uint8_t verticalMask = Eval::lineDefenceMask(position.lineCode(attack, 1), P2);
	check(horizontalMask == ((1U << 2) | (1U << 5)), "open-three defence LUT returned unexpected points");
	check(verticalMask == (1U << 4), "block-four defence LUT returned an unexpected point");
	check(move_set(genT4H3Defence(position)) == move_set(expected),
		  "T4H3 direct-defence generator returned the wrong move set");
	check(move_set(genRootMove(position)) == move_set(expected),
		  "root generator did not restrict opponent T4H3 to exact defences");

	auto collectPicker = [&](Square ttMove) {
		MovePicker picker(P_main, position, nullptr, nullptr, ttMove);
		std::vector<Square> moves;
		for (Square move = picker.nextMove(); move != Square::NONE; move = picker.nextMove())
			moves.push_back(move);
		return moves;
	};
	check(move_set(collectPicker(Square::NONE)) == move_set(expected),
		  "MovePicker did not restrict opponent T4H3 to exact defences");
	check(move_set(collectPicker(Square(14, 14))) == move_set(expected),
		  "MovePicker admitted a non-defence TT move against T4H3");
	const std::vector<Square> validTtMoves = collectPicker(Square(8, 7));
	check(move_set(validTtMoves) == move_set(expected) && validTtMoves.size() == expected.size(),
		  "MovePicker duplicated or omitted a valid T4H3 TT defence");

	for (Square defence : expected) {
		Position defended(position);
		defended.make_move(defence);
		check(defence == attack || defended.type(P2, attack) != T4H3,
			  "generated move did not remove the opponent T4H3 combination");
	}
	validate_candidate_contract(position, "opponent T4H3 defence contract");

	const std::vector<Square> counterSequence{
		Square(3, 7), Square(4, 7), Square(0, 0), Square(5, 7), Square(0, 1),
		Square(6, 7), Square(0, 2), Square(7, 6), Square(6, 5), Square(7, 8),
	};
	Position counterPosition(RULE_BOARD_SIZE);
	for (Square move : counterSequence)
		counterPosition.make_move(move);
	const Square counter(0, 3);
	check(counterPosition.type(P1, counter) == T4, "T4H3 fixture did not create the forcing counter-threat");
	check(counterPosition.type(P2, attack) == T4H3, "counter-threat fixture lost the opponent T4H3 point");
	const std::vector<Square> counterDefences = genT4H3Defence(counterPosition);
	check(std::find(counterDefences.begin(), counterDefences.end(), counter) != counterDefences.end(),
		  "T4H3 generator pruned an own forcing counter-threat");
	validate_candidate_contract(counterPosition, "opponent T4H3 with forcing counter-threat");

	// Regression 1 (real game): own B3+ moves along lines through b4Pos=(7,7) —
	// including winning TDH3 (7,4) and TH3 (7,5) — must be preserved against
	// opponent T4H3 at (5,7) because they arm b4Pos into a counter-T4.
	const std::vector<Square> tdh3CounterSequence{
		Square(7, 1), Square(7, 3), Square(9, 4),  Square(10, 5), Square(9, 5), Square(9, 3), Square(8, 3),
		Square(6, 4), Square(5, 5), Square(10, 4), Square(10, 6), Square(9, 6), Square(8, 7), Square(6, 6),
		Square(6, 7), Square(7, 6), Square(9, 7),  Square(10, 7), Square(5, 6),
	};
	Position tdh3Pos(RULE_BOARD_SIZE);
	for (Square move : tdh3CounterSequence)
		tdh3Pos.make_move(move);
	const Square oppT4H3(5, 7);
	const Square ownTDH3(7, 4);
	const Square ownArmTH3(7, 5);
	check(tdh3Pos.side_to_move() == P2, "TDH3 counter-threat fixture must leave P2 to move");
	check(tdh3Pos.type(P1, oppT4H3) == T4H3, "TDH3 counter-threat fixture lost opponent T4H3");
	check(tdh3Pos.type(P2, ownTDH3) == TDH3, "TDH3 counter-threat fixture did not create own TDH3");
	check(tdh3Pos.st().cntT[T5][P1] == 0 && tdh3Pos.st().cntT[T5][P2] == 0 && tdh3Pos.st().cntT[TH4][P1] == 0 &&
			  tdh3Pos.st().cntT[TH4][P2] == 0,
		  "higher-priority threat masks TDH3 counter-threat fixture");
	const std::vector<Square> tdh3Defences = genT4H3Defence(tdh3Pos);
	check(std::find(tdh3Defences.begin(), tdh3Defences.end(), ownTDH3) != tdh3Defences.end(),
		  "T4H3 generator pruned an own B3+/TDH3 counter-defence through b4Pos");
	check(std::find(tdh3Defences.begin(), tdh3Defences.end(), ownArmTH3) != tdh3Defences.end(),
		  "T4H3 generator pruned an own B3+/TH3 counter-defence through b4Pos");
	const std::vector<Square> tdh3Root = genRootMove(tdh3Pos);
	check(std::find(tdh3Root.begin(), tdh3Root.end(), ownTDH3) != tdh3Root.end(),
		  "root generator pruned an own B3+/TDH3 counter-defence against T4H3");
	MovePicker tdh3TtPicker(P_main, tdh3Pos, nullptr, nullptr, ownTDH3);
	check(tdh3TtPicker.nextMove() == ownTDH3, "MovePicker rejected own B3+/TDH3 TT move against opponent T4H3");
	validate_candidate_contract(tdh3Pos, "opponent T4H3 with own B3+/TDH3 counter-defence");

	// Regression 2: even a pure sleepy three (B3, FType == TNone) along a line
	// through opponent's b4Pos=(8,7) must be included because it arms b4Pos into T4.
	const std::vector<Square> b3ArmSequence{
		Square(3, 7), Square(4, 7), Square(8, 8), Square(5, 7), Square(8, 9), Square(6, 7),
		Square(0, 0), Square(7, 6), Square(2, 4), Square(7, 8), Square(4, 1), Square(8, 11),
	};
	Position b3ArmPos(RULE_BOARD_SIZE);
	for (Square move : b3ArmSequence)
		b3ArmPos.make_move(move);
	const Square b3ArmSquare(8, 10);
	check(b3ArmPos.side_to_move() == P1, "B3 counter-defence fixture must leave P1 to move");
	check(b3ArmPos.type(P2, attack) == T4H3, "B3 counter-defence fixture lost opponent T4H3");
	check(b3ArmPos.type(P1, Square(8, 7)) < T4, "B3 counter-defence fixture should not pre-arm b4Pos");
	check(b3ArmPos.type(P1, b3ArmSquare) == TNone, "B3 counter-defence square should be a sleepy three (TNone)");
	const std::vector<Square> b3Defences = genT4H3Defence(b3ArmPos);
	check(std::find(b3Defences.begin(), b3Defences.end(), b3ArmSquare) != b3Defences.end(),
		  "T4H3 generator pruned a sleepy-three (B3) counter-defence arming b4Pos");
	validate_candidate_contract(b3ArmPos, "opponent T4H3 with own B3 counter-defence");

	// Regression 3: when `us` already holds >= T4 at opponent's unique b4Pos=(8,7),
	// direct T4H3 defence is unnecessary (forced reply at b4Pos counters with T5),
	// so genT4H3Defence returns empty and root/MovePicker fall back to all candidates.
	const std::vector<Square> neutralizedSequence{
		Square(3, 7),  Square(4, 7), Square(8, 8), Square(5, 7), Square(8, 9), Square(6, 7),
		Square(8, 10), Square(7, 6), Square(0, 0), Square(7, 8), Square(4, 1), Square(8, 11),
	};
	Position neutralizedPos(RULE_BOARD_SIZE);
	for (Square move : neutralizedSequence)
		neutralizedPos.make_move(move);
	const Square quietCandidate(1, 0);
	check(neutralizedPos.side_to_move() == P1, "neutralized T4H3 fixture must leave P1 to move");
	check(neutralizedPos.type(P2, attack) == T4H3, "neutralized T4H3 fixture lost opponent T4H3");
	check(neutralizedPos.type(P1, Square(8, 7)) == T4, "neutralized T4H3 fixture did not place own T4 at b4Pos");
	check(neutralizedPos.cand(quietCandidate) && neutralizedPos.type(P1, quietCandidate) == TNone,
		  "expected quiet candidate near (0,0) in neutralized T4H3 fixture");
	check(genT4H3Defence(neutralizedPos).empty(),
		  "genT4H3Defence must return empty when opponent T4H3 is neutralized by own T4 at b4Pos");
	const std::vector<Square> neutralizedRoot = genRootMove(neutralizedPos);
	check(std::find(neutralizedRoot.begin(), neutralizedRoot.end(), quietCandidate) != neutralizedRoot.end(),
		  "genRootMove failed to fall back to full candidates when T4H3 is neutralized");
	MovePicker neutralizedTtPicker(P_main, neutralizedPos, nullptr, nullptr, quietCandidate);
	check(neutralizedTtPicker.nextMove() == quietCandidate,
		  "MovePicker rejected quiet TT move when opponent T4H3 is neutralized");
	validate_candidate_contract(neutralizedPos, "opponent T4H3 neutralized by own T4 at b4Pos");
}

void test_single_t5_cache_contract_and_fallback() {
	Position position(RULE_BOARD_SIZE);
	ReferenceBoard board;
	const std::array<Square, 7> sequence{
		Square(0, 7), Square(14, 0), Square(1, 7), Square(14, 1), Square(2, 7), Square(14, 2), Square(3, 7),
	};

	for (Square move : sequence) {
		position.make_move(move);
		board.play(move);
	}
	validate_position(position, board, "single-T5 cache fixture before stale cache injection");
	check(position.side_to_move() == P2, "single-T5 fixture must leave P2 to move");
	check(position.st().cntT[T5][P2] == 0, "single-T5 fixture must not give the defender its own T5");
	check(position.st().cntT[T5][P1] == 1, "single-T5 fixture must create exactly one opponent T5 point");
	check(position.st().T5Square == Square(4, 7), "single-T5 cache must identify the edge winning point");

	MovePicker ttPicker(P_main, position, nullptr, nullptr, Square(4, 7));
	check(ttPicker.nextMove() == Square(4, 7), "TT move must be returned before generated moves");
	check(ttPicker.nextMove() == Square::NONE, "single-T5 cache equal to TT move must not be generated twice");

	const Square deliberatelyStale(0, 7);
	check(position[deliberatelyStale] == P1, "single-T5 stale-cache fixture square must be occupied");
	PositionTestAccess::set_t5_square(position, deliberatelyStale);

	const std::vector<Square> expected = genRootMove(position);
	check(move_set(expected) == move_set({Square(4, 7)}),
		  "root generator did not recover the single T5 defense from a stale cache");

	MovePicker picker(P_main, position, nullptr, nullptr, Square::NONE);
	std::vector<Square> actual;
	for (Square move = picker.nextMove(); move != Square::NONE; move = picker.nextMove()) {
		check(!position.notin(move) && position[move] == Empty,
			  "MovePicker returned non-empty single-T5 fallback move " + square_name(move));
		actual.push_back(move);
	}
	check(move_set(actual) == move_set(expected),
		  "MovePicker single-T5 fallback differs from root generator when cache is stale");
}

void test_multiple_t5_cache_fallback() {
	Position position(RULE_BOARD_SIZE);
	ReferenceBoard board;
	const std::array<Square, 7> sequence{
		Square(3, 7), Square(0, 0), Square(4, 7), Square(0, 1), Square(5, 7), Square(0, 2), Square(6, 7),
	};

	for (Square move : sequence) {
		position.make_move(move);
		board.play(move);
	}
	validate_position(position, board, "multiple-T5 fallback fixture before stale cache injection");
	check(position.side_to_move() == P2, "multiple-T5 fixture must leave P2 to move");
	check(position.st().cntT[T5][P1] == 2, "multiple-T5 fixture must create two opponent T5 points");

	const Square deliberatelyStale(3, 7);
	check(position[deliberatelyStale] == P1, "stale-cache fixture square must be occupied");
	PositionTestAccess::set_t5_square(position, deliberatelyStale);

	const std::vector<Square> expected = genRootMove(position);
	check(!expected.empty(), "root generator found no defense for opponent T5");

	MovePicker picker(P_main, position, nullptr, nullptr, Square::NONE);
	std::vector<Square> actual;
	for (Square move = picker.nextMove(); move != Square::NONE; move = picker.nextMove()) {
		check(!position.notin(move) && position[move] == Empty,
			  "MovePicker returned non-empty fallback move " + square_name(move));
		actual.push_back(move);
	}

	check(move_set(actual) == move_set(expected),
		  "MovePicker fallback set differs from root generator when T5 cache is stale");
}

void test_blundered_t5_cache_and_vcf_fallback() {
	// Reproduces a real legal move sequence where an earlier T5 survives a counter-four
	// blunder: P1 creates T5 at (4,7), P2 ignores it to create counter-T5 at (14,4),
	// and P1 blocks (14,4) instead of winning at (4,7). T5Square stays on occupied (14,4).
	Position position(RULE_BOARD_SIZE);
	ReferenceBoard board;
	const std::array<Square, 9> sequence{
		Square(0, 7),  Square(14, 0), Square(1, 7),	 Square(14, 1), Square(2, 7),
		Square(14, 2), Square(3, 7),  Square(14, 3), Square(14, 4),
	};
	for (Square move : sequence) {
		position.make_move(move);
		board.play(move);
	}
	validate_position(position, board, "counter-four blunder leaving stale T5Square");
	check(position.side_to_move() == P2, "blunder fixture must leave P2 to move");
	check(position.st().cntT[T5][P2] == 0 && position.st().cntT[T5][P1] == 1,
		  "blunder fixture must leave P1 with a single surviving T5");
	check(position[position.st().T5Square] != Empty,
		  "blunder fixture must naturally leave T5Square pointing to an occupied square");

	auto checkAllGenerators = [&](const std::string& label) {
		const std::vector<Square> rootMoves = genRootMove(position);
		check(move_set(rootMoves) == move_set({Square(4, 7)}), label + ": genRootMove missed true T5");

		for (PickerMod mode : {P_main, P_VCF}) {
			MovePicker picker(mode, position, nullptr, nullptr, Square::NONE);
			std::vector<Square> moves;
			for (Square move = picker.nextMove(); move != Square::NONE; move = picker.nextMove()) {
				check(!position.notin(move) && position[move] == Empty,
					  label + ": MovePicker generated occupied/invalid square " + square_name(move));
				moves.push_back(move);
			}
			check(move_set(moves) == move_set({Square(4, 7)}), label + ": MovePicker did not recover the surviving T5");

			MovePicker ttPicker(mode, position, nullptr, nullptr, Square(4, 7));
			check(ttPicker.nextMove() == Square(4, 7), label + ": TT move must be yielded first");
			check(ttPicker.nextMove() == Square::NONE, label + ": true T5 equal to TT move must not duplicate");
		}
	};

	checkAllGenerators("natural stale T5Square");

	// Also verify Square::NONE boundary in T5Square never reads out of bounds.
	PositionTestAccess::set_t5_square(position, Square::NONE);
	checkAllGenerators("Square::NONE T5Square");
}

void test_knight_candidate_geometry() {
	// 1. Diagonal 2-ply opening (7,7)-(8,8) under unclipped SQUARE2_LINE3 (CAND_RANGE = 3):
	// isolated knight points (9,6) and (6,9) plus all dist=3 collinear ray squares including
	// outer (4,7) and (11,8) must be generated, while non-collinear dist=3 corners such as
	// (4,6) and (11,6) must stay excluded.
	Position pos;
	ReferenceBoard board;
	for (Square sq : {Square(7, 7), Square(8, 8)}) {
		pos.make_move(sq);
		board.play(sq);
	}
	validate_position(pos, board, "knight candidate geometry 2-ply");
	validate_candidate_contract(pos, "knight candidate contract 2-ply");

	auto collectCompact = [](const Position& p) {
		MovePicker mp(P_main, p, nullptr, nullptr, Square::NONE, nullptr, 0, nullptr, nullptr, false);
		std::vector<Square> out;
		for (Square m = mp.nextMove(); m != Square::NONE; m = mp.nextMove())
			out.push_back(m);
		return move_set(out);
	};
	const auto compact2 = collectCompact(pos);
	check(compact2.contains(raw_index(Square(9, 6))),
		  "isolated knight square (9,6) missing from compact SQUARE2_LINE3");
	check(compact2.contains(raw_index(Square(6, 9))),
		  "isolated knight square (6,9) missing from compact SQUARE2_LINE3");
	check(compact2.contains(raw_index(Square(10, 7))), "inner dist=3 square (10,7) missing from compact SQUARE2_LINE3");
	check(compact2.contains(raw_index(Square(4, 7))),
		  "outer dist=3 ray square (4,7) missing from compact SQUARE2_LINE3");
	check(compact2.contains(raw_index(Square(11, 8))),
		  "outer dist=3 ray square (11,8) missing from compact SQUARE2_LINE3");
	check(!compact2.contains(raw_index(Square(4, 6))),
		  "dist=3 corner (4,6) must stay excluded in compact SQUARE2_LINE3");
	check(!compact2.contains(raw_index(Square(11, 6))),
		  "dist=3 corner (11,6) must stay excluded in compact SQUARE2_LINE3");

	const auto wide2 = move_set(genRootMove(pos));
	check(wide2.contains(raw_index(Square(4, 6))), "dist=3 corner (4,6) must be included in wide SQUARE3_LINE4");
	check(wide2.contains(raw_index(Square(11, 6))), "dist=3 corner (11,6) must be included in wide SQUARE3_LINE4");
	check(wide2.contains(raw_index(Square(3, 7))), "collinear dist=4 ray (3,7) must be included in wide SQUARE3_LINE4");
	check(wide2.contains(raw_index(Square(12, 8))),
		  "collinear dist=4 ray (12,8) must be included in wide SQUARE3_LINE4");
	check(!wide2.contains(raw_index(Square(3, 6))), "non-collinear dist=4 (3,6) must stay excluded in SQUARE3_LINE4");
	check(!wide2.contains(raw_index(Square(2, 7))), "dist=5 square (2,7) must stay excluded in SQUARE3_LINE4");

	// 2. Collinear dist=4 square (7,11) on (7,7)-(3,11): excluded in compact SQUARE2_LINE3,
	// included in wide SQUARE3_LINE4.
	Position posSpread;
	ReferenceBoard boardSpread;
	for (Square sq : {Square(7, 7), Square(3, 11)}) {
		posSpread.make_move(sq);
		boardSpread.play(sq);
	}
	validate_position(posSpread, boardSpread, "knight candidate geometry spread");
	validate_candidate_contract(posSpread, "knight candidate contract spread");
	const auto compactSpread = collectCompact(posSpread);
	const auto wideSpread = move_set(genRootMove(posSpread));
	check(!compactSpread.contains(raw_index(Square(7, 11))),
		  "dist=4 square (7,11) must stay excluded in compact SQUARE2_LINE3");
	check(wideSpread.contains(raw_index(Square(7, 11))),
		  "collinear dist=4 square (7,11) must be included in wide SQUARE3_LINE4");
	check(compactSpread.contains(raw_index(Square(7, 10))), "dist=3 ray (7,10) must be included");
	check(compactSpread.contains(raw_index(Square(8, 9))), "knight square (8,9) must be included");
}

void validate_standard_position(const Position& pos, const ReferenceBoard& board, std::string_view label) {
	check(pos.rule() == Rule::Standard, std::string(label) + ": expected Rule::Standard");
	const PositionSnapshot snap = PositionTestAccess::snapshot(pos);
	check(snap.moveCount == board.move_count(), std::string(label) + ": moveCount mismatch");
	check(snap.sideToMove == board.side_to_move(), std::string(label) + ": sideToMove mismatch");

	Key expectedKey = StateInfo::INITIAL_KEY ^ ruleZobristSalt(Rule::Standard);
	for (int i = 0; i < board.move_count(); ++i)
		expectedKey ^= Zobrist[i & 1][raw_index(board.history()[i])];
	check(snap.state.key == expectedKey, std::string(label) + ": Standard Zobrist key mismatch");

	constexpr std::array<std::array<int, 2>, 4> dirs{{{{0, 1}}, {{1, 0}}, {{1, 1}}, {{-1, 1}}}};
	std::array<std::array<int, SIDE_NUM>, FTYPE_NUM> expectedCnt{};
	int64_t expectedValueP1 = 0;

	for (int x = 0; x < board.size(); ++x) {
		for (int y = 0; y < board.size(); ++y) {
			const Square sq(x, y);
			check(pos[sq] == board.at(x, y), std::string(label) + ": cell mismatch at " + square_name(sq));
			if (board.at(x, y) != Empty)
				continue;

			Eval::LinePatternPair expectedLines[4]{};
			for (int d = 0; d < 4; ++d) {
				uint64_t code = 0;
				for (int offset = -5; offset <= 5; ++offset) {
					if (offset == 0)
						continue;
					code |= piece_code(board.at(x + offset * dirs[d][0], y + offset * dirs[d][1]))
							<< (2 * (offset + 5));
				}
				expectedLines[d] = Eval::decodeLineStandard(code);
				check(pos.linePattern(P1, sq, d) == expectedLines[d].p1 &&
						  pos.linePattern(P2, sq, d) == expectedLines[d].p2,
					  std::string(label) + ": line pattern mismatch at " + square_name(sq));
			}

			const Eval::CombEntry c1 =
				Eval::combine(expectedLines[0].p1, expectedLines[1].p1, expectedLines[2].p1, expectedLines[3].p1);
			const Eval::CombEntry c2 =
				Eval::combine(expectedLines[0].p2, expectedLines[1].p2, expectedLines[2].p2, expectedLines[3].p2);
			check(pos.type(P1, sq) == c1.type() && pos.type(P2, sq) == c2.type(),
				  std::string(label) + ": FType mismatch at " + square_name(sq));
			expectedCnt[c1.type()][P1]++;
			expectedCnt[c2.type()][P2]++;
			expectedValueP1 += Eval::emptyPointWeight(c1.index());
			expectedValueP1 -= Eval::emptyPointWeight(c2.index());
		}
	}

	for (int t = 0; t < FTYPE_NUM; ++t) {
		for (int s = 0; s < SIDE_NUM; ++s) {
			check(snap.state.cntT[t][s] == expectedCnt[t][s],
				  std::string(label) + ": cntT mismatch for type=" + std::to_string(t));
		}
	}
	check(snap.state.valueP1 == expectedValueP1, std::string(label) + ": valueP1 mismatch");
}

void test_standard_exact_five_and_overline_patterns() {
	// 1. Zobrist salt isolates Standard keys from Freestyle keys even on empty boards.
	Position emptyFree(RULE_BOARD_SIZE, true, Rule::Freestyle);
	Position emptyStd(RULE_BOARD_SIZE, true, Rule::Standard);
	check(emptyFree.key() == StateInfo::INITIAL_KEY, "Freestyle empty key must stay unchanged");
	check(emptyStd.key() == (StateInfo::INITIAL_KEY ^ ruleZobristSalt(Rule::Standard)) &&
			  emptyStd.key() != emptyFree.key(),
		  "Standard empty key must mix its non-zero Zobrist salt");

	// 2. Overline (6-in-a-row) is T5 in Freestyle but TNone in Standard for both colors.
	{
		const std::vector<Square> seq{
			Square(5, 7), Square(5, 9), Square(6, 7), Square(6, 9),	 Square(7, 7),
			Square(7, 9), Square(9, 7), Square(9, 9), Square(10, 7), Square(10, 9),
		};
		Position pFree(RULE_BOARD_SIZE, true, Rule::Freestyle);
		Position pStd(RULE_BOARD_SIZE, true, Rule::Standard);
		for (Square sq : seq) {
			pFree.make_move(sq);
			pStd.make_move(sq);
		}
		check(pFree.type(P1, Square(8, 7)) == T5 && pFree.type(P2, Square(8, 9)) == T5,
			  "Freestyle must classify 6-in-a-row completion as T5 for both sides");
		check(pStd.type(P1, Square(8, 7)) == TNone && pStd.type(P2, Square(8, 9)) == TNone,
			  "Standard must classify 6-in-a-row completion as TNone for both sides");
		check(pStd.st().cntT[T5][P1] == 0 && pStd.st().cntT[T5][P2] == 0,
			  "Standard must have zero T5 counts when only overlines exist");
	}

	// 3. Distance-5 sliding-window update and 40-unit undo restoration.
	{
		Position pStd(RULE_BOARD_SIZE, true, Rule::Standard);
		Position pStdNnue(RULE_BOARD_SIZE, false, Rule::Standard);
		const std::vector<Square> seq{
			Square(4, 7), Square(0, 0), Square(5, 7), Square(0, 1),
			Square(6, 7), Square(0, 2), Square(7, 7), Square(0, 3),
		};
		for (Square sq : seq) {
			pStd.make_move(sq);
			pStdNnue.make_move(sq);
		}
		check(pStd.type(P1, Square(8, 7)) == T5 && pStdNnue.type(P1, Square(8, 7)) == T5,
			  "exact-5 completion (8,7) must be T5 before distance-5 stone is played");
		// Playing (3,7) sits at distance 5 from (8,7), turning (8,7) into a 6-stone overline.
		pStd.make_move(Square(3, 7));
		pStdNnue.make_move(Square(3, 7));
		check(pStd.type(P1, Square(8, 7)) == TNone && pStdNnue.type(P1, Square(8, 7)) == TNone,
			  "distance-5 move (3,7) must downgrade (8,7) from T5 to TNone in Standard");
		pStd.undo();
		pStdNnue.undo();
		check(pStd.type(P1, Square(8, 7)) == T5 && pStdNnue.type(P1, Square(8, 7)) == T5,
			  "undo of distance-5 move (3,7) must restore (8,7) back to T5");
	}

	// 4. Overline-blocked open four -> T4 (one end makes 6); double-blocked -> TNone.
	{
		Position pFree(RULE_BOARD_SIZE, true, Rule::Freestyle);
		Position pStd(RULE_BOARD_SIZE, true, Rule::Standard);
		const std::vector<Square> seq{
			Square(3, 7), Square(0, 0), Square(5, 7), Square(0, 1),
			Square(6, 7), Square(0, 2), Square(7, 7), Square(0, 3),
		};
		for (Square sq : seq) {
			pFree.make_move(sq);
			pStd.make_move(sq);
		}
		check(pFree.type(P1, Square(8, 7)) == TH4, "Freestyle must treat X_XXX[_]_ as TH4");
		check(pStd.type(P1, Square(8, 7)) == T4, "Standard must downgrade X_XXX[_]_ to T4 (left end is overline)");

		pFree.make_move(Square(10, 7));
		pStd.make_move(Square(10, 7));
		check(pFree.type(P1, Square(8, 7)) == TH4, "Freestyle must still treat X_XXX[_]_X as TH4");
		check(pStd.type(P1, Square(8, 7)) == TNone,
			  "Standard must downgrade X_XXX[_]_X to TNone (both ends are overlines)");
	}

	// 5. Overline-blocked open three (X__X_X__X) must NOT classify as TH3 in Standard.
	{
		Position pFree(RULE_BOARD_SIZE, true, Rule::Freestyle);
		Position pStd(RULE_BOARD_SIZE, true, Rule::Standard);
		const std::vector<Square> seq{
			Square(3, 7), Square(0, 0), Square(6, 7),  Square(0, 1),
			Square(8, 7), Square(0, 2), Square(11, 7), Square(0, 3),
		};
		for (Square sq : seq) {
			pFree.make_move(sq);
			pStd.make_move(sq);
		}
		check(pFree.type(P1, Square(7, 7)) == TH3, "Freestyle must classify X__X[_]X__X as TH3");
		check(pStd.type(P1, Square(7, 7)) == TNone && pStd.linePattern(P1, Square(7, 7), 1) == Eval::L_THREE_STRAIGHT,
			  "Standard must downgrade X__X[_]X__X to L_THREE_STRAIGHT (TNone)");
	}

	// 6. Standard T4H3 defence must exclude overline endpoints from findB4CompletionSquares.
	{
		// P1 builds Standard T4H3 at (7,7): dir 1 is X(3,7)_(4,7)X(5,7)X(6,7)[7,7]X(8,7)_(9,7) (unique exact-5
		// completion is (9,7), since (4,7) makes 6), and dir 0 is _(7,5)X(7,6)[7,7]X(7,8)_(7,9) (open three).
		// Neither side has any T5 or TH4 on the board. P2 holds a counter-T4 at (9,7) via P1(9,3) + P2(9,4..6).
		Position pStd(RULE_BOARD_SIZE, true, Rule::Standard);
		const std::vector<Square> seq{
			Square(3, 7), Square(9, 4), Square(5, 7), Square(9, 5), Square(6, 7),  Square(9, 6), Square(8, 7),
			Square(0, 0), Square(7, 6), Square(0, 2), Square(7, 8), Square(14, 0), Square(9, 3),
		};
		for (Square sq : seq)
			pStd.make_move(sq);
		check(pStd.side_to_move() == P2, "expected P2 to defend against P1 Standard T4H3");
		check(pStd.st().cntT[T5][P1] == 0 && pStd.st().cntT[TH4][P1] == 0 && pStd.st().cntT[TH4][P2] == 0,
			  "Standard T4H3 fixture must have no T5 or TH4 on board");
		check(pStd.type(P1, Square(7, 7)) == T4H3, "expected P1 Standard T4H3 at (7,7)");
		check(pStd.type(P2, Square(9, 7)) == T4, "expected P2 counter-T4 at unique exact-5 square (9,7)");
		check(genT4H3Defence(pStd).empty(),
			  "Standard T4H3 must be neutralized when defender holds T4 at the unique exact-5 completion square");

		// Without the counter-T4 at (9,7), defence generation must restrict and include (7,7) and (9,7).
		Position pStdNoCounter(RULE_BOARD_SIZE, true, Rule::Standard);
		const std::vector<Square> seqNoCounter{
			Square(3, 7), Square(0, 4), Square(5, 7), Square(14, 2), Square(6, 7),	Square(14, 4), Square(8, 7),
			Square(0, 0), Square(7, 6), Square(0, 2), Square(7, 8),	 Square(14, 0), Square(9, 3),
		};
		for (Square sq : seqNoCounter)
			pStdNoCounter.make_move(sq);
		const auto defs = move_set(genT4H3Defence(pStdNoCounter));
		check(!defs.empty() && defs.contains(raw_index(Square(7, 7))) && defs.contains(raw_index(Square(9, 7))),
			  "unneutralized Standard T4H3 defence must include attack (7,7) and exact-5 completion (9,7)");
	}

	// 7. Full-board incremental make_move / undo / copy / NNUE-vs-Classical parity fuzz in Standard.
	{
		std::vector<Square> order;
		order.reserve(RULE_BOARD_SIZE * RULE_BOARD_SIZE);
		for (int x = 0; x < RULE_BOARD_SIZE; ++x)
			for (int y = 0; y < RULE_BOARD_SIZE; ++y)
				order.emplace_back(x, y);
		std::mt19937 rng(0x57A1D4D0u);
		std::shuffle(order.begin(), order.end(), rng);
		// Ensure all 4 board corners are exercised early in the sequence.
		const std::array<Square, 4> corners{Square(0, 0), Square(0, 14), Square(14, 0), Square(14, 14)};
		for (size_t i = 0; i < corners.size(); ++i) {
			auto it = std::find(order.begin(), order.end(), corners[i]);
			std::iter_swap(order.begin() + i, it);
		}

		Position pClass(RULE_BOARD_SIZE, true, Rule::Standard);
		Position pNnue(RULE_BOARD_SIZE, false, Rule::Standard);
		ReferenceBoard refBoard(RULE_BOARD_SIZE);
		validate_standard_position(pClass, refBoard, "standard_empty");

		for (size_t i = 0; i < 120; ++i) {
			pClass.make_move(order[i]);
			pNnue.make_move(order[i]);
			refBoard.play(order[i]);
			if (i < 16 || i % 15 == 0 || i == 119) {
				validate_standard_position(pClass, refBoard, "standard_fwd_" + std::to_string(i));
				// Verify NNUE-mode Position matches Classical-mode FTypes and cntT on every cell.
				for (int t = 0; t < FTYPE_NUM; ++t)
					for (int s = 0; s < SIDE_NUM; ++s)
						check(pNnue.st().cntT[t][s] == pClass.st().cntT[t][s],
							  "Standard NNUE vs Classical cntT mismatch");
				check(pNnue.key() == pClass.key(), "Standard NNUE vs Classical key mismatch");
			}
		}

		// Copy construction and cross-rule copy assignment (Freestyle <- Standard -> Freestyle).
		Position copied(pClass);
		validate_standard_position(copied, refBoard, "standard_copy_ctor");
		Position assigned(RULE_BOARD_SIZE, true, Rule::Freestyle);
		assigned = pClass;
		validate_standard_position(assigned, refBoard, "standard_copy_assign_from_freestyle");
		Position freeEmpty(RULE_BOARD_SIZE, true, Rule::Freestyle);
		assigned = freeEmpty;
		check(assigned.rule() == Rule::Freestyle && assigned.key() == StateInfo::INITIAL_KEY,
			  "cross-rule copy assignment Standard <- Freestyle must restore Freestyle state");

		for (int i = 119; i >= 0; --i) {
			pClass.undo();
			pNnue.undo();
			refBoard.undo();
			if (i % 20 == 0 || i == 0)
				validate_standard_position(pClass, refBoard, "standard_undo_" + std::to_string(i));
		}
	}
}

void validate_renju_position(const Position& pos, const ReferenceBoard& board, std::string_view label) {
	check(pos.rule() == Rule::Renju, std::string(label) + ": expected Rule::Renju");
	const PositionSnapshot snap = PositionTestAccess::snapshot(pos);
	check(snap.moveCount == board.move_count(), std::string(label) + ": moveCount mismatch");
	check(snap.sideToMove == board.side_to_move(), std::string(label) + ": sideToMove mismatch");

	Key expectedKey = StateInfo::INITIAL_KEY ^ ruleZobristSalt(Rule::Renju);
	for (int i = 0; i < board.move_count(); ++i)
		expectedKey ^= Zobrist[i & 1][raw_index(board.history()[i])];
	check(snap.state.key == expectedKey, std::string(label) + ": Renju Zobrist key mismatch");

	constexpr std::array<std::array<int, 2>, 4> dirs{{{{0, 1}}, {{1, 0}}, {{1, 1}}, {{-1, 1}}}};
	std::array<std::array<int, SIDE_NUM>, FTYPE_NUM> expectedCnt{};
	int64_t expectedValueP1 = 0;

	for (int x = 0; x < board.size(); ++x) {
		for (int y = 0; y < board.size(); ++y) {
			const Square sq(x, y);
			check(pos[sq] == board.at(x, y), std::string(label) + ": cell mismatch at " + square_name(sq));
			if (board.at(x, y) != Empty)
				continue;

			Eval::LinePatternPair expectedLines[4]{};
			for (int d = 0; d < 4; ++d) {
				uint64_t code = 0;
				for (int offset = -5; offset <= 5; ++offset) {
					if (offset == 0)
						continue;
					code |= piece_code(board.at(x + offset * dirs[d][0], y + offset * dirs[d][1]))
							<< (2 * (offset + 5));
				}
				expectedLines[d] = Eval::decodeLineRenju(code);
				check(pos.linePattern(P1, sq, d) == expectedLines[d].p1 &&
						  pos.linePattern(P2, sq, d) == expectedLines[d].p2,
					  std::string(label) + ": Renju line pattern mismatch at " + square_name(sq));
			}

			const Eval::CombEntry c1 = Eval::combineRenjuBlack(expectedLines[0].p1, expectedLines[1].p1,
															   expectedLines[2].p1, expectedLines[3].p1);
			const Eval::CombEntry c2 =
				Eval::combine(expectedLines[0].p2, expectedLines[1].p2, expectedLines[2].p2, expectedLines[3].p2);
			check(pos.type(P1, sq) == c1.type() && pos.type(P2, sq) == c2.type(),
				  std::string(label) + ": Renju FType mismatch at " + square_name(sq));
			check(pos.comb(P1, sq).raw == c1.raw && pos.comb(P2, sq).raw == c2.raw,
				  std::string(label) + ": Renju comb() mismatch at " + square_name(sq));
			expectedCnt[c1.type()][P1]++;
			expectedCnt[c2.type()][P2]++;
			expectedValueP1 += Eval::emptyPointWeight(c1.index());
			expectedValueP1 -= Eval::emptyPointWeight(c2.index());
		}
	}

	for (int t = 0; t < FTYPE_NUM; ++t) {
		for (int s = 0; s < SIDE_NUM; ++s) {
			check(snap.state.cntT[t][s] == expectedCnt[t][s],
				  std::string(label) + ": Renju cntT mismatch for type=" + std::to_string(t));
		}
	}
	check(snap.state.valueP1 == expectedValueP1, std::string(label) + ": Renju valueP1 mismatch");
}

void test_renju_patterns_and_forbidden_moves() {
	auto play_nonterminal_renju = [](Position& pos, const std::vector<Square>& seq, std::string_view label) {
		for (size_t i = 0; i < seq.size(); ++i) {
			const Square sq = seq[i];
			const Piece side = pos.side_to_move();
			check(pos.isLegalMove(sq),
				  std::string(label) + ": illegal/forbidden move at ply " + std::to_string(i) + " " + square_name(sq));
			check(pos.type(side, sq) != T5,
				  std::string(label) + ": premature five-in-a-row at ply " + std::to_string(i) + " " + square_name(sq));
			pos.make_move(sq);
		}
	};

	// Independent geometric line run counter (does not call decodeLineRenju/combineRenjuBlack).
	auto max_run_if_placed = [](const Position& pos, Piece side, Square sq, int dx, int dy) -> int {
		int len = 1;
		for (int sign : {-1, 1}) {
			int x = sq.x() + sign * dx;
			int y = sq.y() + sign * dy;
			while (x >= 0 && y >= 0 && x < pos.gameSize() && y < pos.gameSize() && pos[Square(x, y)] == side) {
				++len;
				x += sign * dx;
				y += sign * dy;
			}
		}
		return len;
	};

	// 1. Zobrist salt isolates Renju from both Freestyle and Standard.
	Position emptyFree(RULE_BOARD_SIZE, true, Rule::Freestyle);
	Position emptyStd(RULE_BOARD_SIZE, true, Rule::Standard);
	Position emptyRenju(RULE_BOARD_SIZE, true, Rule::Renju);
	check(emptyRenju.key() == (StateInfo::INITIAL_KEY ^ ruleZobristSalt(Rule::Renju)) &&
			  emptyRenju.key() != emptyFree.key() && emptyRenju.key() != emptyStd.key(),
		  "Renju empty key must mix its distinct non-zero Zobrist salt");

	// 2. Asymmetric overline: 6-in-a-row is Forbid for Black, T5 (winning) for White.
	{
		Position pRenju(RULE_BOARD_SIZE, true, Rule::Renju);
		const std::vector<Square> seq{
			Square(5, 7), Square(5, 9), Square(6, 7), Square(6, 9),	 Square(7, 7),
			Square(7, 9), Square(9, 7), Square(9, 9), Square(10, 7), Square(10, 9),
		};
		play_nonterminal_renju(pRenju, seq, "renju_asymmetric_overline");
		check(pRenju.side_to_move() == P1, "expected Black to move");
		check(max_run_if_placed(pRenju, P1, Square(8, 7), 1, 0) == 6, "geometry check: Black (8,7) must form run 6");
		check(max_run_if_placed(pRenju, P2, Square(8, 9), 1, 0) == 6, "geometry check: White (8,9) must form run 6");
		check(pRenju.type(P1, Square(8, 7)) == Forbid && pRenju.isForbidden(Square(8, 7)) &&
				  !pRenju.isLegalMove(Square(8, 7)),
			  "Renju Black 6-in-a-row at (8,7) must be forbidden");
		check(pRenju.type(P2, Square(8, 9)) == T5 && !pRenju.isForbidden(Square(8, 9)),
			  "Renju White 6-in-a-row at (8,9) must be T5");
	}

	// 3. Exact-5 overrides overline, double-four, and double-three for Black (zero premature wins).
	{
		// Black has horizontal 6-in-a-row at (8,7) AND vertical exact-5 at (8,7): (8,3..6) + [8,7].
		// Dummy White stones are scattered with spacing >= 2 so White never forms a line.
		Position pRenju(RULE_BOARD_SIZE, true, Rule::Renju);
		const std::vector<Square> seq{
			Square(5, 7), Square(0, 0),	 Square(6, 7),	Square(0, 2),  Square(7, 7), Square(0, 4),
			Square(9, 7), Square(0, 6),	 Square(10, 7), Square(0, 8),  Square(8, 3), Square(14, 0),
			Square(8, 4), Square(14, 2), Square(8, 5),	Square(14, 4), Square(8, 6), Square(14, 6),
		};
		play_nonterminal_renju(pRenju, seq, "renju_exact5_override");
		check(max_run_if_placed(pRenju, P1, Square(8, 7), 1, 0) == 6 &&
				  max_run_if_placed(pRenju, P1, Square(8, 7), 0, 1) == 5,
			  "geometry check: (8,7) must simultaneously form run 6 horizontally and exact 5 vertically");
		check(pRenju.type(P1, Square(8, 7)) == T5 && !pRenju.isForbidden(Square(8, 7)) &&
				  pRenju.isLegalMove(Square(8, 7)),
			  "Renju exact-5 must override simultaneous overline at (8,7)");
	}

	// 4. Cross-line double-four AND in-line double-four (XX_X*_XX) are forbidden for Black.
	{
		// Cross-line B4 + B4 at (7,7).
		Position pCross(RULE_BOARD_SIZE, true, Rule::Renju);
		const std::vector<Square> crossSeq{
			Square(4, 7), Square(3, 7), Square(5, 7), Square(7, 3), Square(6, 7), Square(0, 0),
			Square(7, 4), Square(0, 2), Square(7, 5), Square(0, 4), Square(7, 6), Square(0, 6),
		};
		play_nonterminal_renju(pCross, crossSeq, "renju_cross_double_four");
		check(pCross.type(P1, Square(7, 7)) == Forbid && pCross.isForbidden(Square(7, 7)),
			  "Renju cross-line double-four at (7,7) must be forbidden");

		// In-line double-four: X(3,7) X(4,7) _(5,7) X(6,7) [7,7] _(8,7) X(9,7) X(10,7).
		// Filling (5,7) makes exact-5 (3..7) and filling (8,7) makes exact-5 (6..10), span 3 < 5.
		Position pInline(RULE_BOARD_SIZE, true, Rule::Renju);
		const std::vector<Square> inlineSeq{
			Square(3, 7), Square(0, 0), Square(4, 7), Square(0, 2),	 Square(6, 7),
			Square(0, 4), Square(9, 7), Square(0, 6), Square(10, 7), Square(0, 8),
		};
		play_nonterminal_renju(pInline, inlineSeq, "renju_inline_double_four");
		check(pInline.linePattern(P1, Square(7, 7), 1) == Eval::L_DOUBLE_FOUR,
			  "X(3,7)X(4,7)_X(6,7)[7,7]_X(9,7)X(10,7) must classify as L_DOUBLE_FOUR");
		check(pInline.type(P1, Square(7, 7)) == Forbid && pInline.isForbidden(Square(7, 7)),
			  "Renju in-line double-four at (7,7) must be forbidden");
		check(pInline.hasFourOrHigherThreat(P1, Square(7, 7)),
			  "in-line double-four must still report hasFourOrHigherThreat for White defence");
	}

	// 5. True double-three, 1-level false double-three (44 extension), and true 2-level nested
	// recursive double-three (both false and true outcomes), verifying bit-exact snapshot restoration.
	{
		// True double-three at (7,7): horizontal (5,7),(6,7) + vertical (7,5),(7,6).
		Position pTrue33(RULE_BOARD_SIZE, true, Rule::Renju);
		const std::vector<Square> seq33{
			Square(5, 7), Square(0, 0), Square(6, 7), Square(0, 2),
			Square(7, 5), Square(0, 4), Square(7, 6), Square(0, 6),
		};
		play_nonterminal_renju(pTrue33, seq33, "renju_true_33");
		const PositionSnapshot before = PositionTestAccess::snapshot(pTrue33);
		check(pTrue33.type(P1, Square(7, 7)) == Forbid && pTrue33.isForbidden(Square(7, 7)),
			  "Renju true double-three at (7,7) must be forbidden");
		check_snapshot_equal(PositionTestAccess::snapshot(pTrue33), before, "true double-three isForbidden probe");

		// 1-level false double-three at (7,7) where extension (6,7) is double-four forbidden.
		Position pFalse33(RULE_BOARD_SIZE, true, Rule::Renju);
		const std::vector<Square> falseSeq{
			Square(7, 5), Square(6, 2), Square(7, 6), Square(0, 0), Square(5, 7), Square(0, 2), Square(8, 7),
			Square(0, 4), Square(6, 3), Square(0, 6), Square(6, 4), Square(0, 8), Square(6, 5), Square(14, 0),
		};
		play_nonterminal_renju(pFalse33, falseSeq, "renju_false_33_via_44");
		const PositionSnapshot beforeFalse = PositionTestAccess::snapshot(pFalse33);
		check(pFalse33.type(P1, Square(7, 7)) == Forbid,
			  "false double-three candidate (7,7) must be flagged Forbid in static CombTable");
		check(!pFalse33.isForbidden(Square(7, 7)) && pFalse33.isLegalMove(Square(7, 7)),
			  "false double-three at (7,7) must resolve to legal via recursive check");
		check_snapshot_equal(PositionTestAccess::snapshot(pFalse33), beforeFalse,
							 "false double-three isForbidden probe");

		// True 2-level nested recursive double-three (false 33 at A=(7,7) because extension
		// B=(6,7) forms F4 on y=7 + TWO genuine F3s on x=6 and main diagonal -> winByFour==1,
		// forcing a second nested RenjuStoneProbe at B!).
		Position pNestedFalse(RULE_BOARD_SIZE, true, Rule::Renju);
		const std::vector<Square> nestedFalseSeq{
			Square(7, 5), Square(0, 0),	 Square(7, 6), Square(0, 2),  Square(5, 7), Square(0, 4),
			Square(8, 7), Square(0, 6),	 Square(6, 8), Square(0, 8),  Square(6, 9), Square(14, 0),
			Square(4, 5), Square(14, 2), Square(5, 6), Square(14, 4),
		};
		play_nonterminal_renju(pNestedFalse, nestedFalseSeq, "renju_nested_2level_false_33");
		const PositionSnapshot beforeNestedFalse = PositionTestAccess::snapshot(pNestedFalse);
		check(pNestedFalse.type(P1, Square(7, 7)) == Forbid,
			  "2-level nested candidate (7,7) must be flagged Forbid statically");
		check(!pNestedFalse.isForbidden(Square(7, 7)) && pNestedFalse.isLegalMove(Square(7, 7)),
			  "2-level nested false double-three at (7,7) must resolve to legal (B=(6,7) is true 33)");
		check_snapshot_equal(PositionTestAccess::snapshot(pNestedFalse), beforeNestedFalse,
							 "2-level nested false double-three probe");

		// Verify independently that after placing Black at (7,7), extension B=(6,7) really has
		// only ONE four (F4 on y=7) and TWO open threes (requiring nested probe), and is forbidden.
		{
			Position afterA(pNestedFalse);
			afterA.make_move(Square(7, 7));
			check(afterA.linePattern(P1, Square(6, 7), 1) == Eval::L_OPEN_FOUR &&
					  afterA.linePattern(P1, Square(6, 7), 0) == Eval::L_OPEN_THREE_STRAIGHT &&
					  afterA.linePattern(P1, Square(6, 7), 2) == Eval::L_OPEN_THREE_STRAIGHT &&
					  afterA.type(P1, Square(6, 7)) == Forbid && afterA.isForbidden(Square(6, 7)),
				  "extension B=(6,7) after A=(7,7) must be a genuine F4 + double-three forbidden point");
		}

		// True 2-level nested recursive double-three with OPPOSITE outcome (A=(7,7) IS forbidden):
		// Replace B=(6,7)'s vertical straight three with a split three X(6,9), X(6,10) whose
		// unique F4 extension (6,8) has a horizontal B4 (X(2,8)..X(4,8) blocked by W(1,8)) ->
		// (6,8) is 44-forbidden -> B=(6,7)'s vertical three is FAKE -> B=(6,7) is LEGAL ->
		// A=(7,7)'s horizontal three IS VALID -> A=(7,7) is FORBIDDEN!
		Position pNestedTrue(RULE_BOARD_SIZE, true, Rule::Renju);
		const std::vector<Square> nestedTrueSeq{
			Square(7, 5), Square(1, 8),	 Square(7, 6), Square(0, 0),   Square(5, 7),  Square(0, 2),
			Square(8, 7), Square(0, 4),	 Square(6, 9), Square(0, 6),   Square(6, 10), Square(14, 0),
			Square(4, 5), Square(14, 2), Square(5, 6), Square(14, 4),  Square(2, 8),  Square(14, 6),
			Square(3, 8), Square(14, 8), Square(4, 8), Square(14, 10),
		};
		play_nonterminal_renju(pNestedTrue, nestedTrueSeq, "renju_nested_2level_true_33");
		const PositionSnapshot beforeNestedTrue = PositionTestAccess::snapshot(pNestedTrue);
		check(pNestedTrue.type(P1, Square(7, 7)) == Forbid && pNestedTrue.isForbidden(Square(7, 7)) &&
				  !pNestedTrue.isLegalMove(Square(7, 7)),
			  "2-level nested true double-three at (7,7) must resolve to forbidden (B=(6,7) is false 33)");
		check_snapshot_equal(PositionTestAccess::snapshot(pNestedTrue), beforeNestedTrue,
							 "2-level nested true double-three probe");

		// 5b. validateRenjuBlackT4H3 must simulate White's forced block at b4Square before
		// testing the F3->F4 follow-up, and restore the entire PositionSnapshot bit-identically.
		{
			Position pT4H3(RULE_BOARD_SIZE, true, Rule::Renju);
			const std::vector<Square> t4h3Seq{
				Square(7, 7), Square(1, 11), Square(7, 5),	Square(2, 11), Square(7, 6),
				Square(3, 9), Square(6, 8),	 Square(3, 10), Square(9, 7),  Square(7, 4),
				Square(9, 8), Square(12, 4), Square(10, 6), Square(6, 5),  Square(11, 5),
			};
			play_nonterminal_renju(pT4H3, t4h3Seq, "renju_t4h3_reply_unforbid");
			const PositionSnapshot beforeT4H3 = PositionTestAccess::snapshot(pT4H3);
			check(pT4H3.side_to_move() == P2 && pT4H3.type(P1, Square(8, 8)) == T4H3 &&
					  pT4H3.type(P1, Square(7, 8)) == T4H3,
				  "expected Black T4H3 at both (8,8) and (7,8)");
			const auto defs = move_set(genT4H3Defence(pT4H3));
			check(!defs.empty() && defs.contains(raw_index(Square(8, 8))) && defs.contains(raw_index(Square(7, 8))) &&
					  defs.contains(raw_index(Square(7, 9))),
				  "genT4H3Defence must validate Black T4H3 after White's forced reply at (7,9)");
			check_snapshot_equal(PositionTestAccess::snapshot(pT4H3), beforeT4H3,
								 "validateRenjuBlackT4H3 probe restoration");
		}

		// 5c. P1-02 residual: White holds a pre-attack counter-four at (7,9) along diagonal
		// (4,12)-(6,10)-(7,9)-(8,8), which Black's T4H3 attack at (8,8) destroys! Counter-four
		// neutralization must be evaluated AFTER placing Black at (8,8), not before.
		{
			Position pPostCounter(RULE_BOARD_SIZE, true, Rule::Renju);
			const std::vector<Square> postCounterSeq{
				Square(7, 7),  Square(7, 4),  Square(7, 5),	 Square(6, 10), Square(7, 6),  Square(5, 11),
				Square(6, 8),  Square(4, 12), Square(9, 7),	 Square(6, 6),	Square(9, 8),  Square(12, 4),
				Square(10, 6), Square(8, 7),  Square(11, 5), Square(2, 3),	Square(3, 13),
			};
			play_nonterminal_renju(pPostCounter, postCounterSeq, "renju_t4h3_post_attack_counter4");
			const PositionSnapshot beforePost = PositionTestAccess::snapshot(pPostCounter);
			check(pPostCounter.side_to_move() == P2 && pPostCounter.hasFourOrHigherThreat(P2, Square(7, 9)) &&
					  pPostCounter.type(P1, Square(8, 8)) == T4H3,
				  "expected pre-attack White T4 at (7,9) and Black T4H3 at (8,8)");
			const auto defs = move_set(genT4H3Defence(pPostCounter));
			check(!defs.empty() && defs.contains(raw_index(Square(8, 8))) && defs.contains(raw_index(Square(7, 8))) &&
					  defs.contains(raw_index(Square(7, 9))) && !defs.contains(raw_index(Square(4, 10))),
				  "P1-02 residual: Black attack at (8,8) breaks White's (7,9) counter-four so T4H3 defence must hold");
			check_snapshot_equal(PositionTestAccess::snapshot(pPostCounter), beforePost,
								 "post-attack counter-four T4H3 probe restoration");
		}

		// 5d. T-03a: renjuExtraDefences must emit opposite-side extra defence square (10,7)
		// when Black's F3 left extension (5,7) is double-four forbidden after attack (7,7) + reply (7,8).
		{
			Position pExtra(RULE_BOARD_SIZE, true, Rule::Renju);
			const std::vector<Square> extraSeq{
				Square(7, 4), Square(7, 3),	 Square(7, 5), Square(5, 3),  Square(7, 6),
				Square(0, 0), Square(6, 7),	 Square(0, 2), Square(8, 7),  Square(14, 0),
				Square(5, 4), Square(14, 2), Square(5, 5), Square(14, 4), Square(5, 6),
			};
			play_nonterminal_renju(pExtra, extraSeq, "renju_t4h3_extra_defence");
			const PositionSnapshot beforeExtra = PositionTestAccess::snapshot(pExtra);
			check(pExtra.side_to_move() == P2 && pExtra.type(P1, Square(7, 7)) == T4H3,
				  "expected Black T4H3 at (7,7) in extra-defence fixture");
			const auto defs = move_set(genT4H3Defence(pExtra));
			check(defs.contains(raw_index(Square(7, 7))) && defs.contains(raw_index(Square(7, 8))) &&
					  defs.contains(raw_index(Square(9, 7))) && defs.contains(raw_index(Square(10, 7))),
				  "T-03a: genT4H3Defence must include opposite-side extra defence (10,7) when (5,7) is forbidden");
			check_snapshot_equal(PositionTestAccess::snapshot(pExtra), beforeExtra,
								 "renjuExtraDefences probe restoration");
		}

		// 5e. P2-04: MovePicker::tryExpandWide() under Renju Black must NEVER duplicate compact
		// candidates when wide - compact is empty (preserves strict disjointness contract).
		{
			Position pExpand(RULE_BOARD_SIZE, true, Rule::Renju);
			// All 3 remaining empties on a crowded board lie inside compact candidates -> wide - compact == {}.
			std::array<std::array<Piece, RULE_BOARD_SIZE>, RULE_BOARD_SIZE> grid{};
			for (int x = 0; x < RULE_BOARD_SIZE; ++x)
				for (int y = 0; y < RULE_BOARD_SIZE; ++y)
					grid[x][y] = ((x + 2 * y) % 4 < 2) ? P1 : P2;
			grid[1][0] = Empty;
			grid[2][0] = Empty;
			grid[14][14] = Empty;
			grid[1][10] = P2;
			grid[3][13] = P2;
			grid[3][0] = P1;
			std::vector<Square> bList, wList;
			bList.emplace_back(7, 7);
			for (int x = 0; x < RULE_BOARD_SIZE; ++x)
				for (int y = 0; y < RULE_BOARD_SIZE; ++y) {
					if (x == 7 && y == 7)
						continue;
					if (grid[x][y] == P1)
						bList.emplace_back(x, y);
					else if (grid[x][y] == P2)
						wList.emplace_back(x, y);
				}
			check(bList.size() == 111 && wList.size() == 111, "P2-04 fixture must have 111 Black and 111 White stones");
			for (size_t i = 0; i < 111; ++i) {
				pExpand.make_move(bList[i]);
				pExpand.make_move(wList[i]);
			}
			MovePicker mp(P_main, pExpand, nullptr, nullptr, Square::NONE, nullptr, 0, nullptr, nullptr, false);
			std::vector<Square> compact;
			for (Square m = mp.nextMove(); m != Square::NONE; m = mp.nextMove())
				compact.push_back(m);
			check(move_set(compact) == move_set({Square(1, 0), Square(2, 0), Square(14, 14)}),
				  "P2-04 fixture expected all 3 legal empties in compact set");
			check(!mp.tryExpandWide(),
				  "P2-04 regression: tryExpandWide() must return false without duplicating compact Renju candidates");
		}

		// 5f. P1-02 (R3): Black's forced reply at (7,6) transitions from forbidden to a legal
		// counter-four after White's T4H3 attack at (7,5), BUT its sole F5 square (8,5)
		// simultaneously extends White's live-3 into an open-four -> counter-four does NOT
		// neutralize White's T4H3, so genT4H3Defence must preserve defence and exclude (6,8).
		{
			Position pRefute(RULE_BOARD_SIZE, true, Rule::Renju);
			for (Square sq :
				 {Square(7, 7), Square(7, 2), Square(6, 7), Square(7, 3), Square(5, 8), Square(7, 4), Square(4, 9),
				  Square(6, 5), Square(7, 1), Square(9, 5), Square(7, 8), Square(3, 10), Square(7, 9), Square(7, 10)}) {
				pRefute.make_move(sq);
			}
			check(pRefute.side_to_move() == P1 && pRefute.type(P2, Square(7, 5)) == T4H3 &&
					  pRefute.isForbidden(Square(7, 6)),
				  "P1-02 R3 fixture must have White T4H3 at (7,5) and pre-attack forbidden Black (7,6)");
			check(!RenjuRule::counterFourNeutralizesT4H3(pRefute, P2, Square(7, 5), Square(7, 6)),
				  "P1-02 R3: counter-four at (7,6) refuted by White TH4 at sole F5 (8,5) must not neutralize T4H3");
			const std::vector<Square> defs = genT4H3Defence(pRefute);
			const auto hasDef = [&](Square target) {
				return std::find(defs.begin(), defs.end(), target) != defs.end();
			};
			check(!defs.empty() && hasDef(Square(7, 5)) && !hasDef(Square(6, 8)),
				  "P1-02 R3: genT4H3Defence must keep White (7,5) T4H3 defence and exclude blunder (6,8)");
		}

		// 5g. P1-04 (R3): Black's sole open-four at (10,7) is statically classified as Forbid
		// due to a false jump-three, yet passes recursive !isForbidden(). Effective TH4 helpers
		// must surface (10,7) even when cntT[TH4][P1] == 0.
		{
			Position pMasked(RULE_BOARD_SIZE, true, Rule::Renju);
			Position pMaskedNnue(RULE_BOARD_SIZE, false, Rule::Renju);
			for (Square sq : {Square(7, 7), Square(5, 7), Square(8, 7), Square(9, 10), Square(9, 7), Square(13, 8),
							  Square(10, 4), Square(6, 11), Square(10, 6), Square(10, 0), Square(8, 5), Square(6, 8),
							  Square(11, 8), Square(0, 0), Square(9, 8), Square(8, 3), Square(9, 9)}) {
				pMasked.make_move(sq);
				pMaskedNnue.make_move(sq);
			}
			check(pMasked.side_to_move() == P2 && pMasked.st().cntT[TH4][P1] == 0 &&
					  pMasked.type(P1, Square(10, 7)) == Forbid && !pMasked.isForbidden(Square(10, 7)),
				  "P1-04 R3 fixture must have recursively legal Forbid-masked Black TH4 at (10,7)");
			check(pMasked.st().cntMaskedTH4Cand >= 1 &&
					  pMaskedNnue.st().cntMaskedTH4Cand == pMasked.st().cntMaskedTH4Cand &&
					  pMaskedNnue.effectiveTH4Count(P1) == 1,
				  "P1-04 R3: classical and NNUE must both track non-zero cntMaskedTH4Cand");
			{
				const uint8_t preCand = pMaskedNnue.st().cntMaskedTH4Cand;
				Position pCopy(pMaskedNnue);
				check(pCopy.st().cntMaskedTH4Cand == preCand, "P1-04 R3: copy must preserve cntMaskedTH4Cand");
				pCopy.make_move(Square(10, 7));
				check(pCopy.st().cntMaskedTH4Cand == preCand - 1 && pCopy.effectiveTH4Count(P1) == 0,
					  "P1-04 R3: occupying masked TH4 square must decrement cntMaskedTH4Cand");
				pCopy.undo();
				check(pCopy.st().cntMaskedTH4Cand == preCand && pCopy.effectiveTH4Count(P1) == 1,
					  "P1-04 R3: undo must restore cntMaskedTH4Cand");
			}
			check(pMasked.hasEffectiveTH4(P1, Square(10, 7)) && pMasked.effectiveTH4Count(P1) == 1 &&
					  pMasked.hasLegalFourOrHigherThreat(P1, Square(10, 7)),
				  "P1-04 R3: effectiveTH4 helpers must detect legal Forbid-masked Black TH4 at (10,7)");
			const std::vector<Square> rootDefs = genRootMove(pMasked);
			const auto hasRoot = [&](Square target) {
				return std::find(rootDefs.begin(), rootDefs.end(), target) != rootDefs.end();
			};
			check(hasRoot(Square(10, 7)) && !hasRoot(Square(8, 8)),
				  "P1-04 R3: genRootMove must restrict White to defending masked TH4 (10,7), excluding (8,8)");
		}

		// 5h. P1-05 (R4): Black's true 4x4 forbidden square (6,7) is White's SOLE common defence
		// simultaneously eliminating Black's two legal open-fours (10,7) and (6,11).
		{
			Position pCommon(RULE_BOARD_SIZE, true, Rule::Renju);
			for (Square sq : {Square(7, 7), Square(7, 6), Square(8, 7), Square(0, 2), Square(9, 7), Square(2, 0),
							  Square(6, 8), Square(14, 14), Square(6, 9), Square(14, 12), Square(6, 10)}) {
				pCommon.make_move(sq);
			}
			check(pCommon.side_to_move() == P2 && pCommon.isForbidden(Square(6, 7)) &&
					  pCommon.isLegalMove(Square(6, 7)) && pCommon.effectiveTH4Count(P1) == 2,
				  "P1-05 R4 fixture must leave White facing 2 legal Black TH4s with forbidden common defence (6,7)");
			const std::vector<Square> rootDefs = genRootMove(pCommon);
			check(std::find(rootDefs.begin(), rootDefs.end(), Square(6, 7)) != rootDefs.end(),
				  "P1-05 R4: White genRootMove must retain Black-forbidden common defence (6,7)");
			MovePicker mp(P_main, pCommon, nullptr, nullptr, Square::NONE);
			std::vector<Square> picked;
			for (Square m = mp.nextMove(); m != Square::NONE; m = mp.nextMove())
				picked.push_back(m);
			check(std::find(picked.begin(), picked.end(), Square(6, 7)) != picked.end(),
				  "P1-05 R4: White MovePicker must retain Black-forbidden common defence (6,7)");
			pCommon.make_move(Square(6, 7));
			check(pCommon.effectiveTH4Count(P1) == 0,
				  "P1-05 R4: White occupying (6,7) must eliminate both Black open-four attacks");
		}

		// 5i. P1-02 (R4): Black's post-attack counter-four at (7,6) has sole F5 (8,5), where White
		// blocks AND creates a single blocked-four whose sole F5 (4,5) is a Black 3x3 forbidden move.
		// Counter-four does NOT neutralize White's (7,5) T4H3, so Black must defend (not play (8,7)/(6,9)).
		{
			Position pForbidKill(RULE_BOARD_SIZE, true, Rule::Renju);
			for (Square sq :
				 {Square(7, 7), Square(7, 2), Square(6, 7), Square(7, 3), Square(5, 8),	 Square(7, 4), Square(4, 9),
				  Square(6, 5), Square(7, 1), Square(5, 5), Square(7, 8), Square(3, 10), Square(7, 9), Square(7, 10),
				  Square(2, 7), Square(0, 0), Square(5, 4), Square(2, 0), Square(9, 5),	 Square(0, 14)}) {
				pForbidKill.make_move(sq);
			}
			check(pForbidKill.side_to_move() == P1 && pForbidKill.type(P2, Square(7, 5)) == T4H3 &&
					  pForbidKill.isForbidden(Square(7, 6)),
				  "P1-02 R4 fixture must have White T4H3 at (7,5) and pre-attack forbidden Black (7,6)");
			check(!RenjuRule::counterFourNeutralizesT4H3(pForbidKill, P2, Square(7, 5), Square(7, 6)),
				  "P1-02 R4: counter-four at (7,6) refuted by White single-four forbidden-point kill at (4,5) must not "
				  "neutralize T4H3");
			const std::vector<Square> defs = genT4H3Defence(pForbidKill);
			const auto hasDef = [&](Square target) {
				return std::find(defs.begin(), defs.end(), target) != defs.end();
			};
			check(!defs.empty() && hasDef(Square(7, 5)) && !hasDef(Square(8, 7)) && !hasDef(Square(6, 9)),
				  "P1-02 R4: genT4H3Defence must preserve (7,5) defence and exclude blunders (8,7) and (6,9)");
		}

		// 5j. P1-06 (R5): Normal White single-four forbidden-point kill recognition and negative control.
		{
			Position pFK(RULE_BOARD_SIZE, true, Rule::Renju);
			for (Square sq : {Square(7, 7), Square(7, 5), Square(8, 7), Square(10, 8), Square(9, 5), Square(11, 9),
							  Square(9, 8), Square(14, 2), Square(8, 10), Square(14, 14), Square(6, 9), Square(0, 0),
							  Square(10, 10), Square(0, 12), Square(7, 10)}) {
				pFK.make_move(sq);
			}
			check(pFK.side_to_move() == P2 && pFK.effectiveTH4Count(P2) == 0 &&
					  RenjuRule::isWhiteForbiddenPointKill(pFK, Square(8, 6)) &&
					  RenjuRule::findWhiteForbiddenPointWin(pFK) == Square(8, 6),
				  "P1-06 R5: White single-four at (8,6) forcing Black 3x3 at (9,7) must be detected");
			pFK.make_move(Square(8, 6));
			check(pFK.side_to_move() == P1 && pFK.st().cntT[T5][P2] == 1 && pFK.st().T5Square == Square(9, 7) &&
					  pFK.isForbidden(Square(9, 7)),
				  "P1-06 R5: after White (8,6), sole White T5 (9,7) must be a genuine Black forbidden move");

			// Negative control: ordinary White single-four where sole F5 (9,7) is legal for Black.
			Position pNeg(RULE_BOARD_SIZE, true, Rule::Renju);
			for (Square sq : {Square(7, 7), Square(7, 5), Square(0, 14), Square(10, 8), Square(2, 14), Square(11, 9),
							  Square(4, 14)}) {
				pNeg.make_move(sq);
			}
			check(pNeg.side_to_move() == P2 && pNeg.type(P2, Square(8, 6)) == T4 &&
					  !RenjuRule::isWhiteForbiddenPointKill(pNeg, Square(8, 6)) &&
					  RenjuRule::findWhiteForbiddenPointWin(pNeg) == Square::NONE,
				  "P1-06 R5 negative control: ordinary White single-four with legal Black block must not trigger kill");
		}

		// 5k. T-03a (R5): Independent masked-T4H3 fixture where cntT[T4H3][P1] == 0 and
		// effectiveTH4Count(P1) == 0, isolating hasRenjuMaskedT4H3() across all defence entry points.
		{
			Position pMT4H3(RULE_BOARD_SIZE, true, Rule::Renju);
			Position pMT4H3Nnue(RULE_BOARD_SIZE, false, Rule::Renju);
			for (Square sq : {Square(7, 7),	 Square(6, 7),	 Square(8, 7),	Square(9, 10), Square(9, 7), Square(13, 8),
							  Square(10, 4), Square(2, 0),	 Square(10, 6), Square(10, 0), Square(8, 5), Square(6, 8),
							  Square(11, 8), Square(0, 0),	 Square(9, 8),	Square(8, 3),  Square(9, 9), Square(8, 4),
							  Square(9, 4),	 Square(14, 14), Square(9, 5)}) {
				pMT4H3.make_move(sq);
				pMT4H3Nnue.make_move(sq);
			}
			check(pMT4H3.side_to_move() == P2 && pMT4H3.st().cntT[T4H3][P1] == 0 && pMT4H3.effectiveTH4Count(P1) == 0 &&
					  pMT4H3.type(P1, Square(10, 7)) == Forbid && !pMT4H3.isForbidden(Square(10, 7)) &&
					  pMT4H3.hasAnyT4H3Candidate(P1),
				  "T-03a R5: masked T4H3 fixture must isolate hasRenjuMaskedT4H3() with cntT[T4H3][P1]==0");
			check(pMT4H3.st().cntMaskedT4H3Cand >= 1 &&
					  pMT4H3Nnue.st().cntMaskedT4H3Cand == pMT4H3.st().cntMaskedT4H3Cand &&
					  pMT4H3Nnue.hasAnyT4H3Candidate(P1),
				  "T-03a R5: classical and NNUE must both track non-zero cntMaskedT4H3Cand");
			{
				const uint8_t preCand = pMT4H3Nnue.st().cntMaskedT4H3Cand;
				Position pCopy(pMT4H3Nnue);
				check(pCopy.st().cntMaskedT4H3Cand == preCand, "T-03a R5: copy must preserve cntMaskedT4H3Cand");
				pCopy.make_move(Square(10, 7));
				check(pCopy.st().cntMaskedT4H3Cand == preCand - 1,
					  "T-03a R5: occupying masked T4H3 square must decrement cntMaskedT4H3Cand");
				pCopy.undo();
				check(pCopy.st().cntMaskedT4H3Cand == preCand && pCopy.hasAnyT4H3Candidate(P1),
					  "T-03a R5: undo must restore cntMaskedT4H3Cand");
			}
			const std::vector<Square> t4Defs = genT4H3Defence(pMT4H3);
			const std::vector<Square> rootDefs = genRootMove(pMT4H3);
			MovePicker mp(P_main, pMT4H3, nullptr, nullptr, Square::NONE);
			std::vector<Square> mainDefs;
			for (Square m = mp.nextMove(); m != Square::NONE; m = mp.nextMove())
				mainDefs.push_back(m);
			const auto hasIn = [](const std::vector<Square>& v, Square s) {
				return std::find(v.begin(), v.end(), s) != v.end();
			};
			check(hasIn(t4Defs, Square(10, 7)) && !hasIn(t4Defs, Square(8, 8)) && hasIn(rootDefs, Square(10, 7)) &&
					  !hasIn(rootDefs, Square(8, 8)) && hasIn(mainDefs, Square(10, 7)) &&
					  !hasIn(mainDefs, Square(8, 8)),
				  "T-03a R5: genT4H3Defence/genRootMove/MovePicker must defend masked T4H3 (10,7) and exclude (8,8)");
		}

		// 5l. P1-07 (R6): Recursive forbidden-status defences for BOTH masked Black TH4 and masked Black T4H3.
		// White (8,8) flips Black's (7,6) from recursively-legal masked TH4/T4H3 into a true 3x3 forbidden move.
		{
			const std::vector<Square> seqRecTH4{
				Square(7, 7),  Square(4, 13),  Square(5, 8),  Square(5, 1),	 Square(10, 9), Square(2, 6),
				Square(4, 9),  Square(5, 11),  Square(8, 10), Square(11, 5), Square(7, 5),	Square(6, 13),
				Square(5, 10), Square(12, 13), Square(6, 9),  Square(6, 10), Square(9, 8),	Square(10, 6),
				Square(6, 7),  Square(2, 11),  Square(8, 9),
			};
			Position pRecTH4(RULE_BOARD_SIZE, true, Rule::Renju);
			for (Square sq : seqRecTH4)
				pRecTH4.make_move(sq);
			check(pRecTH4.side_to_move() == P2 && pRecTH4.st().cntT[TH4][P1] == 0 &&
					  pRecTH4.type(P1, Square(7, 6)) == Forbid && !pRecTH4.isForbidden(Square(7, 6)) &&
					  pRecTH4.effectiveTH4Count(P1) == 1 && RenjuRule::isWhiteMaskedTH4Defence(pRecTH4, Square(8, 8)),
				  "P1-07 R6 TH4: (7,6) must be recursively-legal masked TH4 with (8,8) as recursive defence");
			const std::vector<Square> rootTH4 = genRootMove(pRecTH4);
			MovePicker mpTH4(P_main, pRecTH4, nullptr, nullptr, Square::NONE);
			std::vector<Square> mainTH4;
			for (Square m = mpTH4.nextMove(); m != Square::NONE; m = mpTH4.nextMove())
				mainTH4.push_back(m);
			const auto hasIn = [](const std::vector<Square>& v, Square s) {
				return std::find(v.begin(), v.end(), s) != v.end();
			};
			MovePicker mpTH4TT(P_main, pRecTH4, nullptr, nullptr, Square(8, 8));
			check(hasIn(rootTH4, Square(8, 8)) && hasIn(mainTH4, Square(8, 8)) && mpTH4TT.nextMove() == Square(8, 8),
				  "P1-07 R6 TH4: genRootMove/MovePicker/TT-move must retain recursive defence (8,8)");
			pRecTH4.make_move(Square(8, 8));
			check(pRecTH4.isForbidden(Square(7, 6)) && pRecTH4.effectiveTH4Count(P1) == 0,
				  "P1-07 R6 TH4: after White (8,8), Black (7,6) must flip to true forbidden and effectiveTH4Count==0");

			// Masked T4H3 counterpart: White (4,13) -> (3,10) turns (7,6) from masked TH4 into masked T4H3.
			std::vector<Square> seqRecT4H3 = seqRecTH4;
			seqRecT4H3[1] = Square(3, 10);
			Position pRecT4H3(RULE_BOARD_SIZE, true, Rule::Renju);
			for (Square sq : seqRecT4H3)
				pRecT4H3.make_move(sq);
			check(pRecT4H3.side_to_move() == P2 && pRecT4H3.effectiveTH4Count(P1) == 0 &&
					  pRecT4H3.type(P1, Square(7, 6)) == Forbid && !pRecT4H3.isForbidden(Square(7, 6)) &&
					  pRecT4H3.hasAnyT4H3Candidate(P1),
				  "P1-07 R6 T4H3: (7,6) must be recursively-legal masked T4H3");
			const std::vector<Square> defsT4H3 = genT4H3Defence(pRecT4H3);
			const std::vector<Square> rootT4H3 = genRootMove(pRecT4H3);
			MovePicker mpT4H3(P_main, pRecT4H3, nullptr, nullptr, Square::NONE);
			std::vector<Square> mainT4H3;
			for (Square m = mpT4H3.nextMove(); m != Square::NONE; m = mpT4H3.nextMove())
				mainT4H3.push_back(m);
			MovePicker mpT4H3TT(P_main, pRecT4H3, nullptr, nullptr, Square(8, 8));
			check(hasIn(defsT4H3, Square(8, 8)) && hasIn(rootT4H3, Square(8, 8)) && hasIn(mainT4H3, Square(8, 8)) &&
					  mpT4H3TT.nextMove() == Square(8, 8),
				  "P1-07 R6 T4H3: genT4H3Defence/genRootMove/MovePicker/TT-move must retain (8,8)");
			pRecT4H3.make_move(Square(8, 8));
			check(pRecT4H3.isForbidden(Square(7, 6)),
				  "P1-07 R6 T4H3: after White (8,8), Black (7,6) must flip to true forbidden");
		}

		// 5m. P1-08 (R7): Black preparatory move (7,8) turns one arm of Black's 4x4 forbidden square
		// (10,5) into an overline, un-forbidding (10,5) into a legal TH4 counter-four against White's
		// (7,5) T4H3 while simultaneously blocking White's (7,8)->(5,6) forbidden-point kill.
		{
			const std::vector<Square> seqUnforbid{
				Square(7, 7),  Square(0, 0),   Square(1, 6),  Square(0, 6),	  Square(2, 6),	 Square(1, 13),
				Square(3, 6),  Square(4, 5),   Square(4, 6),  Square(6, 4),	  Square(6, 6),	 Square(6, 7),
				Square(7, 6),  Square(7, 10),  Square(8, 3),  Square(8, 5),	  Square(8, 7),	 Square(8, 9),
				Square(9, 4),  Square(9, 5),   Square(11, 4), Square(9, 7),	  Square(11, 6), Square(11, 5),
				Square(12, 3), Square(11, 14), Square(12, 5), Square(14, 11),
			};
			Position pUF(RULE_BOARD_SIZE, true, Rule::Renju);
			for (Square sq : seqUnforbid)
				pUF.make_move(sq);
			check(pUF.side_to_move() == P1 && pUF.type(P2, Square(7, 5)) == T4H3 && pUF.isForbidden(Square(10, 5)) &&
					  pUF.isLegalMove(Square(7, 8)),
				  "P1-08 R7 fixture: White T4H3 at (7,5), forbidden Black counter (10,5), legal winning prep (7,8)");
			const std::vector<Square> defsUF = genT4H3Defence(pUF);
			const std::vector<Square> rootUF = genRootMove(pUF);
			MovePicker mpUF(P_main, pUF, nullptr, nullptr, Square::NONE);
			std::vector<Square> mainUF;
			for (Square m = mpUF.nextMove(); m != Square::NONE; m = mpUF.nextMove())
				mainUF.push_back(m);
			MovePicker mpUFTT(P_main, pUF, nullptr, nullptr, Square(7, 8));
			const auto hasIn = [](const std::vector<Square>& v, Square s) {
				return std::find(v.begin(), v.end(), s) != v.end();
			};
			check(hasIn(defsUF, Square(7, 8)) && hasIn(rootUF, Square(7, 8)) && hasIn(mainUF, Square(7, 8)) &&
					  mpUFTT.nextMove() == Square(7, 8),
				  "P1-08 R7: genT4H3Defence/genRootMove/MovePicker/TT-move must retain counter-unforbid move (7,8)");
			pUF.make_move(Square(7, 8));
			check(!pUF.isForbidden(Square(10, 5)) && pUF.hasEffectiveTH4(P1, Square(10, 5)) &&
					  pUF.hasEffectiveTH4(P1, Square(7, 5)),
				  "P1-08 R7: after Black (7,8), (10,5) must un-forbid into legal TH4 alongside TH4 (7,5)");
		}

		// 5n. P1-09 (R8): 25-ply Renju position where White's unique winning prep move (8,4)
		// downgrades Black's counter-four refutation TH4 at (8,8) into a single blocked-four,
		// restoring White's (7,8) counter-four against Black's (7,10) T4H3.
		{
			const std::vector<Square> seqPrepWeaken{
				Square(7, 7),  Square(4, 8),  Square(7, 9),	 Square(5, 8),	Square(7, 11), Square(6, 8),  Square(8, 5),
				Square(12, 8), Square(8, 6),  Square(8, 3),	 Square(8, 7),	Square(6, 7),  Square(9, 8),  Square(9, 10),
				Square(10, 8), Square(4, 11), Square(11, 8), Square(10, 4), Square(3, 8),  Square(11, 4), Square(8, 11),
				Square(7, 5),  Square(9, 12), Square(9, 3),	 Square(12, 6),
			};
			Position pPW(RULE_BOARD_SIZE, true, Rule::Renju);
			for (Square sq : seqPrepWeaken)
				pPW.make_move(sq);
			check(pPW.side_to_move() == P2 && pPW.type(P1, Square(7, 10)) == T4H3 && pPW.isForbidden(Square(8, 8)) &&
					  pPW.hasFourOrHigherThreat(P2, Square(7, 8)),
				  "P1-09 R8 fixture: Black T4H3 (7,10), White counter-four (7,8), initial forbidden Black (8,8)");
			const std::vector<Square> defsPW = genT4H3Defence(pPW);
			const std::vector<Square> rootPW = genRootMove(pPW);
			MovePicker mpPW(P_main, pPW, nullptr, nullptr, Square::NONE);
			std::vector<Square> mainPW;
			for (Square m = mpPW.nextMove(); m != Square::NONE; m = mpPW.nextMove())
				mainPW.push_back(m);
			MovePicker mpPWTT(P_main, pPW, nullptr, nullptr, Square(8, 4));
			const auto hasIn = [](const std::vector<Square>& v, Square s) {
				return std::find(v.begin(), v.end(), s) != v.end();
			};
			check(hasIn(defsPW, Square(8, 4)) && hasIn(rootPW, Square(8, 4)) && hasIn(mainPW, Square(8, 4)) &&
					  mpPWTT.nextMove() == Square(8, 4),
				  "P1-09 R8: genT4H3Defence/genRootMove/MovePicker/TT-move must retain White prep move (8,4)");

			// Control: after passive White (0,0), Black (7,10) -> White (7,8) leaves Black (8,8) as legal TH4.
			Position pWait(pPW);
			pWait.make_move(Square(0, 0));
			pWait.make_move(Square(7, 10));
			pWait.make_move(Square(7, 8));
			check(!pWait.isForbidden(Square(8, 8)) && pWait.hasEffectiveTH4(P1, Square(8, 8)),
				  "P1-09 R8 control: after passive White move, Black (8,8) refutes White (7,8) as legal TH4");

			// With White (8,4), Black (7,10) -> White (7,8) downgrades Black (8,8) to non-TH4 T4,
			// and after Black (8,8) White (8,9) becomes a legal winning TH4.
			pPW.make_move(Square(8, 4));
			pPW.make_move(Square(7, 10));
			pPW.make_move(Square(7, 8));
			check(!pPW.isForbidden(Square(8, 8)) && !pPW.hasEffectiveTH4(P1, Square(8, 8)) &&
					  pPW.type(P1, Square(8, 8)) == T4,
				  "P1-09 R8: after White (8,4), Black (8,8) must downgrade to single blocked-four T4");
			pPW.make_move(Square(8, 8));
			check(pPW.hasEffectiveTH4(P2, Square(8, 9)),
				  "P1-09 R8: after White (8,4) -> Black (7,10) -> White (7,8) -> Black (8,8), White (8,9) is TH4");
		}
	}

	// 6. Full-board (all 225 plies) incremental make_move / undo / copy / NNUE-vs-Classical parity fuzz in Renju.
	{
		std::vector<Square> order;
		order.reserve(RULE_BOARD_SIZE * RULE_BOARD_SIZE);
		for (int x = 0; x < RULE_BOARD_SIZE; ++x)
			for (int y = 0; y < RULE_BOARD_SIZE; ++y)
				order.emplace_back(x, y);
		// Explicit Fisher-Yates shuffle (stdlib-independent across libstdc++/libc++/MSVC)
		// verified to exercise both non-zero masked TH4 and T4H3 candidate counts.
		std::mt19937 rng(0x4E11A05Cu);
		for (size_t i = order.size() - 1; i > 0; --i)
			std::swap(order[i], order[rng() % (i + 1)]);
		const std::array<Square, 4> corners{Square(0, 0), Square(0, 14), Square(14, 0), Square(14, 14)};
		for (size_t i = 0; i < corners.size(); ++i) {
			auto it = std::find(order.begin(), order.end(), corners[i]);
			std::iter_swap(order.begin() + i, it);
		}

		Position pClass(RULE_BOARD_SIZE, true, Rule::Renju);
		Position pNnue(RULE_BOARD_SIZE, false, Rule::Renju);
		ReferenceBoard refBoard(RULE_BOARD_SIZE);
		const PositionSnapshot emptyClassSnap = PositionTestAccess::snapshot(pClass);
		const PositionSnapshot emptyNnueSnap = PositionTestAccess::snapshot(pNnue);
		validate_renju_position(pClass, refBoard, "renju_empty");

		uint8_t maxSeenMaskedTH4Cand = 0;
		uint8_t maxSeenMaskedT4H3Cand = 0;
		for (size_t i = 0; i < order.size(); ++i) {
			pClass.make_move(order[i]);
			pNnue.make_move(order[i]);
			refBoard.play(order[i]);
			check(pNnue.st().cntMaskedTH4Cand == pClass.st().cntMaskedTH4Cand &&
					  pNnue.st().cntMaskedT4H3Cand == pClass.st().cntMaskedT4H3Cand,
				  "Renju NNUE vs Classical masked candidate count mismatch");
			maxSeenMaskedTH4Cand = std::max(maxSeenMaskedTH4Cand, pClass.st().cntMaskedTH4Cand);
			maxSeenMaskedT4H3Cand = std::max(maxSeenMaskedT4H3Cand, pClass.st().cntMaskedT4H3Cand);
			if (i < 16 || i % 25 == 0 || i + 1 == order.size() || pClass.st().cntMaskedTH4Cand > 0 ||
				pClass.st().cntMaskedT4H3Cand > 0) {
				int expectedMaskedTH4Cand = 0;
				int expectedMaskedT4H3Cand = 0;
				for (int x = 0; x < RULE_BOARD_SIZE; ++x)
					for (int y = 0; y < RULE_BOARD_SIZE; ++y) {
						const Square sq(x, y);
						if (pClass[sq] == Empty && pClass.type(P1, sq) == Forbid) {
							const uint8_t kind = RenjuRule::maskedCandKind(PositionTestAccess::unit_at(pClass, x, y));
							if (kind == 1)
								++expectedMaskedTH4Cand;
							else if (kind == 2)
								++expectedMaskedT4H3Cand;
						}
					}
				check(pClass.st().cntMaskedTH4Cand == expectedMaskedTH4Cand &&
						  pClass.st().cntMaskedT4H3Cand == expectedMaskedT4H3Cand,
					  "Renju incremental masked candidate count mismatch vs brute force");
			}
			if (i < 16 || i % 25 == 0 || i + 1 == order.size()) {
				validate_renju_position(pClass, refBoard, "renju_fwd_" + std::to_string(i));
				for (int t = 0; t < FTYPE_NUM; ++t)
					for (int s = 0; s < SIDE_NUM; ++s)
						check(pNnue.st().cntT[t][s] == pClass.st().cntT[t][s], "Renju NNUE vs Classical cntT mismatch");
				check(pNnue.key() == pClass.key(), "Renju NNUE vs Classical key mismatch");
				for (int x = 0; x < RULE_BOARD_SIZE; ++x)
					for (int y = 0; y < RULE_BOARD_SIZE; ++y)
						check(same_unit(PositionTestAccess::unit_at(pNnue, x, y),
										PositionTestAccess::unit_at(pClass, x, y)),
							  "Renju NNUE vs Classical unit cache mismatch");
			}
		}
		check(maxSeenMaskedTH4Cand > 0 && maxSeenMaskedT4H3Cand > 0,
			  "Renju 225-move stress sequence must exercise non-zero masked TH4 and T4H3 candidate counts");

		Position copied(pClass);
		validate_renju_position(copied, refBoard, "renju_copy_ctor");
		Position assigned(RULE_BOARD_SIZE, true, Rule::Freestyle);
		assigned = pClass;
		validate_renju_position(assigned, refBoard, "renju_copy_assign_from_freestyle");

		for (int i = static_cast<int>(order.size()) - 1; i >= 0; --i) {
			pClass.undo();
			pNnue.undo();
			refBoard.undo();
			check(pNnue.st().cntMaskedTH4Cand == pClass.st().cntMaskedTH4Cand &&
					  pNnue.st().cntMaskedT4H3Cand == pClass.st().cntMaskedT4H3Cand,
				  "Renju NNUE vs Classical undo masked candidate count mismatch");
			if (i % 25 == 0 || i == 0) {
				validate_renju_position(pClass, refBoard, "renju_undo_" + std::to_string(i));
				for (int t = 0; t < FTYPE_NUM; ++t)
					for (int s = 0; s < SIDE_NUM; ++s)
						check(pNnue.st().cntT[t][s] == pClass.st().cntT[t][s],
							  "Renju NNUE vs Classical undo cntT mismatch");
				check(pNnue.key() == pClass.key(), "Renju NNUE vs Classical undo key mismatch");
				for (int x = 0; x < RULE_BOARD_SIZE; ++x)
					for (int y = 0; y < RULE_BOARD_SIZE; ++y)
						check(same_unit(PositionTestAccess::unit_at(pNnue, x, y),
										PositionTestAccess::unit_at(pClass, x, y)),
							  "Renju NNUE vs Classical undo unit cache mismatch");
			}
		}
		check_snapshot_equal(PositionTestAccess::snapshot(pClass), emptyClassSnap, "renju_full_225_undo_class");
		check_snapshot_equal(PositionTestAccess::snapshot(pNnue), emptyNnueSnap, "renju_full_225_undo_nnue");
	}
}

void run_test(std::string_view name, void (*test)()) {
	std::cout << "[ RUN      ] " << name << '\n';
	test();
	std::cout << "[       OK ] " << name << '\n';
}

} // namespace

int main() {
	try {
		run_test("eval_line_pattern_contract", test_eval_line_pattern_contract);
		run_test("eval_lookup_color_symmetry", test_eval_lookup_color_symmetry);
		run_test("line_defence_lookup_contract", test_line_defence_lookup_contract);
		run_test("comb_index_contract", test_comb_index_contract);
		run_test("independent_weight_tables", test_independent_weight_tables);
		run_test("straight_three_four_points", test_straight_three_four_points);
		run_test("open_four_with_four_three_companions", test_open_four_with_four_three_companions);
		run_test("position_round_trip_seed_0", [] { run_round_trip(0x00000000U, 225); });
		run_test("position_round_trip_seed_1", [] { run_round_trip(0xC0FFEEU, 225); });
		run_test("position_round_trip_seed_2", [] { run_round_trip(0xA11CEU, 160); });
		run_test("position_round_trip_seed_3", [] { run_round_trip(0x5EEDU, 96); });
		run_test("optional_classical_eval", test_optional_classical_eval);
		run_test("opponent_t4h3_defence_generation", test_opponent_t4h3_defence_generation);
		run_test("single_t5_cache_contract_and_fallback", test_single_t5_cache_contract_and_fallback);
		run_test("multiple_t5_cache_fallback", test_multiple_t5_cache_fallback);
		run_test("blundered_t5_cache_and_vcf_fallback", test_blundered_t5_cache_and_vcf_fallback);
		run_test("knight_candidate_geometry", test_knight_candidate_geometry);
		run_test("standard_exact_five_and_overline_patterns", test_standard_exact_five_and_overline_patterns);
		run_test("renju_patterns_and_forbidden_moves", test_renju_patterns_and_forbidden_moves);
	} catch (const std::exception& error) {
		std::cerr << "[  FAILED  ] " << error.what() << '\n';
		return 1;
	}

	std::cout << "[  PASSED  ] position core verification\n";
	return 0;
}
