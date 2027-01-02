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

#ifndef SEARCH
#define SEARCH

#include "common.h"
#include "db/database.h"
#include "db/db_search.h"
#include "history.h"
#include "move.h"
#include "position.h"
#include "search_params.h"
#include "time_management.h"

#include <cstring>

#include <array>
#include <atomic>
#include <climits>
#include <functional>
#include <map>

enum NType { NonPV, PV, Root };

class TranspositionTable;
class ThreadPool;
class Options;

// Keep per-ply search state compact (24 B vs 1,032 B previously) by storing
// per-ply PV buffers in a separate caller-owned table (`pvTable`). Keeping
// `ss - 2 .. ss + 1` within two cache lines avoids cache thrashing across deep
// forced-four chains and regular alpha-beta recursion.
struct Stack {
	Square* pv = nullptr;
	Value staticEval;
	Square excludedMove = Square::NONE;
	int16_t ply;
	int16_t dbValueDepth = INT16_MIN;
	FType moveFT[2];
	bool ttPv;
	uint8_t dbFlags = 0; // bit 0: child DB written, bit 1: LABEL_BLOCKMOVE skipped

	static constexpr uint8_t DB_FLAG_CHILD_WRITTEN = 1u << 0;
	static constexpr uint8_t DB_FLAG_BLOCK_SKIPPED = 1u << 1;

	bool db_child_written() const {
		return (dbFlags & DB_FLAG_CHILD_WRITTEN) != 0;
	}
	void set_db_child_written(bool v) {
		dbFlags = v ? static_cast<uint8_t>(dbFlags | DB_FLAG_CHILD_WRITTEN)
					: static_cast<uint8_t>(dbFlags & ~DB_FLAG_CHILD_WRITTEN);
	}
	bool db_block_skipped() const {
		return (dbFlags & DB_FLAG_BLOCK_SKIPPED) != 0;
	}
	void set_db_block_skipped(bool v) {
		dbFlags = v ? static_cast<uint8_t>(dbFlags | DB_FLAG_BLOCK_SKIPPED)
					: static_cast<uint8_t>(dbFlags & ~DB_FLAG_BLOCK_SKIPPED);
	}
};
static_assert(sizeof(Stack) <= 24, "Keep Stack compact so adjacent search plies share cache lines");

// RootMove struct is used for moves at the root of the tree. For each root move
// we store a score and a PV (really a refutation in the case of moves which
// fail low). Score is normally set at -VALUE_INFINITE for all non-pv moves.
struct RootMove {
	uint64_t effort = 0;
	Value score = -VALUE_INFINITE;
	Value previousScore = -VALUE_INFINITE;
	Value averageScore = -VALUE_INFINITE;
	Value balanceAvg = -VALUE_INFINITE;
	int64_t meanSquaredScore = -int64_t(VALUE_INFINITE) * VALUE_INFINITE;
	Value uciScore = -VALUE_INFINITE;
	bool scoreLowerbound = false;
	bool scoreUpperbound = false;
	bool swap = false;
	bool dbBlocked = false;
	bool balancePair = false;
	uint8_t dbTier = 1; // 3 = LABEL_WIN, 2 = evaluated/draw, 1 = unknown (default), 0 = LABEL_LOSE
	int selDepth = 0;
	std::vector<Square> pv;

	explicit RootMove(Square sq) : pv(1, sq) {}
	bool operator==(const Square& m) const {
		return pv[0] == m;
	}
	// Sort unblocked moves ahead of DB-blocked moves, then descending by score / previousScore.
	bool operator<(const RootMove& m) const {
		if (dbBlocked != m.dbBlocked)
			return !dbBlocked;
		return m.score != score ? m.score < score : m.previousScore < previousScore;
	}
};

