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

#include "search.h"
#include "engine.h"
#include "nnue.h"
#include "opening.h"
#include "rules/renju.h"
#include "threads.h"
#include "tt.h"

extern uint64_t Zobrist[SIDE_NUM][BOARD_LENGTH * BOARD_LENGTH];

#include <bitset>
#include <cmath>
#include <limits>
#include <type_traits>

static int checkMate(const Stack* ss, const Position& pos) {
	const Piece us = pos.side_to_move(), op = ~us;
	if ((ss - 1)->moveFT[op] == T5)
		return mated_in(ss->ply - 1);

	if (pos.rule() == Rule::Renju)
		return RenjuRule::checkMate(pos, ss->ply);

	const StateInfo& st = pos.st();
	if (st.cntT[T5][us])
		return mate_in(ss->ply);

	const int op5 = st.cntT[T5][op];
	if (op5)
		return op5 > 1 ? mated_in(ss->ply + 1) : VALUE_ZERO;

	if (st.cntT[TH4][us])
		return mate_in(ss->ply + 2);

	// Each square counts only under its strongest threat type.
	if ((st.cntT[TDH3][us] || st.cntT[T4H3][us]) && !st.cntT[T4][op] && !st.cntT[T4H3][op] && !st.cntT[TH4][op])
		return mate_in(ss->ply + 4);

	return VALUE_ZERO;
}

static int staticEval(const Position& pos, const SearchParams& params) {
	if (Nnue::enabled())
		return std::clamp(int(Nnue::evaluate(pos) * params.nnueValueScale / 100), -VALUE_MATE_IN_MAX_PLY + 1,
						  VALUE_MATE_IN_MAX_PLY - 1);
	Piece us = pos.side_to_move();
	const StateInfo& st = pos.st();
	const int evalP1 = (st.valueP1 + pos.prevst().valueP1) / 2;

	if (evalP1 == 0)
		return 1;
	return us == P1 ? evalP1 : -evalP1;
}

static int statBonus(SearchDepth d, const SearchParams& params) {
	const float raw = static_cast<float>(params.historyBonusQuad) * d * d +
					  static_cast<float>(params.historyBonusLin) * d - static_cast<float>(params.historyBonusBias);
	return std::clamp(static_cast<int>(raw), 0, 9000);
}

namespace {

const std::array<float, 256>& lmr_log_table() {
	static const std::array<float, 256> table = [] {
		std::array<float, 256> t{};
		for (int i = 1; i < 256; ++i)
			t[i] = std::log(static_cast<float>(i));
		return t;
	}();
	return table;
}

} // namespace

// Compute the per-node Late Move Pruning threshold once before entering the move loop.
inline float computeLmpLimit(SearchDepth depth, bool improving, const SearchParams& params) {
	return (params.lmpDepthCoeff * 0.1f * depth + params.lmpBase) / (2 - improving);
}

bool should_apply_policy_lmr(bool moveFromPicker, bool mpHasPolicyScore, SearchDepth depth, int moveCount,
							 bool rootNode, int opT5, SearchDepth newDepth) {
	return moveFromPicker && mpHasPolicyScore && depth >= 4.0f && moveCount > 1 + rootNode && !opT5 && newDepth > 1.0f;
}

bool should_policy_prune(bool moveFromPicker, bool mpHasPolicyScore, int opT5, SearchDepth depth, int moveScore,
						 const SearchParams& params) {
	if (!moveFromPicker || !mpHasPolicyScore || opT5 || params.policyPruneMaxDepth <= 0 || depth <= 0.0f ||
		depth >= static_cast<SearchDepth>(params.policyPruneMaxDepth) || params.nnuePolicyWeight <= 0)
		return false;
	const float rhs =
		(static_cast<float>(params.policyPruneBias) - static_cast<float>(params.policyPruneSlope) * depth) *
		static_cast<float>(params.nnuePolicyWeight);
	return static_cast<float>(moveScore) * 32.0f < rhs;
}

SearchDepth useless_defend_lmr_bonus(bool applyPolicyLmr, bool blockReductionAndLmp, int opT, FType oppMoveThreat,
									 Square lastOppMove, Square move, Depth bonus) {
	if (!applyPolicyLmr || blockReductionAndLmp || !opT || oppMoveThreat >= T4 || lastOppMove == Square::NONE ||
		bonus <= 0)
		return 0.0f;
	return Square::distance(lastOppMove, move) > 4 ? static_cast<SearchDepth>(bonus) : 0.0f;
}

SearchDepth compute_pv_tt_lag_reduction(bool rootNode, bool pvNode, SearchDepth depth, bool ttHit, Square ttMove,
										SearchDepth ttDepth) {
	if (rootNode || !pvNode || depth <= 2.0f || !ttHit || ttMove == Square::NONE)
		return 0.0f;
	const float lag = depth - std::max<SearchDepth>(0.0f, ttDepth);
	if (lag <= 0.0f)
		return 0.0f;
	// Rapfi IIR_REDUCTION_TT (~0.19) capped at 3.6 plies (7.25 half-plies), quantized to exact
	// 0.25 half-ply (1/8 full ply) dyadic steps for lossless 10-bit TT round-trip.
	const float rawHalfPlies = std::min(7.25f, lag * 0.19f);
	return static_cast<SearchDepth>(std::floor(rawHalfPlies * 4.0f + 0.5f)) * 0.25f;
}

SearchDepth near_b4_ttmove_extension(bool useNnue, bool rootNode, int opT5, bool isTtMove, int ply, Depth rootDepth,
									 bool isThreat, FType moveThreat, Square prevUsMove, Square move) {
	if (!useNnue || rootNode || opT5 || !isTtMove || ply >= rootDepth * 2 || !isThreat || moveThreat < T4 ||
		prevUsMove == Square::NONE)
		return 0.0f;
	return Square::distance(prevUsMove, move) <= 4 ? 1.0f : 0.0f;
}

uint64_t compute_mt_node_batch_size(size_t nodeLimit, size_t threadCount) {
	if (threadCount <= 1 || nodeLimit == 0)
		return 1;
	const uint64_t t = static_cast<uint64_t>(threadCount);
	if (t > std::numeric_limits<uint64_t>::max() / 16ULL)
		return 1;
	const uint64_t perThreadChunk = static_cast<uint64_t>(nodeLimit) / (16ULL * t);
	return std::clamp<uint64_t>(perThreadChunk, 1ULL, 256ULL);
}

int compute_check_time_interval(int nodesTime, size_t threadCount) {
	if (nodesTime <= 0)
		return 512;
	const uint64_t t = std::max<size_t>(1, threadCount);
	const uint64_t scaled = static_cast<uint64_t>(nodesTime) / t;
	return static_cast<int>(std::clamp<uint64_t>(scaled, 16ULL, 512ULL));
}

float compute_history_lmr_delta_ply(int threatHist, int quietHist, SearchDepth depth) {
	// Rapfi statScore = mainHistory[ATTACK] + mainHistory[QUIET] * 778 / 1024 - 3323,
	// scaled from Rapfi's [-10692, 10692] range to Momoku's [-10000, 10000] range.
	const int statScore = threatHist + quietHist * 778 / 1024 - 3108;
	// Rapfi extensionFromStatScore: divisor increases above 5.3 plies (10.6 half-plies).
	const float denom = depth > 10.6f ? 15568.0f : 11472.0f;
	return -static_cast<float>(statScore) / denom;
}

// ---- correction history helpers (experimental-engine graft) ----
static inline int corr_square_idx(Square sq) {
	if (!sq.is_ok() || sq == Square::NONE)
		return -1;
	const int idx = sq.moveIndex();
	return (idx >= 0 && idx < CorrectionHistory::SQ_NB) ? idx : -1;
}

static inline int corr_threat_grade(const Position& pos, Piece side) {
	const auto& cnt = pos.st().cntT;
	const int fours = cnt[T4][side] + cnt[T4H3][side] + cnt[TH4][side] + cnt[T5][side];
	const int threes = cnt[TH3][side] + cnt[TDH3][side];
	return std::min(fours, 3) * 4 + std::min(threes, 3);
}

static inline int corr_bucket_idx(const Position& pos, Piece us) {
	return int(us) * 256 + corr_threat_grade(pos, us) * 16 + corr_threat_grade(pos, ~us);
}

static inline Square corr_prev_move(const Position& pos, int back) {
	return pos.cntMove() > back ? pos.moveAt(pos.cntMove() - back - 1) : Square::NONE;
}

static inline int correction_value(const Position& pos, Piece us, const CorrectionHistory& ch) {
	int cv = ch.bucket[corr_bucket_idx(pos, us)] * 7512;
	const int oppSq = corr_square_idx(pos.st().move);
	if (oppSq >= 0) {
		const int s2 = corr_square_idx(corr_prev_move(pos, 2));
		const int s4 = corr_square_idx(corr_prev_move(pos, 4));
		const int s6 = corr_square_idx(corr_prev_move(pos, 6));
		if (s2 >= 0)
			cv += ch.cont[s2][oppSq] * 8006;
		if (s4 >= 0)
			cv += ch.cont[s4][oppSq] * 8006;
		if (s6 >= 0)
			cv += ch.cont[s6][oppSq] * 6403;
	}
	return cv;
}

static inline void corr_entry_add(int16_t& entry, int bonus) {
	const int v = int(entry) + bonus - int(entry) * std::abs(bonus) / CorrectionHistory::LIMIT;
	entry = static_cast<int16_t>(std::clamp(v, -CorrectionHistory::LIMIT, CorrectionHistory::LIMIT));
}

static inline void update_correction_history(const Position& pos, Piece us, CorrectionHistory& ch, int bonus) {
	corr_entry_add(ch.bucket[corr_bucket_idx(pos, us)], bonus);
	const int oppSq = corr_square_idx(pos.st().move);
	if (oppSq >= 0) {
		const int s2 = corr_square_idx(corr_prev_move(pos, 2));
		const int s4 = corr_square_idx(corr_prev_move(pos, 4));
		const int s6 = corr_square_idx(corr_prev_move(pos, 6));
		if (s2 >= 0)
			corr_entry_add(ch.cont[s2][oppSq], bonus * 131 / 128);
		if (s4 >= 0)
			corr_entry_add(ch.cont[s4][oppSq], bonus * 63 / 128);
		if (s6 >= 0)
			corr_entry_add(ch.cont[s6][oppSq], bonus * 35 / 128);
	}
}

SearchDepth compute_lmr_reduction(SearchDepth depth, int moveCount, SearchDepth baseReduction, bool applyPolicyLmr,
								  int moveScore, bool ttPv, bool cutNode, bool improving, bool givesThreat,
								  const SearchParams& params, float extraPlyDelta, float pvDeltaPly) {
	if (!applyPolicyLmr || params.policyLmrMax <= 0)
		return baseReduction;
	static_assert(static_cast<float>(45) / 100.0f == 0.45f && static_cast<float>(35) / 100.0f == 0.35f,
				  "Default PolicyLmr2dSlope/PolicyLmrMaxSlope must match legacy float literals bit-for-bit");
	const auto& logTbl = lmr_log_table();
	const float dClamped = std::clamp(depth, 1.0f, 254.0f);
	const int dIdx = static_cast<int>(dClamped);
	const float dFrac = dClamped - static_cast<float>(dIdx);
	const float logVal = logTbl[dIdx] + dFrac * (logTbl[dIdx + 1] - logTbl[dIdx]);
	const float logD = std::max(0.0f, logVal - 0.69314718f);
	const float logM = logTbl[std::clamp(moveCount, 1, 255)];
	const float r2d = (static_cast<float>(params.policyLmr2dSlope) / 100.0f) * logD * logM;

	const float scaledScore =
		static_cast<float>(moveScore) * (0.1f / static_cast<float>(std::max(1, params.nnuePolicyWeight)));
	const float baseBias = params.policyLmrBias * 0.01f - 1.44f;
	const float maxPly = params.policyLmrMax * 0.01f + (static_cast<float>(params.policyLmrMaxSlope) / 100.0f) * r2d;
	float rPly = std::clamp(baseBias + r2d - params.policyLmrScale * 0.01f * scaledScore, 0.0f, maxPly);
	if (pvDeltaPly > 0.0f)
		rPly = std::max(0.0f, rPly - pvDeltaPly);

	// Accumulate node-property adjustments in exact integer hundredths-of-a-ply, then quantize
	// to exact 0.25 half-ply (1/8 full ply) dyadic steps so every search depth is IEEE-754 exact
	// and round-trips losslessly through the piecewise 8-bit TT depth field (flagsMove untouched).
	int adjHundredths = 0;
	if (ttPv)
		adjHundredths -= params.policyLmrTtPv;
	if (cutNode)
		adjHundredths += params.policyLmrCutNode;
	if (!improving)
		adjHundredths += params.policyLmrNotImproving;
	if (givesThreat)
		adjHundredths -= params.policyLmrGivesThreat;
	const double rawHalfPlies =
		std::max(0.0, 2.0 * static_cast<double>(rPly) + static_cast<double>(adjHundredths) / 50.0 +
						  2.0 * static_cast<double>(extraPlyDelta));
	const SearchDepth policyReduction = static_cast<SearchDepth>(std::floor(rawHalfPlies * 4.0 + 0.5)) * 0.25f;
	return baseReduction + policyReduction;
}

SearchDepth compute_lmr_research_depth(SearchDepth newDepth, Value value, Value bestValue, int deeperBase,
									   int deeperSlope) {
	if (!is_valid(bestValue) || is_decisive(bestValue) || is_decisive(value))
		return newDepth;
	const bool doDeeper = static_cast<float>(value) > static_cast<float>(bestValue) + static_cast<float>(deeperBase) +
														  static_cast<float>(deeperSlope) * newDepth;
	const bool doShallower = !doDeeper && static_cast<float>(value) < static_cast<float>(bestValue) + newDepth;
	const SearchDepth researchDepth = newDepth + (doDeeper ? 2.0f : 0.0f) - (doShallower ? 2.0f : 0.0f);
	return std::clamp<SearchDepth>(researchDepth, 1.0f, static_cast<SearchDepth>(MAX_DEPTH_HALF - 1));
}

SingularDecision compute_singular_decision(Value singularValue, Value singularBeta, Value ttValue, Value beta,
										   bool pvNode, bool allowDoubleExt, int doubleExtMargin) {
	if (singularValue < singularBeta) {
		SearchDepth ext = 2.0f;
		if (!pvNode && allowDoubleExt && singularValue < singularBeta - doubleExtMargin)
			ext = 4.0f;
		return {ext, false};
	}
	if (singularBeta >= beta)
		return {0.0f, true};
	if (ttValue >= beta)
		return {-2.0f, false};
	return {0.0f, false};
}

int compute_rfp_margin(SearchDepth depth, bool improving, bool hasTtMove, const SearchParams& params) {
	const float perHalfPly = static_cast<float>(hasTtMove ? params.futilityTtSlope : params.futilitySlope);
	const float effDepth = std::max(0.0f, depth - (improving ? 3.0f : 2.0f));
	return static_cast<int>(static_cast<float>(params.futilityBase) + perHalfPly * effDepth);
}

