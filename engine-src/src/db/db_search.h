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

#ifndef DB_SEARCH_H
#define DB_SEARCH_H

#include "common.h"
#include "db/database.h"

#include <cstddef>
#include <cstdint>
#include <vector>

class Options;
class Position;
class Worker;
struct LimitsType;
struct RootMove;
struct Stack;
struct TTWriter;

// Compile-time zero-overhead YXDB search plugin.
//
// When no database is active (or a readonly database has been passed in move count),
// `Worker::search<false>` elides all `if constexpr (UseDb)` hooks at compile time
// with zero stack-frame or branch overhead. All root planning, move filtering,
// iteration-1 4-tier ordering, node probing, PV adjustment, auto-recording, and
// multi-thread blocked-root reconciliation live in this dedicated module.
namespace DbSearch {

// Zero-sized placeholder used in `Worker::search<false>` so no DB state is allocated on stack.
struct EmptyState {};

struct ProbeState {
	Database::DBSearchRecord record{};
	Value value = VALUE_NONE;
	Bound bound = BOUND_NONE;
	Bound labelBound = BOUND_NONE;
	bool hit = false;
};

inline bool has_determined_label(const ProbeState& db) {
	return db.labelBound != BOUND_NONE;
}
constexpr bool has_determined_label(EmptyState) {
	return false;
}

enum class QSearchProbeAction : uint8_t {
	Miss = 0,
	ReturnValue = 1,
	ClampWin = 2,
	ClampLose = 3,
};

struct QSearchProbeResult {
	QSearchProbeAction action = QSearchProbeAction::Miss;
	Value value = VALUE_NONE;
};

struct RootFilterResult {
	bool allBlocked = false;
	bool filtered = false;
	bool hasFallbackMoves = false;
};

struct InstantMove {
	bool active = false;
	bool swap = false;
	Square move = Square::NONE;
	Value value = VALUE_NONE;
	Depth depth = 1;
	std::vector<Square> pv;
};

struct RootPlan {
	InstantMove instant{};
	bool keepSwap1 = false;
	Depth swapDepth = 0;
	Square winMove = Square::NONE;
	Value winValue = -VALUE_INFINITE;
	Depth winDepth = 0;
	bool offCandidateWin = false;
	bool reordered = false;
};

enum class CursorStep : uint8_t {
	EmitMove = 0,
	UsePicker = 1,
	Done = 2,
};

// Root-only iteration-1 cursor enforcing custom DB fallback candidates, full 4-tier
// ordering (tier 3/2 ahead of MovePicker tier 1), and tier-0 LABEL_LOSE deferral.
class RootMoveCursor {
	const std::vector<RootMove>* rootMoves_ = nullptr;
	size_t pvLast_ = 0;
	size_t customIdx_ = 0;
	Square ttMove_ = Square::NONE;
	bool customMode_ = false;
	bool customTtSent_ = false;
	bool deferLose_ = false;
	bool drainingDeferred_ = false;
	std::vector<Square> priorityMoves_;
	size_t priorityIdx_ = 0;
	std::vector<Square> deferredLoseMoves_;
	size_t deferredIdx_ = 0;

  public:
	void init(const Position& pos, const std::vector<RootMove>& rootMoves, size_t pvIdx, size_t pvLast,
			  Depth completedDepth, bool hasDbFallbackMoves, Square ttMove);

	CursorStep next_pre_picker(Square& outMove);
	bool start_deferred_lose(Square& outMove);
	bool was_priority_move(Square sq) const;
	bool maybe_defer_lose(Square sq, uint8_t dbTier);
};

// Synchronize Database* UCI options into a Worker's SearchConfig snapshot.
void refresh_config(const Options& options, Database::SearchConfig& cfg);

// Expand root candidate mask with evaluated non-local DB children (e.g. Swap1 far-corner refutations).
void expand_root_candidates(Database::YXDBStorage* db, Position& pos);

// Filter root LABEL_BLOCKMOVE candidates and populate quiet-board DB fallbacks when all default moves are blocked.
RootFilterResult filter_root_moves(Database::YXDBStorage* db, const Position& pos, const LimitsType& limits,
								   std::vector<RootMove>& rootMoves);

// Pre-search root DB planner: ply-1 Swap1 decision, LABEL_FORCEMOVE, LABEL_WIN tracking,
// 4-tier root move sorting, and DatabaseBookMinDepth verified book play.
RootPlan plan_root_search(Database::DBClient& dbClient, const Database::SearchConfig& dbConfig, uint16_t dbMaxStones,
						  const Position& rootPos, const LimitsType& limits, int multiPV,
						  std::vector<RootMove>& rootMoves);

// Promote a trusted root DB winning move if search did not already find a mate (Rapfi contract).
bool promote_winning_move(const RootPlan& plan, size_t reqMultiPV, Worker& bestWorker, Depth& prePromoteDoneDepth);

// Leaf / depth <= 0 DB probe before qsearch().
QSearchProbeResult probe_qsearch(Database::DBClient& dbClient, const Position& pos, int ply, Value terminalCheck);

// Shallow-ply pre-TT DB probe and cutoff decision.
bool probe_node(Database::DBClient& dbClient, const Database::SearchConfig& dbConfig, Depth rootDepth, bool PvNode,
				bool rootNode, const Position& pos, Stack* ss, Value alpha, Value beta, Depth depth, Depth ttDepth,
				Key posKey, TTWriter& ttWriter, uint8_t ttGeneration, ProbeState& db, Value& cutValue);

// Auto-record search results into a writable DB (and LABEL_NULL parent links).
void write_node(Database::DBClient& dbClient, const Database::SearchConfig& dbConfig, bool PvNode, bool rootNode,
				const Position& pos, Stack* ss, Depth depth, Value bestValue, Bound bound, Square excludedMove,
				bool partialSearch, const ProbeState& db);

// Adjust PV / determined-label scores from DB metadata without overriding search mates.
void adjust_pv_value(bool PvNode, Value alpha, Value beta, Depth depth, Square bestMove, Stack* ss,
					 const ProbeState& db, Value& bestValue, Bound& bound);

// Mark a single root move recursively blocked by LABEL_BLOCKMOVE.
void mark_blocked_root_move(RootMove& rm);

// Truncate remaining MultiPV lines when every remaining candidate in [pvIdx, pvLast) is DB-blocked.
void truncate_blocked_multipv(std::vector<RootMove>& rootMoves, size_t pvIdx, size_t pvLast, size_t& multiPV,
							  size_t& activeMultiPV);

// Finalize a node where every legal move was blocked by LABEL_BLOCKMOVE.
Value finalize_all_blocked_node(bool rootNode, size_t pvIdx, int selDepth, std::vector<RootMove>& rootMoves);

// Synchronize recursively DB-blocked root moves across all worker threads after search finishes.
void reconcile_blocked_root_moves(const std::vector<Worker*>& workers);

// Check whether main-thread reconciliation changed the published best move / score / MultiPV count.
bool should_republish_reconciled_root_pv(bool isMainBestThread, Square preBest, Value preScore, size_t preMultiPV,
										 const std::vector<RootMove>& postRootMoves, size_t postMultiPV);

} // namespace DbSearch

#endif // DB_SEARCH_H