// LimitsType struct stores information sent by the caller about the analysis required.
struct LimitsType {
	std::vector<Square> searchmoves;
	TimePoint time[2], inc[2], startTime, movetime;
	size_t nodes;
	int depth;
	int nodestime;
	bool swap1;
	bool swapable;
	// When true, searchmoves is a candidate-range filter that may add legal empty
	// squares outside genRootMove()'s local candidate box (wide ranges: square4 /
	// full board). Without this flag searchmoves only narrows the native root set.
	bool extendSearchmoves;
	// Meter/Rapfi-compatible balance search: 1 = balance one move, 2 = balance pair.
	int balanceMode;
	int balanceBias;
	// Accuracy-first offline analysis: keep searching for the whole budget and do
	// not stop early on a proven win (Meter INFO DEEP_ANALYSIS).
	bool bookInstant;
	bool deepAnalysis;
	// Strong evaluation root vision: add Box4 U Line5 candidates around every stone.
	bool wideVision;

	// Initialize every counter explicitly.
	LimitsType() {
		startTime = time[P1] = time[P2] = inc[P1] = inc[P2] = movetime = TimePoint(0);
		nodes = 0;
		depth = 0;
		nodestime = 0;
		swap1 = false;
		swapable = false;
		extendSearchmoves = false;
		balanceMode = 0;
		balanceBias = 0;
		bookInstant = false;
		deepAnalysis = false;
		wideVision = false;
	}

	bool use_time_management() const {
		return time[P1] || time[P2];
	}
};

struct SharedState {
	const Options& options;
	ThreadPool& threads;
	TranspositionTable& tt;
	Database::YXDBStorage* db = nullptr;

	SharedState(const Options& options, ThreadPool& threads, TranspositionTable& tt,
				Database::YXDBStorage* db = nullptr)
		: options(options), threads(threads), tt(tt), db(db) {}
};

struct InfoShort {
	int depth;
	Value score;
};

struct InfoFull : InfoShort {
	int selDepth;
	size_t multiPV;
	std::string_view bound;
	size_t timeMs;
	size_t nodes;
	size_t nps;
	std::vector<Square> pv;
	bool completedIteration = false; // true only for a fully finished iterative-deepening layer
	bool forcePublish = false;       // terminal/override result must bypass analysis throttles
};

struct InfoIteration {
	int depth;
	Square currmove;
	size_t currmovenumber;
};

class Worker;

class ISearchManager {
  public:
	virtual ~ISearchManager() {}
	virtual void check_time(Worker&) = 0;
};

// SearchManager manages the search from the main thread. It is responsible for
// keeping track of the time, and storing data strictly related to the main thread.
class SearchManager final : public ISearchManager {
  public:
	using UpdateShort = std::function<void(const InfoShort&)>;
	using UpdateFull = std::function<void(const InfoFull&)>;
	using UpdateIter = std::function<void(const InfoIteration&)>;
	using UpdateBestmove = std::function<void(const std::vector<RootMove>&)>;

	struct UpdateContext {
		UpdateShort onUpdateNoMoves;
		UpdateFull onUpdateFull;
		UpdateIter onIter;
		UpdateBestmove onBestmove;
	};

	TimeManagement tm;
	int callsCnt;

	Value bestPreviousScore;
	Value bestPreviousAverageScore;
	Piece bestPreviousSide = Empty;
	double previousTimeReduction = 1.0;
	std::vector<Square> previousRootMoves;

	size_t id;

	const UpdateContext& updates;

	SearchManager(const UpdateContext& updateContext) : updates(updateContext) {}

	void check_time(Worker& worker) override;

	void pv(const Worker& worker, const ThreadPool& threads, const TranspositionTable& tt, Depth depth,
			size_t maxMultiPV = 0, Depth secondaryDepth = 0, bool completedIteration = false,
			bool forcePublish = false) const;
};

class NullSearchManager : public ISearchManager {
  public:
	void check_time(Worker&) override {}
};

// Correction history (grafted from the experimental engine: Pikafish / Stockfish 17+ lineage):
// running average of (search value - static eval) indexed by a coarse threat-profile bucket and
// by the opponent's last move crossed with earlier moves at distances 2/4/6.
struct CorrectionHistory {
	static constexpr int SQ_NB = 15 * 15;
	static constexpr int BUCKET_NB = 512;
	static constexpr int LIMIT = 16384;
	static constexpr int CV_SCALE = 131072;

	int16_t cont[SQ_NB][SQ_NB];
	int16_t bucket[BUCKET_NB];