PreviousSearchContext resolve_previous_search_context(const Position& currentPos,
													  const std::vector<Square>& previousMoves, Piece previousSide,
													  Value previousScore, Value previousAverageScore,
													  double previousTimeReduction) {
	if (previousSide != P1 && previousSide != P2)
		return {};

	const int prevCount = static_cast<int>(previousMoves.size());
	const int curCount = currentPos.cntMove();
	if (curCount < prevCount || curCount > prevCount + 2)
		return {};

	for (int i = 0; i < prevCount; ++i) {
		if (currentPos.moveAt(i) != previousMoves[i])
			return {};
	}

	if (currentPos.side_to_move() == previousSide)
		return {previousScore, previousAverageScore, previousTimeReduction};

	auto flipScore = [](Value v) -> Value {
		return (v == VALUE_INFINITE || v == -VALUE_INFINITE) ? VALUE_INFINITE : -v;
	};
	return {flipScore(previousScore), flipScore(previousAverageScore), 1.0};
}

bool can_tt_cutoff(bool pvNode, SearchDepth ttDepth, SearchDepth depth, Value ttValue, Value beta, Bound ttBound) {
	return !pvNode && ttDepth >= depth && is_valid(ttValue) &&
		   (ttBound & (ttValue >= beta ? BOUND_LOWER : BOUND_UPPER));
}

SearchDepth compute_history_bonus_depth(SearchDepth depth, Value bestValue, Value beta, int highFailMargin) {
	// Skip <= 1-ply leaf cutoffs (depth <= 2) where statBonus(1) == 0 and a +2 jump
	// magnifies leaf static-eval noise; above 1 ply, reward decisive fail-highs.
	return depth + (depth >= 3.0f && bestValue > beta + highFailMargin ? 2.0f : 0.0f);
}

int select_tt_cutoff_history_bucket(bool isThreat, FType ttFT) {
	if (isThreat)
		return HIST_THREAT;
	if (ttFT == TNone)
		return HIST_QUIET;
	return -1;
}

Square select_search_tt_move(bool rootNode, Depth completedDepth, size_t pvIdx, size_t pvLast, bool ttHit,
							 Square probedTtMove, const std::vector<RootMove>& rootMoves) {
	if (!rootNode)
		return ttHit ? probedTtMove : Square::NONE;
	const size_t clampedLast = std::min(pvLast, rootMoves.size());
	if (pvIdx >= clampedLast)
		return Square::NONE;
	if (completedDepth > 0) {
		if (rootMoves[pvIdx].dbBlocked || rootMoves[pvIdx].pv.empty())
			return Square::NONE;
		return rootMoves[pvIdx].pv[0];
	}
	if (rootMoves[pvIdx].dbTier >= 2 && !rootMoves[pvIdx].dbBlocked && !rootMoves[pvIdx].pv.empty())
		return rootMoves[pvIdx].pv[0];
	if (pvIdx == 0 && ttHit && probedTtMove != Square::NONE) {
		const auto begin = rootMoves.begin() + static_cast<std::ptrdiff_t>(pvIdx);
		const auto end = rootMoves.begin() + static_cast<std::ptrdiff_t>(clampedLast);
		uint8_t bestUnblockedTier = 0;
		for (auto scan = begin; scan != end; ++scan) {
			if (!scan->dbBlocked && scan->dbTier > bestUnblockedTier)
				bestUnblockedTier = scan->dbTier;
		}
		if (auto it = std::find(begin, end, probedTtMove);
			it != end && !it->dbBlocked && it->dbTier >= bestUnblockedTier)
			return probedTtMove;
	}
	return Square::NONE;
}

bool should_stop_singular_root(bool clockOnlyMode, size_t multiPV, size_t rootMoveCount, Depth doneDepth,
							   Depth firstSingularDepth, Value bestScore) {
	constexpr Depth SINGULAR_ROOT_MIN_DEPTH = 8;
	constexpr Depth SINGULAR_ROOT_CONFIRM_ITERS = 6;
	return clockOnlyMode && multiPV == 1 && rootMoveCount > 1 && firstSingularDepth > 0 &&
		   doneDepth >= SINGULAR_ROOT_MIN_DEPTH && doneDepth - firstSingularDepth >= SINGULAR_ROOT_CONFIRM_ITERS &&
		   is_valid(bestScore) && !is_loss(bestScore);
}

bool reconcile_iteration_best_pv(std::vector<RootMove>& rootMoves, bool abortedSearch, bool searchStopped,
								 int rootDepth, CompletedBestRootState& lastBest, int& lastBestMoveDepth) {
	if (rootMoves.empty())
		return false;
	const bool incompleteIteration = abortedSearch || searchStopped;
	if (incompleteIteration && rootMoves[0].score != -VALUE_INFINITE && is_loss(rootMoves[0].score)) {
		if (lastBest.pv.empty() || lastBest.pv[0] == Square::NONE) {
			rootMoves[0].score = -VALUE_INFINITE;
			rootMoves[0].uciScore = -VALUE_INFINITE;
			rootMoves[0].averageScore = -VALUE_INFINITE;
			rootMoves[0].selDepth = 0;
			rootMoves[0].scoreLowerbound = false;
			rootMoves[0].scoreUpperbound = false;
			if (!rootMoves[0].pv.empty())
				rootMoves[0].pv.resize(1);
			return true;
		}
		auto it = std::find_if(rootMoves.begin(), rootMoves.end(),
							   [pv = lastBest.pv[0]](const auto& rm) { return rm == pv; });
		if (it != rootMoves.end() && it->dbBlocked) {
			// Never roll back to a candidate now known to be recursively blocked by DB.
			return false;
		}
		if (it != rootMoves.end())
			std::rotate(rootMoves.begin(), it, it + 1);
		rootMoves[0].pv = lastBest.pv;
		rootMoves[0].score = lastBest.score;
		rootMoves[0].uciScore = lastBest.uciScore;
		rootMoves[0].averageScore = lastBest.averageScore;
		rootMoves[0].selDepth = lastBest.selDepth;
		rootMoves[0].scoreLowerbound = lastBest.scoreLowerbound;
		rootMoves[0].scoreUpperbound = lastBest.scoreUpperbound;
		return true;
	}
	if (!incompleteIteration && !rootMoves[0].pv.empty() && rootMoves[0].pv[0] != Square::NONE) {
		if (lastBest.pv.empty() || rootMoves[0].pv[0] != lastBest.pv[0])
			lastBestMoveDepth = rootDepth;
		lastBest.pv = rootMoves[0].pv;
		lastBest.score = rootMoves[0].score;
		lastBest.uciScore = rootMoves[0].uciScore;
		lastBest.averageScore = rootMoves[0].averageScore;
		lastBest.selDepth = rootMoves[0].selDepth;
		lastBest.scoreLowerbound = rootMoves[0].scoreLowerbound;
		lastBest.scoreUpperbound = rootMoves[0].scoreUpperbound;
	}
	return false;
}

// Adjusts a mate from "plies to mate from the root" to
// "plies to mate from the current position". Standard scores are unchanged.
// The function is called before storing a value in the transposition table.
Value value_to_tt(Value v, int ply) {
	return is_win(v) ? v + ply : is_loss(v) ? v - ply : v;
}

// Inverse of value_to_tt(): it adjusts a mate score from the transposition
// table (which refers to the plies to mate/be mated from current position) to
// "plies to mate/be mated from the root".
Value value_from_tt(Value v, int ply) {
	return is_valid(v) ? is_win(v) ? v - ply : is_loss(v) ? v + ply : v : VALUE_NONE;
}

void updatePV(Square* pv, Square sq, Square* childPV) {
	for (*pv++ = sq; childPV && *childPV != Square::NONE;)
		*pv++ = *childPV++;
	*pv = Square::NONE;
}

void complete_pv_from_tt(const Position& rootPos, const TranspositionTable& tt, std::vector<Square>& pv) {
	if (pv.empty() || !pv.front().is_ok())
		return;

	constexpr size_t MAX_COMPLETE_PV_LEN = 64;
	Position pos(rootPos);

	bool inForcedMateTail = false;
	size_t validLen = 0;
	for (Square sq : pv) {
		if (!sq.is_ok() || !pos.isLegalMove(sq) || pos.full())
			return;
		const Piece us = pos.side_to_move();
		const Piece op = ~us;
		const StateInfo& st = pos.st();
		const FType ft = pos.type(us, sq);
		const bool winsNow = ft == T5;
		if (!winsNow) {
			if (st.cntT[T5][op] > 1)
				inForcedMateTail = true;
			else if (st.cntT[T5][op] == 0 &&
					 (pos.hasEffectiveTH4(us, sq) || (us == P2 && RenjuRule::isWhiteForbiddenPointKill(pos, sq)) ||
					  ((ft == T4H3 || ft == TDH3) && !st.cntT[T4][op] && !st.cntT[T4H3][op] && !st.cntT[TH4][op] &&
					   RenjuRule::allowsFourThreeMateShortcut(pos, us))))
				inForcedMateTail = true;
		}
		pos.make_move(sq);
		++validLen;
		if (winsNow) {
			pv.resize(validLen);
			return;
		}
	}

	auto findSquareOfType = [&](Piece side, FType target) -> Square {
		const int sz = pos.gameSize();
		for (int x = 0; x < sz; ++x) {
			for (int y = 0; y < sz; ++y) {
				const Square sq(x, y);
				if (pos.isLegalMove(sq) && pos.type(side, sq) == target)
					return sq;
			}
		}
		return Square::NONE;
	};

	auto findEffectiveTH4 = [&](Piece side) -> Square {
		const int sz = pos.gameSize();
		for (int x = 0; x < sz; ++x) {
			for (int y = 0; y < sz; ++y) {
				const Square sq(x, y);
				if (pos.isLegalMove(sq) && pos.hasEffectiveTH4(side, sq))
					return sq;
			}
		}
		return Square::NONE;
	};

	auto isLegalTtMove = [&](Square sq) -> bool {
		if (!sq.is_ok() || !pos.isLegalMove(sq))
			return false;
		const Piece us = pos.side_to_move();
		const Piece op = ~us;
		const StateInfo& st = pos.st();
		if (st.cntT[T5][us])
			return pos.type(us, sq) == T5;
		if (st.cntT[T5][op])
			return pos.type(op, sq) == T5;
		if (pos.effectiveTH4Count(us) > 0)
			return pos.hasEffectiveTH4(us, sq);
		if (pos.effectiveTH4Count(op) > 0)
			return pos.hasLegalFourOrHigherThreat(us, sq) || pos.hasFourOrHigherThreat(op, sq) ||
				   RenjuRule::isWhiteMaskedTH4Defence(pos, sq);
		return true;
	};

	while (!pos.full() && pv.size() < MAX_COMPLETE_PV_LEN) {
		const Piece us = pos.side_to_move();
		const Piece op = ~us;
		const StateInfo& st = pos.st();
		Square next = Square::NONE;

		if (st.cntT[T5][us] > 0) {
			next = findSquareOfType(us, T5);
		} else if (st.cntT[T5][op] > 0) {
			const auto [ttHit, ttData] = tt.probe_readonly(pos.key());
			if (ttHit && isLegalTtMove(ttData.move))
				next = ttData.move;
			else if (st.cntT[T5][op] == 1 && st.move != Square::NONE && pos.isLegalMove(st.T5Square) &&
					 pos.type(op, st.T5Square) == T5)
				next = st.T5Square;
			else
				next = findSquareOfType(op, T5);
			if (st.cntT[T5][op] > 1)
				inForcedMateTail = true;
		} else if (const Square zugzwangWin = RenjuRule::findWhiteZugzwangWin(pos); zugzwangWin != Square::NONE) {
			next = zugzwangWin;
			inForcedMateTail = true;
		} else if (pos.effectiveTH4Count(us) > 0) {
			next = findEffectiveTH4(us);
			inForcedMateTail = true;
		} else if (const Square forbidWin = (us == P2) ? RenjuRule::findWhiteForbiddenPointWin(pos) : Square::NONE;
				   forbidWin != Square::NONE) {
			next = forbidWin;
			inForcedMateTail = true;
		} else if ((st.cntT[T4H3][us] > 0 || st.cntT[TDH3][us] > 0) && !st.cntT[T4][op] && !st.cntT[T4H3][op] &&
				   !st.cntT[TH4][op] && RenjuRule::allowsFourThreeMateShortcut(pos, us)) {
			next = st.cntT[T4H3][us] > 0 ? findSquareOfType(us, T4H3) : findSquareOfType(us, TDH3);
			inForcedMateTail = true;
		} else {
			const auto [ttHit, ttData] = tt.probe_readonly(pos.key());
			if (ttHit && isLegalTtMove(ttData.move)) {
				next = ttData.move;
			} else if (const int opTH4 = pos.effectiveTH4Count(op);
					   opTH4 > 0 &&
					   (inForcedMateTail || (opTH4 >= 3 && !st.cntT[T4][us] && !st.cntT[T4H3][us] &&
											 !st.cntT[TH4][us] && RenjuRule::canAssumeNoOwnForcing(pos, us)))) {
				next = findEffectiveTH4(op);
				inForcedMateTail = true;
			}
		}

		if (!next.is_ok() || !pos.isLegalMove(next))
			break;
		const bool winsNow = pos.type(us, next) == T5;
		pv.push_back(next);
		pos.make_move(next);
		if (winsNow)
			break;
	}
}

Worker::Worker(SharedState& sharedState, std::unique_ptr<ISearchManager> sm, size_t threadId)
	: // Unpack the SharedState struct into member variables
	  threadIdx(threadId), manager(std::move(sm)), options(sharedState.options), threads(sharedState.threads),
	  tt(sharedState.tt), dbClient(sharedState.db) {
	clear();
}

