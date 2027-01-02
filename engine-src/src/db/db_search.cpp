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

#include "db/db_search.h"
#include <sstream>
#include "engine.h"
#include "move.h"
#include "position.h"
#include "search.h"
#include "tt.h"

#include <algorithm>
#include <bitset>
#include <climits>
#include <cstdlib>
#include <utility>

namespace DbSearch {

namespace {

inline Value value_to_tt(Value v, int ply) {
	return is_win(v) ? v + ply : is_loss(v) ? v - ply : v;
}

} // namespace

void RootMoveCursor::init(const Position& pos, const std::vector<RootMove>& rootMoves, size_t pvIdx, size_t pvLast,
						  Depth completedDepth, bool hasDbFallbackMoves, Square ttMove) {
	rootMoves_ = &rootMoves;
	pvLast_ = std::min(pvLast, rootMoves.size());
	customIdx_ = pvIdx;
	ttMove_ = ttMove;
	customTtSent_ = false;
	deferLose_ = false;
	drainingDeferred_ = false;
	priorityMoves_.clear();
	priorityIdx_ = 0;
	deferredLoseMoves_.clear();
	deferredIdx_ = 0;

	// When DB fallback populated root moves outside MovePicker's default generator (e.g.
	// empty-board non-center candidates, or quiet-board non-local DB fallbacks when every
	// local candidate was blocked), iterate rootMoves directly so every root candidate is
	// guaranteed to be visited by search.
	customMode_ = !rootMoves.empty() &&
				  (hasDbFallbackMoves ||
				   (pos.cntMove() == 0 &&
					(rootMoves.size() != 1 || rootMoves[0].pv[0] != Square(pos.gameSize() / 2, pos.gameSize() / 2))));

	// On iteration 1, enforce the full 4-tier DB ordering at the root: consume unblocked
	// tier-3 (LABEL_WIN) and tier-2 (evaluated/draw) root moves in sorted order ahead of
	// MovePicker's tier-1 (unknown) moves, and defer tier-0 (LABEL_LOSE) moves until last.
	if (completedDepth == 0 && pvIdx < pvLast_) {
		bool hasHigherTier = false;
		bool hasLoseTier = false;
		for (size_t i = pvIdx; i < pvLast_; ++i) {
			const RootMove& rm = rootMoves[i];
			if (rm.dbBlocked || rm.pv.empty())
				continue;
			if (rm.dbTier == 0) {
				hasLoseTier = true;
			} else {
				hasHigherTier = true;
				if (!customMode_ && rm.dbTier >= 2)
					priorityMoves_.push_back(rm.pv[0]);
			}
		}
		deferLose_ = hasHigherTier && hasLoseTier;
	}
}

CursorStep RootMoveCursor::next_pre_picker(Square& outMove) {
	if (drainingDeferred_) {
		if (deferredIdx_ < deferredLoseMoves_.size()) {
			outMove = deferredLoseMoves_[deferredIdx_++];
			return CursorStep::EmitMove;
		}
		return CursorStep::Done;
	}
	if (customMode_) {
		if (!customTtSent_ && ttMove_ != Square::NONE) {
			customTtSent_ = true;
			outMove = ttMove_;
			return CursorStep::EmitMove;
		}
		while (customIdx_ < pvLast_) {
			const Square cand = (*rootMoves_)[customIdx_++].pv[0];
			if (cand != ttMove_) {
				outMove = cand;
				return CursorStep::EmitMove;
			}
		}
		if (deferLose_ && !deferredLoseMoves_.empty()) {
			drainingDeferred_ = true;
			outMove = deferredLoseMoves_[deferredIdx_++];
			return CursorStep::EmitMove;
		}
		return CursorStep::Done;
	}
	if (priorityIdx_ < priorityMoves_.size()) {
		outMove = priorityMoves_[priorityIdx_++];
		return CursorStep::EmitMove;
	}
	return CursorStep::UsePicker;
}

bool RootMoveCursor::start_deferred_lose(Square& outMove) {
	if (deferLose_ && !deferredLoseMoves_.empty()) {
		drainingDeferred_ = true;
		outMove = deferredLoseMoves_[deferredIdx_++];
		return true;
	}
	return false;
}

bool RootMoveCursor::was_priority_move(Square sq) const {
	return !priorityMoves_.empty() &&
		   std::find(priorityMoves_.begin(), priorityMoves_.end(), sq) != priorityMoves_.end();
}

bool RootMoveCursor::maybe_defer_lose(Square sq, uint8_t dbTier) {
	if (deferLose_ && !drainingDeferred_ && dbTier == 0) {
		deferredLoseMoves_.push_back(sq);
		return true;
	}
	return false;
}

void refresh_config(const Options& options, Database::SearchConfig& cfg) {
	cfg.readonly = options["DatabaseReadonly"] != 0;
	cfg.queryPly = static_cast<int>(options["DatabaseQueryPly"]);
	cfg.bookMinDepth = static_cast<int>(options["DatabaseBookMinDepth"]);
	cfg.writePly = static_cast<int>(options["DatabaseWritePly"]);
	cfg.writeMinDepth = static_cast<int>(options["DatabaseWriteMinDepth"]);
}

void expand_root_candidates(Database::YXDBStorage* db, Position& pos) {
	if (!db || pos.cntMove() == 0)
		return;
	if (pos.cntMove() + 1 > static_cast<int>(db->max_stones(Database::from_rule(pos.rule()))))
		return;
	if (pos.st().cntT[T5][pos.side_to_move()] || pos.st().cntT[T5][~pos.side_to_move()])
		return;

	std::bitset<BOARD_SIZE> dbMask;
	const auto parentCtx = db->make_parent_context(Database::construct_raw_key(pos));
	if (parentCtx.is_valid()) {
		const int n = pos.gameSize();
		for (int x = 0; x < n; ++x) {
			for (int y = 0; y < n; ++y) {
				const Square sq(x, y);
				if (!pos.isLegalMove(sq) || pos.cand(sq))
					continue;
				Database::DBRecord rec;
				if (db->get_child(parentCtx, sq, rec, Database::RECORD_MASK_LABEL)) {
					const Database::DBLabel lbl = Database::normalize_label(rec.label);
					if (lbl != Database::LABEL_NULL && lbl != Database::LABEL_BLOCKMOVE)
						dbMask.set(sq._sq);
				}
			}
		}
	}
	pos.apply_candidate_expansion(dbMask);
}

RootFilterResult filter_root_moves(Database::YXDBStorage* db, const Position& pos, const LimitsType& limits,
								   std::vector<RootMove>& rootMoves) {
	RootFilterResult result{};
	const bool hadRootMovesBeforeDb = !rootMoves.empty();
	if (!db || rootMoves.empty() ||
		pos.cntMove() + 1 > static_cast<int>(db->max_stones(Database::from_rule(pos.rule()))) ||
		pos.st().cntT[T5][pos.side_to_move()] || pos.st().cntT[T5][~pos.side_to_move()])
		return result;

	const auto parentCtx = db->make_parent_context(Database::construct_raw_key(pos));
	std::vector<RootMove> filtered;
	filtered.reserve(rootMoves.size());
	bool anyBlockedAtRoot = false;
	for (const RootMove& rm : rootMoves) {
		Database::DBRecord rec;
		if (parentCtx.is_valid() && db->get_child(parentCtx, rm.pv[0], rec, Database::RECORD_MASK_LABEL) &&
			Database::normalize_label(rec.label) == Database::LABEL_BLOCKMOVE) {
			anyBlockedAtRoot = true;
			continue;
		}
		filtered.push_back(rm);
	}

	// If every default root candidate (e.g. empty-board center (7,7)) was excluded by
	// LABEL_BLOCKMOVE, fall back to legal explicit DB candidates (LABEL_FORCEMOVE when
	// non-swapable, or any evaluated non-NULL/non-blocked child on a quiet board) honoring
	// searchmoves before declaring the position all-blocked. Never let DB fallbacks bypass
	// mandatory TH4/T4H3 tactical defenses on a non-quiet board.
	if (filtered.empty() && anyBlockedAtRoot && parentCtx.is_valid()) {
		const Piece us = pos.side_to_move();
		const Piece op = ~us;
		const bool quietBoard = !pos.effectiveTH4Count(us) && !pos.effectiveTH4Count(op) && genT4H3Defence(pos).empty();
		const int n = pos.gameSize();
		for (int x = 0; x < n; ++x) {
			for (int y = 0; y < n; ++y) {
				const Square sq(x, y);
				if (!pos.isLegalMove(sq))
					continue;
				if (!limits.searchmoves.empty() &&
					std::find(limits.searchmoves.begin(), limits.searchmoves.end(), sq) == limits.searchmoves.end())
					continue;
				Database::DBRecord rec;
				if (db->get_child(parentCtx, sq, rec, Database::RECORD_MASK_LABEL)) {
					const Database::DBLabel lbl = Database::normalize_label(rec.label);
					if ((!limits.swapable && lbl == Database::LABEL_FORCEMOVE) ||
						(quietBoard && lbl != Database::LABEL_NULL && lbl != Database::LABEL_BLOCKMOVE)) {
						filtered.emplace_back(sq);
						if (lbl != Database::LABEL_FORCEMOVE)
							result.hasFallbackMoves = true;
					}
				}
			}
		}
	}

	rootMoves.swap(filtered);
	result.allBlocked = hadRootMovesBeforeDb && rootMoves.empty();
	result.filtered = anyBlockedAtRoot;
	return result;
}

RootPlan plan_root_search(Database::DBClient& dbClient, const Database::SearchConfig& dbConfig, uint16_t dbMaxStones,
						  const Position& rootPos, const LimitsType& limits, int multiPV,
						  std::vector<RootMove>& rootMoves) {
	RootPlan plan{};
	if (!dbClient.attached() || rootMoves.empty())
		return plan;

	// 1. Direct ply-1 Swap1 decision from root DB evaluation (readonly MultiPV=1).
	if (rootPos.cntMove() == 1 && limits.swapable && dbConfig.readonly && multiPV == 1 &&
		rootPos.cntMove() <= static_cast<int>(dbMaxStones)) {
		Database::DBRecord rootRec;
		if (dbClient.query(rootPos, rootRec) && !rootRec.is_null()) {
			const Database::DBLabel rootLbl = Database::normalize_label(rootRec.label);
			if (rootLbl != Database::LABEL_BLOCKMOVE) {
				const int minSwapDepth = std::max(1, dbConfig.bookMinDepth);
				const Bound rootBound = rootRec.bound();
				Value rootVal = Database::value_from_db(rootRec.value, 0);
				bool shouldInstantSwap = false;
				bool provesKeep = false;
				if (rootLbl == Database::LABEL_WIN) {
					// Move 1 (Black) wins -> White must swap immediately.
					rootVal = std::min(rootVal, mated_in(MAX_PLY - 1));
					shouldInstantSwap = true;
				} else if (rootLbl == Database::LABEL_LOSE) {
					// Move 1 (Black) loses -> White keeps and refutes.
					rootVal = std::max(rootVal, mate_in(MAX_PLY - 1));
					provesKeep = true;
				} else if (rootLbl == Database::LABEL_DRAW) {
					rootVal = VALUE_DRAW;
					provesKeep = true;
				} else if (rootRec.depth() >= minSwapDepth) {
					if (rootVal < VALUE_ZERO && (rootBound == BOUND_EXACT || rootBound == BOUND_UPPER))
						shouldInstantSwap = true;
					else if (rootVal >= VALUE_ZERO && (rootBound == BOUND_EXACT || rootBound == BOUND_LOWER))
						provesKeep = true;
				}

				if (shouldInstantSwap) {
					plan.instant.active = true;
					plan.instant.swap = true;
					plan.instant.value = rootVal;
					plan.instant.depth = std::max<Depth>(1, Database::db_ply_to_depth(rootRec.depth()));
					return plan;
				}
				if (provesKeep) {
					plan.keepSwap1 = true;
					plan.swapDepth = Database::is_determined_label(rootLbl)
										 ? MAX_PLY
										 : std::max<Depth>(1, Database::db_ply_to_depth(rootRec.depth()));
				}
			}
		}
	}

	if (rootPos.cntMove() + 1 > static_cast<int>(dbMaxStones))
		return plan;

	// 2. Query root children for LABEL_FORCEMOVE, LABEL_WIN, 4-tier sorting, and verified book moves.
	const Piece rootUs = rootPos.side_to_move();
	const Piece rootOp = ~rootUs;
	const bool hasImmediateFive = rootPos.st().cntT[T5][rootUs] || rootPos.st().cntT[T5][rootOp];
	const bool fillsBoard = rootPos.cntMove() + 1 >= rootPos.gameSize() * rootPos.gameSize();
	auto allowedBySearchMoves = [&](Square sq) {
		if (!rootPos.isLegalMove(sq))
			return false;
		if (limits.searchmoves.empty())
			return true;
		return std::find(limits.searchmoves.begin(), limits.searchmoves.end(), sq) != limits.searchmoves.end();
	};
	const auto childRecords = dbClient.query_children(rootPos);
	Square forceMove = Square::NONE;
	Value forceValue = -VALUE_INFINITE;

	for (const auto& [sq, rec] : childRecords) {
		const Database::DBLabel lbl = Database::normalize_label(rec.label);
		if (lbl == Database::LABEL_FORCEMOVE && !hasImmediateFive && allowedBySearchMoves(sq)) {
			// Child record values are from the child's side-to-move perspective (opponent of root).
			const Value v = fillsBoard ? VALUE_DRAW : -Database::value_from_db(rec.value, 1);
			if (forceMove == Square::NONE || v > forceValue) {
				forceMove = sq;
				forceValue = v;
			}
		} else if (lbl == Database::LABEL_WIN && !hasImmediateFive && !fillsBoard && allowedBySearchMoves(sq) &&
				   (rootPos.cntMove() == 0 || std::find(rootMoves.begin(), rootMoves.end(), sq) != rootMoves.end())) {
			// Child LABEL_WIN means the side that moved to reach the child (us) wins (Rapfi contract).
			const Value childEval = Database::value_from_db(rec.value, 1);
			const Value ourValue = std::max(-childEval, mate_in(MAX_PLY - 1));
			if (plan.winMove == Square::NONE || ourValue > plan.winValue) {
				plan.winMove = sq;
				plan.winValue = ourValue;
				plan.winDepth = std::max<Depth>(1, Database::db_ply_to_depth(rec.depth()));
			}
		}
	}

	if (plan.winMove != Square::NONE && std::find(rootMoves.begin(), rootMoves.end(), plan.winMove) == rootMoves.end())
		plan.offCandidateWin = true;

	if (forceMove != Square::NONE && (!limits.swapable || plan.keepSwap1)) {
		plan.instant.active = true;
		plan.instant.move = forceMove;
		plan.instant.value = forceValue;
		plan.instant.depth = 1;
		return plan;
	}

	// Order root moves into 4 tiers so proven wins and normal DB lines are searched first,
	// unknown moves stay ahead of proven losses, and proven LABEL_LOSE children go last:
	//   3 = LABEL_WIN, 2 = evaluated DB move / draw, 1 = unknown, 0 = LABEL_LOSE.
	struct DbMoveRank {
		Square sq;
		int tier;
		Value score;
	};
	std::vector<DbMoveRank> dbOrder;
	dbOrder.reserve(childRecords.size());
	for (const auto& [sq, rec] : childRecords) {
		const Database::DBLabel lbl = Database::normalize_label(rec.label);
		if (lbl == Database::LABEL_NULL || lbl == Database::LABEL_BLOCKMOVE || !rootPos.isLegalMove(sq))
			continue;
		int tier = 2;
		Value ourEst = fillsBoard ? VALUE_DRAW : -Database::value_from_db(rec.value, 1);
		if (lbl == Database::LABEL_WIN && !fillsBoard) {
			tier = 3;
			ourEst = std::max(ourEst, mate_in(MAX_PLY - 1));
		} else if (lbl == Database::LABEL_LOSE && !fillsBoard) {
			tier = 0;
			ourEst = std::min(ourEst, mated_in(MAX_PLY - 1));
		} else if (lbl == Database::LABEL_DRAW) {
			ourEst = VALUE_DRAW;
		}
		dbOrder.push_back({sq, tier, ourEst});
	}
	if (dbOrder.empty())
		return plan;

	auto dbRankOf = [&](Square sq) -> std::pair<int, Value> {
		for (const auto& entry : dbOrder) {
			if (entry.sq == sq)
				return {entry.tier, entry.score};
		}
		return {1, VALUE_ZERO};
	};
	std::stable_sort(rootMoves.begin(), rootMoves.end(), [&](const RootMove& a, const RootMove& b) {
		const auto ra = dbRankOf(a.pv[0]);
		const auto rb = dbRankOf(b.pv[0]);
		if (ra.first != rb.first)
			return ra.first > rb.first;
		return ra.second > rb.second;
	});
	for (RootMove& rm : rootMoves)
		rm.dbTier = !rm.pv.empty() ? static_cast<uint8_t>(dbRankOf(rm.pv[0]).first) : uint8_t(1);
	plan.reordered = true;

	// If both the root position and its best child have deep exact DB evaluations
	// and the best child preserves the root evaluation (within 10 cp), play it
	// directly as a verified opening-book move to save clock and preserve deep opening accuracy.
	// Native Momoku root-evaluated text-PV records ("MPV:x,y x,y ..."): the PV comes from
	// rootRec's own exact root search, so play it directly without requiring an exhaustive
	// child-record set. Only runs for real game searches (limits.bookInstant).
	if (dbConfig.readonly && limits.bookInstant && dbConfig.bookMinDepth > 0 && multiPV == 1 &&
		(!limits.swapable || plan.keepSwap1) && !hasImmediateFive && plan.winMove == Square::NONE &&
		dbClient.get_storage()) {
		Database::DBRecord fullRec;
		if (dbClient.get_storage()->get(Database::construct_key(rootPos), fullRec, Database::RECORD_MASK_ALL) &&
			fullRec.bound() == BOUND_EXACT && fullRec.depth() >= dbConfig.bookMinDepth &&
			fullRec.text.rfind("MPV:", 0) == 0) {
			std::vector<Square> pv;
			std::istringstream iss(fullRec.text.substr(4));
			std::string tok;
			bool okPv = true;
			Position tmpPos(rootPos);
			while (iss >> tok) {
				if (pv.size() >= 64)
					break;
				const size_t comma = tok.find(',');
				if (comma == std::string::npos) { okPv = false; break; }
				int x = -1, y = -1;
				try {
					x = std::stoi(tok.substr(0, comma));
					y = std::stoi(tok.substr(comma + 1));
				} catch (...) { okPv = false; break; }
				if (x < 0 || x >= rootPos.gameSize() || y < 0 || y >= rootPos.gameSize()) { okPv = false; break; }
				const Square sq(x, y);
				if (!tmpPos.isLegalMove(sq)) { okPv = false; break; }
				pv.push_back(sq);
				tmpPos.make_move(sq);
			}
			if (okPv && !pv.empty()) {
				const Square m1 = pv.front();
				const bool inRange =
					(limits.searchmoves.empty() ||
					 std::find(limits.searchmoves.begin(), limits.searchmoves.end(), m1) != limits.searchmoves.end()) &&
					(std::find(rootMoves.begin(), rootMoves.end(), m1) != rootMoves.end());
				if (inRange) {
					Value rootVal = Database::value_from_db(fullRec.value, 0);
					const Database::DBLabel rootLbl = Database::normalize_label(fullRec.label);
					if (rootLbl == Database::LABEL_DRAW)
						rootVal = VALUE_DRAW;
					plan.instant.active = true;
					plan.instant.move = m1;
					plan.instant.value = rootVal;
					plan.instant.depth = std::max<Depth>(1, Database::db_ply_to_depth(fullRec.depth()));
					plan.instant.pv = std::move(pv);
					return plan;
				}
			}
		}
	}

	Database::DBRecord rootRec;
	if (!hasImmediateFive && plan.winMove == Square::NONE && dbConfig.readonly && limits.bookInstant &&
		dbConfig.bookMinDepth > 0 &&
		(!limits.swapable || plan.keepSwap1) && multiPV == 1 && dbClient.query(rootPos, rootRec) &&
		rootRec.bound() == BOUND_EXACT && !rootRec.is_null() && rootRec.depth() >= dbConfig.bookMinDepth) {
		const Database::DBLabel rootLbl = Database::normalize_label(rootRec.label);
		Value rootVal = Database::value_from_db(rootRec.value, 0);
		if (rootLbl == Database::LABEL_DRAW)
			rootVal = VALUE_DRAW;
		else if (rootLbl == Database::LABEL_LOSE)
			rootVal = std::max(rootVal, mate_in(MAX_PLY - 1));
		Square bestBookMove = Square::NONE;
		Value bestBookVal = -VALUE_INFINITE;
		int bestBookDepth = 0;
		const int minChildDepth = std::max(1, dbConfig.bookMinDepth - 2);
		for (const auto& [sq, rec] : childRecords) {
			const Database::DBLabel lbl = Database::normalize_label(rec.label);
			if (lbl == Database::LABEL_NULL || lbl == Database::LABEL_BLOCKMOVE || lbl == Database::LABEL_LOSE)
				continue;
			if (rec.bound() != BOUND_EXACT || rec.depth() < minChildDepth)
				continue;
			if (!allowedBySearchMoves(sq) || std::find(rootMoves.begin(), rootMoves.end(), sq) == rootMoves.end())
				continue;
			if (lbl == Database::LABEL_WIN && fillsBoard)
				continue;
			Value ourVal = fillsBoard ? VALUE_DRAW : -Database::value_from_db(rec.value, 1);
			if (!fillsBoard && lbl == Database::LABEL_WIN)
				ourVal = std::max(ourVal, mate_in(MAX_PLY - 1));
			else if (lbl == Database::LABEL_DRAW)
				ourVal = VALUE_DRAW;
			if (bestBookMove == Square::NONE || ourVal > bestBookVal) {
				bestBookMove = sq;
				bestBookVal = ourVal;
				bestBookDepth = rec.depth();
			}
		}
		const Value minBookVal = limits.swapable ? std::max<Value>(VALUE_ZERO, rootVal - 10) : rootVal - 10;
		if (bestBookMove != Square::NONE && bestBookVal >= minBookVal) {
			plan.instant.active = true;
			plan.instant.move = bestBookMove;
			plan.instant.value = bestBookVal;
			plan.instant.depth = std::max<Depth>(1, Database::db_ply_to_depth(bestBookDepth));
		}
	}

	return plan;
}

bool promote_winning_move(const RootPlan& plan, size_t reqMultiPV, Worker& bestWorker, Depth& prePromoteDoneDepth) {
	if (plan.winMove == Square::NONE || bestWorker.rootMoves.empty() ||
		bestWorker.rootMoves[0].score >= VALUE_MATE_IN_MAX_PLY)
		return false;

	auto it = std::find(bestWorker.rootMoves.begin(), bestWorker.rootMoves.end(), plan.winMove);
	if (it != bestWorker.rootMoves.end()) {
		if (it->dbBlocked)
			return false;
		prePromoteDoneDepth = bestWorker.completedDepth.load(std::memory_order_relaxed);
		it->score = it->uciScore = plan.winValue;
		it->scoreLowerbound = it->scoreUpperbound = false;
		if (it->pv.empty())
			it->pv.push_back(plan.winMove);
		std::stable_sort(bestWorker.rootMoves.begin(), bestWorker.rootMoves.end());
		bestWorker.completedDepth.store(std::max<Depth>(prePromoteDoneDepth, plan.winDepth), std::memory_order_relaxed);
		bestWorker.completedRootScore = plan.winValue;
		return true;
	}

	prePromoteDoneDepth = bestWorker.completedDepth.load(std::memory_order_relaxed);
	RootMove wm(plan.winMove);
	wm.score = wm.previousScore = wm.averageScore = wm.uciScore = plan.winValue;
	bestWorker.rootMoves.insert(bestWorker.rootMoves.begin(), std::move(wm));
	bestWorker.rootAllBlockedByDb = false;
	const size_t validMultiPV = static_cast<size_t>(
		std::count_if(bestWorker.rootMoves.begin(), bestWorker.rootMoves.end(),
					  [](const RootMove& rm) { return !rm.dbBlocked && rm.score != -VALUE_INFINITE; }));
	bestWorker.activeMultiPV = std::min(reqMultiPV, std::max<size_t>(1, validMultiPV));
	bestWorker.completedDepth.store(std::max<Depth>(prePromoteDoneDepth, plan.winDepth), std::memory_order_relaxed);
	bestWorker.completedRootScore = plan.winValue;
	return true;
}

QSearchProbeResult probe_qsearch(Database::DBClient& dbClient, const Position& pos, int ply, Value terminalCheck) {
	// Match depth > 0 Step 2 terminal/mate priority: never let a DB record override an
	// already-completed 5-in-a-row, immediate forced mate, or full board.
	if (terminalCheck != VALUE_ZERO || pos.full())
		return {};

	Database::DBSearchRecord qsRec;
	if (!dbClient.query_search(pos, qsRec))
		return {};

	const Database::DBLabel lbl = Database::normalize_label(qsRec.label);
	if (lbl == Database::LABEL_BLOCKMOVE)
		return {QSearchProbeAction::ReturnValue, -VALUE_BLOCKED};
	if (lbl == Database::LABEL_DRAW)
		return {QSearchProbeAction::ReturnValue, VALUE_DRAW};
	if (lbl == Database::LABEL_WIN)
		return {QSearchProbeAction::ClampWin,
				std::min(Database::value_from_db(qsRec.value, ply), mated_in(MAX_PLY - 1))};
	if (lbl == Database::LABEL_LOSE)
		return {QSearchProbeAction::ClampLose,
				std::max(Database::value_from_db(qsRec.value, ply), mate_in(MAX_PLY - 1))};
	return {};
}

bool probe_node(Database::DBClient& dbClient, const Database::SearchConfig& dbConfig, Depth rootDepth, bool PvNode,
				bool rootNode, const Position& pos, Stack* ss, Value alpha, Value beta, Depth depth, Depth ttDepth,
				Key posKey, TTWriter& ttWriter, uint8_t ttGeneration, ProbeState& db, Value& cutValue) {
	const int queryInc = rootDepth / std::max(1, PvNode ? dbConfig.queryPvIterPerPly : dbConfig.queryNonPvIterPerPly);
	const int maxQueryPly = dbConfig.queryPly + queryInc;
	if (ss->ply > maxQueryPly || !dbClient.query_search(pos, db.record))
		return false;

	db.hit = true;
	db.value = Database::value_from_db(db.record.value, ss->ply);
	db.bound = db.record.bound();
	db.labelBound = BOUND_NONE;
	bool tryCut = true;

	switch (Database::normalize_label(db.record.label)) {
	case Database::LABEL_NULL:
		tryCut = false;
		break;
	case Database::LABEL_BLOCKMOVE:
		if (!rootNode) {
			cutValue = -VALUE_BLOCKED;
			return true;
		}
		tryCut = false;
		break;
	case Database::LABEL_WIN: // Opponent (who played to reach this position) wins -> side-to-move loses
		db.value = std::min(db.value, mated_in(MAX_PLY - 1));
		if (db.bound != BOUND_EXACT)
			db.bound = BOUND_UPPER;
		db.labelBound = BOUND_UPPER;
		break;
	case Database::LABEL_LOSE: // Opponent loses -> side-to-move wins
		db.value = std::max(db.value, mate_in(MAX_PLY - 1));
		if (db.bound != BOUND_EXACT)
			db.bound = BOUND_LOWER;
		db.labelBound = BOUND_LOWER;
		break;
	case Database::LABEL_DRAW:
		db.value = VALUE_DRAW;
		db.bound = BOUND_EXACT;
		db.labelBound = BOUND_EXACT;
		break;
	default:
		break;
	}

	if (tryCut && !rootNode) {
		const Depth dbDepth = Database::db_ply_to_depth(db.record.depth());
		// For normal (non-determined) DB evaluations, defer to a strictly deeper TT entry so
		// pre-TT database checking never overrides deeper search results, while LABEL_BLOCKMOVE
		// and determined WIN/LOSE/DRAW labels always take precedence over heuristic TT scores.
		const bool dbCut = dbDepth >= depth && dbDepth >= ttDepth &&
						   (db.value >= beta ? (db.bound & BOUND_LOWER) : (db.bound & BOUND_UPPER));
		if ((!PvNode && dbCut) || (db.labelBound == BOUND_LOWER && db.value >= beta) ||
			(db.labelBound == BOUND_UPPER && db.value <= alpha) || db.labelBound == BOUND_EXACT) {
			static_assert(MAX_PLY - 1 < DEPTH_ENTRY_OFFSET + 256, "MAX_PLY must fit in TTEntry depth");
			ttWriter.write(posKey, value_to_tt(db.value, ss->ply), ss->ttPv, db.bound,
						   db.labelBound == BOUND_EXACT ? MAX_PLY - 1 : std::min<Depth>(dbDepth, MAX_PLY - 1),
						   Square::NONE, VALUE_NONE, ttGeneration);
			cutValue = db.value;
			return true;
		}
	}
	return false;
}

void write_node(Database::DBClient& dbClient, const Database::SearchConfig& dbConfig, bool PvNode, bool rootNode,
				const Position& pos, Stack* ss, Depth depth, Value bestValue, Bound bound, Square excludedMove,
				bool partialSearch, const ProbeState& db) {
	if (excludedMove != Square::NONE || partialSearch) {
		if (ss->db_child_written() && !db.hit) {
			Database::DBRecord nullRec{};
			nullRec.label = Database::LABEL_NULL;
			if (dbClient.save(pos, nullRec, dbConfig.overwriteRule) && ss->ply > 0 && dbConfig.mandatoryParentWrite)
				(ss - 1)->set_db_child_written(true);
		}
		return;
	}

	const bool exact = PvNode && bound == BOUND_EXACT;
	const bool isWin = is_win(bestValue) && (bound & BOUND_LOWER);
	const bool isLoss = is_loss(bestValue) && (bound & BOUND_UPPER);
	bool shouldWrite = ss->db_child_written();

	if (!shouldWrite && (isWin || isLoss)) {
		const int mateStep = isWin ? std::max(1, VALUE_MATE - bestValue - ss->ply + 1)
								   : std::max(0, VALUE_MATE + bestValue - ss->ply + 1);
		if ((ss->ply <= dbConfig.mateWritePly && mateStep >= dbConfig.mateWriteMinStep) || db.hit)
			shouldWrite = true;
	} else if (!shouldWrite) {
		if ((rootNode && depth >= dbConfig.writeMinDepth) ||
			(ss->ply <= dbConfig.writePly && depth >= dbConfig.writeMinDepth &&
			 std::abs(bestValue) <= dbConfig.writeValueRange &&
			 (exact || bound == BOUND_UPPER || bound == BOUND_LOWER))) {
			shouldWrite = true;
		}
	}

	if (shouldWrite) {
		Database::DBRecord newRec;
		// Upgrade LABEL_NULL placeholders to LABEL_NONE when persisting a real evaluation so
		// save_stream() preserves value, depth, and bound instead of writing a 0-byte null record.
		newRec.label = isWin	? Database::LABEL_LOSE
					   : isLoss ? Database::LABEL_WIN
					   : (db.hit && !db.record.is_null() && !Database::is_determined_label(db.record.label))
						   ? db.record.label
						   : Database::LABEL_NONE;
		newRec.value = Database::value_to_db(bestValue, ss->ply);
		newRec.set_depth_bound(Database::depth_to_db_ply(depth), bound);
		if (dbClient.save(pos, newRec, dbConfig.overwriteRule) && ss->ply > 0 && dbConfig.mandatoryParentWrite)
			(ss - 1)->set_db_child_written(true);
	}
}

void adjust_pv_value(bool PvNode, Value alpha, Value beta, Depth depth, Square bestMove, Stack* ss,
					 const ProbeState& db, Value& bestValue, Bound& bound) {
	if (db.labelBound == BOUND_LOWER) {
		if (db.value > bestValue) {
			bestValue = db.value;
			bound = (bestValue >= beta || db.bound != BOUND_EXACT || !PvNode) ? BOUND_LOWER : BOUND_EXACT;
		}
	} else if (db.labelBound == BOUND_UPPER) {
		if (db.value < bestValue) {
			bestValue = db.value;
			bound = (bestValue <= alpha || db.bound != BOUND_EXACT || !PvNode) ? BOUND_UPPER : BOUND_EXACT;
		}
	} else if (db.labelBound == BOUND_EXACT) {
		bestValue = db.value;
		bound = bestValue >= beta ? BOUND_LOWER : (bestValue <= alpha ? BOUND_UPPER : BOUND_EXACT);
	} else if (PvNode && !db.record.is_null() && bestMove != Square::NONE && !is_decisive(bestValue)) {
		const int dbFullPly = db.record.depth();
		const int curFullPly = (int(depth) + 1) / 2;
		if ((db.bound == BOUND_EXACT || (db.bound == BOUND_LOWER && db.value >= beta) ||
			 (db.bound == BOUND_UPPER && db.value <= alpha)) &&
			dbFullPly > std::max<int>(curFullPly, ss->dbValueDepth) &&
			db.value > bestValue - (dbFullPly - curFullPly) * 10) {
			bestValue = db.value;
			bound = db.bound;
			ss->dbValueDepth = static_cast<int16_t>(std::min<int>(dbFullPly, INT16_MAX));
		}
	}
}

void mark_blocked_root_move(RootMove& rm) {
	rm.score = rm.uciScore = rm.previousScore = -VALUE_INFINITE;
	rm.scoreLowerbound = rm.scoreUpperbound = false;
	rm.dbBlocked = true;
	if (!rm.pv.empty())
		rm.pv.resize(1);
}

void truncate_blocked_multipv(std::vector<RootMove>& rootMoves, size_t pvIdx, size_t pvLast, size_t& multiPV,
							  size_t& activeMultiPV) {
	for (size_t k = pvIdx; k < pvLast; ++k)
		mark_blocked_root_move(rootMoves[k]);
	multiPV = pvIdx;
	activeMultiPV = multiPV;
}

Value finalize_all_blocked_node(bool rootNode, size_t pvIdx, int selDepth, std::vector<RootMove>& rootMoves) {
	if (rootNode && pvIdx == 0) {
		RootMove& rm = rootMoves[0];
		rm.score = rm.uciScore = rm.averageScore = VALUE_DRAW;
		rm.selDepth = selDepth;
		rm.scoreLowerbound = rm.scoreUpperbound = false;
		if (!rm.pv.empty())
			rm.pv.resize(1);
		return VALUE_DRAW;
	}
	return -VALUE_BLOCKED;
}

void reconcile_blocked_root_moves(const std::vector<Worker*>& workers) {
	std::vector<Square> blockedRoots;
	for (const Worker* w : workers) {
		if (!w)
			continue;
		for (const RootMove& rm : w->rootMoves) {
			if (rm.dbBlocked && !rm.pv.empty() &&
				std::find(blockedRoots.begin(), blockedRoots.end(), rm.pv[0]) == blockedRoots.end())
				blockedRoots.push_back(rm.pv[0]);
		}
	}
	if (blockedRoots.empty())
		return;

	for (Worker* w : workers) {
		if (!w || w->rootMoves.empty())
			continue;
		auto& rms = w->rootMoves;
		for (RootMove& rm : rms) {
			if (!rm.pv.empty() && std::find(blockedRoots.begin(), blockedRoots.end(), rm.pv[0]) != blockedRoots.end())
				rm.dbBlocked = true;
		}
		const bool hasUnblocked = std::any_of(rms.begin(), rms.end(), [](const RootMove& rm) { return !rm.dbBlocked; });
		if (hasUnblocked) {
			for (RootMove& rm : rms) {
				if (rm.dbBlocked)
					mark_blocked_root_move(rm);
			}
			std::stable_sort(rms.begin(), rms.end());
			const size_t unblockedCnt = static_cast<size_t>(
				std::count_if(rms.begin(), rms.end(), [](const RootMove& rm) { return !rm.dbBlocked; }));
			if (w->activeMultiPV > unblockedCnt)
				w->activeMultiPV = unblockedCnt;
			w->completedRootScore = rms[0].score != -VALUE_INFINITE ? rms[0].score : VALUE_NONE;
		} else {
			for (size_t i = 0; i < rms.size(); ++i) {
				RootMove& rm = rms[i];
				rm.scoreLowerbound = rm.scoreUpperbound = false;
				if (!rm.pv.empty())
					rm.pv.resize(1);
				if (i == 0) {
					rm.score = rm.uciScore = rm.averageScore = rm.previousScore = VALUE_DRAW;
				} else {
					rm.score = rm.uciScore = rm.previousScore = -VALUE_INFINITE;
				}
			}
			w->completedRootScore = VALUE_DRAW;
			w->activeMultiPV = 1;
			w->rootAllBlockedByDb = true;
		}
	}
}

bool should_republish_reconciled_root_pv(bool isMainBestThread, Square preBest, Value preScore, size_t preMultiPV,
										 const std::vector<RootMove>& postRootMoves, size_t postMultiPV) {
	return isMainBestThread && !postRootMoves.empty() && !postRootMoves[0].pv.empty() &&
		   (postRootMoves[0].pv[0] != preBest || postRootMoves[0].score != preScore || postMultiPV != preMultiPV);
}

} // namespace DbSearch