	void clear() {
		std::memset(cont, 0, sizeof(cont));
		std::memset(bucket, 0, sizeof(bucket));
	}
};

class Worker {

	Depth pick_next_depth(int lastDepth);

	void iterative_deepening();
	void balance_iterative_deepening();
	// Rapfi-style balance root dispatch (BALANCE_TWO iterates first moves, inner Root search over pairs).
	Value search_balance_root(Position& pos, Stack* ss, Value alpha, Value beta, SearchDepth depth, bool cutNode);

	// This is the main search function, templated on `UseDb` so all DB hooks
	// compile out to zero instructions when no opening database is active.
	template <bool UseDb> Value search(NType, Position&, Stack*, Value, Value, SearchDepth, bool cutNode);
	Value search(NType nt, Position& pos, Stack* ss, Value alpha, Value beta, SearchDepth depth, bool cutNode) {
		return dbSearchActive ? search<true>(nt, pos, ss, alpha, beta, depth, cutNode)
							  : search<false>(nt, pos, ss, alpha, beta, depth, cutNode);
	}

	// This is the qsearch function, which is called by the main search
	Value qsearch(NType, Position&, Stack*, Value, Value);

	// Pointer to the search manager, only allowed to be called by the main thread
	SearchManager* main_manager() const {
		assert(threadIdx == 0);
		return static_cast<SearchManager*>(manager.get());
	}

	TimePoint elapsed_time() const;

	LimitsType limits;

	size_t pvIdx = 0, pvLast = 0;
	std::atomic<uint64_t> nodes, bestMoveChanges;
	uint64_t qnodes = 0;
	uint64_t localNodeAllowance = 0;
	uint64_t nodeBatchSize = 1;
	int selDepth;

	// Only the owning Worker thread mutates `nodes`; other threads only read it
	// via `ThreadPool::nodes_searched()`. Using relaxed load+store instead of
	// `fetch_add` avoids atomic RMW (`lock add` / `ldadd` / `i64.atomic.rmw.add`)
	// on every searched node while remaining race-free under C++20.
	uint64_t increment_nodes() {
		const uint64_t next = nodes.load(std::memory_order_relaxed) + 1;
		nodes.store(next, std::memory_order_relaxed);
		return next;
	}

	bool try_consume_node_budget();

	SearchParams params;
	Position rootPos;
	std::vector<RootMove> rootMoves;
	std::vector<int> balance2Index;
	std::vector<uint8_t> balance2First;
	Depth rootDepth = 0;
	std::atomic<Depth> completedDepth{0};
	Value completedRootScore = VALUE_NONE;
	bool rolledBackBestPv = false;
	bool iterSingularRoot = false;
	bool rootAllBlockedByDb = false;
	bool rootFilteredByDb = false;
	bool rootHasDbFallbackMoves = false;
	bool dbSearchActive = false;
	uint16_t dbMaxStones = 0;
	size_t activeMultiPV = 0;
	Value rootDelta;

	size_t threadIdx;

	// The main thread has a SearchManager, the others have a NullSearchManager
	std::unique_ptr<ISearchManager> manager;

	const Options& options;
	ThreadPool& threads;
	TranspositionTable& tt;

	friend class ThreadPool;
	friend class SearchManager;
	friend class EngineTestAccess;
	friend bool DbSearch::promote_winning_move(const DbSearch::RootPlan&, size_t, Worker&, Depth&);
	friend void DbSearch::reconcile_blocked_root_moves(const std::vector<Worker*>&);

  public:
	Worker(SharedState&, std::unique_ptr<ISearchManager>, size_t);

	// Called at instantiation to initialize reductions tables.
	// Reset histories, usually before a new game.
	void clear();

	// Called when the program receives the UCI 'go' command.
	// It searches from the root position and outputs the "bestmove".
	void start_searching();

	bool is_mainthread() const {
		return threadIdx == 0;
	}

	MainHistory mainHistory;
	CounterMoveHistory counterMoveHistory;
	ContinuationHistory cont1History;
	ContinuationHistory cont2History;
	MainPolicyCache policyCache;
	bool disablePolicyCache = false;
	CorrectionHistory corrHistory;
	Database::DBClient dbClient;
	Database::SearchConfig dbConfig;
};