void Worker::start_searching() {
	DbSearch::refresh_config(options, dbConfig);
	const Database::Rule rootDbRule = Database::from_rule(rootPos.rule());
	dbMaxStones = dbClient.attached() ? dbClient.get_storage()->max_stones(rootDbRule) : 0;
	// In readonly mode, pos.cntMove() only increases down the search tree, so once
	// rootPos.cntMove() reaches or exceeds the DB's deepest stored position for this rule,
	// no descendant node can hit and search() cannot cut, adjust PV, or write.
	dbSearchActive = dbClient.attached() && (!dbConfig.readonly || rootPos.cntMove() < static_cast<int>(dbMaxStones));

	// Non-main threads go directly to iterative_deepening()
	if (limits.balanceMode != 0)
		dbSearchActive = false;
	if (!is_mainthread()) {
		if (limits.balanceMode == 0)
			iterative_deepening();
		return;
	}

	main_manager()->tm.init(limits, rootPos.side_to_move(), params, rootPos.cntMove());
	{
		const PreviousSearchContext prevCtx = resolve_previous_search_context(
			rootPos, main_manager()->previousRootMoves, main_manager()->bestPreviousSide,
			main_manager()->bestPreviousScore, main_manager()->bestPreviousAverageScore,
			main_manager()->previousTimeReduction);
		main_manager()->bestPreviousScore = prevCtx.previousScore;
		main_manager()->bestPreviousAverageScore = prevCtx.previousAverageScore;
		main_manager()->previousTimeReduction = prevCtx.previousTimeReduction;
	}
	tt.new_search();

	if (limits.balanceMode != 0) {
		// Dedicated Rapfi-style balance search (main thread only). Avoids DB root planning, Lazy-SMP thread
		// selection and complete_pv_from_tt, all of which assume ordinary best-score root values.
		balance_iterative_deepening();
		threads.stop = true;
		threads.wait_for_search_finished();
		main_manager()->updates.onBestmove(rootMoves);
		return;
	}

	auto recordRootContext = [&]() {
		main_manager()->bestPreviousSide = rootPos.side_to_move();
		main_manager()->previousRootMoves.resize(rootPos.cntMove());
		for (int i = 0; i < rootPos.cntMove(); ++i)
			main_manager()->previousRootMoves[i] = rootPos.moveAt(i);
	};

	if (rootPos.cntMove() == 0 && limits.swap1) {
		const Square openingMove = Opening::swap1BalanceMove(rootPos.gameSize(), rootPos.rule());
		rootMoves.assign(1, RootMove(openingMove));
		RootMove& opening = rootMoves.front();
		opening.score = opening.previousScore = opening.averageScore = opening.uciScore = VALUE_ZERO;
		main_manager()->bestPreviousScore = VALUE_ZERO;
		main_manager()->bestPreviousAverageScore = VALUE_ZERO;
		main_manager()->previousTimeReduction = 1.0;
		recordRootContext();
		main_manager()->updates.onUpdateFull({1, VALUE_ZERO, 1, 1, {}, 0, 0, 0, opening.pv, true, true});
		main_manager()->updates.onBestmove(rootMoves);
		return;
	}

	const DbSearch::RootPlan dbPlan = DbSearch::plan_root_search(dbClient, dbConfig, dbMaxStones, rootPos, limits,
																 int(options["MultiPV"]), rootMoves);
	if (dbPlan.offCandidateWin) {
		rootFilteredByDb = true;
		for (auto& th : threads)
			th->worker->rootFilteredByDb = true;
	}
	if (dbPlan.reordered) {
		for (auto& th : threads) {
			if (th->worker.get() != this)
				th->worker->rootMoves = rootMoves;
		}
	}
	if (dbPlan.instant.active) {
		if (!dbPlan.instant.swap)
			rootMoves.assign(1, RootMove(dbPlan.instant.move));
		RootMove& chosen = rootMoves.front();
		chosen.score = chosen.previousScore = chosen.averageScore = chosen.uciScore = dbPlan.instant.value;
		chosen.swap = dbPlan.instant.swap;
		if (!dbPlan.instant.pv.empty())
			chosen.pv = dbPlan.instant.pv;
		completedDepth.store(dbPlan.instant.depth, std::memory_order_relaxed);
		completedRootScore = dbPlan.instant.value;
		main_manager()->bestPreviousScore = dbPlan.instant.value;
		main_manager()->bestPreviousAverageScore = dbPlan.instant.value;
		main_manager()->previousTimeReduction = 1.0;
		recordRootContext();
		main_manager()->updates.onUpdateFull(
			{dbPlan.instant.depth, dbPlan.instant.value, 1, 1, {}, 0, 0, 0, chosen.pv, true, true});
		main_manager()->updates.onBestmove(rootMoves);
		return;
	}

	if (rootMoves.empty()) {
		rootMoves.emplace_back(Square::NONE);
		// A full board or all-DB-blocked root position is a draw, not a failed tactical search.
		// Keep Renju Black's zero-legal-move positions as -VALUE_MATE by checking rootAllBlockedByDb
		// explicitly. Store the terminal result in RootMove so bestmove and protocol consumers match.
		const Value terminalScore = (rootPos.full() || rootAllBlockedByDb) ? VALUE_DRAW : -VALUE_MATE;
		RootMove& terminalMove = rootMoves.front();
		terminalMove.score = terminalScore;
		terminalMove.previousScore = terminalScore;
		terminalMove.averageScore = terminalScore;
		terminalMove.uciScore = terminalScore;
		main_manager()->updates.onUpdateNoMoves({0, terminalScore});
	} else if (limits.use_time_management() && !limits.depth && !limits.nodes && !limits.movetime && !limits.swapable &&
			   int(options["MultiPV"]) == 1 && rootMoves.size() == 1 && dbPlan.winMove == Square::NONE) {
		// In game-clock mode, time carries over to future branch points, so play a single
		// forced move immediately. Probe immediate terminal status and TT for a real score;
		// on a TT miss report VALUE_NONE (score omitted in UCI) rather than a noisy depth-1 eval.
		const Piece us = rootPos.side_to_move();
		RootMove& rm = rootMoves.front();
		const Square forcedMove = rm.pv.front();
		const FType moveFT = rootPos.type(us, forcedMove);
		Value fastScore = VALUE_NONE;
		Depth fastDepth = 0;
		std::string_view fastBound{};

		if (moveFT == T5) {
			fastScore = mate_in(0);
			fastDepth = 1;
		} else {
			rootPos.make_move(forcedMove);
			if (rootPos.full()) {
				fastScore = VALUE_DRAW;
				fastDepth = 1;
			} else {
				Stack miniStack[2] = {};
				miniStack[0].ply = 0;
				miniStack[0].moveFT[us] = moveFT;
				miniStack[1].ply = 1;
				const Value childMate = checkMate(&miniStack[1], rootPos);
				if (childMate != VALUE_ZERO) {
					fastScore = -childMate;
					fastDepth = 1;
				} else {
					const auto [ttHit, ttData, ttWriter] = tt.probe(rootPos.key());
					(void)ttWriter;
					if (ttHit && is_valid(ttData.value)) {
						const Value rootVal = -value_from_tt(ttData.value, 1);
						if (ttData.bound == BOUND_EXACT && (ttData.depth >= 4.0f || is_decisive(rootVal))) {
							fastScore = rootVal;
							fastDepth = std::max<Depth>(1, static_cast<Depth>(ttData.depth));
						} else if (is_win(rootVal) && (ttData.bound & BOUND_UPPER)) {
							fastScore = rootVal;
							fastDepth = std::max<Depth>(1, static_cast<Depth>(ttData.depth));
							fastBound = "lowerbound";
						} else if (is_loss(rootVal) && (ttData.bound & BOUND_LOWER)) {
							fastScore = rootVal;
							fastDepth = std::max<Depth>(1, static_cast<Depth>(ttData.depth));
							fastBound = "upperbound";
						}
					}
				}
			}
			rootPos.undo();
		}

		if (is_valid(fastScore)) {
			complete_pv_from_tt(rootPos, tt, rm.pv);
			rm.score = fastScore;
			rm.previousScore = fastScore;
			rm.averageScore = fastScore;
			rm.uciScore = fastScore;
			rm.scoreLowerbound = (fastBound == "lowerbound");
			rm.scoreUpperbound = (fastBound == "upperbound");
			completedDepth.store(fastDepth, std::memory_order_relaxed);
			completedRootScore = fastScore;
			if (fastBound.empty()) {
				main_manager()->bestPreviousScore = fastScore;
				main_manager()->bestPreviousAverageScore = fastScore;
				recordRootContext();
			} else {
				main_manager()->bestPreviousScore = VALUE_INFINITE;
				main_manager()->bestPreviousAverageScore = VALUE_INFINITE;
				main_manager()->bestPreviousSide = Empty;
				main_manager()->previousRootMoves.clear();
			}
		} else {
			rm.score = -VALUE_INFINITE;
			rm.uciScore = VALUE_NONE;
			completedDepth.store(0, std::memory_order_relaxed);
			completedRootScore = VALUE_NONE;
			main_manager()->bestPreviousScore = VALUE_INFINITE;
			main_manager()->bestPreviousAverageScore = VALUE_INFINITE;
			main_manager()->bestPreviousSide = Empty;
			main_manager()->previousRootMoves.clear();
		}
		main_manager()->previousTimeReduction = 1.0;
		main_manager()->updates.onUpdateFull({fastDepth, fastScore, 0, 1, fastBound, 1, 0, 0, rm.pv, true, true});
		main_manager()->updates.onBestmove(rootMoves);
		return;
	} else {
		threads.start_searching(); // start non-main threads
		iterative_deepening();	   // main thread start searching
	}

	// When we reach the maximum depth
	// Stop the threads if not already stopped
	threads.stop = true;

	// Wait until all threads have finished
	threads.wait_for_search_finished();

	// Propagate any recursively DB-blocked root candidate discovered by any worker thread across
	// all threads so neither get_best_thread(), dbWinMove promotion, nor final bestmove can ever
	// select a blocked candidate (or a stale finite score when every root move is blocked).
	const Square preFilterMainBest =
		(!rootMoves.empty() && !rootMoves[0].pv.empty()) ? rootMoves[0].pv[0] : Square::NONE;
	const Value preFilterMainScore = !rootMoves.empty() ? rootMoves[0].score : -VALUE_INFINITE;
	const size_t preFilterMainMultiPV = activeMultiPV;
	if (dbClient.attached()) {
		std::vector<Worker*> allWorkers;
		allWorkers.reserve(threads.size());
		for (const auto& th : threads)
			allWorkers.push_back(th->worker.get());
		DbSearch::reconcile_blocked_root_moves(allWorkers);
	}

	Worker* bestThread = this;

	if (int(options["MultiPV"]) == 1 && rootMoves[0].pv[0] != Square::NONE &&
		(!dbClient.attached() || dbConfig.readonly))
		bestThread = threads.get_best_thread()->worker.get();

	Depth prePromoteDoneDepth = 0;
	const bool promotedDbWin = DbSearch::promote_winning_move(dbPlan, static_cast<size_t>(options["MultiPV"]),
															  *bestThread, prePromoteDoneDepth);

	const bool demotedBlockedBest = DbSearch::should_republish_reconciled_root_pv(
		bestThread == this, preFilterMainBest, preFilterMainScore, preFilterMainMultiPV, rootMoves, activeMultiPV);

	const bool hasScoredRootMove =
		bestThread->rootMoves[0].pv[0] != Square::NONE && bestThread->rootMoves[0].score != -VALUE_INFINITE;
	if (hasScoredRootMove) {
		main_manager()->bestPreviousScore = bestThread->rootMoves[0].score;
		main_manager()->bestPreviousAverageScore = bestThread->rootMoves[0].averageScore != -VALUE_INFINITE
													   ? bestThread->rootMoves[0].averageScore
													   : VALUE_INFINITE;
		recordRootContext();
	} else {
		main_manager()->bestPreviousScore = VALUE_INFINITE;
		main_manager()->bestPreviousAverageScore = VALUE_INFINITE;
		main_manager()->bestPreviousSide = Empty;
		main_manager()->previousRootMoves.clear();
		main_manager()->previousTimeReduction = 1.0;
	}

	// Send again PV info if we have a new best thread, promoted a DB winning move, or rolled back
	// an incomplete iteration's unproven loss to the last completed depth (republish only
	// the restored primary PV line so untouched completed MultiPV lines keep their depth).
	// Node-limited searches also stop mid-iteration: republish the primary line so protocol hosts
	// observe the actual terminal score/nodes without touching or downgrading secondary MultiPV lines
	// that were not re-searched before the stop (republish only maxMultiPV=1 here).
	if (bestThread != this || promotedDbWin || demotedBlockedBest) {
		const Depth pubDepth = std::max<Depth>(1, bestThread->completedDepth.load(std::memory_order_relaxed));
		const Depth secDepth = (promotedDbWin && prePromoteDoneDepth > 0 && prePromoteDoneDepth < pubDepth)
								   ? prePromoteDoneDepth
								   : Depth(0);
		main_manager()->pv(*bestThread, threads, tt, pubDepth, 0, secDepth, true, true);
	} else if ((rolledBackBestPv || limits.nodes > 0) && completedDepth.load(std::memory_order_relaxed) > 0 &&
			   rootMoves[0].score != -VALUE_INFINITE)
		main_manager()->pv(*this, threads, tt, completedDepth.load(std::memory_order_relaxed), 1, 0, true, true);

	// Complete the winning thread's final PV only after get_best_thread() has already selected
	// bestThread using raw search PV lengths, so final bestmove PV matches the last published info PV.
	if (hasScoredRootMove && !bestThread->rootAllBlockedByDb)
		complete_pv_from_tt(bestThread->rootPos, tt, bestThread->rootMoves[0].pv);

	if (limits.swapable && !bestThread->rootMoves.empty() && bestThread->rootMoves[0].pv[0] != Square::NONE) {
		const Depth finalDoneDepth = bestThread->completedDepth.load(std::memory_order_relaxed);
		const bool keepByDeeperDb = dbPlan.keepSwap1 && finalDoneDepth < dbPlan.swapDepth;
		if (!keepByDeeperDb && Opening::shouldSwap1(rootPos, finalDoneDepth, bestThread->completedRootScore))
			bestThread->rootMoves[0].swap = true;
	}

	main_manager()->updates.onBestmove(bestThread->rootMoves);
}

Depth Worker::pick_next_depth(int lastDepth) {

	if (is_mainthread() || threads.size() < 3)
		return lastDepth + 1;

	for (int nextDepth = lastDepth + 1;; nextDepth++) {
		size_t numThreadsAboveNextDepth = 0;

		for (const auto& th : threads) {
			if (th->id() != threadIdx && th->worker->completedDepth.load(std::memory_order_relaxed) + 1 >= nextDepth)
				numThreadsAboveNextDepth++;
		}

		// If more than half of all threads are already searching depth above
		// the next depth, skip and find another next depth.
		if (numThreadsAboveNextDepth > threads.size() / 2)
			continue;
		else
			return nextDepth;
	}
}

namespace {
// Rapfi Search::balancedValue: -|value - bias| + bias. Comparable higher = more balanced;
// balanced windows [alpha, 2*bias - alpha] are raw-value intervals symmetric around bias.
inline Value balanceValueBalanced(Value v, int bias) {
	return static_cast<Value>(-std::llabs(static_cast<long long>(v) - static_cast<long long>(bias)) +
							  static_cast<long long>(bias));
}
struct BalanceRootComparator {
	int bias;
	bool operator()(const RootMove& a, const RootMove& b) const {
		const Value ba = balanceValueBalanced(a.score, bias);
		const Value bb = balanceValueBalanced(b.score, bias);
		if (ba != bb)
			return ba > bb;
		return balanceValueBalanced(a.previousScore, bias) > balanceValueBalanced(b.previousScore, bias);
	}
};
} // namespace

// Rapfi search() dispatch wrapper: for BALANCE_TWO it iterates first moves and runs a root search
// over reply moves on the board after each first move; for BALANCE_ONE it runs the root search directly.
Value Worker::search_balance_root(Position& pos, Stack* ss, Value alpha, Value beta, SearchDepth depth, bool cutNode) {
	const int balWindowBias = limits.balanceBias;
	if (limits.balanceMode == 2) {
		std::fill(balance2Index.begin(), balance2Index.end(), -1);
		std::fill(balance2First.begin(), balance2First.end(), 0);
		for (size_t i = 0; i < rootMoves.size(); ++i) {
			const auto& pv = rootMoves[i].pv;
			if (!rootMoves[i].balancePair || pv.size() < 2)
				continue;
			const int k1 = pv[0].moveIndex(), k2 = pv[1].moveIndex();
			if (k1 < 0 || k1 >= 225 || k2 < 0 || k2 >= 225)
				continue;
			balance2Index[size_t(k1) * 225 + size_t(k2)] = int(i);
			balance2First[size_t(k1)] = 1;
		}

		Value bestValue = -VALUE_INFINITE;
		Value outerAlpha = alpha, outerBeta = beta;
		// Order first moves by the previous iteration's best balanced pair for that first move
		// (rootMoves is already sorted by the balance comparator), matching the static/observed
		// root ordering that keeps balance-two PVS efficient without policy-only shuffling.
		std::vector<Square> m1Order;
		m1Order.reserve(225);
		bool seenM1[225] = {};
		for (const RootMove& rm : rootMoves) {
			if (!rm.balancePair || rm.pv.size() < 2)
				continue;
			const int k1 = rm.pv[0].moveIndex();
			if (k1 < 0 || k1 >= 225 || seenM1[k1])
				continue;
			seenM1[k1] = true;
			m1Order.push_back(rm.pv[0]);
		}
		for (Square m1 : m1Order) {
			const int k1 = m1.moveIndex();
			if (k1 < 0 || k1 >= 225 || !balance2First[size_t(k1)])
				continue;
			if (!pos.isLegalMove(m1))
				continue;
			if (threads.stop.load(std::memory_order_relaxed))
				break;
			pos.make_move(m1);
			const Value value = search<false>(Root, pos, ss, outerAlpha, outerBeta, depth, false);
			pos.undo();
			if (threads.stop.load(std::memory_order_relaxed))
				break;
			if (value > bestValue) {
				bestValue = value;
				if (value > outerAlpha) {
					outerAlpha = value;
					const long long nb = 2LL * balWindowBias - static_cast<long long>(outerAlpha);
					outerBeta = static_cast<Value>(
						std::min<long long>(VALUE_INFINITE, std::max<long long>(-VALUE_INFINITE, nb)));
					if (outerAlpha >= outerBeta)
						break;
				}
			}
		}
		return bestValue == -VALUE_INFINITE ? outerAlpha : bestValue;
	}
	return search<false>(Root, pos, ss, alpha, beta, depth, cutNode);
}

