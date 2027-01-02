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

#ifndef MOVE
#define MOVE

#include <memory>
#include <type_traits>
#include <vector>

#include "common.h"
#include "history.h"
#include "position.h"
#include "search_params.h"

enum PickerMod {
	P_main,
	P_VCF,
};

// Direct-mapped cache of raw Mix9SVQ policy logits for one worker within a
// single root search. Stores logits indexed by square (`moveIndex()`) with a
// 225-bit validity mask so subset queries (e.g. parent lookup after singular
// search or different TT move exclusion) reuse cached logits without losing
// bit-exact non-functional equivalence.
struct MainPolicyCache {
	static constexpr size_t Capacity = 1024; // Shared entry budget across all workers.
	static constexpr int NumSquares = RULE_BOARD_SIZE * RULE_BOARD_SIZE;

	struct Entry {
		Key key = 0;
		uint64_t rows[RULE_BOARD_SIZE];
		uint64_t validMask[4];
		Piece side = Empty;
		Rule rule = Rule::Freestyle;
		bool valid = false;
		float scores[NumSquares];

		bool matchesBoard(const Position& pos) const;
		int probe(const Square* sqs, int count, float* outScores, Square* missingSqs, int* missingIdx) const;
		void storeNew(const Position& pos, const Square* sqs, const float* logits, int count);
		void mergeMissing(const Square* missingSqs, const float* missingLogits, int missingCount);
	};

	void allocate(size_t workers);
	void reset() {
		entries.reset();
		mask = 0;
	}
	bool active() const {
		return entries != nullptr;
	}

	std::unique_ptr<Entry[]> entries;
	size_t mask = 0;
};

class MovePicker {
	const Position& pos;
	const MainHistory* mainHistory;
	const CounterMoveHistory* counterMoveHistory;
	const ContinuationHistory* cont1History;
	const ContinuationHistory* cont2History;
	const SearchParams* params;
	MainPolicyCache* policyCache;
	SearchDepth searchDepth;

	Square ttMove;
	int stage;
	bool hasPolicy;
	bool wideRange;
	bool wideExpanded;
	bool usedCompactCandidates;
	bool customOrder = false;
	int16_t curScore;
	int curIdx;
	int endIdx;

	// Structure-of-Arrays without default zero-initialization:
	//   1) Previously, `ExtMove` default-initialized every slot (`sq = NONE`, `val = 0`),
	//      forcing a 1,808 B `rep stos` zero-fill on every search/qsearch entry even on
	//      TT cutoffs, RFP cutoffs, stand-pat exits, and forced opT5 replies.
	//   2) Packing `int16_t` scores contiguously (2 B/move vs 8 B/move) lets the compiler
	//      auto-vectorize max selection over `moveVals`.
	// Only entries in `[curIdx, endIdx)` are valid.
	static_assert(std::is_trivially_default_constructible_v<Square>,
				  "Square must remain trivially default-constructible to avoid per-node zero-fill");
	alignas(32) int16_t moveVals[MAX_MOVE];
	Square moveSqs[MAX_MOVE];

	static int16_t clampMoveScore(int score) {
		return static_cast<int16_t>(std::clamp(score, -30000, 30000));
	}
	void pushMove(Square sq, int16_t val = 0) {
		moveSqs[endIdx] = sq;
		moveVals[endIdx++] = val;
	}
	// Used only when `extraScore()` will immediately overwrite `moveVals` (NNUE policy path).
	void pushUnscoredMove(Square sq) {
		moveSqs[endIdx++] = sq;
	}
	Square popBestMove(int16_t* outScore = nullptr);

	bool shouldUseNnuePolicy() const;
	void genMove();
	void extraScore();
	void genVCFMove();

  public:
	MovePicker(PickerMod mod, const Position& pos, const MainHistory* mh, const CounterMoveHistory* ch, Square ttMove,
			   const SearchParams* params = nullptr, SearchDepth depth = 0.0f, const ContinuationHistory* c1 = nullptr,
			   const ContinuationHistory* c2 = nullptr, bool wideRange = false, MainPolicyCache* policyCache = nullptr);

	Square nextMove();
	// Balance root only: yield the legal candidate squares in the caller-provided
	// order while keeping each square's original policy score for LMR decisions.
	void setRootOrder(const std::vector<Square>& order);
	// Lazily expand the disjoint SQUARE3_LINE4 \ SQUARE2_LINE3 remainder after
	// compact candidates are exhausted (used on losing-defense fallback nodes).
	bool tryExpandWide();
	bool hasPolicyScore() const {
		return hasPolicy;
	}
	int curMoveScore() const {
		return curScore;
	}
};

std::vector<Square> genRootMove(const Position& pos, bool wideVision = false);
std::vector<Square> genT4H3Defence(const Position& pos);
#endif