uint64_t compute_mt_node_batch_size(size_t nodeLimit, size_t threadCount);

int compute_check_time_interval(int nodesTime, size_t threadCount);

float compute_history_lmr_delta_ply(int threatHist, int quietHist, SearchDepth depth);

SearchDepth compute_lmr_reduction(SearchDepth depth, int moveCount, SearchDepth baseReduction, bool applyPolicyLmr,
								  int moveScore, bool ttPv, bool cutNode, bool improving, bool givesThreat,
								  const SearchParams& params, float extraPlyDelta = 0.0f, float pvDeltaPly = 0.0f);

bool should_apply_policy_lmr(bool moveFromPicker, bool mpHasPolicyScore, SearchDepth depth, int moveCount,
							 bool rootNode, int opT5, SearchDepth newDepth);

bool should_policy_prune(bool moveFromPicker, bool mpHasPolicyScore, int opT5, SearchDepth depth, int moveScore,
						 const SearchParams& params);

SearchDepth useless_defend_lmr_bonus(bool applyPolicyLmr, bool blockReductionAndLmp, int opT, FType oppMoveThreat,
									 Square lastOppMove, Square move, Depth bonus = 2);

SearchDepth compute_pv_tt_lag_reduction(bool rootNode, bool pvNode, SearchDepth depth, bool ttHit, Square ttMove,
										SearchDepth ttDepth);

SearchDepth compute_lmr_research_depth(SearchDepth newDepth, Value value, Value bestValue, int deeperBase = 45,
									   int deeperSlope = 2);

struct SingularDecision {
	SearchDepth extension = 0.0f;
	bool multiCut = false;
};

SingularDecision compute_singular_decision(Value singularValue, Value singularBeta, Value ttValue, Value beta,
										   bool pvNode, bool allowDoubleExt, int doubleExtMargin = 50);

SearchDepth near_b4_ttmove_extension(bool useNnue, bool rootNode, int opT5, bool isTtMove, int ply, Depth rootDepth,
									 bool isThreat, FType moveThreat, Square prevUsMove, Square move);

int compute_rfp_margin(SearchDepth depth, bool improving, bool hasTtMove, const SearchParams& params);

struct PreviousSearchContext {
	Value previousScore = VALUE_INFINITE;
	Value previousAverageScore = VALUE_INFINITE;
	double previousTimeReduction = 1.0;
};

PreviousSearchContext resolve_previous_search_context(const Position& currentPos,
													  const std::vector<Square>& previousMoves, Piece previousSide,
													  Value previousScore, Value previousAverageScore,
													  double previousTimeReduction);

bool can_tt_cutoff(bool pvNode, SearchDepth ttDepth, SearchDepth depth, Value ttValue, Value beta, Bound ttBound);

SearchDepth compute_history_bonus_depth(SearchDepth depth, Value bestValue, Value beta, int highFailMargin = 100);

int select_tt_cutoff_history_bucket(bool isThreat, FType ttFT);

Square select_search_tt_move(bool rootNode, Depth completedDepth, size_t pvIdx, size_t pvLast, bool ttHit,
							 Square probedTtMove, const std::vector<RootMove>& rootMoves);

bool should_stop_singular_root(bool clockOnlyMode, size_t multiPV, size_t rootMoveCount, Depth doneDepth,
							   Depth firstSingularDepth, Value bestScore);

void complete_pv_from_tt(const Position& rootPos, const TranspositionTable& tt, std::vector<Square>& pv);

struct CompletedBestRootState {
	std::vector<Square> pv{Square::NONE};
	Value score = -VALUE_INFINITE;
	Value uciScore = -VALUE_INFINITE;
	Value averageScore = -VALUE_INFINITE;
	int selDepth = 0;
	bool scoreLowerbound = false;
	bool scoreUpperbound = false;
};

bool reconcile_iteration_best_pv(std::vector<RootMove>& rootMoves, bool abortedSearch, bool searchStopped,
								 int rootDepth, CompletedBestRootState& lastBest, int& lastBestMoveDepth);

using DbSearch::reconcile_blocked_root_moves;
using DbSearch::should_republish_reconciled_root_pv;

#endif