void Worker::balance_iterative_deepening() {
	if (!is_mainthread())
		return;
	SearchManager* mainThread = main_manager();
	dbSearchActive = false;
	rootAllBlockedByDb = rootFilteredByDb = rootHasDbFallbackMoves = false;
	activeMultiPV = 1;

	// Match the normal iterative-deepening policy-cache lifetime so balance roots reuse
	// NNUE policy logits across the inner reply searches instead of recomputing them.
	struct BalancePolicyCacheGuard {
		MainPolicyCache& cache;
		~BalancePolicyCacheGuard() { cache.reset(); }
	} balancePolicyCacheGuard{policyCache};
	if (Nnue::enabled() && params.nnuePolicyWeight > 0 && rootPos.gameSize() == RULE_BOARD_SIZE &&
		!dbSearchActive && tt.size_bytes() >= 8ULL * 1024ULL * 1024ULL)
		policyCache.allocate(threads.size());

	constexpr int STACK_PREFIX = 7;
	constexpr int STACK_SUFFIX = 2;
	Stack stack[MAX_PLY + STACK_PREFIX + STACK_SUFFIX] = {};
	std::array<Square, MAX_PLY + 1> pvTable[MAX_PLY + STACK_SUFFIX] = {};
	Stack* ss = stack + STACK_PREFIX;

	Value evalMinus1 = VALUE_NONE, evalMinus2 = VALUE_NONE;
	if (rootPos.cntMove() >= 1) {
		Position prevPos(rootPos);
		prevPos.undo();
		evalMinus1 = staticEval(prevPos, params);
		if (prevPos.cntMove() >= 1) {
			prevPos.undo();
			evalMinus2 = staticEval(prevPos, params);
		}
	}
	(ss - 1)->staticEval = evalMinus1;
	(ss - 2)->staticEval = evalMinus2;
	for (int i = 0; i <= MAX_PLY + 1; ++i) {
		(ss + i)->ply = static_cast<int16_t>(i);
		(ss + i)->pv = pvTable[i].data();
		(ss + i)->excludedMove = Square::NONE;
		(ss + i)->dbValueDepth = INT16_MIN;
		(ss + i)->dbFlags = 0;
	}

	balance2Index.assign(225 * 225, -1);
	balance2First.assign(225, 0);
	pvIdx = 0;
	pvLast = rootMoves.size();
	rootDepth = 0;

	const BalanceRootComparator comp{limits.balanceBias};
	// Seed the initial ordering with a cheap static balance estimate so early PVS layers
	// probe near-balanced candidates first (Rapfi/Meter static root ordering).
	if (rootMoves.size() > 1) {
		for (RootMove& rm : rootMoves) {
			if (rm.pv.empty())
				continue;
			Position p(rootPos);
			if (!p.isLegalMove(rm.pv[0]))
				continue;
			p.make_move(rm.pv[0]);
			if (limits.balanceMode == 2) {
				if (rm.pv.size() < 2 || !p.isLegalMove(rm.pv[1]))
					continue;
				p.make_move(rm.pv[1]);
			}
			// Both modes store the inner-root side's POV, matching limits.balanceBias.
			const Value approx = -staticEval(p, params);
			rm.score = rm.previousScore = approx;
		}
	}
	std::stable_sort(rootMoves.begin(), rootMoves.end(), comp);
	for (auto& rm : rootMoves)
		rm.previousScore = rm.score;

	const int maxDepth = limits.depth > 0 ? std::min(limits.depth, MAX_DEPTH_HALF) : MAX_DEPTH_HALF;
	bool haveCompleted = false;
	RootMove lastCompleted(Square::NONE);
	const RootMove initialFront = rootMoves.empty() ? RootMove(Square::NONE) : rootMoves.front();

	// Stable display incumbent for balance output: keeps the previously shown point when a
	// challenger's current-depth utility gain is within the confirmation margin, and emits
	// the candidate's depth-averaged score (all candidates remain fully searched).
	std::vector<Square> stableKey;
	const size_t balanceKeyLen = limits.balanceMode == 2 ? 2 : 1;
	const Value balanceSwitchMargin = limits.balanceMode == 2 ? 25 : 12;
	auto balanceKeyMatches = [&](const RootMove& rm, const std::vector<Square>& key) {
		if (rm.pv.size() < key.size())
			return false;
		for (size_t i = 0; i < key.size(); ++i) {
			if (rm.pv[i] != key[i])
				return false;
		}
		return true;
	};
	auto balanceKeyOf = [&](const RootMove& rm) {
		std::vector<Square> k;
		const size_t n = std::min<size_t>(balanceKeyLen, rm.pv.size());
		k.reserve(n);
		for (size_t i = 0; i < n; ++i)
			k.push_back(rm.pv[i]);
		return k;
	};

	// Full-plies iteration (rootDepth in half-plies increments by 2 per iteration, as in Rapfi).
	for (int d = 2; d <= maxDepth && !threads.stop.load(std::memory_order_relaxed); d += 2) {
		rootDepth = d;
		for (RootMove& rm : rootMoves) {
			rm.previousScore = rm.score;
			rm.score = -VALUE_INFINITE; // only this iteration's exact in-window values may become best
		}
		selDepth = 0;
		pvIdx = 0;
		pvLast = rootMoves.size();

		const Value alpha0 = -VALUE_INFINITE, beta0 = VALUE_INFINITE; // no aspiration in balance mode (Rapfi)
		rootDelta = beta0 - alpha0;
		search_balance_root(rootPos, ss, alpha0, beta0, SearchDepth(d), false);
		if (threads.stop.load(std::memory_order_relaxed))
			break;

		std::stable_sort(rootMoves.begin(), rootMoves.end(), comp);
		if (rootMoves.empty())
			break;

		if (rootMoves.front().score == -VALUE_INFINITE) {
			// No new exact in-window improvement was recorded this layer; keep last completed best.
			if (haveCompleted) {
				std::vector<RootMove> keep;
				keep.push_back(lastCompleted);
				for (size_t i = 1; i < rootMoves.size(); ++i)
					keep.push_back(rootMoves[i]);
				rootMoves.swap(keep);
			}
		} else {
			RootMove* newBest = &rootMoves.front();
			RootMove* displayRm = newBest;
			if (!stableKey.empty() && !balanceKeyMatches(*newBest, stableKey)) {
				RootMove* oldBest = nullptr;
				for (RootMove& rm : rootMoves) {
					if (balanceKeyMatches(rm, stableKey)) {
						oldBest = &rm;
						break;
					}
				}
				if (oldBest) {
					Value oldScore = oldBest->score;
					if (oldScore == -VALUE_INFINITE)
						oldScore = oldBest->balanceAvg;
					if (oldScore != -VALUE_INFINITE) {
						const Value oldBal = balanceValueBalanced(oldScore, limits.balanceBias);
						const Value newBal = balanceValueBalanced(newBest->score, limits.balanceBias);
						if (newBal - oldBal < balanceSwitchMargin)
							displayRm = oldBest;
					}
				}
			}
			// Move the stable incumbent to the front so next-layer PVS probes it first.
			if (displayRm != &rootMoves.front()) {
				const size_t idx = static_cast<size_t>(displayRm - rootMoves.data());
				std::rotate(rootMoves.begin(), rootMoves.begin() + static_cast<std::ptrdiff_t>(idx),
							rootMoves.begin() + static_cast<std::ptrdiff_t>(idx + 1));
				displayRm = &rootMoves.front();
			}
			stableKey = balanceKeyOf(*displayRm);
			const Value displayScore =
				displayRm->balanceAvg != -VALUE_INFINITE ? displayRm->balanceAvg : displayRm->score;
			lastCompleted = *displayRm;
			lastCompleted.score = lastCompleted.uciScore = displayScore;
			haveCompleted = true;
			completedDepth.store(d, std::memory_order_relaxed);
			completedRootScore = displayScore;

			InfoFull info{};
			info.depth = d;
			info.score = displayScore;
			info.selDepth = std::max(d / 2, int(std::lround(selDepth * 0.5f)));
			info.multiPV = 1;
			info.bound = {};
			info.timeMs = static_cast<size_t>(std::max<TimePoint>(1, mainThread->tm.elapsed_time()));
			info.nodes = threads.nodes_searched();
			info.nps = info.timeMs > 0 ? info.nodes * 1000 / info.timeMs : 0;
			info.pv = displayRm->pv;
			info.completedIteration = true;
			info.forcePublish = false;
			mainThread->updates.onUpdateFull(info);
		}

		if (!threads.stop.load(std::memory_order_relaxed))
			mainThread->check_time(*this);
	}

	if (haveCompleted) {
		rootMoves.assign(1, lastCompleted);
	} else {
		// Stopped before completing the first layer: publish best partial candidate so UI/host always has a valid pick.
		std::stable_sort(rootMoves.begin(), rootMoves.end(), comp);
		if (rootMoves.empty()) {
			rootMoves.emplace_back(Square::NONE);
		} else if (limits.balanceMode == 2 && (rootMoves[0].pv.size() < 2 || rootMoves[0].pv[1] == Square::NONE)) {
			// Restore a legal initial pair from initialRootPair.
			rootMoves[0] = initialFront;
		}
		if (limits.balanceMode == 2 && rootMoves[0].pv.size() >= 2) {
			rootMoves[0].pv.resize(2);
		}
		if (rootMoves[0].pv.empty() || rootMoves[0].pv[0] == Square::NONE)
			rootMoves[0].pv = {Square(7, 7)};
		InfoFull info{};
		info.depth = rootDepth > 0 ? int(rootDepth) : 2;
		info.score = (rootMoves[0].score != -VALUE_INFINITE) ? rootMoves[0].score : 0;
		info.selDepth = info.depth / 2;
		info.multiPV = 1;
		info.bound = {};
		info.timeMs = static_cast<size_t>(std::max<TimePoint>(1, mainThread->tm.elapsed_time()));
		info.nodes = threads.nodes_searched();
		info.nps = info.timeMs > 0 ? info.nodes * 1000 / info.timeMs : 0;
		info.pv = rootMoves[0].pv;
		info.completedIteration = true;
		info.forcePublish = true;
		mainThread->updates.onUpdateFull(info);
	}
	if (limits.balanceMode == 2 && !rootMoves.empty() && rootMoves[0].pv.size() < 2)
		rootMoves[0] = initialFront;
}

// Main iterative deepening loop. It calls search()
// repeatedly with increasing depth until the allocated thinking time has been
// consumed, the user stops the search, or the maximum search depth is reached.
void Worker::iterative_deepening() {

	if (limits.balanceMode != 0) {
		balance_iterative_deepening();
		return;
	}

	SearchManager* mainThread = (is_mainthread() ? main_manager() : nullptr);

	struct PolicyCacheGuard {
		MainPolicyCache& cache;
		~PolicyCacheGuard() {
			cache.reset();
		}
	} policyCacheGuard{policyCache};

	constexpr size_t MIN_TT_BYTES_FOR_POLICY_CACHE = 8ULL * 1024ULL * 1024ULL;
	if (!disablePolicyCache && Nnue::enabled() && params.nnuePolicyWeight > 0 &&
		rootPos.gameSize() == RULE_BOARD_SIZE && !dbSearchActive &&
		tt.size_bytes() >= MIN_TT_BYTES_FOR_POLICY_CACHE) {
		policyCache.allocate(threads.size());
	}

	CompletedBestRootState lastBest;

	int alpha, beta;
	int bestValue = -VALUE_INFINITE;
	double totBestMoveChanges = 0;
	int lastBestMoveDepth = 0;
	double timeReduction = 1.0;
	int delta;

	// Allocate sentinels around the real search stack. Root search reads
	// ss-2 for the improving heuristic, while continuation logic may need a
	// larger negative prefix; ss+2 leaves room for child initialization.
	constexpr int STACK_PREFIX = 7;
	constexpr int STACK_SUFFIX = 2;
	Stack stack[MAX_PLY + STACK_PREFIX + STACK_SUFFIX] = {};
	// Separate PV buffers keep `Stack` compact (24 B/ply) while giving every ply
	// its own writable line so callers can safely copy `(ss + 1)->pv`.
	std::array<Square, MAX_PLY + 1> pvTable[MAX_PLY + STACK_SUFFIX] = {};
	Stack* ss = stack + STACK_PREFIX;

	Value evalMinus1 = VALUE_NONE;
	Value evalMinus2 = VALUE_NONE;
	if (rootPos.cntMove() >= 1) {
		// Evaluate prior plies on a copy so rootPos keeps any root-level candidate
		// expansion (border openings / Swap1) untouched.
		Position prevPos(rootPos);
		prevPos.undo();
		evalMinus1 = staticEval(prevPos, params);
		if (prevPos.cntMove() >= 1) {
			prevPos.undo();
			evalMinus2 = staticEval(prevPos, params);
		}
	}
	(ss - 1)->staticEval = evalMinus1;
	(ss - 2)->staticEval = evalMinus2;

	for (int i = 0; i <= MAX_PLY + 1; ++i) {
		(ss + i)->ply = static_cast<int16_t>(i);
		(ss + i)->pv = pvTable[i].data();
		(ss + i)->excludedMove = Square::NONE;
		(ss + i)->dbValueDepth = INT16_MIN;
		(ss + i)->dbFlags = 0;
	}

	size_t multiPV = size_t(options["MultiPV"]);
	multiPV = std::min(multiPV, rootMoves.size());
	activeMultiPV = multiPV;

	const int maxDepth = limits.depth > 0 ? std::min(limits.depth, MAX_DEPTH_HALF) : 199;
	Depth firstSingularDepth = 0;
	Square singularMove = Square::NONE;
	// Iterative deepening loop until requested to stop or the target depth is reached
	for (rootDepth = 1; rootDepth <= maxDepth && !threads.stop; rootDepth = pick_next_depth(rootDepth)) {
		// Age out PV variability metric
		if (mainThread)
			totBestMoveChanges /= 2;

		// Save the last iteration's scores before the first PV line is searched and
		// all the move scores except the (new) PV are set to -VAL_INF.
		for (RootMove& rm : rootMoves)
			rm.previousScore = rm.score;

		size_t pvFirst = 0;
		pvLast = rootMoves.size();
		bool iterationCompleted = true;

		// MultiPV loop. We perform a full root search for each PV line
		for (pvIdx = 0; pvIdx < multiPV; ++pvIdx) {
			// Reset protocol selDepth for each depth and each PV line
			selDepth = 0;

			// Use a full window for shallow depths or until a real score exists;
			// then enable aspiration windows around the running average score.
			if (rootDepth < params.aspirationMinDepth || rootMoves[pvIdx].averageScore == -VALUE_INFINITE) {
				delta = VALUE_INFINITE;
				alpha = -VALUE_INFINITE;
				beta = VALUE_INFINITE;
			} else {
				const int64_t spread = std::abs(rootMoves[pvIdx].meanSquaredScore);
				const int div = std::max(1, params.aspirationDeltaDiv);
				delta = params.aspirationDeltaBase + static_cast<int>(spread / div);
				int avg = rootMoves[pvIdx].averageScore;
				alpha = std::max(avg - delta, -VALUE_INFINITE);
				beta = std::min(avg + delta, VALUE_INFINITE);
			}

			// Start with a small aspiration window and, in the case of a fail
			// high/low, re-search with a bigger window until we don't fail
			// high/low anymore.
			int failedHighCnt = 0;
			bool remainingBlocked = false;
			while (true) {
				// Adjust the effective depth searched, but ensure at least one
				// effective increment for every four searchAgain steps (see issue #2717).
				int adjustedDepth = std::max(1, rootDepth - failedHighCnt / 4);
				rootDelta = beta - alpha;

				bestValue = dbSearchActive ? search<true>(Root, rootPos, ss, alpha, beta, adjustedDepth, false)
										   : search<false>(Root, rootPos, ss, alpha, beta, adjustedDepth, false);
				if (dbSearchActive && bestValue == -VALUE_BLOCKED) {
					DbSearch::truncate_blocked_multipv(rootMoves, pvIdx, pvLast, multiPV, activeMultiPV);
					remainingBlocked = true;
					break;
				}
				// Bring the best move to the front. It is critical that sorting
				// is done with a stable algorithm because all the values but the
				// first and eventually the new best one is set to -VAL_INF
				// and we want to keep the same order for all the moves except the
				// new PV that goes to the front. Note that in the case of MultiPV
				// search the already searched PV lines are preserved.
				std::stable_sort(rootMoves.begin() + pvIdx, rootMoves.begin() + pvLast);

				// If search has been stopped, we break immediately. Sorting is
				// safe because RootMoves is still valid, although it refers to
				// the previous iteration.
				if (threads.stop) {
					iterationCompleted = false;
					break;
				}

				// When failing high/low give some update before a re-search.
				if (mainThread && multiPV == 1 && (bestValue <= alpha || bestValue >= beta))
					main_manager()->pv(*this, threads, tt, rootDepth);

				// In case of failing low/high increase aspiration window and re-search,
				// otherwise exit the loop.
				if (bestValue <= alpha) {
					beta = (alpha + beta) / 2;
					alpha = std::max(bestValue - delta, -VALUE_INFINITE);

					failedHighCnt = 0;
				} else if (bestValue >= beta) {
					beta = std::min(bestValue + delta, VALUE_INFINITE);
					++failedHighCnt;
				} else {
					break;
				}

				delta = std::min(delta + delta / 3, VALUE_INFINITE);

				assert(alpha >= -VALUE_INFINITE && beta <= VALUE_INFINITE);
			}

			if (remainingBlocked) {
				if (mainThread && !threads.stop && multiPV > 0)
					main_manager()->pv(*this, threads, tt, rootDepth, multiPV);
				break;
			}

			// Sort the PV lines searched so far and publish a protocol update
			std::stable_sort(rootMoves.begin() + pvFirst, rootMoves.begin() + pvIdx + 1);

			const bool rootMoveIsLoss = (rootMoves[0].score != -VALUE_INFINITE && is_loss(rootMoves[0].score)) ||
										(rootMoves[0].uciScore != -VALUE_INFINITE && is_loss(rootMoves[0].uciScore));
			if (mainThread &&
				(threads.stop || pvIdx + 1 == multiPV)
				// A thread that stopped mid-iteration can have mated-in PV and
				// score that cannot be trusted, i.e. it can be delayed or refuted
				// if we would have had time to fully search other root-moves. Thus
				// we suppress this output and below pick a proven score/PV for this
				// thread (from the previous iteration).
				&& !(!iterationCompleted && rootMoveIsLoss))
				main_manager()->pv(*this, threads, tt, rootDepth, 0, 0,
								   !threads.stop && pvIdx + 1 == multiPV);

			if (threads.stop) {
				if (pvIdx + 1 < multiPV)
					iterationCompleted = false;
				break;
			}
		}

		const bool iterationIncomplete = !iterationCompleted;
		if (!iterationIncomplete) {
			completedDepth.store(rootDepth, std::memory_order_relaxed);
			if (!rootMoves.empty())
				completedRootScore = rootMoves[0].score;
			if (multiPV == 1 && rootMoves.size() > 1 && iterSingularRoot && !rootMoves[0].pv.empty() &&
				!is_loss(rootMoves[0].score)) {
				const Square curBest = rootMoves[0].pv[0];
				if (firstSingularDepth == 0 || singularMove != curBest) {
					firstSingularDepth = rootDepth;
					singularMove = curBest;
				}
			} else {
				firstSingularDepth = 0;
				singularMove = Square::NONE;
			}
		}

		// We make sure not to pick an unproven mated-in score,
		// in case this thread stopped before completing the iteration.
		rolledBackBestPv = reconcile_iteration_best_pv(
			rootMoves, iterationIncomplete && threads.abortedSearch.load(std::memory_order_relaxed),
			iterationIncomplete, rootDepth, lastBest, lastBestMoveDepth);

		if (!mainThread)
			continue;

		// Use part of the gained time from a previous stable move for the current move
		for (auto&& th : threads)
			totBestMoveChanges += th->worker->bestMoveChanges.exchange(0, std::memory_order_relaxed);

		// Do we have time for the next iteration? Can we stop searching now?
		if (!threads.stop) {
			const Depth doneDepth = completedDepth.load(std::memory_order_relaxed);
			const bool timedSearch = limits.use_time_management() || limits.movetime > 0;
			const bool provenWin = timedSearch && !limits.deepAnalysis && multiPV == 1 && is_win(rootMoves[0].score) &&
								   rootDepth >= VALUE_MATE - rootMoves[0].score;
			const bool clockOnlyMode =
				limits.use_time_management() && !limits.depth && !limits.nodes && !limits.movetime && !limits.swapable;
			const bool singularRootStop = should_stop_singular_root(clockOnlyMode, multiPV, rootMoves.size(), doneDepth,
																	firstSingularDepth, rootMoves[0].score);
			bool softTimeUp = false;
			if (limits.use_time_management()) {
				double fallingEval = 1.0;
				const Value curScore = rootMoves[0].score;
				if (mainThread->bestPreviousScore != VALUE_INFINITE && !is_decisive(curScore) &&
					!is_decisive(mainThread->bestPreviousScore)) {
					const double avgPrev = mainThread->bestPreviousAverageScore != VALUE_INFINITE
											   ? double(mainThread->bestPreviousAverageScore)
											   : double(mainThread->bestPreviousScore);
					const double drop = 0.65 * (mainThread->bestPreviousScore - curScore) + 0.35 * (avgPrev - curScore);
					fallingEval = std::clamp(1.0 + drop * (params.timeFallSlope / 10000.0), 0.55, 1.65);
				}
				const int stableDepth = std::max(0, rootDepth - lastBestMoveDepth);
				timeReduction = 1.0 + (params.timeStableSlope / 1000.0) * std::min(stableDepth, 12);
				const double reduction =
					std::clamp(std::sqrt(std::max(1.0, mainThread->previousTimeReduction)) / timeReduction, 0.72, 1.35);
				const double avgChanges = totBestMoveChanges / double(threads.size());
				const double instability = std::clamp(1.0 + (params.timeInstabPct / 100.0) * avgChanges, 1.0, 2.5);
				double effortScale = 1.0;
				const uint64_t mainNodes = nodes.load(std::memory_order_relaxed);
				if (doneDepth >= 6 && mainNodes > 0 && double(rootMoves[0].effort) > 0.88 * double(mainNodes) &&
					stableDepth >= 4)
					effortScale = 0.85;
				// Center softTarget around 1.20x of the legacy 60% stop threshold (~72% of optimum)
				// so dynamic reallocation uses the full clock instead of leaving ~48% unused.
				const double dynamicFactor = 1.20 * fallingEval * instability * reduction * effortScale;
				const TimePoint softTarget =
					std::clamp<TimePoint>(static_cast<TimePoint>(double(mainThread->tm.optimum()) *
																 (params.timeIterStopPct / 100.0) * dynamicFactor),
										  TimePoint(1), mainThread->tm.maximum());
				softTimeUp = elapsed_time() > softTarget;
			}
			const bool nodeLimitDone =
				limits.nodes &&
				(threads.nodes_searched() >= limits.nodes ||
				 (threads.size() > 1 && localNodeAllowance == 0 && threads.node_budget_remaining() == 0));
			if (provenWin || singularRootStop || softTimeUp || (limits.movetime && elapsed_time() > limits.movetime) ||
				nodeLimitDone)
				threads.stop = true;
		}
	}
	if (limits.nodes && threads.size() > 1 && localNodeAllowance > 0) {
		threads.release_node_budget(localNodeAllowance);
		localNodeAllowance = 0;
	}
	if (mainThread && limits.use_time_management())
		mainThread->previousTimeReduction = timeReduction;
}

// Reset histories, usually before a new game
void Worker::clear() {
	localNodeAllowance = 0;
	nodeBatchSize = 1;
	policyCache.reset();
	for (auto& i : mainHistory) {
		for (auto& j : i) {
			for (auto& k : j) {
				k = 0;
			}
		}
	}
	for (auto& i : counterMoveHistory) {
		for (auto& j : i) {
			j = {Square::NONE, TNone};
		}
	}
	for (auto& sideTbl : cont1History)
		for (auto& row : sideTbl)
			for (auto& entry : row)
				entry = 0;
	for (auto& sideTbl : cont2History)
		for (auto& row : sideTbl)
			for (auto& entry : row)
				entry = 0;
	corrHistory.clear();
}

// Consume one unit of the explicit `limits.nodes` budget before executing a move.
// Returns true if searching this move is permitted, or false (stopping the search)
// once the budget is exhausted. Under Threads > 1, workers lease adaptive chunks from
// `ThreadPool::nodeBudgetRemaining` so total nodes across all threads can never exceed
// `limits.nodes` while avoiding per-node O(T^2) cross-core atomic sweeps.
inline bool Worker::try_consume_node_budget() {
	if (!limits.nodes)
		return true;
	if (threads.size() == 1) {
		if (nodes.load(std::memory_order_relaxed) >= limits.nodes) {
			threads.stop = threads.abortedSearch = true;
			return false;
		}
		return true;
	}
	if (localNodeAllowance > 0) {
		--localNodeAllowance;
		return true;
	}
	const uint64_t granted = threads.claim_node_budget(nodeBatchSize);
	if (granted == 0) {
		threads.stop = threads.abortedSearch = true;
		return false;
	}
	localNodeAllowance = granted - 1;
	return true;
}

template <bool UseDb>
int Worker::search(NType NT, Position& pos, Stack* ss, Value alpha, Value beta, SearchDepth depth, bool cutNode) {

	bool PvNode = NT != NonPV;
	bool rootNode = NT == Root;
	const bool balRoot = (rootNode && limits.balanceMode != 0);
	const int balBias = limits.balanceBias;
	// qsearch if depth < 0.5f (centered half-ply boundary matching integer rounding,
	// while keeping every search() node at depth >= 0.5f > DEPTH_QS = 0.0f in TT)
	if (depth < 0.5f) {
		if constexpr (UseDb) {
			ss->set_db_block_skipped(false);
			if (!rootNode && (!dbConfig.readonly || pos.cntMove() <= static_cast<int>(dbMaxStones))) {
				const auto qsProbe = DbSearch::probe_qsearch(dbClient, pos, ss->ply, checkMate(ss, pos));
				if (qsProbe.action == DbSearch::QSearchProbeAction::ReturnValue)
					return qsProbe.value;
				if (qsProbe.action != DbSearch::QSearchProbeAction::Miss) {
					Value qsVal = qsearch(NT, pos, ss, alpha, beta);
					if (threads.stop.load(std::memory_order_relaxed))
						return VALUE_ZERO;
					return qsProbe.action == DbSearch::QSearchProbeAction::ClampWin ? std::min(qsVal, qsProbe.value)
																					: std::max(qsVal, qsProbe.value);
				}
			}
		}
		return qsearch(NT, pos, ss, alpha, beta);
	}

	assert(-VALUE_INFINITE <= alpha && alpha < beta && beta <= VALUE_INFINITE);
	assert(PvNode || (alpha == beta - 1));
	assert(0.5f <= depth && depth < static_cast<SearchDepth>(MAX_DEPTH_HALF));
	assert(!(PvNode && cutNode));

	const StateInfo& st = pos.st();

	Key posKey;
	Square move, bestMove;
	const Square excludedMove = ss->excludedMove;
	SearchDepth newDepth;
	Value bestValue, value, eval;
	Value unadjustedEval = VALUE_NONE;
	int opT5, opT;

	// Step 1. Initialize node
	Worker* thisThread = this;
	Piece us = pos.side_to_move(), op = ~us;
	opT5 = st.cntT[T5][op];
	opT = opT5 + pos.effectiveTH4Count(op);
	const bool opHasT4H3 = pos.hasAnyT4H3Candidate(op);
	const RenjuRule::SearchGuards ruleGuards = RenjuRule::searchGuards(pos, opT);
	bestValue = -VALUE_INFINITE;
	[[maybe_unused]] std::conditional_t<UseDb, DbSearch::ProbeState, DbSearch::EmptyState> db{};
	if constexpr (UseDb) {
		ss->dbFlags = (rootNode && (thisThread->rootFilteredByDb || !limits.searchmoves.empty()))
						  ? Stack::DB_FLAG_BLOCK_SKIPPED
						  : 0;
	}
	// A null-window probe can return before visiting children. Never retain a
	// previous sibling's PV in this reusable stack frame.
	if (excludedMove == Square::NONE)
		ss->pv[0] = Square::NONE;

	ValueList<Square, 32> threatsSearched;
	ValueList<Square, 32> quietsSearched;

	// Check for the available remaining time
	if (is_mainthread())
		main_manager()->check_time(*thisThread);

	// Used to send selDepth info to protocol clients (selDepth counts from 1, ply from 0)
	if (PvNode && thisThread->selDepth < ss->ply + 1)
		thisThread->selDepth = ss->ply + 1;

	// Step 2. Check for end of game and aborted search
	if (!rootNode) {

		// Check for win/loss
		if (value = checkMate(ss, pos); value != VALUE_ZERO)
			return value;

		// Check for draw
		if (pos.full())
			return VALUE_DRAW;

		if (threads.stop.load(std::memory_order_relaxed) || ss->ply >= MAX_PLY)
			return VALUE_DRAW;

		// Step 3. Mate distance pruning. checkMate() already handled immediate T5 wins
		// at ss->ply, so normally the fastest remaining win is mate_in(ss->ply + 2).
		// Under Rule::Renju, White can also win in 1 ply by leaving Black with zero
		// legal moves (mated_in(ss->ply + 1) at the child => mate_in(ss->ply + 1)).
		alpha = std::max(mated_in(ss->ply), alpha);
		beta = std::min(mate_in(ss->ply + ruleGuards.minWinOffset), beta);
		if (alpha >= beta) {
			return alpha;
		}
	}

	assert(0 <= ss->ply && ss->ply < MAX_PLY);

	bestMove = Square::NONE;

	// Step 4. Transposition table lookup
	const bool useNnue = Nnue::enabled();

	posKey = pos.key();
	auto [ttHit, ttData, ttWriter] = tt.probe(posKey);
	// Need further processing of the saved data.
	// At the root, only seed ttMove from rootMoves[pvIdx] after at least one completed
	// iteration; on the initial iteration rootMoves is still in raw coordinate order,
	// so keep any eligible probed TT move or fall through to MovePicker policy ordering.
	if (rootNode) {
		if (balRoot) {
			const size_t kpv = thisThread->pvIdx;
			if (limits.balanceMode == 2) {
				// Inner balance-two root: seed the TT move with the best previously ranked
				// reply for this particular first move, not the global best pair's reply.
				Square bestReply = Square::NONE;
				if (thisThread->completedDepth.load(std::memory_order_relaxed) > 0) {
					for (const RootMove& rm : rootMoves) {
						if (rm.pv.size() >= 2 && rm.pv[0] == st.move) {
							bestReply = rm.pv[1];
							break;
						}
					}
				}
				ttData.move = bestReply;
			} else if (thisThread->completedDepth.load(std::memory_order_relaxed) > 0 && kpv < rootMoves.size() &&
					   !rootMoves[kpv].pv.empty()) {
				ttData.move = rootMoves[kpv].pv[0];
			} else if (!ttHit) {
				ttData.move = Square::NONE;
			}
		} else {
			ttData.move =
				select_search_tt_move(true, thisThread->completedDepth.load(std::memory_order_relaxed), thisThread->pvIdx,
									  thisThread->pvLast, ttHit, ttData.move, thisThread->rootMoves);
		}
	}
	else if (!ttHit)
		ttData.move = Square::NONE;
	ttData.value = ttHit ? value_from_tt(ttData.value, ss->ply) : VALUE_NONE;
	if (excludedMove != Square::NONE) {
		ttHit = false;
		ttData.move = Square::NONE;
		ttData.value = VALUE_NONE;
		ttData.eval = VALUE_NONE;
		ttData.depth = DEPTH_UNSEARCHED;
		ttData.bound = BOUND_NONE;
		eval = ss->staticEval;
		goto moves_loop;
	}
	ss->ttPv = PvNode || (ttHit && ttData.is_pv);

	// At this point, if excluded, skip straight to step 5, static eval. However,
	// to save indentation, we list the condition in all code between here and there.

	// Step 4b. Pre-TT database lookup (compiled out completely when UseDb == false).
	if constexpr (UseDb) {
		if (!dbConfig.readonly || (!rootNode && pos.cntMove() <= static_cast<int>(dbMaxStones))) {
			Value dbCutValue;
			const Depth ttEffDepth = ttHit ? static_cast<Depth>(std::ceil(ttData.depth)) : DEPTH_UNSEARCHED;
			if (DbSearch::probe_node(dbClient, dbConfig, rootDepth, PvNode, rootNode, pos, ss, alpha, beta,
									 static_cast<Depth>(std::ceil(depth)), ttEffDepth, posKey, ttWriter,
									 tt.generation(), db, dbCutValue))
				return dbCutValue;
		}
	}

	// At non-PV nodes we check for an early TT cutoff
	if (can_tt_cutoff(PvNode, ttData.depth, depth, ttData.value, beta, ttData.bound)) {

		// Update move heuristics for ttMove (quiet and threat moves alike, matching regular history)
		// Validate ttMove first
		if (ttData.move.is_ok() && pos[ttData.move] == Empty && !opT5) {
			const FType ttFT = pos.type(us, ttData.move);
			const int histBucket = select_tt_cutoff_history_bucket(pos.isThreatType(us, ttFT), ttFT);
			if (histBucket >= 0) {
				const int bonus = statBonus(depth, params);
				const int ttDelta = ttData.value >= beta ? bonus : -bonus;
				mainHistory[us][ttData.move][histBucket] << ttDelta;
				if (st.move != Square::NONE)
					cont1History[us][st.move.moveIndex()][ttData.move.moveIndex()] << ttDelta;
				if (pos.cntMove() >= 2 && pos.prevst().move != Square::NONE)
					cont2History[us][pos.prevst().move.moveIndex()][ttData.move.moveIndex()] << ttDelta;
			}
		}

		return ttData.value;
	}

	// Step 5. Static evaluation of the position
	if (opT) {
		// Skip early pruning when in check
		ss->staticEval = eval = -(ss - 1)->staticEval;
		if (opT5)
			goto moves_loop;
	} else if (ttHit) {
		// Never assume anything about values stored in TT
		ss->staticEval = eval = is_valid(ttData.eval) ? ttData.eval : staticEval(pos, params);
		// ttValue can be used as a better position evaluation
		if (is_valid(ttData.value) && (ttData.bound & (ttData.value > eval ? BOUND_LOWER : BOUND_UPPER)))
			eval = ttData.value;
	} else {
		ss->staticEval = eval = staticEval(pos, params);
		// Static evaluation is saved as it was before adjustment by correction history
		unadjustedEval = eval;
		ttWriter.write(posKey, VALUE_NONE, ss->ttPv, BOUND_NONE, DEPTH_UNSEARCHED, Square::NONE, eval, tt.generation());
	}

	// Correction history adjusts the eval used by all pruning / reduction heuristics (off by default).
	if (params.corrHistoryPct != 0 && !opT && !is_decisive(eval)) {
		const int corrScaled = correction_value(pos, us, corrHistory) * params.corrHistoryPct / 100;
		const int delta = corrScaled / CorrectionHistory::CV_SCALE;
		eval = static_cast<Value>(std::clamp(int(eval) + delta, -VALUE_MATE_IN_MAX_PLY, VALUE_MATE_IN_MAX_PLY));
		ss->staticEval = eval;
	}

	// Step 6. Razoring
	// If eval is really low, skip search entirely and return the qsearch value.
	// For PvNodes, we must have a guard against mates being returned.
	{
		const int razorMargin = static_cast<int>(static_cast<float>(params.razorQuad) * depth * depth +
												 static_cast<float>(params.razorBase));
		if (!opT && !opHasT4H3 && !ruleGuards.blockStaticPruning && !DbSearch::has_determined_label(db) && !PvNode &&
			depth < static_cast<float>(params.razorMaxDepth) && !is_win(alpha) && eval + razorMargin < alpha) {
			value = qsearch(NonPV, pos, ss, alpha, alpha + 1);
			if (value <= alpha || threads.stop.load(std::memory_order_relaxed))
				return value;
		}
	}

	// Step 7. Reverse futility pruning (static null move pruning)
	// Allow pruning even when a TT move exists, tightening the margin when improving
	// and adding a safety buffer when a TT move is present.
	{
		const bool improving = !opT && is_valid((ss - 2)->staticEval) && ss->staticEval > (ss - 2)->staticEval;
		const int futMargin = compute_rfp_margin(depth, improving, ttData.move != Square::NONE, params);
		const bool contB4 = ss->ply >= 4 && (ss - 2)->moveFT[us] >= T4 && (ss - 4)->moveFT[us] >= T4;
		if (!PvNode && !opT && !opHasT4H3 && !ruleGuards.blockStaticPruning && !DbSearch::has_determined_label(db) &&
			!ss->ttPv && !contB4 && depth < static_cast<float>(params.futilityMaxDepth) && !is_loss(beta) &&
			!is_win(eval) && eval - futMargin >= beta) {
			return (eval + beta) / 2;
		}
	}

	// Step 9. Internal iterative reductions
	// For non-root PV nodes without a ttMove as well as for deep enough cutNodes, we decrease depth.
	// Skip IIR on nodes with a determined DB label (matching Razoring/RFP) so shallow PV searches
	// never dive straight into raw qsearch() and drop an already-hit trusted LABEL_WIN/LABEL_LOSE.
	if (!rootNode && !ruleGuards.blockReductionAndLmp && !DbSearch::has_determined_label(db) &&
		params.iirReduction > 0 && (PvNode || (cutNode && depth >= static_cast<SearchDepth>(params.iirCutDepth))) &&
		!ttData.move) {
		depth -= static_cast<SearchDepth>(params.iirReduction);
		if (depth < 0.5f)
			return qsearch(PvNode ? PV : NonPV, pos, ss, alpha, beta);
	} else if (!rootNode && !ruleGuards.blockReductionAndLmp && !DbSearch::has_determined_label(db) &&
			   params.iirReduction > 0) {
		const SearchDepth ttLagRed =
			compute_pv_tt_lag_reduction(rootNode, PvNode, depth, ttHit, ttData.move, ttData.depth);
		if (ttLagRed > 0.0f) {
			depth -= ttLagRed;
			if (depth < 0.5f)
				return qsearch(PV, pos, ss, alpha, beta);
		}
	}

moves_loop:
	// Dual-range candidate policy: use wider SQUARE3_LINE4 at root and deep PV nodes
	// (plus lazy expansion on losing-defense fallback), while keeping compact SQUARE2_LINE3
	// on routine interior nodes to avoid MovePicker/NNUE policy O(N) overhead.
	const bool wideRange = rootNode || (PvNode && depth >= 10.0f);
	MovePicker mp(P_main, pos, &mainHistory, &counterMoveHistory, ttData.move, &params, depth, &cont1History,
				  &cont2History, wideRange, &policyCache);
	if (balRoot) {
		// Search balance root moves in the previous iteration's balanced ranking order.
		// Rapfi's root PVS relies on strong policy ordering; Momoku's wider root list
		// benefits from reusing exact previous scores, especially for balance-two replies.
		std::vector<Square> balOrder;
		balOrder.reserve(rootMoves.size());
		const size_t endIdx = std::min<size_t>(thisThread->pvLast, rootMoves.size());
		for (size_t i = thisThread->pvIdx; i < endIdx; ++i) {
			const RootMove& rm = rootMoves[i];
			if (limits.balanceMode == 2) {
				if (rm.pv.size() >= 2 && rm.pv[0] == st.move)
					balOrder.push_back(rm.pv[1]);
			} else if (!rm.pv.empty()) {
				balOrder.push_back(rm.pv[0]);
			}
		}
		mp.setRootOrder(balOrder);
	}

	value = bestValue;

	int moveCount = 0;
	int unblockedMoveCount = 0;
	int nonMatedCount = 0;
	bool skippedBlockedRootMove = false;
	if (rootNode)
		thisThread->iterSingularRoot = false;

	// Step 12. Loop through all pseudo-legal moves until no moves remain
	// or a beta cutoff occurs.
	const bool improving = is_valid((ss - 2)->staticEval) && ss->staticEval > (ss - 2)->staticEval;
	const float lmpLimit = computeLmpLimit(depth, improving, params);
	const bool canPruneLoop = !rootNode && !ruleGuards.blockReductionAndLmp;
	[[maybe_unused]] std::conditional_t<UseDb, DbSearch::RootMoveCursor, DbSearch::EmptyState> dbCursor{};
	if constexpr (UseDb) {
		if (rootNode && limits.balanceMode == 0)
			dbCursor.init(pos, thisThread->rootMoves, thisThread->pvIdx, thisThread->pvLast,
						  thisThread->completedDepth.load(std::memory_order_relaxed),
						  thisThread->rootHasDbFallbackMoves, ttData.move);
	}

	while (true) {
		// Pre-picker LMP guard: strictly equivalent to checking `moveCount > lmpLimit`
		// after `moveCount++` because:
		//   - When `moveCount == 0`, `bestValue == -VALUE_INFINITE`, so `!is_loss(bestValue)` is false.
		//   - Once `moveCount >= 1` and `(moveCount + 1) > lmpLimit`, any remaining move would
		//     immediately break after incrementing `moveCount` (or `nextMove()` returns `NONE`).
		// Breaking before `mp.nextMove()` skips full move generation and `Nnue::evaluatePolicy()`
		// at shallow non-improving nodes (`lmpLimit < 2`) right after a non-losing TT move.
		if (canPruneLoop && !is_loss(bestValue) && (moveCount + 1) > lmpLimit)
			break;

		bool moveFromPicker = true;
		if constexpr (UseDb) {
			const DbSearch::CursorStep step =
				(rootNode && limits.balanceMode == 0) ? dbCursor.next_pre_picker(move) : DbSearch::CursorStep::UsePicker;
			if (step == DbSearch::CursorStep::Done)
				break;
			if (step == DbSearch::CursorStep::EmitMove) {
				moveFromPicker = false;
			} else {
				move = mp.nextMove();
				if (move == Square::NONE) {
					if (rootNode && limits.balanceMode == 0 && dbCursor.start_deferred_lose(move)) {
						moveFromPicker = false;
					} else {
						const bool allowEmptyExpand = RenjuRule::needsEmptyWideExpand(pos, excludedMove, moveCount);
						const bool allowBlockedExpand = ss->db_block_skipped() && bestValue == -VALUE_INFINITE;
						if (!allowEmptyExpand && !allowBlockedExpand &&
							(!is_loss(bestValue) || bestValue == -VALUE_INFINITE))
							break;
						if (!mp.tryExpandWide())
							break;
						move = mp.nextMove();
						if (move == Square::NONE)
							break;
					}
				}
				if (moveFromPicker && rootNode && dbCursor.was_priority_move(move))
					continue;
			}
		} else {
			move = mp.nextMove();
			if (move == Square::NONE) {
				const bool allowEmptyExpand = RenjuRule::needsEmptyWideExpand(pos, excludedMove, moveCount);
				if (!allowEmptyExpand && (!is_loss(bestValue) || bestValue == -VALUE_INFINITE))
					break;
				if (!mp.tryExpandWide())
					break;
				move = mp.nextMove();
				if (move == Square::NONE)
					break;
			}
		}

		if (move == excludedMove)
			continue;

		// At root obey the "searchmoves" option and skip moves not listed in Root Move List.
		// In MultiPV mode we also skip PV moves that have been already searched.
		RootMove* rootMovePtr = nullptr;
		if (rootNode) {
			if (balRoot && limits.balanceMode == 2) {
				// Inner balance-two root: m2 entries indexed by (lastMove = m1, m2) pair key.
				const int k1 = (st.move != Square::NONE) ? st.move.moveIndex() : -1;
				const int k2 = move.moveIndex();
				if (k1 < 0 || k2 < 0 || k1 >= 225 || k2 >= 225)
					continue;
				const int pidx = balance2Index[size_t(k1) * 225 + size_t(k2)];
				if (pidx < 0 || size_t(pidx) < thisThread->pvIdx || size_t(pidx) >= rootMoves.size())
					continue;
				rootMovePtr = &rootMoves[size_t(pidx)];
			} else {
				const auto rmEnd = thisThread->rootMoves.begin() + thisThread->pvLast;
				auto rmIt = std::find(thisThread->rootMoves.begin() + thisThread->pvIdx, rmEnd, move);
				if (rmIt == rmEnd)
					continue;
				if constexpr (UseDb) {
					if (limits.balanceMode == 0) {
						if (rmIt->dbBlocked) {
							ss->set_db_block_skipped(true);
							skippedBlockedRootMove = true;
							continue;
						}
						if (dbCursor.maybe_defer_lose(move, rmIt->dbTier))
							continue;
					}
				}
				rootMovePtr = &(*rmIt);
			}
		}

		moveCount++;

		if (rootNode && is_mainthread()) {
			main_manager()->updates.onIter({(int)depth, move, moveCount + thisThread->pvIdx});
		}

		ss->moveFT[P1] = pos.type(P1, move);
		ss->moveFT[P2] = pos.type(P2, move);

		bool trivialMove = ss->moveFT[P1] == TNone && ss->moveFT[P2] == TNone;

		// pruning at shallow depth
		if (canPruneLoop && !is_loss(bestValue)) {

			// Prune distracted defence move which is likely to delay a winning line
			if (opT && ss->moveFT[op] < T4 && depth <= params.dispersedPruneDepth) {
				int disop = st.move != Square::NONE ? Square::distance(st.move, move) : 0;
				int disus = pos.prevst().move != Square::NONE ? Square::distance(pos.prevst().move, move) : 0;
				if (disus > params.dispersedDistance && disop > params.dispersedDistance)
					continue;
			}

			// Skip trivial moves at lower depth (continue instead of break so later tactical moves are never skipped)
			if (trivialMove && depth <= params.trivialPruneDepth)
				continue;

			// Direct shallow policy pruning: MovePicker yields NNUE-scored moves in descending
			// score order, so once curMoveScore() falls below the depth threshold, all remaining
			// moves in the picker also fall below it and we can break cleanly.
			if (should_policy_prune(moveFromPicker, mp.hasPolicyScore(), opT5, depth, mp.curMoveScore(), params))
				break;
		}

		newDepth = depth - (opT5 ? 0.0f : (opT ? 1.0f : 2.0f));

		// Step 14. Singular extensions & multi-cut pruning
		if (!rootNode && depth >= static_cast<SearchDepth>(params.singularMinDepth) && move == ttData.move &&
			excludedMove == Square::NONE && !opT5 && ttHit && is_valid(ttData.value) && !is_decisive(ttData.value) &&
			(ttData.bound & BOUND_LOWER) &&
			ttData.depth >= depth - static_cast<SearchDepth>(params.singularTtDepthMargin) &&
			ss->ply < thisThread->rootDepth * 2) {
			const Value singularBeta = std::max<Value>(
				ttData.value - static_cast<Value>((depth * static_cast<float>(params.singularBetaSlope)) / 100.0f),
				VALUE_MATED_IN_MAX_PLY + 1);
			const double rawSingularDepth =
				(static_cast<double>(depth) - 2.0) * static_cast<double>(params.singularDepthPct) / 100.0;
			const SearchDepth singularDepth =
				std::max<SearchDepth>(1.0f, static_cast<SearchDepth>(std::floor(rawSingularDepth * 4.0)) * 0.25f);
			const bool savedTtPv = ss->ttPv;
			const FType savedFT0 = ss->moveFT[P1];
			const FType savedFT1 = ss->moveFT[P2];
			[[maybe_unused]] uint8_t savedDbFlags = 0;
			if constexpr (UseDb)
				savedDbFlags = ss->dbFlags;

			ss->excludedMove = move;
			value = search<UseDb>(NonPV, pos, ss, singularBeta - 1, singularBeta, singularDepth, cutNode);
			ss->excludedMove = Square::NONE;
			ss->ttPv = savedTtPv;
			ss->moveFT[P1] = savedFT0;
			ss->moveFT[P2] = savedFT1;
			if constexpr (UseDb)
				ss->dbFlags |= savedDbFlags;

			if (threads.stop.load(std::memory_order_relaxed))
				return VALUE_ZERO;

			if constexpr (UseDb) {
				if (value == -VALUE_BLOCKED) {
					ss->set_db_block_skipped(true);
				} else {
					const SingularDecision decision =
						compute_singular_decision(value, singularBeta, ttData.value, beta, PvNode,
												  ss->ply < thisThread->rootDepth, params.singularDoubleExtMargin);
					if (decision.multiCut)
						return singularBeta;
					if (decision.extension != 0.0f)
						newDepth = std::clamp<SearchDepth>(newDepth + decision.extension, 1.0f,
														   static_cast<SearchDepth>(MAX_DEPTH_HALF - 1));
				}
			} else {
				const SingularDecision decision =
					compute_singular_decision(value, singularBeta, ttData.value, beta, PvNode,
											  ss->ply < thisThread->rootDepth, params.singularDoubleExtMargin);
				if (decision.multiCut)
					return singularBeta;
				if (decision.extension != 0.0f)
					newDepth = std::clamp<SearchDepth>(newDepth + decision.extension, 1.0f,
													   static_cast<SearchDepth>(MAX_DEPTH_HALF - 1));
			}
		} else if (const SearchDepth ttExt = near_b4_ttmove_extension(
					   useNnue, rootNode, opT5, move == ttData.move, ss->ply, thisThread->rootDepth,
					   pos.isThreatType(us, ss->moveFT[us]), ss->moveFT[us], pos.prevst().move, move);
				   ttExt > 0.0f) {
			// Rapfi-style near-B4 ttMove half-ply extension when singular extension did not run.
			newDepth = std::min<SearchDepth>(newDepth + ttExt, static_cast<SearchDepth>(MAX_DEPTH_HALF - 1));
		}

		// Step 15. Make the move
		if (!thisThread->try_consume_node_budget())
			return VALUE_ZERO;
		tt.prefetch(pos.key() ^ Zobrist[pos.side_to_move()][move]);
		pos.make_move(move);
		const uint64_t curNodes = thisThread->increment_nodes();
		const uint64_t nodeCount = rootNode ? curNodes : 0;

		if (!PvNode || bestValue > -VALUE_INFINITE) {
			// Probe late alternatives at reduced depth; if the probe beats alpha, adjust the
			// re-search depth from the margin over bestValue and re-search only if deeper.
			const SearchDepth baseReduction =
				(cutNode && !opT && trivialMove && depth >= 8.0f && moveCount >= 4) ? 2.0f : 0.0f;
			const bool applyPolicyLmr = should_apply_policy_lmr(moveFromPicker, mp.hasPolicyScore(), depth, moveCount,
																rootNode, opT5, newDepth);
			const bool givesThreat = pos.isThreatType(us, ss->moveFT[us]);
			const float histDeltaPly = applyPolicyLmr
										   ? compute_history_lmr_delta_ply(mainHistory[us][move][HIST_THREAT],
																		   mainHistory[us][move][HIST_QUIET], depth)
										   : 0.0f;
			const float pvDeltaPly = (params.pvDeltaLmrPct > 0 && (PvNode || rootNode) && rootDelta > 0)
				? (static_cast<float>(params.pvDeltaLmrPct) * 0.01f *
				   static_cast<float>(std::max(1, beta - alpha)) / static_cast<float>(rootDelta))
				: 0.0f;
			SearchDepth reduction =
				compute_lmr_reduction(depth, moveCount, baseReduction, applyPolicyLmr, mp.curMoveScore(), ss->ttPv,
									  cutNode, improving || opT, givesThreat, params, histDeltaPly, pvDeltaPly);
			// Rapfi-style useless-defend LMR: under opT, reduce distant non-blocking defense moves
			// (distance > 4 from opponent's last move) by `policyLmrUselessDefend` half-plies.
			reduction += useless_defend_lmr_bonus(applyPolicyLmr, ruleGuards.blockReductionAndLmp, opT, ss->moveFT[op],
												  st.move, move, params.policyLmrUselessDefend);
			const SearchDepth lmrDepth =
				reduction > 0.0f ? std::max<SearchDepth>(newDepth - reduction, 1.0f) : newDepth;
			const bool childCutNode = (lmrDepth < newDepth || PvNode) ? true : !cutNode;
			value = -search<UseDb>(NonPV, pos, ss + 1, -alpha - 1, -alpha, lmrDepth, childCutNode);
			if (lmrDepth < newDepth && value > alpha && !threads.stop.load(std::memory_order_relaxed)) {
				const SearchDepth researchDepth =
					compute_lmr_research_depth(newDepth, value, bestValue, params.lmrDeeperBase, params.lmrDeeperSlope);
				if (researchDepth > lmrDepth)
					value = -search<UseDb>(NonPV, pos, ss + 1, -alpha - 1, -alpha, researchDepth, !cutNode);
			}
		}

		// Balance root: probe for moves that exceed beta (too good to be balanced) so they can be discarded (Rapfi Step 16).
		if (balRoot && moveCount > 1 && value > alpha) {
			(ss + 1)->pv[0] = Square::NONE;
			value = -search<UseDb>(NonPV, pos, ss + 1, -beta, -(beta - 1), newDepth, !cutNode);
		}

		const bool pvShouldSearch =
			balRoot ? (moveCount == 1 || balanceValueBalanced(value, balBias) > alpha)
					: (bestValue == -VALUE_INFINITE || (value > alpha && (value < beta || rootNode)));
		if (PvNode && pvShouldSearch) {

			(ss + 1)->pv[0] = Square::NONE;
			if constexpr (UseDb)
				(ss + 1)->dbValueDepth = INT16_MIN;

			// Extend move from transposition table if we are about to dive into qsearch
			if (move == ttData.move && ss->ply <= thisThread->rootDepth * 2)
				newDepth = std::max<SearchDepth>(newDepth, 1.0f);

			value = -search<UseDb>(PV, pos, ss + 1, -beta, -alpha, newDepth, false);
		}

		// Step 18. Undo move
		pos.undo();

		// Step 19. Check for a new best move
		// Finished searching the move. If a stop occurred, the return value of
		// the search cannot be trusted, and we return immediately without updating
		// best move, principal variation nor transposition table.
		if (threads.stop.load(std::memory_order_relaxed))
			return VALUE_ZERO;

		// Skip moves explicitly blocked by LABEL_BLOCKMOVE in the database (clearing stale RootMove state).
		if constexpr (UseDb) {
			if (value == VALUE_BLOCKED) {
				ss->set_db_block_skipped(true);
				if (rootMovePtr)
					DbSearch::mark_blocked_root_move(*rootMovePtr);
				continue;
			}
			if ((ss + 1)->db_block_skipped())
				ss->set_db_block_skipped(true);
		}
		++unblockedMoveCount;

		if (rootNode) {
			const Value rawValue = value;

			if (!is_loss(rawValue))
				++nonMatedCount;

			RootMove& rm = *rootMovePtr;

			rm.effort += thisThread->nodes.load(std::memory_order_relaxed) - nodeCount;

			rm.averageScore = rm.averageScore != -VALUE_INFINITE ? (2 * rawValue + rm.averageScore) / 3 : rawValue;

			const int64_t signedSq = int64_t(rawValue) * std::abs(int64_t(rawValue));
			const int64_t unsetSq = -int64_t(VALUE_INFINITE) * VALUE_INFINITE;
			rm.meanSquaredScore = rm.meanSquaredScore != unsetSq ? (signedSq + rm.meanSquaredScore) / 2 : signedSq;

			const Value cmpValue = balRoot ? balanceValueBalanced(rawValue, balBias) : rawValue;

			if (balRoot ? (cmpValue > alpha) : (bestValue == -VALUE_INFINITE || value > alpha)) {
				rm.score = rm.uciScore = rawValue;
				if (balRoot) {
					// Balance display stability: average exact in-window scores for this
					// candidate across completed depths so single-layer noise does not jitter.
					rm.balanceAvg = rm.balanceAvg == -VALUE_INFINITE
										? rawValue
										: static_cast<Value>((int64_t(rm.balanceAvg) + int64_t(rawValue)) / 2);
				}
				rm.selDepth = thisThread->selDepth;
				rm.scoreLowerbound = rm.scoreUpperbound = false;

				if (!balRoot) {
					if (value >= beta) {
						rm.scoreLowerbound = true;
						rm.uciScore = beta;
					} else if (value <= alpha) {
						rm.scoreUpperbound = true;
						rm.uciScore = alpha;
					}
				}

				if (balRoot && limits.balanceMode == 2) {
					rm.pv.resize(2);
					if (rm.pv.size() >= 2) {
						rm.pv[0] = (st.move != Square::NONE) ? st.move : rm.pv[0];
						rm.pv[1] = move;
					}
				} else {
					rm.pv.resize(1);
				}

				assert((ss + 1)->pv);

				for (Square* m = (ss + 1)->pv; *m != Square::NONE; ++m)
					rm.pv.push_back(*m);

				if (!balRoot && bestValue > -VALUE_INFINITE && !thisThread->pvIdx)
					++thisThread->bestMoveChanges;
			} else {
				rm.score = -VALUE_INFINITE;
			}
			if (balRoot)
				value = cmpValue;
		}

		if (value > bestValue) {

			bestValue = value;

			if constexpr (UseDb) {
				if (PvNode)
					ss->dbValueDepth = (ss + 1)->dbValueDepth > INT16_MIN
										   ? static_cast<int16_t>(std::min<int>((ss + 1)->dbValueDepth + 1, INT16_MAX))
										   : INT16_MIN;
			}

			if (value > alpha) {

				bestMove = move;

				if (PvNode && !rootNode) // Update pv even in fail-high case
					updatePV(ss->pv, move, (ss + 1)->pv);

				if (value >= beta) {
					break;
				} else {
					alpha = value; // Update alpha! Always alpha < beta
					if (balRoot) {
						const long long nb = 2LL * balBias - static_cast<long long>(alpha);
						beta = static_cast<Value>(std::min<long long>(VALUE_INFINITE, std::max<long long>(-VALUE_INFINITE, nb)));
						if (alpha >= beta)
							break;
					}
				}
			}
		}

		// If the move is worse than some previously searched move,
		// remember it, to update its stats later.
		if (move != bestMove && moveCount <= 32) {
			if (pos.isThreatType(us, ss->moveFT[us]))
				threatsSearched.push_back(move);
			else if (!opT5)
				quietsSearched.push_back(move);
		}
	}

	if constexpr (UseDb) {
		if ((moveCount > 0 || skippedBlockedRootMove) && bestValue == -VALUE_INFINITE)
			return DbSearch::finalize_all_blocked_node(rootNode, thisThread->pvIdx, thisThread->selDepth,
													   thisThread->rootMoves);
	}

	if (rootNode && !balRoot && bestValue < beta && unblockedMoveCount > 1 &&
		moveCount == static_cast<int>(thisThread->rootMoves.size()) && nonMatedCount == 1)
		thisThread->iterSingularRoot = true;

	// Step 20. Check for mate
	// All legal moves have been searched and if there are no legal moves,
	// it must be a mate.
	if (!moveCount)
		bestValue = excludedMove != Square::NONE ? alpha : mated_in(ss->ply);

	// If there is a move that produces search value greater than alpha,
	// we update the stats of searched moves.
	else if (bestMove) {

		const int bonus =
			statBonus(compute_history_bonus_depth(depth, bestValue, beta, params.historyHighFailMargin), params);
		const int malus = bonus * params.historyMalusPct / 100;

		const int prev1Idx = st.move != Square::NONE ? st.move.moveIndex() : -1;
		const int prev2Idx =
			(pos.cntMove() >= 2 && pos.prevst().move != Square::NONE) ? pos.prevst().move.moveIndex() : -1;
		auto updateCont = [&](Square sq, int delta) {
			const int sqIdx = sq.moveIndex();
			if (prev1Idx >= 0)
				cont1History[us][prev1Idx][sqIdx] << delta;
			if (prev2Idx >= 0)
				cont2History[us][prev2Idx][sqIdx] << delta;
		};
		const FType bestFT = pos.type(us, bestMove);
		if (pos.isThreatType(us, bestFT)) {

			mainHistory[us][bestMove][HIST_THREAT] << bonus;
			updateCont(bestMove, bonus);
		} else if (!opT5) {

			mainHistory[us][bestMove][HIST_QUIET] << bonus;
			updateCont(bestMove, bonus);
			// Decrease stats for all the other played non-best quiet moves
			for (Square sq : quietsSearched) {
				mainHistory[us][sq][HIST_QUIET] << -malus;
				updateCont(sq, -malus);
			}
		}

		// Decrease stats for all the other played non-best attack moves
		for (Square sq : threatsSearched) {
			mainHistory[us][sq][HIST_THREAT] << -malus;
			updateCont(sq, -malus);
		}

		// Update counter move history keyed by opponent's last move
		if (Square lastMove = st.move; lastMove != Square::NONE)
			counterMoveHistory[op][lastMove.moveIndex()] = std::make_pair(bestMove, pos.type(us, bestMove));
	}

	// If no good move is found and the previous position was ttPv, then the previous
	// opponent move is probably good and the new position is added to the search tree.
	if (bestValue <= alpha)
		ss->ttPv = ss->ttPv || ((ss - 1)->ttPv && depth > 3.0f);

	Bound bound = bestValue >= beta ? BOUND_LOWER : (PvNode && bestMove ? BOUND_EXACT : BOUND_UPPER);

	const Depth dbWriteDepth = static_cast<Depth>(std::floor(depth));

	if constexpr (UseDb) {
		if (!dbConfig.readonly && limits.balanceMode == 0 && !threads.stop.load(std::memory_order_relaxed) && !(rootNode && thisThread->pvIdx))
			DbSearch::write_node(dbClient, dbConfig, PvNode, rootNode, pos, ss, dbWriteDepth, bestValue, bound,
								 excludedMove, ss->db_block_skipped(), db);
		if (!rootNode && db.hit && (PvNode || db.labelBound != BOUND_NONE))
			DbSearch::adjust_pv_value(PvNode, alpha, beta, dbWriteDepth, bestMove, ss, db, bestValue, bound);
	}

	const bool skipTtForBlock = [&]() {
		if constexpr (UseDb)
			return ss->db_block_skipped();
		else
			return false;
	}();

	// Write gathered information in transposition table. Under opT, ss->staticEval
	// is only a parent-negated proxy rather than a true static evaluation, so never
	// pollute TTEntry.eval (which qsearch may later trust for stand-pat on opTH4).
	if (excludedMove == Square::NONE && !balRoot && !(rootNode && thisThread->pvIdx) && !skipTtForBlock) {
		const Value ttEval = opT ? (ttHit ? ttData.eval : VALUE_NONE)
								 : (unadjustedEval != VALUE_NONE ? unadjustedEval : ss->staticEval);
		ttWriter.write(posKey, value_to_tt(bestValue, ss->ply), ss->ttPv, bound, depth, bestMove, ttEval,
					   tt.generation());
	}

	// Correction history update: discrepancy between raw static eval and the search score.
	if (params.corrHistoryPct != 0 && !rootNode && !opT && !opT5 && unadjustedEval != VALUE_NONE &&
		!is_decisive(bestValue) && (bestValue > ss->staticEval) == bool(bestMove)) {
		const int d = std::max(1, static_cast<int>(depth));
		int bonus = static_cast<int>(bestValue - ss->staticEval) * d * (bestMove ? 12 : 17) / 128;
		bonus = std::clamp(bonus, -CorrectionHistory::LIMIT / 4, CorrectionHistory::LIMIT / 4);
		update_correction_history(pos, us, corrHistory, 1091 * bonus / 1024);
	}

	assert(bestValue > -VALUE_INFINITE && bestValue < VALUE_INFINITE);

	return bestValue;
}

template Value Worker::search<false>(NType, Position&, Stack*, Value, Value, SearchDepth, bool);
template Value Worker::search<true>(NType, Position&, Stack*, Value, Value, SearchDepth, bool);

int Worker::qsearch(NType NT, Position& pos, Stack* ss, Value alpha, Value beta) {
	this->qnodes++;

	bool PvNode = NT != NonPV;

	assert(alpha >= -VALUE_INFINITE && alpha < beta && beta <= VALUE_INFINITE);
	assert(PvNode || (alpha == beta - 1));

	const StateInfo& st = pos.st();

	Key posKey;
	Square move, bestMove;
	Value bestValue, value;
	bool pvHit;
	int moveCount;
	int opT5;

	// Step 1. Initialize node
	// A null-window probe can return before visiting children. Never retain a
	// previous sibling's PV in this reusable stack frame.
	ss->pv[0] = Square::NONE;

	Worker* thisThread = this;
	if (is_mainthread())
		main_manager()->check_time(*thisThread);
	if (threads.stop.load(std::memory_order_relaxed))
		return VALUE_ZERO;
	Piece us = pos.side_to_move(), op = ~us;
	opT5 = st.cntT[T5][op];
	bestValue = -VALUE_INFINITE;
	bestMove = Square::NONE;
	moveCount = 0;

	// Used to send selDepth info to protocol clients (selDepth counts from 1, ply from 0)
	if (PvNode && thisThread->selDepth < ss->ply + 1)
		thisThread->selDepth = ss->ply + 1;

	// Check for win/loss
	if (value = checkMate(ss, pos); value != VALUE_ZERO)
		return value;

	// Check for draw
	if (pos.full())
		return VALUE_DRAW;

	// max ply
	if (ss->ply >= MAX_PLY)
		return staticEval(pos, params);

	// mate distance pruning (checkMate already handled immediate T5 at ss->ply;
	// Renju White can still win in 1 ply by leaving Black with zero legal moves)
	alpha = std::max(mated_in(ss->ply), alpha);
	beta = std::min(mate_in(ss->ply + RenjuRule::minWinOffset(pos)), beta);
	if (alpha >= beta)
		return alpha;

	// Step 3. Transposition table lookup
	posKey = pos.key();
	auto [ttHit, ttData, ttWriter] = tt.probe(posKey);
	// Need further processing of the saved data
	ttData.move = ttHit ? ttData.move : Square::NONE;
	ttData.value = ttHit ? value_from_tt(ttData.value, ss->ply) : VALUE_NONE;
	pvHit = ttHit && ttData.is_pv;

	// At non-PV nodes we check for an early TT cutoff
	if (!PvNode && ttData.depth >= static_cast<SearchDepth>(DEPTH_QS) &&
		is_valid(ttData.value) // Can happen when !ttHit or when access race in probe()
		&& (ttData.bound & (ttData.value >= beta ? BOUND_LOWER : BOUND_UPPER))) {
		return ttData.value;
	}

	// Step 4. Static evaluation of the position

	if (opT5) {
		// A forced reply has no stand pat. Preserve any cached evaluation for the TT.
		ss->staticEval = ttHit ? ttData.eval : VALUE_NONE;
		bestValue = -VALUE_INFINITE;
	} else {
		if (ttHit) {
			// Never assume anything about values stored in TT
			ss->staticEval = bestValue = is_valid(ttData.eval) ? ttData.eval : staticEval(pos, params);

			// ttValue can be used as a better position evaluation (~7 Elo)
			if (is_valid(ttData.value) && (ttData.bound & (ttData.value > bestValue ? BOUND_LOWER : BOUND_UPPER)))
				bestValue = ttData.value;
		} else {
			ss->staticEval = bestValue = staticEval(pos, params);
		}

		// Stand pat. Return immediately if static value is at least beta
		if (bestValue >= beta) {
			if (!ttHit)
				ttWriter.write(posKey, value_to_tt(bestValue, ss->ply), false, BOUND_LOWER, DEPTH_UNSEARCHED,
							   Square::NONE, ss->staticEval, tt.generation());
			// Temper unsearched static cutoffs for non-PV scouts while storing the full TT lower bound.
			if (!PvNode && (!ttHit || !is_valid(ttData.value)) && !is_loss(beta) && !is_win(bestValue))
				return beta + (bestValue - beta) / 2;
			return bestValue;
		}

		if (bestValue > alpha)
			alpha = bestValue;
	}

	// Forced single-reply fast path for opponent four (opT5 == 1, ~26% of qsearch nodes):
	// `checkMate()` already handled `cntT[T5][us] > 0` and `opT5 >= 2`, and `bestValue` is
	// `-VALUE_INFINITE` (so `qsearchQuietLimit` cannot prune the reply). Guarding
	// `st.move != Square::NONE` preserves `genVCFMove()`'s empty-move-list contract on
	// synthetic positions with no prior move. Bypassing `MovePicker` avoids VCF generation
	// and selection overhead for this single legal block.
	const bool hasForcedT5Reply = opT5 == 1 && st.move != Square::NONE && !pos.notin(st.T5Square) &&
								  pos[st.T5Square] == Empty && pos.type(op, st.T5Square) == T5 &&
								  pos.isLegalMove(st.T5Square);
	if (hasForcedT5Reply) {
		move = st.T5Square;
		ss->moveFT[P1] = pos.type(P1, move);
		ss->moveFT[P2] = pos.type(P2, move);
		if (!thisThread->try_consume_node_budget())
			return VALUE_ZERO;

		tt.prefetch(pos.key() ^ Zobrist[pos.side_to_move()][move]);
		pos.make_move(move);
		thisThread->increment_nodes();
		value = -qsearch(NT, pos, ss + 1, -beta, -alpha);
		pos.undo();
		if (threads.stop.load(std::memory_order_relaxed))
			return VALUE_ZERO;

		bestValue = value;
		if (value > alpha) {
			bestMove = move;
			if (PvNode)
				updatePV(ss->pv, move, (ss + 1)->pv);
		}
		ttWriter.write(posKey, value_to_tt(bestValue, ss->ply), pvHit, bestValue >= beta ? BOUND_LOWER : BOUND_UPPER,
					   DEPTH_QS, bestMove, ss->staticEval, tt.generation());
		assert(bestValue > -VALUE_INFINITE && bestValue < VALUE_INFINITE);
		return bestValue;
	}

	MovePicker mp(P_VCF, pos, &mainHistory, nullptr, ttData.move, &params, 0);
	while ((move = mp.nextMove()) != Square::NONE) {

		moveCount++;

		ss->moveFT[P1] = pos.type(P1, move);
		ss->moveFT[P2] = pos.type(P2, move);

		// Futility pruning and moveCount pruning
		if (!is_loss(bestValue) && !pos.isForcingType(us, ss->moveFT[us])) {
			if (moveCount > params.qsearchQuietLimit)
				continue;
		}

		if (!thisThread->try_consume_node_budget())
			return VALUE_ZERO;
		pos.make_move(move);
		thisThread->increment_nodes();

		value = -qsearch(NT, pos, ss + 1, -beta, -alpha);

		pos.undo();
		if (threads.stop.load(std::memory_order_relaxed))
			return VALUE_ZERO;

		if (value > bestValue) {

			bestValue = value;

			if (value > alpha) {

				bestMove = move;

				if (PvNode) // Update pv even in fail-high case
					updatePV(ss->pv, move, (ss + 1)->pv);

				if (value < beta) // Update alpha
					alpha = value;
				else {
					break;
				}
			}
		}
	}

	// Save gathered info in transposition table.
	ttWriter.write(posKey, value_to_tt(bestValue, ss->ply), pvHit, bestValue >= beta ? BOUND_LOWER : BOUND_UPPER,
				   DEPTH_QS, bestMove, ss->staticEval, tt.generation());

	assert(bestValue > -VALUE_INFINITE && bestValue < VALUE_INFINITE);

	return bestValue;
}

TimePoint Worker::elapsed_time() const {
	if (limits.nodestime > 0)
		return static_cast<TimePoint>(threads.nodes_searched() / static_cast<uint64_t>(limits.nodestime));
	return main_manager()->tm.elapsed_time();
}

// Used to print debug info and, more importantly, to detect
// when we are out of available time and thus stop the search.
void SearchManager::check_time(Worker& worker) {

	if (--callsCnt > 0)
		return;

	const int nodesTime = worker.limits.nodestime;
	callsCnt = compute_check_time_interval(nodesTime, worker.threads.size());

	TimePoint elapsed = nodesTime > 0 ? worker.elapsed_time() : tm.elapsed_time() + 5;

	const bool nodeLimitReached = worker.limits.nodes && worker.threads.nodes_searched() >= worker.limits.nodes;

	if (
		// Later we rely on the fact that we can at least use the mainthread previous
		// root-search score and PV in a multithreaded environment to prove mated-in scores.
		(nodeLimitReached || ((worker.limits.use_time_management() && (elapsed > tm.maximum())) ||
							  (worker.limits.movetime && elapsed >= worker.limits.movetime)))) {
		worker.threads.stop = worker.threads.abortedSearch = true;
	}
}

void SearchManager::pv(const Worker& worker, const ThreadPool& threads, const TranspositionTable& tt, Depth depth,
					   size_t maxMultiPV, Depth secondaryDepth, bool completedIteration, bool forcePublish) const {

	const auto nodes = threads.nodes_searched();
	const auto& rootMoves = worker.rootMoves;
	size_t pvIdx = worker.pvIdx;
	size_t multiPV = std::min(size_t(worker.options["MultiPV"]), rootMoves.size());
	if (worker.activeMultiPV > 0)
		multiPV = std::min(multiPV, worker.activeMultiPV);
	if (maxMultiPV > 0)
		multiPV = std::min(multiPV, maxMultiPV);

	for (size_t i = 0; i < multiPV; ++i) {

		bool updated = rootMoves[i].score != -VALUE_INFINITE;

		if (!updated && i > 0 && (depth == 1 || rootMoves[i].previousScore == -VALUE_INFINITE))
			continue;

		const Depth lineDepth = (i > 0 && secondaryDepth > 0) ? secondaryDepth : depth;
		Depth d = updated ? lineDepth : std::max(1, lineDepth - 1);
		Value v = updated ? rootMoves[i].uciScore : rootMoves[i].previousScore;

		if (v == -VALUE_INFINITE)
			v = VALUE_ZERO;

		auto bound = rootMoves[i].scoreLowerbound ? "lowerbound" : (rootMoves[i].scoreUpperbound ? "upperbound" : "");

		InfoFull info;

		info.depth = d;
		info.selDepth = rootMoves[i].selDepth;
		info.multiPV = i + 1;
		info.score = v;
		info.completedIteration = completedIteration && updated;
		info.forcePublish = forcePublish && updated;

		if (i == pvIdx && updated) // previous-scores are exact
			info.bound = bound;

		TimePoint time = std::max(TimePoint(1), tm.elapsed_time());
		info.timeMs = time;
		info.nodes = nodes;
		info.nps = nodes * 1000 / time;
		info.pv = rootMoves[i].pv;
		if (!worker.rootAllBlockedByDb)
			complete_pv_from_tt(worker.rootPos, tt, info.pv);

		updates.onUpdateFull(info);
	}
}
