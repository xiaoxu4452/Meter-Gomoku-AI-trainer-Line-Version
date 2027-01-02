// SPDX-License-Identifier: GPL-3.0-only
//
// Copyright (C) 2024-2026 Momoku contributors
//
// This file is part of Momoku.

#include "engine.h"
#include "misc.h"
#include "move.h"
#include "nnue.h"
#include "nnue/network.h"
#include "opening.h"
#include "rule.h"
#include "time_management.h"
#include "tt.h"
#include <future>
#include <tuple>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

class EngineTestAccess {
  public:
	static TimePoint search_time_budget(TimePoint turnLimit) {
		return Engine::search_time_budget(turnLimit);
	}

	static Value qsearch(Engine& engine, const std::vector<Square>& moves, Value alpha, Value beta, NType nodeType = PV,
						 bool clearSearch = true) {
		if (clearSearch)
			engine.search_clear();

		Value result = VALUE_NONE;
		engine.threads.run_on_thread(0, [&] {
			Position position(RULE_BOARD_SIZE, true, engine.rule());
			for (Square move : moves)
				position.make_move(move);

			constexpr int STACK_PREFIX = 7;
			constexpr int STACK_SUFFIX = 2;
			std::array<Stack, MAX_PLY + STACK_PREFIX + STACK_SUFFIX> stack{};
			std::array<std::array<Square, MAX_PLY + 1>, MAX_PLY + STACK_SUFFIX> pvTable{};
			Stack* ss = stack.data() + STACK_PREFIX;
			for (int ply = 0; ply <= MAX_PLY + 1; ++ply) {
				(ss + ply)->ply = ply;
				(ss + ply)->pv = pvTable[ply].data();
			}

			Worker* worker = engine.threads.main_thread()->worker.get();
			worker->qnodes = 0;
			worker->params = SearchParams{};
			engine.threads.stop = false;
			engine.threads.abortedSearch = false;
			result = worker->qsearch(nodeType, position, ss, alpha, beta);
			testData[qn] = worker->qnodes;
		});
		engine.threads.wait_on_thread(0);
		return result;
	}

	static bool qsearch_aborts_when_time_expired(Engine& engine, const std::vector<Square>& moves) {
		engine.search_clear();

		bool stopped = false;
		engine.threads.run_on_thread(0, [&] {
			Position position(RULE_BOARD_SIZE, true, engine.rule());
			for (Square move : moves)
				position.make_move(move);

			constexpr int STACK_PREFIX = 7;
			constexpr int STACK_SUFFIX = 2;
			std::array<Stack, MAX_PLY + STACK_PREFIX + STACK_SUFFIX> stack{};
			std::array<std::array<Square, MAX_PLY + 1>, MAX_PLY + STACK_SUFFIX> pvTable{};
			Stack* ss = stack.data() + STACK_PREFIX;
			for (int ply = 0; ply <= MAX_PLY + 1; ++ply) {
				(ss + ply)->ply = ply;
				(ss + ply)->pv = pvTable[ply].data();
			}

			Worker* worker = engine.threads.main_thread()->worker.get();
			worker->qnodes = 0;
			worker->params = SearchParams{};
			worker->limits = LimitsType{};
			worker->limits.movetime = 1;
			worker->limits.startTime = now() - 100;
			worker->completedDepth = 1;
			worker->main_manager()->tm.init(worker->limits, position.side_to_move(), worker->params,
											position.cntMove());
			worker->main_manager()->callsCnt = 1;
			engine.threads.stop = false;
			engine.threads.abortedSearch = false;

			const Value value = worker->qsearch(NonPV, position, ss, 0, 1);
			stopped = value == VALUE_ZERO && worker->qnodes == 1 && engine.threads.stop.load() &&
					  engine.threads.abortedSearch.load();
			engine.threads.stop = false;
			engine.threads.abortedSearch = false;
		});
		engine.threads.wait_on_thread(0);
		return stopped;
	}

	static std::pair<Value, uint64_t> non_pv_search(Engine& engine, const std::vector<Square>& moves, Value alpha,
													Value beta, Depth depth, bool cutNode = false) {
		engine.search_clear();

		Value result = VALUE_NONE;
		uint64_t nodes = 0;
		engine.threads.run_on_thread(0, [&] {
			Position position(RULE_BOARD_SIZE, true, engine.rule());
			for (Square move : moves)
				position.make_move(move);

			constexpr int STACK_PREFIX = 7;
			constexpr int STACK_SUFFIX = 2;
			std::array<Stack, MAX_PLY + STACK_PREFIX + STACK_SUFFIX> stack{};
			std::array<std::array<Square, MAX_PLY + 1>, MAX_PLY + STACK_SUFFIX> pvTable{};
			Stack* ss = stack.data() + STACK_PREFIX;
			for (int ply = 0; ply <= MAX_PLY + 1; ++ply) {
				(ss + ply)->ply = ply;
				(ss + ply)->pv = pvTable[ply].data();
			}

			Worker* worker = engine.threads.main_thread()->worker.get();
			worker->nodes = 0;
			worker->qnodes = 0;
			worker->params = SearchParams{};
			worker->limits = LimitsType{};
			worker->main_manager()->callsCnt = 512;
			engine.threads.stop = false;
			engine.threads.abortedSearch = false;
			result = worker->search(NonPV, position, ss + 1, alpha, beta, depth, cutNode);
			nodes = worker->nodes.load(std::memory_order_relaxed);
		});
		engine.threads.wait_on_thread(0);
		return {result, nodes};
	}

	static Value search_and_read_tt_eval(Engine& engine, const std::vector<Square>& moves, Value parentEval,
										 Depth depth) {
		engine.search_clear();
		Value storedEval = VALUE_ZERO;
		engine.threads.run_on_thread(0, [&] {
			Position position(RULE_BOARD_SIZE, true, engine.rule());
			for (Square move : moves)
				position.make_move(move);

			constexpr int STACK_PREFIX = 7;
			constexpr int STACK_SUFFIX = 2;
			std::array<Stack, MAX_PLY + STACK_PREFIX + STACK_SUFFIX> stack{};
			std::array<std::array<Square, MAX_PLY + 1>, MAX_PLY + STACK_SUFFIX> pvTable{};
			Stack* ss = stack.data() + STACK_PREFIX;
			for (int ply = 0; ply <= MAX_PLY + 1; ++ply) {
				(ss + ply)->ply = ply;
				(ss + ply)->pv = pvTable[ply].data();
			}
			ss->staticEval = parentEval;

			Worker* worker = engine.threads.main_thread()->worker.get();
			worker->params = SearchParams{};
			worker->limits = LimitsType{};
			worker->main_manager()->callsCnt = 512;
			engine.threads.stop = false;
			engine.threads.abortedSearch = false;
			(void)worker->search(NonPV, position, ss + 1, -1, 0, depth, false);

			auto [hit, data, writer] = engine.tt.probe(position.key());
			(void)writer;
			storedEval = hit ? data.eval : VALUE_ZERO;
		});
		engine.threads.wait_on_thread(0);
		return storedEval;
	}

	static bool tt_hits(Engine& engine, Key key) {
		auto [hit, data, writer] = engine.tt.probe(key);
		(void)data;
		(void)writer;
		return hit;
	}

	static std::pair<bool, TTData> probe_tt_readonly(Engine& engine, Key key) {
		return engine.tt.probe_readonly(key);
	}

	static void write_tt(Engine& engine, Key key, Value value, Bound bound, int depth, Square move) {
		auto [hit, data, writer] = engine.tt.probe(key);
		(void)hit;
		(void)data;
		writer.write(key, value, true, bound, depth, move, value, engine.tt.generation());
	}

	static std::pair<Square, bool> run_swap1_zero_node_stop(Engine& engine, const std::vector<Square>& moves) {
		engine.search_clear();
		Square best = Square::NONE;
		bool swapped = false;
		engine.threads.run_on_thread(0, [&] {
			Position pos(RULE_BOARD_SIZE, !Nnue::enabled());
			for (Square sq : moves)
				pos.make_move(sq);
			Opening::expandSwap1Candidates(pos, moves);

			Worker* worker = engine.threads.main_thread()->worker.get();
			worker->limits = LimitsType{};
			worker->limits.swap1 = true;
			worker->limits.swapable = true;
			worker->params = SearchParams{};
			worker->nodes = worker->bestMoveChanges = 0;
			worker->qnodes = 0;
			worker->rootDepth = worker->completedDepth = 0;
			worker->completedRootScore = VALUE_NONE;
			worker->rootMoves.clear();
			for (Square m : genRootMove(pos))
				worker->rootMoves.emplace_back(m);
			worker->rootPos = pos;

			// Simulate an immediate `stop` arriving before iteration 1 searches any node.
			engine.threads.stop = true;
			engine.threads.abortedSearch = true;
			worker->start_searching();

			if (!worker->rootMoves.empty() && !worker->rootMoves.front().pv.empty()) {
				best = worker->rootMoves.front().pv.front();
				swapped = worker->rootMoves.front().swap;
			}
		});
		engine.threads.wait_on_thread(0);
		return {best, swapped};
	}

	struct PreviousState {
		Value score = VALUE_INFINITE;
		Value avgScore = VALUE_INFINITE;
		Piece side = Empty;
		double timeReduction = 1.0;
		std::vector<Square> moves;
	};

	static PreviousState previous_search_state(Engine& engine) {
		const SearchManager* sm = engine.threads.main_manager();
		return {sm->bestPreviousScore, sm->bestPreviousAverageScore, sm->bestPreviousSide, sm->previousTimeReduction,
				sm->previousRootMoves};
	}

	static bool run_swap1_aborted_aspiration_fallback(Engine& engine, const std::vector<Square>& moves,
													  Depth completedDepth, Value completedScore, Value abortedScore) {
		engine.search_clear();
		bool swapped = false;
		engine.threads.run_on_thread(0, [&] {
			Position pos(RULE_BOARD_SIZE, !Nnue::enabled());
			for (Square sq : moves)
				pos.make_move(sq);
			Opening::expandSwap1Candidates(pos, moves);

			Worker* worker = engine.threads.main_thread()->worker.get();
			worker->limits = LimitsType{};
			worker->limits.swap1 = true;
			worker->limits.swapable = true;
			worker->params = SearchParams{};
			worker->nodes = worker->bestMoveChanges = 0;
			worker->qnodes = 0;
			worker->rootDepth = completedDepth + 1;
			worker->completedDepth = completedDepth;
			worker->completedRootScore = completedScore;
			worker->rootMoves.clear();
			for (Square m : genRootMove(pos))
				worker->rootMoves.emplace_back(m);
			worker->rootMoves.front().score = abortedScore;
			worker->rootMoves.front().uciScore = abortedScore;
			worker->rootMoves.front().scoreUpperbound = abortedScore < completedScore;
			worker->rootMoves.front().scoreLowerbound = abortedScore > completedScore;
			worker->rootPos = pos;

			// Pre-stop so iterative_deepening() does not overwrite the simulated aborted state.
			engine.threads.stop = true;
			engine.threads.abortedSearch = true;
			worker->start_searching();
			swapped = worker->rootMoves.front().swap;
		});
		engine.threads.wait_on_thread(0);
		return swapped;
	}

	static InfoFull publish_root_move_pv(Engine& engine, const RootMove& rm, Depth depth) {
		engine.search_clear();
		InfoFull captured{};
		auto prevCallback = std::move(engine.updateContext.onUpdateFull);
		engine.set_on_update_full([&](const InfoFull& info) { captured = info; });
		engine.threads.run_on_thread(0, [&] {
			Worker* worker = engine.threads.main_thread()->worker.get();
			worker->pvIdx = 0;
			worker->completedDepth = depth;
			worker->rootMoves.assign(1, rm);
			worker->main_manager()->pv(*worker, engine.threads, engine.tt, depth);
		});
		engine.threads.wait_on_thread(0);
		engine.updateContext.onUpdateFull = std::move(prevCallback);
		return captured;
	}

	static size_t select_best_thread_id_many(Engine& engine,
											 const std::vector<std::pair<RootMove, Depth>>& candidates) {
		engine.set_options("Threads", candidates.size());
		engine.search_clear();
		size_t selected = 0;
		engine.threads.run_on_thread(0, [&] {
			size_t idx = 0;
			for (auto&& th : engine.threads) {
				Worker* w = th->worker.get();
				w->rootMoves.assign(1, candidates[idx].first);
				w->completedDepth.store(candidates[idx].second, std::memory_order_relaxed);
				++idx;
			}
			selected = engine.threads.get_best_thread()->id();
		});
		engine.threads.wait_on_thread(0);
		engine.set_options("Threads", 1);
		return selected;
	}

	static size_t select_best_thread_id(Engine& engine, const RootMove& mainRm, Depth mainCompletedDepth,
										const RootMove& helperRm, Depth helperCompletedDepth) {
		engine.set_options("Threads", 2);
		engine.search_clear();
		size_t selected = 0;
		engine.threads.run_on_thread(0, [&] {
			auto it = engine.threads.begin();
			Worker* w0 = (*it)->worker.get();
			++it;
			Worker* w1 = (*it)->worker.get();
			w0->rootMoves.assign(1, mainRm);
			w0->completedDepth = mainCompletedDepth;
			w1->rootMoves.assign(1, helperRm);
			w1->completedDepth = helperCompletedDepth;
			selected = engine.threads.get_best_thread()->id();
		});
		engine.threads.wait_on_thread(0);
		engine.set_options("Threads", 1);
		return selected;
	}

	struct PublishedThreadSelection {
		size_t publishedPvLen = 0;
		size_t rawMainPvLen = 0;
		size_t selectedThreadId = 0;
	};

	static PublishedThreadSelection publish_and_select_best_thread(Engine& engine, const std::vector<Square>& moves,
																   const RootMove& mainRm, Depth mainDepth,
																   const RootMove& helperRm, Depth helperDepth) {
		engine.set_options("Threads", 2);
		engine.search_clear();
		PublishedThreadSelection out{};
		auto prevCallback = std::move(engine.updateContext.onUpdateFull);
		engine.set_on_update_full([&](const InfoFull& info) { out.publishedPvLen = info.pv.size(); });
		engine.threads.run_on_thread(0, [&] {
			Position pos(RULE_BOARD_SIZE, !Nnue::enabled());
			for (Square sq : moves)
				pos.make_move(sq);

			auto it = engine.threads.begin();
			Worker* w0 = (*it)->worker.get();
			++it;
			Worker* w1 = (*it)->worker.get();
			w0->rootPos = pos;
			w0->pvIdx = 0;
			w0->rootMoves.assign(1, mainRm);
			w0->completedDepth = mainDepth;
			w1->rootPos = pos;
			w1->pvIdx = 0;
			w1->rootMoves.assign(1, helperRm);
			w1->completedDepth = helperDepth;

			w0->main_manager()->pv(*w0, engine.threads, engine.tt, mainDepth);
			out.rawMainPvLen = w0->rootMoves[0].pv.size();
			out.selectedThreadId = engine.threads.get_best_thread()->id();
		});
		engine.threads.wait_on_thread(0);
		engine.updateContext.onUpdateFull = std::move(prevCallback);
		engine.set_options("Threads", 1);
		return out;
	}

	struct ReadonlyProbeResult {
		bool placedInSample = false;
		int hashfullAfterNewSearch = -1;
		bool roHit = false;
		Square roMove = Square::NONE;
		Value roValue = VALUE_NONE;
		int hashfullAfterReadonly = -1;
		bool rwHit = false;
		int hashfullAfterMutating = -1;
	};

	static ReadonlyProbeResult check_probe_readonly_generation(Engine& engine) {
		engine.search_clear();
		TranspositionTable& tt = engine.tt;
		ReadonlyProbeResult res{};
		std::vector<Key> sampledKeys;
		const uint8_t oldGen = tt.generation();
		for (uint64_t k = 1; k < 1000000; ++k) {
			auto [hit, data, writer] = tt.probe(k);
			(void)hit;
			(void)data;
			writer.write(k, 42, true, BOUND_EXACT, 8, Square(7, 7), 42, oldGen);
			sampledKeys.push_back(k);
			if (tt.hashfull(0) > 0)
				break;
		}
		if (tt.hashfull(0) == 0)
			return res;
		res.placedInSample = true;

		tt.new_search();
		res.hashfullAfterNewSearch = tt.hashfull(0);

		res.roHit = true;
		for (Key k : sampledKeys) {
			const auto [roHit, roData] = tt.probe_readonly(k);
			if (!roHit || roData.move != Square(7, 7) || roData.value != 42)
				res.roHit = false;
			res.roMove = roData.move;
			res.roValue = roData.value;
		}
		res.hashfullAfterReadonly = tt.hashfull(0);

		res.rwHit = true;
		for (Key k : sampledKeys) {
			const auto [rwHit, rwData, rwWriter] = tt.probe(k);
			(void)rwData;
			(void)rwWriter;
			if (!rwHit)
				res.rwHit = false;
		}
		res.hashfullAfterMutating = tt.hashfull(0);
		return res;
	}

	static std::pair<Square, PreviousState>
	run_unscored_aborted_start_searching(Engine& engine, const std::vector<Square>& moves, const RootMove& rootMove) {
		engine.search_clear();
		Square best = Square::NONE;
		engine.threads.run_on_thread(0, [&] {
			Position pos(RULE_BOARD_SIZE, !Nnue::enabled());
			for (Square sq : moves)
				pos.make_move(sq);
			Worker* worker = engine.threads.main_thread()->worker.get();
			// Seed prior cross-move state to verify an unscored abort clears it instead of leaking -VALUE_INFINITE.
			worker->main_manager()->bestPreviousScore = 123;
			worker->main_manager()->bestPreviousAverageScore = 120;
			worker->main_manager()->bestPreviousSide = pos.side_to_move();
			worker->main_manager()->previousRootMoves = moves;
			worker->main_manager()->previousTimeReduction = 1.25;

			worker->limits = LimitsType{};
			worker->params = SearchParams{};
			worker->nodes = worker->bestMoveChanges = 0;
			worker->qnodes = 0;
			worker->rootDepth = 1;
			worker->completedDepth = 0;
			worker->completedRootScore = VALUE_NONE;
			worker->rolledBackBestPv = false;
			worker->rootMoves.assign(1, rootMove);
			worker->rootPos = pos;

			engine.threads.stop = true;
			engine.threads.abortedSearch = true;
			worker->start_searching();
			if (!worker->rootMoves.empty() && !worker->rootMoves.front().pv.empty())
				best = worker->rootMoves.front().pv.front();
		});
		engine.threads.wait_on_thread(0);
		return {best, previous_search_state(engine)};
	}

	static InfoFull run_main_thread_rolled_back_start_searching(Engine& engine, const std::vector<Square>& moves,
																const RootMove& restoredRootMove,
																Depth completedDepth) {
		engine.search_clear();
		InfoFull published{};
		bool gotInfo = false;
		auto prevCallback = std::move(engine.updateContext.onUpdateFull);
		engine.set_on_update_full([&](const InfoFull& info) {
			published = info;
			gotInfo = true;
		});
		engine.threads.run_on_thread(0, [&] {
			Position pos(RULE_BOARD_SIZE, !Nnue::enabled());
			for (Square sq : moves)
				pos.make_move(sq);
			Worker* worker = engine.threads.main_thread()->worker.get();
			worker->limits = LimitsType{};
			worker->params = SearchParams{};
			worker->nodes = worker->bestMoveChanges = 0;
			worker->qnodes = 0;
			worker->pvIdx = 0;
			worker->rootDepth = completedDepth + 1;
			worker->completedDepth = completedDepth;
			worker->completedRootScore = restoredRootMove.score;
			worker->rolledBackBestPv = true;
			worker->rootMoves.assign(1, restoredRootMove);
			worker->rootPos = pos;

			engine.threads.stop = true;
			engine.threads.abortedSearch = true;
			worker->start_searching();
		});
		engine.threads.wait_on_thread(0);
		engine.updateContext.onUpdateFull = std::move(prevCallback);
		if (!gotInfo)
			published.depth = -1;
		return published;
	}

	static std::vector<InfoFull> run_multipv_rolled_back_start_searching(Engine& engine,
																		 const std::vector<Square>& moves,
																		 const std::vector<RootMove>& rootMoves,
																		 Depth completedDepth) {
		engine.set_options("MultiPV", rootMoves.size());
		engine.search_clear();
		std::vector<InfoFull> published;
		auto prevCallback = std::move(engine.updateContext.onUpdateFull);
		engine.set_on_update_full([&](const InfoFull& info) { published.push_back(info); });
		engine.threads.run_on_thread(0, [&] {
			Position pos(RULE_BOARD_SIZE, !Nnue::enabled());
			for (Square sq : moves)
				pos.make_move(sq);
			Worker* worker = engine.threads.main_thread()->worker.get();
			worker->limits = LimitsType{};
			worker->params = SearchParams{};
			worker->nodes = worker->bestMoveChanges = 0;
			worker->qnodes = 0;
			worker->pvIdx = 0;
			worker->rootDepth = completedDepth + 1;
			worker->completedDepth = completedDepth;
			worker->completedRootScore = rootMoves.front().score;
			worker->rolledBackBestPv = true;
			worker->rootMoves = rootMoves;
			worker->rootPos = pos;

			engine.threads.stop = true;
			engine.threads.abortedSearch = true;
			worker->start_searching();
		});
		engine.threads.wait_on_thread(0);
		engine.updateContext.onUpdateFull = std::move(prevCallback);
		engine.set_options("MultiPV", 1);
		return published;
	}
};

namespace {

constexpr std::size_t TEST_HASH_BYTES = 16ULL * 1024ULL * 1024ULL;

void check(bool condition, std::string_view message) {
	if (!condition)
		throw std::runtime_error(std::string(message));
}

void test_nnue_branch_and_sparse_policy(const char* path) {
	std::string error;
	check(Nnue::load(path, error), error);
	const std::vector<std::vector<int>> branches{{}, {0}, {0, 224, 112, 1}, {0, 224, 111}, {14, 210}, {}, {14}};
	const std::array<Square, 4> candidates{Square(13, 14), Square(8, 0), Square(0, 1), Square(8, 0)};
	std::array<Square, 225> cells;
	for (int i = 0; i < 225; ++i)
		cells[i] = Square(i % 15, i / 15);
	for (const auto& moves : branches) {
		Position position(RULE_BOARD_SIZE);
		for (int cell : moves)
			position.make_move(cells[cell]);
		std::array<float, 4> sparse;
		std::array<float, 3> actualWdl;
		Nnue::evaluatePolicy(position, candidates.data(), candidates.size(), sparse.data());
		int actual = Nnue::evaluate(position, actualWdl.data());
		// A fresh thread owns a fresh evaluator, providing an independent full replay.
		auto expected = std::async(std::launch::async, [&] {
							std::array<float, 225> dense;
							std::array<float, 3> wdl;
							int value = Nnue::evaluate(position, wdl.data());
							Nnue::evaluatePolicy(position, cells.data(), cells.size(), dense.data());
							return std::make_tuple(value, wdl, dense);
						}).get();
		check(actual == std::get<0>(expected) && actualWdl == std::get<1>(expected),
			  "incremental NNUE differs from fresh replay");
		for (size_t i = 0; i < candidates.size(); ++i) {
			int cell = candidates[i].y() * RULE_BOARD_SIZE + candidates[i].x();
			check(sparse[i] == std::get<2>(expected)[cell], "sparse NNUE policy score or order differs");
		}
	}
}

std::string square_name(Square square) {
	return std::to_string(square.x()) + ',' + std::to_string(square.y());
}

std::set<int> move_set(const std::vector<Square>& moves) {
	std::set<int> result;
	for (Square move : moves)
		result.insert(move._sq);
	return result;
}

void play(Position& position, const std::vector<Square>& moves) {
	for (Square move : moves)
		position.make_move(move);
}

void test_search_time_budget_reserves_protocol_margin() {
	check(EngineTestAccess::search_time_budget(0) == 0, "unlimited search acquired a deadline");
	check(EngineTestAccess::search_time_budget(1) == 1, "one-millisecond search lost its only millisecond");
	check(EngineTestAccess::search_time_budget(20) == 19, "short search reserve is not scaled down");
	check(EngineTestAccess::search_time_budget(100) == 95, "100 ms search reserve is not five percent");
	check(EngineTestAccess::search_time_budget(1'000) == 970, "1000 ms search does not reserve 30 ms");
	check(EngineTestAccess::search_time_budget(10'000) == 9'970, "long search reserve exceeds 30 ms");
}

void test_position_key_transposition() {
	// The two sequences reach the same coloured board and side-to-move through
	// different independent move orders. This is the minimum Zobrist/TT
	// transposition contract, not merely a make/undo round trip.
	const std::vector<Square> first{
		Square(7, 7),
		Square(8, 8),
		Square(7, 8),
		Square(8, 7),
	};
	const std::vector<Square> second{
		Square(7, 8),
		Square(8, 7),
		Square(7, 7),
		Square(8, 8),
	};

	Position left(RULE_BOARD_SIZE);
	Position right(RULE_BOARD_SIZE);
	play(left, first);
	play(right, second);

	check(left.side_to_move() == right.side_to_move(), "transposed positions disagree on side to move");
	check(left.key() == right.key(), "Zobrist key depends on move order");
	check(left.st().valueP1 == right.st().valueP1, "incremental evaluation depends on move order");
	for (int type = 0; type < FTYPE_NUM; ++type)
		for (int side = P1; side < SIDE_NUM; ++side)
			check(left.st().cntT[type][side] == right.st().cntT[type][side], "threat count depends on move order");

	check(move_set(genRootMove(left)) == move_set(genRootMove(right)), "root candidate set depends on move order");
}

void test_transposition_table_probe_and_cluster() {
	TranspositionTable table;
	table.resize(TEST_HASH_BYTES);
	check(table.size_bytes() == TEST_HASH_BYTES, "TT size_bytes mismatch after resize");
	table.clear();

	constexpr Key key = 0xA1B2C3D4E5F6BEEFULL;
	auto [initialHit, initialData, initialWriter] = table.probe(key);
	check(!initialHit, "empty TT unexpectedly reports a hit");
	check(initialData.move == Square::NONE && initialData.value == VALUE_NONE, "empty TT returned non-empty data");

	initialWriter.write(key, 137, true, BOUND_EXACT, 9, Square(7, 7), -21, table.generation());
	auto [writtenHit, writtenData, unusedWriter] = table.probe(key);
	check(writtenHit, "TT misses immediately after write");
	check(writtenData.move == Square(7, 7), "TT move differs after write");
	check(writtenData.value == 137 && writtenData.eval == -21 && writtenData.depth == 9,
		  "TT score fields differ after write");
	check(writtenData.bound == BOUND_EXACT && writtenData.is_pv, "TT bound/PV fields differ after write");

	// A shallow non-exact replacement for the same key must keep the deeper
	// entry's score data while still refreshing an available move.
	unusedWriter.write(key, 71, false, BOUND_LOWER, 1, Square(6, 6), 99, table.generation());
	auto [preservedHit, preservedData, preservedWriter] = table.probe(key);
	check(preservedHit && preservedData.move == Square(6, 6), "TT shallow same-key write did not refresh the move");
	check(preservedData.value == 137 && preservedData.eval == -21 && preservedData.depth == 9 &&
			  preservedData.bound == BOUND_EXACT && preservedData.is_pv,
		  "TT shallow same-key write overwrote a deeper exact entry");

	// Exact entries take precedence even when they are shallower.
	preservedWriter.write(key, 42, false, BOUND_EXACT, 2, Square(5, 5), 7, table.generation());
	auto [exactHit, exactData, exactWriter] = table.probe(key);
	check(exactHit && exactData.move == Square(5, 5) && exactData.value == 42 && exactData.eval == 7 &&
			  exactData.depth == 2 && exactData.bound == BOUND_EXACT && !exactData.is_pv,
		  "TT exact same-key write did not replace the entry");

	// A one-bucket table makes the collision/replacement contract fully
	// deterministic, without a probabilistic key search against a 16 MiB TT.
	// The TT bucket deliberately uses a single 64-byte cache line in tt.cpp.
	TranspositionTable collisionTable;
	collisionTable.resize(64);
	const std::array<Key, 6> keys{
		0x1111111111110001ULL, 0x2222222222220002ULL, 0x3333333333330003ULL,
		0x4444444444440004ULL, 0x5555555555550005ULL, 0x6666666666660006ULL,
	};

	// Refill the five slots with strictly increasing depths. The shallowest key
	// must be the deterministic victim of the next collision.
	const std::array<int, 5> depths{5, 10, 15, 20, 25};
	for (std::size_t index = 0; index < depths.size(); ++index) {
		auto [hit, data, writer] = collisionTable.probe(keys[index]);
		check(!hit, "fresh key in TT collision fixture unexpectedly hits");
		writer.write(keys[index], Value(200 + index), false, BOUND_LOWER, depths[index],
					 Square(int(index), int(index + 1)), Value(-30 - int(index)), collisionTable.generation());
	}

	auto [replacementHit, replacementData, replacementWriter] = collisionTable.probe(keys[5]);
	check(!replacementHit, "sixth key in a full TT bucket unexpectedly hits");
	replacementWriter.write(keys[5], 303, false, BOUND_LOWER, 30, Square(5, 6), -33, collisionTable.generation());

	auto [evictedHit, evictedData, evictedWriter] = collisionTable.probe(keys[0]);
	check(!evictedHit, "TT collision did not evict the shallowest same-age entry");
	for (std::size_t index = 1; index < keys.size(); ++index) {
		auto [hit, data, writer] = collisionTable.probe(keys[index]);
		check(hit, "TT cluster lost a freshly written entry");
	}

	collisionTable.new_search();
	auto [agedHit, agedData, agedWriter] = collisionTable.probe(keys[5]);
	check(agedHit && agedData.move == Square(5, 6), "TT generation advance erased a live entry");

	table.clear();
	auto [clearedHit, clearedData, clearedWriter] = table.probe(key);
	check(!clearedHit, "TT clear did not remove entry");
}

struct SearchResult {
	bool gotBestmove = false;
	bool noMoves = false;
	bool swap = false;
	Square bestMove = Square::NONE;
	Value score = VALUE_NONE;
	Value noMoveScore = VALUE_NONE;
	uint64_t nodes = 0;
	std::vector<Square> pv;
	std::string finalBound;
	bool gotInfo = false;
	int lastInfoDepth = 0;
	Value lastInfoScore = VALUE_NONE;
	std::string lastInfoBound;
	std::vector<Square> lastInfoPv;
	int lastMultiPv2Depth = 0;
	int maxMultiPv2Depth = 0;
};

class SearchHarness {
	std::mutex mutex;
	SearchResult result;
	Engine engine;

	void reset_result() {
		std::lock_guard lock(mutex);
		result = {};
	}

  public:
	SearchHarness() : engine(TEST_HASH_BYTES) {
		engine.set_on_update_no_moves([this](const InfoShort& info) {
			std::lock_guard lock(mutex);
			result.noMoves = true;
			result.noMoveScore = info.score;
			result.score = info.score;
		});
		engine.set_on_update_full([this](const InfoFull& info) {
			std::lock_guard lock(mutex);
			if (info.multiPV == 2) {
				result.lastMultiPv2Depth = info.depth;
				result.maxMultiPv2Depth = std::max(result.maxMultiPv2Depth, info.depth);
				return;
			}
			if (info.multiPV != 1)
				return;
			result.score = info.score;
			result.gotInfo = true;
			result.lastInfoDepth = info.depth;
			result.lastInfoScore = info.score;
			result.lastInfoBound = std::string(info.bound);
			result.lastInfoPv = info.pv;
		});
		engine.set_on_iter([](const InfoIteration&) {});
		engine.set_on_bestmove([this](const std::vector<RootMove>& rootMoves) {
			std::lock_guard lock(mutex);
			result.gotBestmove = true;
			if (!rootMoves.empty() && !rootMoves.front().pv.empty()) {
				const RootMove& rm = rootMoves.front();
				result.bestMove = rm.pv.front();
				result.swap = rm.swap;
				result.score = rm.uciScore;
				result.pv = rm.pv;
				result.finalBound = rm.scoreLowerbound ? "lowerbound" : (rm.scoreUpperbound ? "upperbound" : "");
			}
		});

		check(engine.set_options("Threads", 1), "failed to set single-thread search");
		check(engine.set_options("timeout_turn", 0), "failed to disable time limit for search tests");
	}

	void configure(const std::string& name, size_t value) {
		check(engine.set_options(name, value), "invalid test option: " + name);
	}

	void clear() {
		engine.search_clear();
	}

	Value qsearch(const std::vector<Square>& moves, Value alpha, Value beta) {
		return EngineTestAccess::qsearch(engine, moves, alpha, beta);
	}

	Engine& raw_engine() {
		return engine;
	}

	SearchResult run(const std::vector<Square>& moves, std::size_t nodeLimit, bool clearBeforeSearch) {
		if (clearBeforeSearch)
			clear();
		reset_result();
		check(engine.set_options("nodes_limit", nodeLimit), "failed to set test node limit");
		engine.go(RULE_BOARD_SIZE, moves);
		engine.wait_for_search_finished();

		std::lock_guard lock(mutex);
		SearchResult snapshot = result;
		snapshot.nodes = engine.nodes_searched();
		return snapshot;
	}

	SearchResult run_clock(const std::vector<Square>& moves, TimePoint btime, TimePoint wtime, TimePoint binc,
						   TimePoint winc, bool clearBeforeSearch, TimePoint movetime = 0) {
		if (clearBeforeSearch)
			clear();
		reset_result();
		check(engine.set_options("nodes_limit", 0), "failed to clear test node limit");
		check(engine.set_options("timeout_turn", movetime), "failed to set timeout_turn");
		check(engine.set_options("clock_p1", btime), "failed to set clock_p1");
		check(engine.set_options("clock_p2", wtime), "failed to set clock_p2");
		check(engine.set_options("inc_p1", binc), "failed to set inc_p1");
		check(engine.set_options("inc_p2", winc), "failed to set inc_p2");
		engine.go(RULE_BOARD_SIZE, moves);
		engine.wait_for_search_finished();
		check(engine.set_options("timeout_turn", 0), "failed to reset timeout_turn");
		check(engine.set_options("clock_p1", 0), "failed to reset clock_p1");
		check(engine.set_options("clock_p2", 0), "failed to reset clock_p2");
		check(engine.set_options("inc_p1", 0), "failed to reset inc_p1");
		check(engine.set_options("inc_p2", 0), "failed to reset inc_p2");

		std::lock_guard lock(mutex);
		SearchResult snapshot = result;
		snapshot.nodes = engine.nodes_searched();
		return snapshot;
	}

	SearchResult run_depth(const std::vector<Square>& moves, Depth depthLimit, bool clearBeforeSearch) {
		if (clearBeforeSearch)
			clear();
		reset_result();
		check(engine.set_options("nodes_limit", 0), "failed to clear test node limit");
		check(engine.set_options("depth_limit", depthLimit), "failed to set test depth limit");
		engine.go(RULE_BOARD_SIZE, moves);
		engine.wait_for_search_finished();
		check(engine.set_options("depth_limit", 0), "failed to reset test depth limit");

		std::lock_guard lock(mutex);
		SearchResult snapshot = result;
		snapshot.nodes = engine.nodes_searched();
		return snapshot;
	}
};

void check_legal_bestmove(const std::vector<Square>& moves, const SearchResult& result, std::string_view context) {
	check(result.gotBestmove, std::string(context) + ": engine did not report bestmove");
	check(!result.noMoves, std::string(context) + ": engine unexpectedly reported no moves");
	Position position(RULE_BOARD_SIZE);
	play(position, moves);
	check(!position.notin(result.bestMove) && position[result.bestMove] == Empty,
		  std::string(context) + ": illegal bestmove " + square_name(result.bestMove));
	check(result.nodes > 0, std::string(context) + ": search did not visit a node");
	check(!result.pv.empty() && result.pv.front() == result.bestMove,
		  std::string(context) + ": bestmove and PV head differ");

	Position pvPosition(RULE_BOARD_SIZE);
	play(pvPosition, moves);
	for (std::size_t index = 0; index < result.pv.size(); ++index) {
		const Square move = result.pv[index];
		check(move != Square::NONE && !pvPosition.notin(move) && pvPosition[move] == Empty,
			  std::string(context) + ": PV contains an illegal move " + square_name(move) + " at ply " +
				  std::to_string(index));
		pvPosition.make_move(move);
	}
}

bool contains_move(const std::vector<Square>& moves, Square target) {
	return std::find(moves.begin(), moves.end(), target) != moves.end();
}

void test_t5_priority_matrix(SearchHarness& harness) {
	const std::vector<Square> ownWin{
		Square(0, 7), Square(14, 0), Square(1, 7), Square(14, 2),
		Square(2, 7), Square(12, 0), Square(3, 7), Square(12, 2),
	};
	const SearchResult ownWinResult = harness.run(ownWin, 256, true);
	check_legal_bestmove(ownWin, ownWinResult, "own T5");
	check(ownWinResult.bestMove == Square(4, 7), "own T5 was not played immediately");

	const std::vector<Square> singleDefense{
		Square(0, 7), Square(14, 0), Square(1, 7), Square(14, 1), Square(2, 7), Square(14, 2), Square(3, 7),
	};
	const SearchResult singleDefenseResult = harness.run(singleDefense, 256, true);
	check_legal_bestmove(singleDefense, singleDefenseResult, "single opponent T5");
	check(singleDefenseResult.bestMove == Square(4, 7), "single opponent T5 was not blocked");

	const std::vector<Square> doubleThreat{
		Square(3, 7), Square(0, 0), Square(4, 7), Square(0, 1), Square(5, 7), Square(0, 2), Square(6, 7),
	};
	const SearchResult doubleThreatResult = harness.run(doubleThreat, 256, true);
	check_legal_bestmove(doubleThreat, doubleThreatResult, "double opponent T5");
	check(doubleThreatResult.bestMove == Square(2, 7) || doubleThreatResult.bestMove == Square(7, 7),
		  "double opponent T5 returned a non-defense move");

	const std::vector<Square> ownWinOverDoubleThreat{
		Square(3, 7), Square(0, 0), Square(4, 7), Square(1, 0),	  Square(5, 7),
		Square(2, 0), Square(6, 7), Square(3, 0), Square(10, 10),
	};
	const SearchResult priorityResult = harness.run(ownWinOverDoubleThreat, 256, true);
	check_legal_bestmove(ownWinOverDoubleThreat, priorityResult, "own T5 over double opponent T5");
	check(priorityResult.bestMove == Square(4, 0), "own T5 did not take precedence over double opponent T5");
}

void test_forced_threat_classes(SearchHarness& harness) {
	const std::vector<Square> ownTH4{
		Square(3, 7), Square(14, 0), Square(4, 7), Square(14, 2), Square(5, 7), Square(14, 4),
	};
	Position ownTH4Position(RULE_BOARD_SIZE);
	play(ownTH4Position, ownTH4);
	check(ownTH4Position.type(P1, Square(2, 7)) == TH4 && ownTH4Position.type(P1, Square(6, 7)) == TH4,
		  "own TH4 fixture does not contain its two open-four moves");
	check(ownTH4Position.st().cntT[TH4][P1] == 2, "own TH4 fixture has an unexpected open-four count");
	const std::vector<Square> ownTH4Moves = genRootMove(ownTH4Position);
	check(move_set(ownTH4Moves) == move_set({Square(2, 7), Square(6, 7)}),
		  "own TH4 root move generation is not forced to open-four moves");
	const SearchResult ownTH4Result = harness.run(ownTH4, 1'024, true);
	check_legal_bestmove(ownTH4, ownTH4Result, "own TH4");
	check(contains_move(ownTH4Moves, ownTH4Result.bestMove), "own TH4 search did not play an open-four move");

	const std::vector<Square> blockTH4{
		Square(0, 0), Square(3, 7), Square(2, 4), Square(4, 7), Square(4, 1), Square(5, 7),
	};
	Position blockTH4Position(RULE_BOARD_SIZE);
	play(blockTH4Position, blockTH4);
	check(blockTH4Position.type(P2, Square(2, 7)) == TH4 && blockTH4Position.type(P2, Square(6, 7)) == TH4,
		  "opponent TH4 fixture does not contain its two open-four moves");
	const std::vector<Square> blockTH4Moves = genRootMove(blockTH4Position);
	check(contains_move(blockTH4Moves, Square(2, 7)) && contains_move(blockTH4Moves, Square(6, 7)),
		  "opponent TH4 root move generation omitted an open-four block");
	for (Square move : blockTH4Moves)
		check(blockTH4Position.type(P1, move) >= T4 || blockTH4Position.type(P2, move) >= T4,
			  "opponent TH4 root move generation admitted a non-forcing move");
	const SearchResult blockTH4Result = harness.run(blockTH4, 1'024, true);
	check_legal_bestmove(blockTH4, blockTH4Result, "opponent TH4");
	check(blockTH4Position.type(P1, blockTH4Result.bestMove) >= T4 ||
			  blockTH4Position.type(P2, blockTH4Result.bestMove) >= T4,
		  "opponent TH4 search did not choose a forcing response");

	const std::vector<Square> doubleTH3{
		Square(6, 7), Square(0, 0), Square(8, 7), Square(2, 4), Square(7, 6), Square(4, 1), Square(7, 8), Square(6, 5),
	};
	Position doubleTH3Position(RULE_BOARD_SIZE);
	play(doubleTH3Position, doubleTH3);
	const Square centre(7, 7);
	check(doubleTH3Position.type(P1, centre) == TDH3, "double-three fixture centre is not TDH3");
	check(doubleTH3Position.st().cntT[TDH3][P1] >= 1, "double-three fixture has no TDH3 threat");
	check(contains_move(genRootMove(doubleTH3Position), centre),
		  "double-three move is missing from root move generation");
	const SearchResult doubleTH3Result = harness.run(doubleTH3, 2'048, true);
	check_legal_bestmove(doubleTH3, doubleTH3Result, "double TH3");
	check(doubleTH3Result.bestMove == centre,
		  "double-three search did not play the TDH3 move; got " + square_name(doubleTH3Result.bestMove));

	const std::vector<Square> t4h3{
		Square(4, 7), Square(3, 7), Square(5, 7), Square(0, 0), Square(6, 7),
		Square(2, 4), Square(7, 6), Square(4, 1), Square(7, 8), Square(6, 5),
	};
	Position t4h3Position(RULE_BOARD_SIZE);
	play(t4h3Position, t4h3);
	check(t4h3Position.type(P1, centre) == T4H3, "four-three fixture centre is not T4H3");
	check(t4h3Position.st().cntT[T4H3][P1] >= 1, "four-three fixture has no T4H3 threat");
	check(contains_move(genRootMove(t4h3Position), centre), "four-three move is missing from root move generation");
	const SearchResult t4h3Result = harness.run(t4h3, 2'048, true);
	check_legal_bestmove(t4h3, t4h3Result, "T4H3");
	check(t4h3Result.bestMove == centre,
		  "four-three search did not play the T4H3 move; got " + square_name(t4h3Result.bestMove));

	const std::vector<Square> defendT4H3{
		Square(3, 7), Square(4, 7), Square(0, 0), Square(5, 7), Square(2, 4),
		Square(6, 7), Square(4, 1), Square(7, 6), Square(6, 5), Square(7, 8),
	};
	Position defendT4H3Position(RULE_BOARD_SIZE);
	play(defendT4H3Position, defendT4H3);
	const std::vector<Square> defences{centre, Square(8, 7), Square(7, 5), Square(7, 9)};
	check(defendT4H3Position.type(P2, centre) == T4H3, "opponent four-three fixture centre is not T4H3");
	check(move_set(genRootMove(defendT4H3Position)) == move_set(defences),
		  "opponent four-three root generation did not produce exact defences");
	const SearchResult defendT4H3Result = harness.run(defendT4H3, 4'096, true);
	check_legal_bestmove(defendT4H3, defendT4H3Result, "opponent T4H3 defence");
	check(std::find(defences.begin(), defences.end(), defendT4H3Result.bestMove) != defences.end(),
		  "opponent four-three search played a non-defence move " + square_name(defendT4H3Result.bestMove));
}

void test_full_board_terminal_result(SearchHarness& harness) {
	std::vector<Square> fullBoard;
	fullBoard.reserve(RULE_BOARD_SIZE * RULE_BOARD_SIZE);
	for (int x = 0; x < RULE_BOARD_SIZE; ++x)
		for (int y = 0; y < RULE_BOARD_SIZE; ++y)
			fullBoard.emplace_back(x, y);

	Position position(RULE_BOARD_SIZE);
	play(position, fullBoard);
	check(position.full(), "full-board fixture is not full");
	check(genRootMove(position).empty(), "full board generated a root move");

	const SearchResult result = harness.run(fullBoard, 64, true);
	check(result.gotBestmove && result.noMoves, "full board did not report the no-move terminal state");
	check(result.bestMove == Square::NONE && result.pv == std::vector<Square>{Square::NONE},
		  "full board reported a non-empty best move");
	check(result.noMoveScore == VALUE_DRAW && result.score == VALUE_DRAW, "full board was not scored as a draw");
	check(result.nodes == 0, "full-board terminal state unexpectedly searched nodes");
}

void test_qsearch_terminal_and_forcing_paths(SearchHarness& harness) {
	const std::vector<Square> quietMidgame{
		Square(7, 7), Square(8, 8), Square(6, 7), Square(8, 7), Square(7, 6),
		Square(9, 8), Square(6, 6), Square(9, 7), Square(7, 8), Square(8, 6),
	};
	std::fill(std::begin(testData), std::end(testData), size_t(0));
	const Value standPat = harness.qsearch(quietMidgame, -VALUE_INFINITE, -VALUE_MATE);
	check(standPat >= -VALUE_MATE, "qsearch stand-pat failed to clear beta");
	check(testData[qn] == 1, "qsearch stand-pat unexpectedly searched a forcing move");

	const std::vector<Square> ownTH4{
		Square(3, 7), Square(14, 0), Square(4, 7), Square(14, 2), Square(5, 7), Square(14, 4),
	};
	std::fill(std::begin(testData), std::end(testData), size_t(0));
	check(harness.qsearch(ownTH4, -VALUE_INFINITE, VALUE_INFINITE) == mate_in(2),
		  "qsearch did not recognise an own TH4 forced win");
	check(testData[qn] == 1, "qsearch TH4 terminal node recursed unexpectedly");

	const std::vector<Square> doubleTH3{
		Square(6, 7), Square(0, 0), Square(8, 7), Square(2, 4), Square(7, 6), Square(4, 1), Square(7, 8), Square(6, 5),
	};
	std::fill(std::begin(testData), std::end(testData), size_t(0));
	check(harness.qsearch(doubleTH3, -VALUE_INFINITE, VALUE_INFINITE) == mate_in(4),
		  "qsearch did not recognise a TDH3 forced win");
	check(testData[qn] == 1, "qsearch TDH3 terminal node recursed unexpectedly");

	const std::vector<Square> singleDefense{
		Square(0, 7), Square(14, 0), Square(1, 7), Square(14, 1), Square(2, 7), Square(14, 2), Square(3, 7),
	};
	std::fill(std::begin(testData), std::end(testData), size_t(0));
	const Value defenseValue = harness.qsearch(singleDefense, -VALUE_INFINITE, VALUE_INFINITE);
	check(is_valid(defenseValue), "qsearch single-T5 defense returned an invalid score");
	check(testData[qn] >= 2, "qsearch did not search the required single-T5 defense");
}

void test_qsearch_nonpv_standpat_softening(SearchHarness& harness) {
	// Scattered 6-stone position with no fours or open threes (guaranteed static stand-pat).
	const std::vector<Square> quietPos{
		Square(7, 7), Square(7, 8), Square(8, 8), Square(6, 6), Square(6, 8), Square(8, 6),
	};
	Position pos(RULE_BOARD_SIZE);
	play(pos, quietPos);
	const Key key = pos.key();
	Engine& engine = harness.raw_engine();

	// Baseline PV stand-pat captures the exact un-tempered static evaluation
	// (alpha/beta stay strictly inside mate-distance bounds at ply 0).
	const Value rawEval = EngineTestAccess::qsearch(engine, quietPos, -10001, -10000, PV, true);
	check(testData[qn] == 1, "baseline PV stand-pat unexpectedly searched a child node");
	check(is_valid(rawEval) && !is_win(rawEval) && !is_loss(rawEval),
		  "quiet midgame stand-pat fixture did not produce a finite non-mate eval");

	const Value beta = rawEval - 200;
	check(!is_loss(beta), "test beta unexpectedly fell into loss mate range");
	const Value expectedSoftened = beta + (rawEval - beta) / 2;

	// 1. Cold TT NonPV stand-pat softens the returned score while storing the full lower bound in TT.
	const Value coldNonPv = EngineTestAccess::qsearch(engine, quietPos, beta - 1, beta, NonPV, true);
	check(testData[qn] == 1, "cold-TT NonPV stand-pat unexpectedly searched a child node");
	check(coldNonPv == expectedSoftened && coldNonPv >= beta && coldNonPv < rawEval,
		  "cold-TT NonPV stand-pat did not soften return value to beta + (bestValue - beta) / 2");
	const auto [ttHit, ttData] = EngineTestAccess::probe_tt_readonly(engine, key);
	check(ttHit && ttData.bound == BOUND_LOWER && ttData.depth == static_cast<SearchDepth>(DEPTH_UNSEARCHED) &&
			  ttData.value == rawEval,
		  "cold-TT NonPV stand-pat did not preserve full un-tempered lower bound in TT");

	// 2. Subsequent NonPV probe with a valid cached TT score must NOT re-soften.
	const Value warmValidNonPv = EngineTestAccess::qsearch(engine, quietPos, beta - 1, beta, NonPV, false);
	check(warmValidNonPv == rawEval, "warm-TT NonPV stand-pat with valid TT score must return full value");

	// 3. Cold TT PV stand-pat must return the full un-tempered static evaluation.
	const Value coldPv = EngineTestAccess::qsearch(engine, quietPos, beta - 1, beta, PV, true);
	check(coldPv == rawEval, "PV qsearch stand-pat must not soften return value");

	// 4. Cold TT NonPV with beta in loss mate range must bypass softening.
	const Value lossBeta = mated_in(10);
	check(is_loss(lossBeta), "mated_in(10) must satisfy is_loss");
	const Value lossGuardNonPv = EngineTestAccess::qsearch(engine, quietPos, lossBeta - 1, lossBeta, NonPV, true);
	check(lossGuardNonPv == rawEval, "NonPV stand-pat must skip softening when is_loss(beta)");

	// 5. Warm TT hit without a valid ttData.value still softens NonPV stand-pat.
	engine.search_clear();
	EngineTestAccess::write_tt(engine, key, VALUE_NONE, BOUND_NONE, DEPTH_UNSEARCHED, Square::NONE);
	const auto [seededHit, seededData] = EngineTestAccess::probe_tt_readonly(engine, key);
	check(seededHit && !is_valid(seededData.value), "seeded TT entry did not register as hit with VALUE_NONE");
	const Value warmInvalidValNonPv = EngineTestAccess::qsearch(engine, quietPos, beta - 1, beta, NonPV, false);
	check(warmInvalidValNonPv == expectedSoftened,
		  "warm-TT NonPV stand-pat with VALUE_NONE TT score must still soften");
}

void test_qsearch_respects_time_limit(SearchHarness& harness) {
	const std::vector<Square> singleDefense{
		Square(0, 7), Square(14, 0), Square(1, 7), Square(14, 1), Square(2, 7), Square(14, 2), Square(3, 7),
	};
	check(EngineTestAccess::qsearch_aborts_when_time_expired(harness.raw_engine(), singleDefense),
		  "qsearch did not invoke check_time() and abort after movetime expired");
}

void test_qsearch_four_counterthreats(SearchHarness& harness) {
	auto checkCounter = [&](const std::vector<Square>& moves, FType counter, std::string_view failure) {
		Position pos(RULE_BOARD_SIZE);
		play(pos, moves);
		const auto& count = pos.st().cntT;
		check(pos.side_to_move() == P2 && count[TDH3][P2] && !count[TH4][P2], "expected White's double three");
		check(!count[T5][P1] && !count[T5][P2] && !count[T4][P1], "unexpected five or plain counter-four");
		check(count[counter][P1] && !count[counter == TH4 ? T4H3 : TH4][P1], "expected an isolated counter type");
		// With this beta, stand pat cuts off as soon as the mate shortcut defers to search.
		const Value score = harness.qsearch(moves, -VALUE_INFINITE, -VALUE_MATE);
		check(is_valid(score) && !is_win(score), failure);
	};

	// Both ends of Black's horizontal three create a four-three.
	checkCounter(
		{{4, 4}, {2, 4}, {5, 4}, {8, 4}, {6, 4}, {9, 10}, {3, 3}, {11, 10}, {3, 5}, {10, 9}, {7, 3}, {10, 11}, {7, 5}},
		T4H3, "opposing four-three ignored by mate shortcut");

	// Each empty corner of Black's square creates two perpendicular fours.
	checkCounter({{4, 3}, {3, 2}, {4, 7}, {3, 8}, {3, 4}, {2, 3},	{7, 4}, {8, 3}, {5, 3}, {7, 2},	  {5, 7}, {7, 8},
				  {3, 5}, {2, 7}, {7, 5}, {8, 7}, {6, 3}, {10, 14}, {6, 7}, {9, 8}, {3, 6}, {13, 13}, {7, 6}},
				 TH4, "opposing double four ignored by mate shortcut");
}

void test_razoring_skips_opponent_t4h3(SearchHarness& harness) {
	// Opponent (White) holds an active T4H3 threat while opT (T5/TH4) is zero.
	// MovePicker generates dedicated T4H3 defenses, whereas qsearch does not; razoring
	// must skip this node instead of failing low via stand-pat qsearch.
	const std::vector<Square> moves{
		{3, 7}, {4, 7}, {5, 6}, {5, 7}, {2, 4}, {6, 7}, {4, 1}, {7, 6}, {6, 5}, {7, 8},
	};
	Position pos(RULE_BOARD_SIZE);
	play(pos, moves);
	const auto& count = pos.st().cntT;
	check(pos.side_to_move() == P1, "expected Black to move in T4H3 razoring regression");
	check(!count[T5][P2] && !count[TH4][P2] && count[T4H3][P2] > 0,
		  "expected opponent T4H3 without T5/TH4 in razoring regression");

	const auto [score, nodes] = EngineTestAccess::non_pv_search(harness.raw_engine(), moves, -141, -140, 1, false);
	check(nodes > 0, "razoring pruned a node with an active opponent T4H3 without searching defenses");
	check(score >= -140, "T4H3 razoring regression failed low instead of finding a defense fail-high");
}

void test_rfp_skips_opponent_t4h3(SearchHarness& harness) {
	// Opponent (White) holds dual T4H3 threats at (6,6) and (7,8) while opT (T5/TH4) is zero.
	// Deep linear RFP must skip this node instead of producing a false fail-high on a forced loss.
	const std::vector<Square> moves{
		{1, 0},	 {5, 8}, {1, 12}, {6, 3}, {2, 10},	{6, 4}, {7, 4},	  {7, 5},
		{7, 11}, {7, 6}, {9, 1},  {8, 8}, {10, 10}, {9, 9}, {13, 14}, {7, 7},
	};
	Position pos(RULE_BOARD_SIZE);
	play(pos, moves);
	const auto& count = pos.st().cntT;
	check(pos.side_to_move() == P1, "expected Black to move in T4H3 RFP regression");
	check(!count[T5][P2] && !count[TH4][P2] && count[T4H3][P2] > 0,
		  "expected opponent T4H3 without T5/TH4 in RFP regression");

	const auto [score, nodes] = EngineTestAccess::non_pv_search(harness.raw_engine(), moves, -2001, -2000, 14, false);
	check(nodes > 0, "RFP pruned a node with an active opponent T4H3 without searching defenses");
	check(is_loss(score), "T4H3 RFP regression failed to recognize forced loss");
}

void test_t4h3_defence_preserves_own_tdh3_win(SearchHarness& harness) {
	// Real-game regression: after 19:(5,6), Black threatens T4H3 at (5,7), while
	// White holds an immediate winning TDH3 at (7,4) whose forced block of Black's
	// T4 at (7,7) simultaneously creates a counter-T5 at (7,5). collectT4H3Defence
	// must include own TDH3 counter-threats so White finds the forced win instead
	// of pruning (7,4) and mis-evaluating the position as a loss.
	const std::vector<Square> moves{
		{7, 1},	 {7, 3}, {9, 4}, {10, 5}, {9, 5}, {9, 3}, {8, 3}, {6, 4},  {5, 5}, {10, 4},
		{10, 6}, {9, 6}, {8, 7}, {6, 6},  {6, 7}, {7, 6}, {9, 7}, {10, 7}, {5, 6},
	};
	Position pos(RULE_BOARD_SIZE);
	play(pos, moves);
	check(pos.side_to_move() == P2, "expected White to move in T4H3/TDH3 regression");
	check(pos.type(P1, Square(5, 7)) == T4H3, "expected Black T4H3 at (5,7)");
	check(pos.type(P2, Square(7, 4)) == TDH3, "expected White TDH3 at (7,4)");

	const SearchResult result = harness.run(moves, 4'096, true);
	check(result.bestMove == Square(7, 4), "search missed winning TDH3 counter-threat (7,4) against opponent T4H3");
	check(is_win(result.score), "search did not prove forced win on TDH3 counter-threat (7,4)");
}

void test_warm_tt_search_repeat(SearchHarness& harness) {
	const std::vector<Square> quietMidgame{
		Square(7, 7), Square(8, 8), Square(6, 7), Square(8, 7), Square(7, 6),
		Square(9, 8), Square(6, 6), Square(9, 7), Square(7, 8), Square(8, 6),
	};

	harness.clear();
	const SearchResult cold = harness.run(quietMidgame, 2'048, false);
	const SearchResult warm = harness.run(quietMidgame, 2'048, false);
	check_legal_bestmove(quietMidgame, cold, "cold TT search");
	check_legal_bestmove(quietMidgame, warm, "warm TT search");
	check(cold.bestMove == warm.bestMove, "cold and warm single-thread searches selected different best moves");
}

void test_strict_node_budget(SearchHarness& harness) {
	const std::vector<Square> moves{Square(7, 7), Square(8, 8), Square(6, 7)};
	for (size_t budget : {size_t(1), size_t(7), size_t(513), size_t(2048)}) {
		const auto first = harness.run(moves, budget, true);
		const auto second = harness.run(moves, budget, true);
		check_legal_bestmove(moves, first, "strict node budget");
		check(first.nodes <= budget, "single-thread search exceeded node budget");
		check(first.nodes == second.nodes && first.bestMove == second.bestMove,
			  "cold fixed-node search is not deterministic");
	}
}

void test_multithread_search_smoke(SearchHarness& harness) {
	// Pure contracts for multi-thread node-budget batching and nodestime check_time scaling.
	check(compute_mt_node_batch_size(0, 4) == 1, "unlimited nodes must keep batch size 1");
	check(compute_mt_node_batch_size(100'000, 1) == 1, "single-thread search must keep batch size 1");
	check(compute_mt_node_batch_size(1, 4) == 1 && compute_mt_node_batch_size(50, 4) == 1,
		  "tiny multi-thread node budgets must lease 1 node at a time");
	check(compute_mt_node_batch_size(2'048, 4) == 32 && compute_mt_node_batch_size(10'000, 4) == 156,
		  "medium multi-thread node budgets must scale chunk size with budget / (16 * threads)");
	check(compute_mt_node_batch_size(1'000'000, 16) == 256,
		  "large multi-thread node budgets must cap chunk size at 256");
	check(compute_check_time_interval(0, 1) == 512 && compute_check_time_interval(0, 16) == 512,
		  "wall-clock check_time interval must stay 512 regardless of thread count");
	check(compute_check_time_interval(450, 1) == 450, "1T nodestime check_time interval must remain exact");
	check(compute_check_time_interval(450, 4) == 112 && compute_check_time_interval(450, 16) == 28 &&
			  compute_check_time_interval(450, 32) == 16 && compute_check_time_interval(10'000, 16) == 512,
		  "multi-thread nodestime check_time interval must scale inversely with thread count and clamp to [16, 512]");

	const std::vector<Square> moves{Square(7, 7), Square(7, 8), Square(8, 7), Square(6, 7)};
	for (size_t threads : {size_t(2), size_t(4)}) {
		harness.configure("Threads", threads);
		const auto result = harness.run(moves, 2'048, true);
		check_legal_bestmove(moves, result, "multithread search");
		check(result.nodes > 0 && result.nodes <= 2'048,
			  "multi-thread fixed-node search must strictly respect node budget without overshoot");
	}

	// Strict zero-overshoot multi-thread fixed-node budgets across 1, 4000, 10000, and 16384 nodes.
	{
		harness.configure("Threads", 4);
		const auto tiny = harness.run(moves, 1, true);
		check_legal_bestmove(moves, tiny, "multithread 1-node budget");
		check(tiny.nodes == 1, "4-thread 1-node budget must search exactly 1 node");

		for (size_t budget : {size_t(4'000), size_t(10'000), size_t(16'384)}) {
			const auto result = harness.run(moves, budget, true);
			check_legal_bestmove(moves, result, "multithread batched node budget");
			check(result.nodes >= (budget * 9) / 10 && result.nodes <= budget,
				  "multi-thread batched node budget must utilize budget efficiently with zero overshoot");
		}
	}

	// Multi-thread nodestime virtual clock (movetime + clock) and MultiPV=4 concurrency smoke (exercised under TSan).
	{
		Engine& eng = harness.raw_engine();
		struct MtOptionResetGuard {
			Engine& e;
			~MtOptionResetGuard() {
				e.set_options("nodestime", 0);
				e.set_options("MultiPV", 1);
				e.set_options("timeout_turn", 0);
				e.set_options("Threads", 1);
			}
		} guard{eng};

		check(eng.set_options("Threads", 4), "set Threads=4 for nodestime/MultiPV smoke failed");
		check(eng.set_options("nodestime", 200), "set nodestime=200 for MT smoke failed");
		// Independent movetime virtual-clock check: 50ms * 200 nodes/ms = 10,000 target nodes.
		const SearchResult ntMt = harness.run_clock(moves, 0, 0, 0, 0, true, 50);
		check_legal_bestmove(moves, ntMt, "multithread nodestime movetime");
		check(ntMt.nodes > 0 && ntMt.nodes <= 16'000,
			  "multithread nodestime=200 movetime=50ms must stop tightly around 10,000 virtual nodes");

		const SearchResult ntRes = harness.run_clock(moves, 200, 200, 10, 10, true);
		check_legal_bestmove(moves, ntRes, "multithread nodestime clock");
		check(ntRes.nodes > 0 && ntRes.nodes <= 40'000,
			  "multithread nodestime=200 with 200ms clock must respect scaled virtual node budget");
		check(eng.set_options("nodestime", 0), "restore nodestime=0 failed");

		check(eng.set_options("MultiPV", 4), "set MultiPV=4 for MT smoke failed");
		const SearchResult mpvRes = harness.run_clock(moves, 0, 0, 0, 0, true, 40);
		check_legal_bestmove(moves, mpvRes, "multithread MultiPV=4");
		check(eng.set_options("MultiPV", 1), "restore MultiPV=1 failed");
	}

	// Regression: back-to-back go() + set_options() while 4 threads are active
	// must synchronize cleanly on the main thread without losing wakeups or deadlocking.
	{
		Engine& eng = harness.raw_engine();
		eng.set_options("Threads", 4);
		eng.set_options("nodes_limit", 0);
		eng.set_options("depth_limit", 0);
		eng.set_options("clock_p1", 0);
		eng.set_options("clock_p2", 0);
		eng.set_options("inc_p1", 0);
		eng.set_options("inc_p2", 0);
		eng.set_options("timeout_turn", 40);
		eng.go(RULE_BOARD_SIZE, moves);
		// Immediately invoke set_options while the previous search is running
		// (mirrors pipelined UCI `go` / `setoption` commands).
		eng.set_options("timeout_turn", 40);
		eng.go(RULE_BOARD_SIZE, moves);
		eng.wait_for_search_finished();
		eng.set_options("timeout_turn", 0);
	}

	// get_best_thread() contracts: shortest proven win, non-loss over proven loss,
	// longest proven loss resistance, order independence, and non-decisive vote isolation.
	auto makeRm = [](Square sq, Value score, std::vector<Square> pv) {
		RootMove rm(sq);
		rm.pv = std::move(pv);
		rm.score = rm.uciScore = rm.averageScore = score;
		return rm;
	};
	const Square sqA(6, 6), sqB(8, 8), sqC(9, 9);
	const RootMove winFast = makeRm(sqA, mate_in(5), {sqA, Square(6, 7), Square(5, 5)});
	const RootMove winSlow = makeRm(sqB, mate_in(9), {sqB, Square(6, 7), Square(5, 5)});
	const RootMove normalHi = makeRm(sqA, 80, {sqA, Square(6, 7), Square(5, 5)});
	const RootMove normalLo = makeRm(sqB, 10, {sqB, Square(6, 7), Square(5, 5)});
	const RootMove lossShort = makeRm(sqC, mated_in(7), {sqC, Square(6, 7), Square(5, 5)});
	const RootMove lossLong = makeRm(sqB, mated_in(15), {sqB, Square(6, 7), Square(5, 5)});

	Engine& eng = harness.raw_engine();
	// Shortest proven win in both orders
	check(EngineTestAccess::select_best_thread_id(eng, winFast, 10, winSlow, 12) == 0,
		  "get_best_thread must prefer shorter proven win on main thread");
	check(EngineTestAccess::select_best_thread_id(eng, winSlow, 12, winFast, 10) == 1,
		  "get_best_thread must prefer shorter proven win on helper thread");

	// Proven win beats normal and loss in both orders
	check(EngineTestAccess::select_best_thread_id(eng, normalHi, 14, winSlow, 10) == 1,
		  "get_best_thread must prefer proven win over non-decisive score");
	check(EngineTestAccess::select_best_thread_id(eng, lossLong, 14, winSlow, 10) == 1,
		  "get_best_thread must prefer proven win over proven loss");

	// Strictly deeper proven loss overrides shallower blind non-loss in both orders,
	// while equal/deeper non-loss overrides shallower proven loss in both orders.
	check(EngineTestAccess::select_best_thread_id(eng, lossLong, 14, normalLo, 10) == 0,
		  "get_best_thread must trust strictly deeper completed proven loss (main)");
	check(EngineTestAccess::select_best_thread_id(eng, normalLo, 10, lossLong, 14) == 1,
		  "get_best_thread must trust strictly deeper completed proven loss (helper)");
	check(EngineTestAccess::select_best_thread_id(eng, lossLong, 10, normalLo, 10) == 1,
		  "get_best_thread must switch from equal-depth proven loss to non-losing helper");
	check(EngineTestAccess::select_best_thread_id(eng, normalLo, 12, lossLong, 10) == 0,
		  "get_best_thread must keep deeper non-losing thread over shallower proven loss");

	// Among proven losses, prefer longest resistance (higher/less-negative score) in both orders
	check(EngineTestAccess::select_best_thread_id(eng, lossShort, 12, lossLong, 12) == 1,
		  "get_best_thread must pick longest proven loss resistance (helper)");
	check(EngineTestAccess::select_best_thread_id(eng, lossLong, 12, lossShort, 12) == 0,
		  "get_best_thread must pick longest proven loss resistance (main)");

	// A single proven-loss thread must not collapse minScore and drown out cp differences
	// between non-losing threads (normalHi=+80@d10 vs normalLo=+10@d12: +80 must beat +10).
	check(EngineTestAccess::select_best_thread_id_many(eng, {{normalLo, 12}, {normalHi, 10}, {lossShort, 12}}) == 1,
		  "proven-loss thread must not swamp centipawn voting between non-losing threads");

	// Three-thread edge case: a shallower higher-scoring proven loss must not mask a
	// strictly deeper proven loss over a shallower non-losing thread.
	check(EngineTestAccess::select_best_thread_id_many(eng, {{normalLo, 12}, {lossLong, 11}, {lossShort, 14}}) == 2,
		  "strictly deeper proven loss must override shallower non-loss even with a shallower longer loss");
	check(EngineTestAccess::select_best_thread_id_many(eng, {{lossLong, 11}, {lossShort, 14}, {normalLo, 12}}) == 1,
		  "strictly deeper proven loss override must be order-independent");
	check(EngineTestAccess::select_best_thread_id_many(eng, {{normalLo, 12}, {lossShort, 15}, {lossLong, 14}}) == 2,
		  "among strictly deeper proven losses, prefer longest resistance");

	harness.configure("Threads", 1);
}

void test_tunable_params_roundtrip(SearchHarness& harness) {
	const std::vector<Square> moves{Square(7, 7), Square(8, 8), Square(6, 7)};
	harness.configure("RazorBase", 60);
	harness.configure("FutilityBase", 96);
	harness.configure("PolicySelfWeight", 120);
	harness.configure("PolicyOppWeight", 90);
	harness.configure("CounterMoveBonus", 35);
	const auto tuned = harness.run(moves, 1'024, true);
	check_legal_bestmove(moves, tuned, "tuned params search");
	check(tuned.nodes <= 1'024, "tuned params exceeded node budget");
	forEachTuneParam([&](const TuneParamDesc& desc) {
		const auto value = static_cast<size_t>(desc.defaultValue);
		harness.configure(desc.name, value);
	});
}

void test_search_params_metadata_and_rule_isolation() {
	std::map<std::string, int> groupCounts;
	std::map<std::string, int> scopeCounts;
	int total = 0;
	forEachTuneParam([&](const TuneParamDesc& desc) {
		++total;
		++groupCounts[desc.tuneGroup];
		++scopeCounts[desc.tuneScope];
	});
	check(total == 68, "TUNE_PARAM_DESCS must contain all 68 UCI search parameters (Meter extended)");
	check(groupCounts["policy_lmr"] == 15, "policy_lmr group must hold 15 coupled Policy-LMR/PolicyPrune params");
	check(groupCounts["forward_pruning"] == 10,
		  "forward_pruning group must hold 10 continuous forward-pruning/LMR-research params");
	check(groupCounts["singular"] == 5, "singular group must hold 5 singular-extension/multi-cut params");
	check(groupCounts["ordering"] == 13, "ordering group must hold 13 NNUE/history/continuation ordering params");
	check(groupCounts["time"] == 10, "time group must hold 10 clock-management params (excluding MoveOverhead)");
	check(groupCounts["aspiration"] == 3, "aspiration group must hold 3 window params");
	check(groupCounts["discrete"] == 7, "discrete group must hold 7 small-step pruning thresholds");
	check(groupCounts["scale"] == 1, "scale group must hold NNUEValueScale");
	check(groupCounts["classical"] == 2, "classical group must hold PolicySelfWeight and PolicyOppWeight");
	check(groupCounts["fixed"] == 1, "fixed group must hold MoveOverhead");
	check(groupCounts["onefox"] == 1, "onefox group must hold CorrHistoryPct");
	check(scopeCounts["fixed"] == 1 && scopeCounts["classical"] == 2 && scopeCounts["clock"] == 10 &&
			  scopeCounts["nnue"] == 19 && scopeCounts["shared"] == 36,
		  "tuneScope breakdown must be 1 fixed + 2 classical + 10 clock + 19 nnue + 36 shared");

	const auto* overhead = findTuneParam("MoveOverhead");
	const auto* selfW = findTuneParam("PolicySelfWeight");
	const auto* timeMoves = findTuneParam("TimeMovesToGo");
	const auto* pruneSlope = findTuneParam("PolicyPruneSlope");
	check(overhead != nullptr && std::string_view(overhead->tuneScope) == "fixed", "MoveOverhead must be tagged fixed");
	for (const char* removed :
		 {"NNUEPruning", "NNUERazorScale", "NNUEFutilityScale", "NNUEMoveCountScale", "NNUEPolicyMinDepth"}) {
		check(findTuneParam(removed) == nullptr, std::string("Removed legacy param must stay absent: ") + removed);
	}
	check(selfW != nullptr && std::string_view(selfW->tuneScope) == "classical",
		  "PolicySelfWeight must be tagged classical");
	check(timeMoves != nullptr && std::string_view(timeMoves->tuneGroup) == "time" &&
			  std::string_view(timeMoves->tuneScope) == "clock",
		  "TimeMovesToGo must belong to clock-scoped time group");
	check(pruneSlope != nullptr && std::string_view(pruneSlope->tuneGroup) == "policy_lmr" &&
			  std::string_view(pruneSlope->tuneScope) == "nnue",
		  "PolicyPruneSlope must belong to nnue-scoped policy_lmr group");

	// Per-rule default tables must remain explicitly isolated and preserve exact baseline values.
	const SearchParams& fs = defaultSearchParams(Rule::Freestyle);
	const SearchParams& st = defaultSearchParams(Rule::Standard);
	const SearchParams& rj = defaultSearchParams(Rule::Renju);
	check(fs.nnueValueScale == 100 && fs.policyLmrMax == 500 && fs.policyLmrUselessDefend == 4 &&
			  fs.policyPruneMaxDepth == 16 && fs.timeMovesToGo == 19 && fs.timeOptimumPct == 106 &&
			  fs.timeMaximumPct == 409 && fs.timeIterStopPct == 63,
		  "Freestyle defaults must match verified baseline and Fishtest-SPSA-tuned clock params");
	check(st.nnueValueScale == 95 && st.policyLmrMax == 540 && st.policyPruneMaxDepth == 16 &&
			  st.policyPruneBias == 372 && st.policyPruneSlope == 24 && st.timeMovesToGo == 20 &&
			  st.timeOptimumPct == 100 && st.timeMaximumPct == 400 && st.timeIterStopPct == 60,
		  "Standard defaults must preserve tuned values and explicit policyPrune/clock baseline");
	check(rj.nnueValueScale == 94 && rj.razorBase == 44 && rj.razorQuad == 12 && rj.futilityBase == 34 &&
			  rj.futilitySlope == 33 && rj.futilityTtSlope == 45 && rj.lmpDepthCoeff == 12 &&
			  rj.nnuePolicyWeight == 53 && rj.policyLmrBias == 482 && rj.policyLmrScale == 256 &&
			  rj.policyLmrMax == 500 && rj.policyPruneMaxDepth == 16 && rj.policyPruneBias == 351 &&
			  rj.policyPruneSlope == 25 && rj.timeMovesToGo == 20 && rj.timeOptimumPct == 100 &&
			  rj.timeMaximumPct == 400 && rj.timeIterStopPct == 60,
		  "Renju defaults must preserve Fishtest-SPSA-tuned values and explicit baseline");

	// Verify newly exposed Tier-1 parameters take effect deterministically while defaults preserve legacy behavior.
	const auto* singSlope = findTuneParam("SingularBetaSlope");
	check(singSlope != nullptr && std::string_view(singSlope->tuneGroup) == "singular" &&
			  std::string_view(singSlope->tuneScope) == "shared",
		  "SingularBetaSlope must belong to shared singular group");
	const auto* phaseAmp = findTuneParam("TimePhaseAmpPct");
	check(phaseAmp != nullptr && std::string_view(phaseAmp->tuneGroup) == "time" &&
			  std::string_view(phaseAmp->tuneScope) == "clock",
		  "TimePhaseAmpPct must belong to clock-scoped time group");

	// Policy-LMR new continuous adjustments & 2D slope.
	SearchParams lmrParams = defaultSearchParams(Rule::Freestyle);
	const SearchDepth baseRed = compute_lmr_reduction(12.0f, 6, 0.0f, true, 64, false, false, true, false, lmrParams);
	lmrParams.policyLmr2dSlope = 90;
	const SearchDepth steeper2d = compute_lmr_reduction(12.0f, 6, 0.0f, true, 64, false, false, true, false, lmrParams);
	check(steeper2d > baseRed, "Increasing PolicyLmr2dSlope must increase Policy-LMR reduction");

	SearchParams lmrAdj = defaultSearchParams(Rule::Freestyle);
	lmrAdj.policyLmrCutNode = 200; // +2.0 plies (+4 half-plies)
	const SearchDepth cutHeavy = compute_lmr_reduction(12.0f, 6, 0.0f, true, 64, false, true, true, false, lmrAdj);
	lmrAdj.policyLmrCutNode = 0;
	const SearchDepth cutNone = compute_lmr_reduction(12.0f, 6, 0.0f, true, 64, false, true, true, false, lmrAdj);
	check(std::abs(cutHeavy - (cutNone + 4.0f)) < 1e-4f,
		  "PolicyLmrCutNode=200 vs 0 must shift cutNode LMR by +4 half-plies");

	// [P2-01] Continuous half-ply LMR preserves exact +0.5 half-ply adjustment without rounding loss.
	SearchParams lmrTie = defaultSearchParams(Rule::Freestyle);
	lmrTie.policyLmrCutNode = 115;
	lmrTie.policyLmrGivesThreat = 90; // net +25 hundredths = exact +0.5 half-ply
	check(std::abs(compute_lmr_reduction(4.0f, 2, 0.0f, true, 800, false, true, true, true, lmrTie) - 0.5f) < 1e-5f,
		  "PolicyLmrCutNode=115 - PolicyLmrGivesThreat=90 must equal exact +0.5 half-ply");

	// Fractional depth continuity across LMR, RFP, policy pruning, TT cutoff, and re-search helpers.
	{
		const SearchParams def = defaultSearchParams(Rule::Freestyle);
		const SearchDepth rLo = compute_lmr_reduction(4.0f, 8, 0.0f, true, 64, false, false, true, false, def);
		const SearchDepth rMid = compute_lmr_reduction(4.5f, 8, 0.0f, true, 64, false, false, true, false, def);
		const SearchDepth rHi = compute_lmr_reduction(5.0f, 8, 0.0f, true, 64, false, false, true, false, def);
		check(rLo < rMid && rMid < rHi, "Continuous float depth LMR must interpolate strictly between half-plies");

		const int rfpLo = compute_rfp_margin(6.0f, false, false, def);
		const int rfpMid = compute_rfp_margin(6.5f, false, false, def);
		const int rfpHi = compute_rfp_margin(7.0f, false, false, def);
		check(rfpLo < rfpMid && rfpMid < rfpHi, "Continuous float depth RFP margin must interpolate smoothly");

		// Conservative TT cutoff & 10-bit uniform 1/8-ply TT round-trip (flagsMove 13 bits untouched):
		check(can_tt_cutoff(false, 6.0f, 6.0f, 150, 100, BOUND_LOWER), "TT depth=6.0f must cut off float depth=6.0f");
		check(can_tt_cutoff(false, 5.75f, 5.75f, 150, 100, BOUND_LOWER),
			  "Lossless fractional TT depth=5.75f must self-cut off at 5.75f");
		check(!can_tt_cutoff(false, 6.0f, 6.25f, 150, 100, BOUND_LOWER),
			  "TT depth=6.0f must NOT cut off deeper float depth=6.25f");
		check(!can_tt_cutoff(false, DEPTH_QS, 0.5f, 150, 100, BOUND_LOWER),
			  "DEPTH_QS TT entry must NOT cut off fractional search depth >= 0.5f");

		TranspositionTable fracTt;
		fracTt.resize(1ULL << 16);
		for (SearchDepth d : {SearchDepth(DEPTH_UNSEARCHED), SearchDepth(DEPTH_QS), 0.5f, 5.75f, 48.0f, 100.25f,
							  SearchDepth(MAX_PLY - 1)}) {
			const Key k = static_cast<Key>(0x9E3779B97F4A7C15ULL ^ static_cast<uint64_t>(d * 16.0f + 64.0f));
			auto [h0, td0, w] = fracTt.probe(k);
			(void)h0;
			(void)td0;
			w.write(k, 123, true, BOUND_LOWER, d, Square(7, 8), 45, fracTt.generation());
			auto [h1, td1] = fracTt.probe_readonly(k);
			check(h1 && td1.depth == d && td1.move == Square(7, 8) && td1.bound == BOUND_LOWER && td1.is_pv,
				  "10-bit uniform 1/8-ply TT depth must round-trip losslessly up to MAX_PLY - 1");
		}
		// [P3-01] 6-bit generation wraparound: verify refreshed high-bit depth survives writeback via probe_readonly.
		const Key wrapKey = 0x123456789ABCDEF0ULL;
		{
			auto [h0, td0, w] = fracTt.probe(wrapKey);
			(void)h0;
			(void)td0;
			w.write(wrapKey, 88, true, BOUND_EXACT, 100.25f, Square(5, 5), 12, fracTt.generation());
		}
		for (int g = 0; g < 65; ++g)
			fracTt.new_search();
		{
			auto [h1, td1, w1] = fracTt.probe(wrapKey);
			(void)w1;
			check(h1 && td1.depth == 100.25f, "6-bit TT generation wraparound probe must still hit live entry");
			auto [h2, td2] = fracTt.probe_readonly(wrapKey);
			check(
				h2 && td2.depth == 100.25f && td2.value == 88 && td2.eval == 12 && td2.move == Square(5, 5) &&
					td2.bound == BOUND_EXACT && td2.is_pv,
				"6-bit TT generation refresh writeback must preserve high-bit 10-bit depth, payload, and XOR checksum");
		}
		// [P3-02] DEPTH_UNSEARCHED (-2) must stay 2 half-plies below DEPTH_QS (0) in replacement priority.
		{
			TranspositionTable repTt;
			repTt.resize(64); // single 5-entry bucket
			const std::array<Key, 6> ks{
				0xA001ULL, 0xA002ULL, 0xA003ULL, 0xA004ULL, 0xA005ULL, 0xA006ULL,
			};
			// Put 1 aged QS entry + 3 deep entries in generation 0, then 1 current-gen UNSEARCHED entry in
			// generation 1.
			{
				auto [h, d, w] = repTt.probe(ks[0]);
				(void)h;
				(void)d;
				w.write(ks[0], 10, false, BOUND_LOWER, SearchDepth(DEPTH_QS), Square(1, 1), 10, repTt.generation());
			}
			for (int i = 1; i <= 3; ++i) {
				auto [h, d, w] = repTt.probe(ks[i]);
				(void)h;
				(void)d;
				w.write(ks[i], 20, false, BOUND_LOWER, 10.0f, Square(i, i), 20, repTt.generation());
			}
			repTt.new_search();
			{
				auto [h, d, w] = repTt.probe(ks[4]);
				(void)h;
				(void)d;
				w.write(ks[4], VALUE_NONE, false, BOUND_NONE, SearchDepth(DEPTH_UNSEARCHED), Square::NONE, 15,
						repTt.generation());
			}
			// 6th key must evict current-gen UNSEARCHED (score -6) before 1-gen-old QS (score 2 - 4 = -2).
			{
				auto [h, d, w] = repTt.probe(ks[5]);
				(void)h;
				(void)d;
				w.write(ks[5], 30, false, BOUND_LOWER, 12.0f, Square(5, 5), 30, repTt.generation());
			}
			check(repTt.probe_readonly(ks[0]).first, "1-gen-old QS entry must outrank current-gen UNSEARCHED entry");
			check(!repTt.probe_readonly(ks[4]).first,
				  "Current-gen UNSEARCHED entry must be evicted before 1-gen-old QS");
		}
	}

	// Useless-defend, LMR re-search, singular double-ext, and history high-fail margin hooks.
	check(useless_defend_lmr_bonus(true, false, 1, TH3, Square(7, 7), Square(7, 12), 4) == 4,
		  "Custom PolicyLmrUselessDefend bonus must be returned");
	check(useless_defend_lmr_bonus(true, false, 1, TH3, Square(7, 7), Square(7, 12), 0) == 0,
		  "PolicyLmrUselessDefend=0 must disable useless-defend bonus");
	// Continuous 1/8-ply PV TT-lag IIR reduction.
	check(compute_pv_tt_lag_reduction(true, true, 12.0f, true, Square(7, 7), 4.0f) == 0.0f,
		  "PV TT-lag IIR must not apply at root");
	check(compute_pv_tt_lag_reduction(false, false, 12.0f, true, Square(7, 7), 4.0f) == 0.0f,
		  "PV TT-lag IIR must not apply on NonPV nodes");
	check(compute_pv_tt_lag_reduction(false, true, 12.0f, false, Square(7, 7), 4.0f) == 0.0f,
		  "PV TT-lag IIR must require a TT hit");
	check(compute_pv_tt_lag_reduction(false, true, 12.0f, true, Square(7, 7), 12.0f) == 0.0f,
		  "PV TT-lag IIR must be zero when TT depth is current");
	check(compute_pv_tt_lag_reduction(false, true, 6.0f, true, Square(7, 7), 4.0f) == 0.5f,
		  "PV TT-lag IIR lag=2 half-plies must quantize to 0.5 half-ply (1/4 ply)");
	check(compute_pv_tt_lag_reduction(false, true, 60.0f, true, Square(7, 7), 4.0f) == 7.25f,
		  "PV TT-lag IIR must cap at 7.25 half-plies");
	// Continuous 1/8-ply mainHistory statScore LMR adjustment.
	{
		const float goodDelta = compute_history_lmr_delta_ply(6000, 4000, 8.0f);
		const float badDelta = compute_history_lmr_delta_ply(-6000, -4000, 8.0f);
		check(goodDelta < 0.0f && badDelta > 0.0f,
			  "Positive history must reduce LMR and negative history must increase LMR");
		check(std::abs(compute_history_lmr_delta_ply(6000, 4000, 14.0f)) < std::abs(goodDelta),
			  "Deeper search (>10.6 half-plies) must dampen history LMR delta");
		const SearchParams def = defaultSearchParams(Rule::Freestyle);
		const SearchDepth rGood =
			compute_lmr_reduction(8.0f, 6, 0.0f, true, 64, false, false, true, false, def, goodDelta);
		const SearchDepth rBad =
			compute_lmr_reduction(8.0f, 6, 0.0f, true, 64, false, false, true, false, def, badDelta);
		check(rGood < rBad, "History LMR delta must shift quantized 1/8-ply reduction monotonically");
	}
	check(compute_lmr_research_depth(10, 120, 40, 100, 2) == 10,
		  "Raising LmrDeeperBase must suppress deeper LMR re-search");
	check(compute_lmr_research_depth(10, 120, 40, 20, 2) == 12,
		  "Lowering LmrDeeperBase must trigger deeper LMR re-search");
	// [P3-01] doDeeper takes precedence over doShallower when LmrDeeperSlope=0 overlaps bestValue + newDepth.
	check(compute_lmr_research_depth(10, 47, 40, 5, 0) == 12,
		  "doDeeper must take precedence over doShallower when thresholds overlap");
	check(compute_singular_decision(120, 200, 220, 210, false, true, 100).extension == 2,
		  "Raising SingularDoubleExtMargin must suppress double extension");
	check(compute_singular_decision(120, 200, 220, 210, false, true, 50).extension == 4,
		  "Default SingularDoubleExtMargin must allow double extension");
	check(compute_history_bonus_depth(4, 250, 100, 200) == 4,
		  "Raising HistoryHighFailMargin must suppress +2 bonus depth");
	check(compute_history_bonus_depth(4, 250, 100, 100) == 6,
		  "Default HistoryHighFailMargin must grant +2 bonus depth");

	// Cont1HistoryPct scaling (0% disables cont1, 300% amplifies cont1 over classical policy).
	{
		Position pos(RULE_BOARD_SIZE, true, Rule::Freestyle);
		pos.make_move(Square(7, 7));
		pos.make_move(Square(8, 8));
		MainHistory mh{};
		CounterMoveHistory cmh{};
		ContinuationHistory c1{};
		ContinuationHistory c2{};
		const Square target(5, 5);
		const int prev1Idx = pos.st().move.moveIndex();
		c1[pos.side_to_move()][prev1Idx][target.moveIndex()] = 9000;
		SearchParams p0 = defaultSearchParams(Rule::Freestyle);
		p0.cont1HistoryPct = 0;
		SearchParams p300 = defaultSearchParams(Rule::Freestyle);
		p300.cont1HistoryPct = 300;
		MovePicker mp0(P_main, pos, &mh, &cmh, Square::NONE, &p0, 6, &c1, &c2, false);
		MovePicker mp300(P_main, pos, &mh, &cmh, Square::NONE, &p300, 6, &c1, &c2, false);
		const Square first0 = mp0.nextMove();
		const Square first300 = mp300.nextMove();
		check(first0 != target && first300 == target,
			  "Cont1HistoryPct=300 must promote strong cont1 move ahead of Cont1HistoryPct=0");
	}

	// TimePhaseAmpPct=0 flattens early/endgame phase scaling.
	LimitsType tmLimits;
	tmLimits.time[P1] = tmLimits.time[P2] = 20'000;
	tmLimits.inc[P1] = tmLimits.inc[P2] = 200;
	tmLimits.startTime = now();
	SearchParams flatTm = defaultSearchParams(Rule::Freestyle);
	flatTm.timePhaseAmpPct = 0;
	TimeManagement tmEarly, tmLate;
	tmEarly.init(tmLimits, P1, flatTm, 4);
	tmLate.init(tmLimits, P1, flatTm, 90);
	check(tmEarly.optimum() == tmLate.optimum(),
		  "TimePhaseAmpPct=0 must flatten early-game vs endgame optimum time allocation");
}

void test_clock_time_management_budget() {
	const SearchParams params;
	struct ClockCase {
		TimePoint time;
		TimePoint inc;
	};
	for (const ClockCase c : {ClockCase{10'000, 100}, ClockCase{60'000, 600}, ClockCase{300, 10}, ClockCase{40, 0}}) {
		LimitsType limits;
		limits.time[P1] = limits.time[P2] = c.time;
		limits.inc[P1] = limits.inc[P2] = c.inc;
		limits.startTime = now();
		TimeManagement tm;
		tm.init(limits, P1, params);
		check(tm.optimum() >= 1 && tm.optimum() <= tm.maximum(), "clock target must lie within the hard cap");
		const TimePoint hardCap = std::max<TimePoint>(1, c.time * 8 / 10 - params.moveOverhead);
		check(tm.maximum() <= hardCap, "clock hard cap must keep 20% of the remaining time");
	}

	LimitsType stc;
	stc.time[P1] = stc.time[P2] = 10'000;
	stc.inc[P1] = stc.inc[P2] = 100;
	TimeManagement tm;
	tm.init(stc, P2, params);
	check(tm.optimum() >= 200 && tm.optimum() <= 1'500, "10+0.1 should target a few hundred ms per move");

	// Ply-aware phase scaling: early/midgame should invest more clock than late endgame
	// while staying strictly bounded within [1, maximum()].
	TimeManagement tmEarly, tmMid, tmLate;
	tmEarly.init(stc, P2, params, 10);
	tmMid.init(stc, P2, params, 52);
	tmLate.init(stc, P2, params, 110);
	check(tmEarly.optimum() > tmMid.optimum() && tmMid.optimum() > tmLate.optimum(),
		  "ply-aware time management must invest more time in early/midgame than late endgame");
	check(tmEarly.optimum() >= 1 && tmEarly.optimum() <= tmEarly.maximum() && tmLate.optimum() >= 1 &&
			  tmLate.optimum() <= tmLate.maximum(),
		  "ply-aware clock targets must stay within [1, maximum()]");

	LimitsType noClock;
	noClock.movetime = 500;
	tm.init(noClock, P1, params);
	check(tm.optimum() == 0 && tm.maximum() == 0, "movetime searches must not use clock management");
}

void test_dynamic_time_management_continuity(SearchHarness& harness) {
	// Unit contracts for resolve_previous_search_context().
	const std::vector<Square> blackBase{Square(7, 7), Square(7, 8)};
	Position whiteNext(RULE_BOARD_SIZE);
	play(whiteNext, {Square(7, 7), Square(7, 8), Square(8, 9)});
	const PreviousSearchContext flipped = resolve_previous_search_context(whiteNext, blackBase, P1, 145, 146, 1.30);
	check(flipped.previousScore == -145 && flipped.previousAverageScore == -146 && flipped.previousTimeReduction == 1.0,
		  "alternating-side continuation must flip previous score perspective and reset timeReduction");

	Position blackNext(RULE_BOARD_SIZE);
	play(blackNext, {Square(7, 7), Square(7, 8), Square(8, 9), Square(6, 7)});
	const PreviousSearchContext sameSide = resolve_previous_search_context(blackNext, blackBase, P1, 145, 146, 1.30);
	check(sameSide.previousScore == 145 && sameSide.previousAverageScore == 146 &&
			  sameSide.previousTimeReduction == 1.30,
		  "same-side +2 ply continuation must preserve previous scores and timeReduction");

	Position unrelated(RULE_BOARD_SIZE);
	play(unrelated, {Square(2, 2), Square(3, 3), Square(4, 4)});
	const PreviousSearchContext resetUnrelated =
		resolve_previous_search_context(unrelated, blackBase, P1, 145, 146, 1.30);
	check(resetUnrelated.previousScore == VALUE_INFINITE && resetUnrelated.previousAverageScore == VALUE_INFINITE &&
			  resetUnrelated.previousTimeReduction == 1.0,
		  "unrelated position must reset previous search context");

	Position jumped(RULE_BOARD_SIZE);
	play(jumped, {Square(7, 7), Square(7, 8), Square(8, 9), Square(6, 7), Square(9, 8)});
	const PreviousSearchContext resetJump = resolve_previous_search_context(jumped, blackBase, P1, 145, 146, 1.30);
	check(resetJump.previousScore == VALUE_INFINITE && resetJump.previousAverageScore == VALUE_INFINITE &&
			  resetJump.previousTimeReduction == 1.0,
		  "jump of >2 plies must reset previous search context");

	// End-to-end consecutive alternating-side clock `go` calls on a single engine process.
	const SearchResult blackRes = harness.run_clock(blackBase, 400, 400, 10, 10, true);
	check_legal_bestmove(blackBase, blackRes, "tm_continuity_black");
	const auto stBlack = EngineTestAccess::previous_search_state(harness.raw_engine());
	check(stBlack.side == P1 && stBlack.moves == blackBase,
		  "first clock search must record Black side and root move history");

	std::vector<Square> whiteHist = blackBase;
	whiteHist.push_back(blackRes.bestMove);
	const SearchResult whiteRes = harness.run_clock(whiteHist, 400, 400, 10, 10, false);
	check_legal_bestmove(whiteHist, whiteRes, "tm_continuity_white");
	const auto stWhite = EngineTestAccess::previous_search_state(harness.raw_engine());
	check(stWhite.side == P2 && stWhite.moves == whiteHist,
		  "alternating-side clock search must update recorded side to White and append played move");

	// Unrelated position without clear() must cleanly replace prior context and return a legal move.
	const std::vector<Square> otherPos{Square(2, 2), Square(3, 3)};
	const SearchResult otherRes = harness.run_clock(otherPos, 400, 400, 10, 10, false);
	check_legal_bestmove(otherPos, otherRes, "tm_continuity_unrelated");
	const auto stOther = EngineTestAccess::previous_search_state(harness.raw_engine());
	check(stOther.side == P1 && stOther.moves == otherPos,
		  "unrelated position search must replace recorded root move history");
}

void test_nodestime_deterministic_clock(SearchHarness& harness) {
	Engine& engine = harness.raw_engine();
	struct NodesTimeResetGuard {
		Engine& eng;
		~NodesTimeResetGuard() {
			eng.set_options("nodestime", 0);
		}
	} resetGuard{engine};

	check(!engine.set_options("nodestime", 10001), "nodestime > 10000 must be rejected");
	check(engine.set_options("nodestime", 50), "nodestime=50 must be accepted");

	const std::vector<Square> pos{Square(7, 7), Square(8, 8), Square(6, 7), Square(7, 8)};
	const SearchResult run1 = harness.run_clock(pos, 1000, 1000, 10, 10, true);
	const SearchResult run2 = harness.run_clock(pos, 1000, 1000, 10, 10, true);
	check_legal_bestmove(pos, run1, "nodestime_run1");
	check_legal_bestmove(pos, run2, "nodestime_run2");
	check(run1.bestMove == run2.bestMove && run1.score == run2.score && run1.nodes == run2.nodes &&
			  run1.lastInfoDepth == run2.lastInfoDepth,
		  "nodestime clock search with Threads=1 must be bit-exact deterministic across fresh runs");
	check(run1.nodes > 0 && run1.nodes < 50'000,
		  "nodestime=50 with 1000ms virtual clock must respect virtual node budget");

	// Scaling nodestime up increases virtual node budget on the same virtual clock.
	check(engine.set_options("nodestime", 250), "nodestime=250 must be accepted");
	const SearchResult runScaled = harness.run_clock(pos, 1000, 1000, 10, 10, true);
	check_legal_bestmove(pos, runScaled, "nodestime_scaled");
	check(runScaled.nodes > run1.nodes, "larger nodestime must allocate proportionally more nodes on the same clock");

	// Movetime under nodestime must also be deterministic and bounded by movetime * nodestime.
	check(engine.set_options("nodestime", 50), "nodestime=50 must be accepted for movetime");
	const SearchResult mt1 = harness.run_clock(pos, 0, 0, 0, 0, true, 40);
	const SearchResult mt2 = harness.run_clock(pos, 0, 0, 0, 0, true, 40);
	check_legal_bestmove(pos, mt1, "nodestime_movetime_1");
	check(mt1.bestMove == mt2.bestMove && mt1.nodes == mt2.nodes && mt1.nodes > 0,
		  "nodestime movetime search must be deterministic");
}

constexpr bool matches_nnue_isa(std::string_view expected, std::string_view actual) {
	if (expected == "AVX2")
		expected = "AVX2/FMA";
	else if (expected == "SSE")
		expected = "SSE4.1";
	return !expected.empty() && actual.substr(0, actual.find_first_of(" \t\r\n")) == expected;
}

void test_nnue_isa_identity() {
	constexpr std::array<std::string_view, 9> configured{"SSE",		   "AVX2", "AVX2VNNI",	   "AVX2VNNIINT8", "AVX512",
														 "AVX512VNNI", "NEON", "NEON_DOTPROD", "NEON_I8MM"};
	constexpr std::array<std::string_view, 9> reported{
		"SSE4.1", "AVX2/FMA", "AVX2VNNI", "AVX2VNNIINT8", "AVX512", "AVX512VNNI", "NEON", "NEON_DOTPROD", "NEON_I8MM"};
	for (size_t expected = 0; expected < configured.size(); ++expected) {
		for (size_t actual = 0; actual < reported.size(); ++actual) {
			const bool same = expected == actual;
			check(matches_nnue_isa(configured[expected], reported[actual]) == same,
				  "NNUE ISA identities must match exactly");
			check(matches_nnue_isa(configured[expected], std::string(reported[actual]) + " static") == same,
				  "NNUE ISA metadata must not change the first-token comparison");
		}
	}
	check(matches_nnue_isa("AVX2/FMA", "AVX2/FMA\tstatic"), "normalized ISA names must match");
	check(!matches_nnue_isa("AVX2", "AVX2/FMA-extra"), "ISA suffixes must not match");
	check(!matches_nnue_isa("AVX2", ""), "missing ISA must not match");
	check(!matches_nnue_isa("", ""), "empty ISA must not match");
}

void test_policy_pruning_contracts() {
	SearchParams params;
	params.nnuePolicyWeight = 32;
	params.policyPruneMaxDepth = 16;
	params.policyPruneBias = 372;
	params.policyPruneSlope = 24;

	// Exact threshold arithmetic at weight=32: threshold(depth) = 372 - 24 * depth.
	// depth=8 -> threshold=180: 179 prunes, 180 does not.
	check(should_policy_prune(true, true, 0, 8, 179, params),
		  "move score below shallow policy pruning threshold must prune");
	check(!should_policy_prune(true, true, 0, 8, 180, params),
		  "move score equal to shallow policy pruning threshold must not prune");

	// Depth ceiling (exclusive) and non-positive depth guard.
	check(should_policy_prune(true, true, 0, 15, 11, params), "depth=15 (threshold=12) should prune score=11");
	check(!should_policy_prune(true, true, 0, 16, -5000, params), "depth >= policyPruneMaxDepth must not prune");
	check(!should_policy_prune(true, true, 0, 0, -5000, params), "non-positive depth must not prune");

	// Guards: disabled maxDepth, zero policy weight, opT5, non-picker, or missing NNUE policy score.
	SearchParams disabled = params;
	disabled.policyPruneMaxDepth = 0;
	check(!should_policy_prune(true, true, 0, 4, -5000, disabled), "PolicyPruneMaxDepth=0 must disable pruning");
	SearchParams zeroWeight = params;
	zeroWeight.nnuePolicyWeight = 0;
	check(!should_policy_prune(true, true, 0, 4, -5000, zeroWeight), "NNUEPolicyWeight=0 must disable pruning");
	check(!should_policy_prune(true, true, 1, 4, -5000, params), "opT5 forced defense must not policy-prune");
	check(!should_policy_prune(false, true, 0, 4, -5000, params), "non-picker move must not policy-prune");
	check(!should_policy_prune(true, false, 0, 4, -5000, params), "move without NNUE policy score must not prune");

	// Scaling with NNUEPolicyWeight: doubling weight doubles the effective score threshold.
	SearchParams scaled = params;
	scaled.nnuePolicyWeight = 64;
	check(should_policy_prune(true, true, 0, 8, 359, scaled), "threshold must scale linearly with NNUEPolicyWeight");
	check(!should_policy_prune(true, true, 0, 8, 360, scaled), "scaled threshold boundary must remain exact");

	// Monotonicity: deeper plies have a strictly lower pruning threshold (harder to prune).
	check(should_policy_prune(true, true, 0, 4, 250, params) && !should_policy_prune(true, true, 0, 10, 250, params),
		  "shallow policy pruning threshold must decrease monotonically with depth");
}

void test_useless_defend_lmr_contracts() {
	const Square lastOpp(7, 7);
	const Square nearSq(7, 11); // Chebyshev distance == 4 (boundary: must not reduce)
	const Square farSq(7, 12);	// Chebyshev distance == 5 (> 4: must reduce by 2 half-plies)
	const Square diagNear(11, 11);
	const Square diagFar(12, 12);

	// Distance boundary: > 4 triggers +2 half-plies (1 full ply), <= 4 returns 0.
	check(useless_defend_lmr_bonus(true, false, 1, TH3, lastOpp, nearSq) == 0,
		  "distance == 4 must not add useless-defend LMR");
	check(useless_defend_lmr_bonus(true, false, 1, TH3, lastOpp, diagNear) == 0,
		  "diagonal distance == 4 must not add useless-defend LMR");
	check(useless_defend_lmr_bonus(true, false, 1, TH3, lastOpp, farSq) == 2,
		  "distance > 4 under opT with non-blocking move must add +2 half-plies");
	check(useless_defend_lmr_bonus(true, false, 1, TNone, lastOpp, diagFar) == 2,
		  "diagonal distance > 4 under opT with TNone must add +2 half-plies");

	// Guards: policy LMR disabled, rule guard active, no opT, blocking threat >= T4, or missing lastOppMove.
	check(useless_defend_lmr_bonus(false, false, 1, TNone, lastOpp, farSq) == 0,
		  "applyPolicyLmr=false must disable useless-defend LMR");
	check(useless_defend_lmr_bonus(true, true, 1, TNone, lastOpp, farSq) == 0,
		  "blockReductionAndLmp=true must disable useless-defend LMR");
	check(useless_defend_lmr_bonus(true, false, 0, TNone, lastOpp, farSq) == 0,
		  "opT=0 must disable useless-defend LMR");
	check(useless_defend_lmr_bonus(true, false, 1, T4, lastOpp, farSq) == 0,
		  "blocking opponent T4 must not add useless-defend LMR");
	check(useless_defend_lmr_bonus(true, false, 1, TH4, lastOpp, farSq) == 0,
		  "blocking opponent TH4 must not add useless-defend LMR");
	check(useless_defend_lmr_bonus(true, false, 1, T5, lastOpp, farSq) == 0,
		  "blocking opponent T5 must not add useless-defend LMR");
	check(useless_defend_lmr_bonus(true, false, 1, TNone, Square::NONE, farSq) == 0,
		  "Square::NONE lastOppMove must not add useless-defend LMR");
}

void test_near_b4_ttmove_extension_contracts() {
	const Square prevUs(7, 7);
	const Square nearSq(7, 11); // Chebyshev distance == 4 (boundary: must extend)
	const Square farSq(7, 12);	// Chebyshev distance == 5 (> 4: must not extend)
	const Square diagNear(11, 11);
	const Square diagFar(12, 12);

	// Distance boundary: <= 4 triggers +1 half-ply on T4+ ttMove threats, > 4 returns 0.
	check(near_b4_ttmove_extension(true, false, 0, true, 6, 8, true, T4, prevUs, nearSq) == 1,
		  "distance == 4 near-B4 ttMove must add +1 half-ply");
	check(near_b4_ttmove_extension(true, false, 0, true, 6, 8, true, T4H3, prevUs, diagNear) == 1,
		  "diagonal distance == 4 T4H3 ttMove must add +1 half-ply");
	check(near_b4_ttmove_extension(true, false, 0, true, 15, 8, true, TH4, prevUs, nearSq) == 1,
		  "ply == rootDepth*2 - 1 boundary must still extend");
	check(near_b4_ttmove_extension(true, false, 0, true, 6, 8, true, T4, prevUs, farSq) == 0,
		  "distance == 5 must not extend near-B4 ttMove");
	check(near_b4_ttmove_extension(true, false, 0, true, 6, 8, true, T4, prevUs, diagFar) == 0,
		  "diagonal distance == 5 must not extend near-B4 ttMove");

	// Threat threshold & guard boundaries.
	check(near_b4_ttmove_extension(true, false, 0, true, 6, 8, true, TH3, prevUs, nearSq) == 0,
		  "sub-T4 threat (TH3) must not extend");
	check(near_b4_ttmove_extension(true, false, 0, true, 6, 8, true, TDH3, prevUs, nearSq) == 0,
		  "sub-T4 threat (TDH3) must not extend");
	check(near_b4_ttmove_extension(true, false, 0, true, 6, 8, false, T4, prevUs, nearSq) == 0,
		  "isThreat=false must disable near-B4 ttMove extension");
	check(near_b4_ttmove_extension(false, false, 0, true, 6, 8, true, T4, prevUs, nearSq) == 0,
		  "useNnue=false must keep classical search unchanged");
	check(near_b4_ttmove_extension(true, true, 0, true, 6, 8, true, T4, prevUs, nearSq) == 0,
		  "rootNode=true must not extend");
	check(near_b4_ttmove_extension(true, false, 1, true, 6, 8, true, T4, prevUs, nearSq) == 0,
		  "opT5 > 0 must not extend");
	check(near_b4_ttmove_extension(true, false, 0, false, 6, 8, true, T4, prevUs, nearSq) == 0,
		  "non-ttMove must not extend");
	check(near_b4_ttmove_extension(true, false, 0, true, 16, 8, true, T4, prevUs, nearSq) == 0,
		  "ply >= rootDepth*2 must cap extension");
	check(near_b4_ttmove_extension(true, false, 0, true, 6, 8, true, T4, Square::NONE, nearSq) == 0,
		  "Square::NONE prevUsMove must not extend");
}

void test_policy_lmr_contracts() {
	// Pin explicit Policy LMR fixture parameters for exact anchor-point arithmetic checks.
	SearchParams params;
	params.nnuePolicyWeight = 32;
	params.policyLmrBias = 390;
	params.policyLmrScale = 257;
	params.policyLmrMax = 479;

	// Base cut-node LMR (2) must not be cancelled by ttPv when policy LMR is 0.
	check(compute_lmr_reduction(12, 6, 2, true, 500, true, false, true, false, params) == 2,
		  "ttPv cancelled base LMR when high-policy move had zero policy reduction");
	SearchParams noPolicyLmr = params;
	noPolicyLmr.policyLmrMax = 0;
	check(compute_lmr_reduction(12, 6, 2, true, -200, true, true, false, false, noPolicyLmr) == 2,
		  "ttPv cancelled base LMR when PolicyLmrMax=0");

	// Anchor point (depth=12, moveCount=6): Policy LMR applies ttPv protection (-2) only to policy component.
	const SearchDepth unguarded = compute_lmr_reduction(12.0f, 6, 0.0f, true, 64, false, false, true, false, params);
	check(unguarded == 6.75f, "unexpected continuous policy LMR value at anchor (depth=12, moveCount=6, score=64)");
	check(compute_lmr_reduction(12.0f, 6, 0.0f, true, 64, true, false, true, false, params) == 4.75f,
		  "ttPv did not reduce positive policy LMR by 2");
	check(compute_lmr_reduction(12.0f, 6, 2.0f, true, 64, true, false, true, false, params) == 6.75f,
		  "ttPv should preserve base LMR while reducing policy LMR");
	check(compute_lmr_reduction(12.0f, 6, 2.0f, false, -200, true, true, false, false, params) == 2.0f,
		  "disabled policy LMR should return base reduction unchanged");

	// 2D depth x moveCount monotonicity: shallow early moves reduce less, deep late moves reduce more.
	const SearchDepth shallowEarly = compute_lmr_reduction(4.0f, 2, 0.0f, true, 64, false, false, true, false, params);
	const SearchDepth deepLate = compute_lmr_reduction(20.0f, 14, 0.0f, true, 64, false, false, true, false, params);
	check(shallowEarly < unguarded && unguarded < deepLate,
		  "2D LMR must increase monotonically with depth and moveCount");

	// Multi-factor adjustments: cutNode (+2), !improving (+1), givesThreat (-2).
	check(std::abs(compute_lmr_reduction(12.0f, 6, 0.0f, true, 64, false, true, true, false, params) -
				   (unguarded + 2.0f)) < 1e-4f,
		  "cutNode must increase LMR by 2 half-plies");
	check(std::abs(compute_lmr_reduction(12.0f, 6, 0.0f, true, 64, false, false, false, false, params) -
				   (unguarded + 1.0f)) < 1e-4f,
		  "non-improving position must increase LMR by 1 half-ply");
	check(std::abs(compute_lmr_reduction(12.0f, 6, 0.0f, true, 64, false, false, true, true, params) -
				   (unguarded - 2.0f)) < 1e-4f,
		  "forcing threat move must reduce LMR by 2 half-plies");

	// Verify the same monotonicity and multi-factor contracts hold under current default SearchParams.
	const SearchParams defaults{};
	const SearchDepth defAnchor = compute_lmr_reduction(12.0f, 6, 0.0f, true, 64, false, false, true, false, defaults);
	check(defAnchor >= 2.0f, "default SearchParams must produce positive LMR at depth=12, moveCount=6");
	check(compute_lmr_reduction(4.0f, 2, 0.0f, true, 64, false, false, true, false, defaults) < defAnchor &&
			  defAnchor < compute_lmr_reduction(20.0f, 14, 0.0f, true, 64, false, false, true, false, defaults),
		  "default SearchParams 2D LMR must increase monotonically with depth and moveCount");
	check(std::abs(compute_lmr_reduction(12.0f, 6, 0.0f, true, 64, true, false, true, false, defaults) -
				   (defAnchor - 2.0f)) < 1e-4f,
		  "default SearchParams ttPv must reduce policy LMR by 2 half-plies");
	check(std::abs(compute_lmr_reduction(12.0f, 6, 0.0f, true, 64, false, true, true, false, defaults) -
				   (defAnchor + 2.0f)) < 1e-4f,
		  "default SearchParams cutNode must increase LMR by 2 half-plies");
	check(std::abs(compute_lmr_reduction(12.0f, 6, 0.0f, true, 64, false, false, false, false, defaults) -
				   (defAnchor + 1.0f)) < 1e-4f,
		  "default SearchParams non-improving must increase LMR by 1 half-ply");
	check(std::abs(compute_lmr_reduction(12.0f, 6, 0.0f, true, 64, false, false, true, true, defaults) -
				   (defAnchor - 2.0f)) < 1e-4f,
		  "default SearchParams giving threat must reduce LMR by 2 half-plies");

	// Singular extension / multi-cut / negative extension decision contracts.
	const SingularDecision single = compute_singular_decision(80, 100, 120, 110, true, true);
	check(single.extension == 2 && !single.multiCut, "PV singular move must extend by +2 half-plies");
	const SingularDecision dbl = compute_singular_decision(40, 100, 120, 110, false, true);
	check(dbl.extension == 4 && !dbl.multiCut, "deeply singular non-PV move must double-extend by +4 half-plies");
	const SingularDecision mcut = compute_singular_decision(115, 115, 140, 110, false, true);
	check(mcut.multiCut && mcut.extension == 0,
		  "singularBeta >= beta with fail-high alternative must trigger multi-cut");
	const SingularDecision neg = compute_singular_decision(105, 100, 120, 110, false, true);
	check(neg.extension == -2 && !neg.multiCut, "non-singular fail-high TT move must apply negative extension");
	const SingularDecision neutral = compute_singular_decision(105, 100, 105, 110, false, true);
	check(neutral.extension == 0 && !neutral.multiCut, "non-singular move below beta must not extend or multi-cut");
}

void test_swap1_opening_and_decision(SearchHarness& harness, bool expectNnueSwapEval) {
	// 1. Balance opening point and border candidate expansion contracts.
	check(Opening::swap1BalanceMove(RULE_BOARD_SIZE) == Square(7, 1),
		  "Swap1 opening on 15x15 Freestyle must return balance point (7, 1)");
	check(Opening::swap1BalanceMove(RULE_BOARD_SIZE, Rule::Standard) == Square(7, 1),
		  "Swap1 opening on 15x15 Standard must return balance point (7, 1)");
	check(Opening::swap1BalanceMove(RULE_BOARD_SIZE, Rule::Renju) == Square(7, 2),
		  "Swap1 opening on 15x15 Renju must return balance point (7, 2)");
	check(Opening::swap1BalanceMove(11) == Square(5, 5), "small boards must fall back to center");
	check(Opening::swap1BalanceMove(11, Rule::Renju) == Square(5, 5),
		  "small boards under Renju must fall back to center");

	{
		Position pos(RULE_BOARD_SIZE);
		pos.make_move(Square(0, 0));
		const auto before = move_set(genRootMove(pos));
		check(!pos.cand(Square(4, 4)), "compact SQUARE2_LINE3 should not emit (4, 4) from corner (0, 0)");
		check(before.count(Square(4, 4)._sq), "wide SQUARE3_LINE4 root must emit diagonal LINE4 (4, 4) from (0, 0)");
		check(!before.count(Square(4, 3)._sq), "wide SQUARE3_LINE4 must not emit non-ray dist=4 (4, 3) from (0, 0)");
		check(!before.count(Square(7, 7)._sq), "wide SQUARE3_LINE4 must not emit center (7, 7) from corner (0, 0)");
		Opening::expandSwap1Candidates(pos, {Square(0, 0)});
		const auto after = move_set(genRootMove(pos));
		check(pos.cand(Square(4, 4)) && after.count(Square(4, 4)._sq),
			  "Swap1 border expansion must emit distance-4 reply (4, 4) in both compact and wide sets");
		check(after.count(Square(4, 3)._sq),
			  "Swap1 border expansion must emit non-ray Box(+-4) reply (4, 3) from (0, 0)");
		check(after.count(Square(7, 7)._sq), "Swap1 border expansion must emit center (7, 7) from (0, 0)");
		const uint64_t keyBefore = pos.key();
		pos.make_move(Square(7, 7));
		pos.undo();
		check(pos.key() == keyBefore && pos.cand(Square(7, 7)), "make/undo must preserve expanded root candidates");
	}

	// 1b. P1 unit contracts: uncompleted / -VALUE_INFINITE scores must never trigger swap,
	//     and aborted aspiration bounds must fall back to the last completed iteration score.
	{
		Position pos(RULE_BOARD_SIZE);
		pos.make_move(Square(0, 0));
		check(!Opening::shouldSwap1(pos, 0, -VALUE_INFINITE), "0-depth -VALUE_INFINITE must not trigger swap");
		check(!Opening::shouldSwap1(pos, 0, -250), "uncompleted iteration must not trigger swap");
		check(!Opening::shouldSwap1(pos, 1, VALUE_NONE), "VALUE_NONE must not trigger swap");
		check(!Opening::shouldSwap1(pos, 1, -VALUE_INFINITE), "-VALUE_INFINITE must not trigger swap");
		check(Opening::shouldSwap1(pos, 1, -1), "completed negative score at ply 1 must trigger swap");
		check(!Opening::shouldSwap1(pos, 1, 0), "zero score at ply 1 must not trigger swap");

		const auto [zeroMove, zeroSwapped] =
			EngineTestAccess::run_swap1_zero_node_stop(harness.raw_engine(), {Square(0, 0)});
		check(zeroMove.is_ok() && zeroMove != Square(0, 0) && !zeroSwapped,
			  "zero-node immediate stop under Swap1 must return a legal move and never swap");

		const bool failLowSwap =
			EngineTestAccess::run_swap1_aborted_aspiration_fallback(harness.raw_engine(), {Square(0, 0)}, 4, 320, -150);
		check(!failLowSwap, "aborted fail-low aspiration re-search must keep positive completed score and not swap");
		const bool failHighSwap =
			EngineTestAccess::run_swap1_aborted_aspiration_fallback(harness.raw_engine(), {Square(7, 7)}, 4, -320, 150);
		check(failHighSwap, "aborted fail-high aspiration re-search must keep negative completed score and swap");
	}

	// 1c. P2 TT key isolation across different Swap1 candidate expansion areas in the same engine.
	{
		const std::vector<Square> wideHist{Square(0, 0), Square(7, 7), Square(4, 4)};
		const std::vector<Square> narrowHist{Square(4, 4), Square(7, 7), Square(0, 0)};

		Position posWide(RULE_BOARD_SIZE);
		play(posWide, wideHist);
		Opening::expandSwap1Candidates(posWide, wideHist);

		Position posNarrow(RULE_BOARD_SIZE);
		play(posNarrow, narrowHist);
		Opening::expandSwap1Candidates(posNarrow, narrowHist);

		check(posWide.cand(Square(1, 3)) && !posNarrow.cand(Square(1, 3)),
			  "Swap1 history prefixes must produce distinct compact interior candidate sets");
		// Also verify distinct root-level wide sets when (4,4) does not already cover Box(+-4) of (0,0).
		{
			const std::vector<Square> wideCorner{Square(0, 0), Square(7, 7), Square(8, 8)};
			const std::vector<Square> narrowCorner{Square(8, 8), Square(7, 7), Square(0, 0)};
			Position pW(RULE_BOARD_SIZE), pN(RULE_BOARD_SIZE);
			play(pW, wideCorner);
			Opening::expandSwap1Candidates(pW, wideCorner);
			play(pN, narrowCorner);
			Opening::expandSwap1Candidates(pN, narrowCorner);
			const auto wideRoot = move_set(genRootMove(pW));
			const auto narrowRoot = move_set(genRootMove(pN));
			check(wideRoot.size() > narrowRoot.size() && wideRoot.count(Square(1, 4)._sq) &&
					  !narrowRoot.count(Square(1, 4)._sq),
				  "Swap1 history prefixes must produce distinct wide vs narrow root candidate sets");
			check(pW.key() != pN.key(), "distinct wide vs narrow Swap1 roots must not share a TT key");
		}
		check(posWide.key() != posNarrow.key(),
			  "positions with different Swap1 candidate sets must not share a TT key");

		// Warm TT continuity within the same Swap1 game must still match across plies.
		Position posIncremental(RULE_BOARD_SIZE);
		posIncremental.make_move(Square(0, 0));
		Opening::expandSwap1Candidates(posIncremental, {Square(0, 0)});
		posIncremental.make_move(Square(7, 7));
		posIncremental.make_move(Square(4, 4));
		check(posIncremental.key() == posWide.key(),
			  "incremental play in the same Swap1 opening must preserve warm TT keys");

		// Child positions reached by the same move must stay isolated in TT too.
		Position childWide(posWide);
		childWide.make_move(Square(7, 8));
		Position childNarrow(posNarrow);
		childNarrow.make_move(Square(7, 8));
		check(childWide.key() != childNarrow.key(),
			  "descendants with different Swap1 candidate sets must stay isolated in TT");

		// End-to-end same-engine TT isolation without clearing between histories.
		harness.clear();
		harness.configure("swap1", 1);
		harness.configure("swapable", 0);
		EngineTestAccess::write_tt(harness.raw_engine(), posNarrow.key(), -999, BOUND_EXACT, 30, Square(7, 8));
		check(EngineTestAccess::tt_hits(harness.raw_engine(), posNarrow.key()),
			  "narrow-history TT entry should be present");
		check(!EngineTestAccess::tt_hits(harness.raw_engine(), posWide.key()),
			  "wide-history probe must not hit narrow-history TT entry");
		const SearchResult wideRes = harness.run(wideHist, 600, false);
		check_legal_bestmove(wideHist, wideRes, "swap1_tt_switch_wide");
		const SearchResult narrowRes = harness.run(narrowHist, 600, false);
		check_legal_bestmove(narrowHist, narrowRes, "swap1_tt_switch_narrow");
	}

	// 2. Default Freestyle opening (Swap1=0) stays center (7, 7).
	harness.configure("swap1", 0);
	harness.configure("swapable", 0);
	const SearchResult freeOpen = harness.run({}, 100, true);
	check(freeOpen.gotBestmove && !freeOpen.swap && freeOpen.bestMove == Square(7, 7),
		  "default opening with Swap1 disabled must stay (7, 7)");

	// 3. Swap1 opening (Swap1=1) plays rule-specific balance point immediately:
	//    Freestyle / Standard -> (7, 1); Renju -> (7, 2).
	harness.configure("swap1", 1);
	const SearchResult swapOpen = harness.run({}, 100, true);
	check(swapOpen.gotBestmove && !swapOpen.swap && swapOpen.bestMove == Square(7, 1),
		  "Swap1 opening on empty Freestyle board must play (7, 1)");

	if (!expectNnueSwapEval) {
		// Only switch rules in classical mode so NNUE suite retains its Freestyle fixture weight.
		Engine& engine = harness.raw_engine();
		struct RuleResetGuard {
			Engine& eng;
			~RuleResetGuard() {
				std::string err;
				eng.set_rule(Rule::Freestyle, err);
			}
		} resetGuard{engine};
		for (const auto& [rule, expectedSq, label] : std::array<std::tuple<Rule, Square, const char*>, 2>{
				 {std::make_tuple(Rule::Standard, Square(7, 1), "Standard"),
				  std::make_tuple(Rule::Renju, Square(7, 2), "Renju")}}) {
			std::string ruleErr;
			check(engine.set_rule(rule, ruleErr) && ruleErr.empty(),
				  std::string("set_rule failed for ") + label + ": " + ruleErr);
			const SearchResult ruleSwapOpen = harness.run({}, 100, true);
			check(ruleSwapOpen.gotBestmove && !ruleSwapOpen.swap && ruleSwapOpen.bestMove == expectedSq,
				  std::string("Swap1 opening on empty ") + label + " board must play its rule balance point");
		}
	}

	// 4. ply == 1 with swapable=0 (e.g. Black Turn 2 after opponent swapped) must NEVER swap.
	harness.configure("swapable", 0);
	const SearchResult noSwapReply = harness.run({Square(7, 7)}, 800, true);
	check_legal_bestmove({Square(7, 7)}, noSwapReply, "swap1_non_swapable_reply");
	check(!noSwapReply.swap, "engine must not swap when swapable=0");

	// 5. ply >= 2 even with swapable=1 must NEVER swap.
	harness.configure("swapable", 1);
	const SearchResult ply2Reply = harness.run({Square(7, 7), Square(8, 8)}, 800, true);
	check_legal_bestmove({Square(7, 7), Square(8, 8)}, ply2Reply, "swap1_ply2_no_swap");
	check(!ply2Reply.swap, "Swap1 must only allow swapping at ply == 1");

	// 6. ply == 1 with swapable=1: decision matches sign of searched score.
	const SearchResult centerSwap = harness.run({Square(7, 7)}, 1500, true);
	check_legal_bestmove({Square(7, 7)}, centerSwap, "swap1_center_probe");
	check(centerSwap.swap == (centerSwap.score < 0), "Swap1 decision must match (bestValue < 0) at ply == 1");

	// 1-node search aborts before completing iteration 1 and must never swap.
	const SearchResult oneNodeCorner = harness.run({Square(0, 0)}, 1, true);
	check_legal_bestmove({Square(0, 0)}, oneNodeCorner, "swap1_one_node_no_swap");
	check(!oneNodeCorner.swap, "aborted 1-node search without completed iteration must not swap");

	if (expectNnueSwapEval) {
		check(centerSwap.swap, "NNUE Swap1 must swap against strong center opening (7, 7)");
		const SearchResult cornerReply = harness.run({Square(0, 0)}, 2500, true);
		check_legal_bestmove({Square(0, 0)}, cornerReply, "swap1_corner_refutation");
		check(!cornerReply.swap && cornerReply.score > 0,
			  "NNUE Swap1 with border candidate expansion must refute corner (0, 0) instead of swapping");
	}

	harness.configure("swapable", 0);
	harness.configure("swap1", 0);
}

void test_rfp_margin_contracts() {
	const SearchParams params{};
	const int mNotImpNoTt = compute_rfp_margin(6, false, false, params);
	const int mImpNoTt = compute_rfp_margin(6, true, false, params);
	const int mImpWithTt = compute_rfp_margin(6, true, true, params);
	const int mDeep = compute_rfp_margin(10, false, false, params);
	check(mImpNoTt < mNotImpNoTt, "improving positions must have a tighter RFP margin");
	check(mImpWithTt > mImpNoTt, "present TT move must add a safety buffer to RFP margin");
	check(mDeep > mNotImpNoTt, "RFP margin must grow monotonically with depth");

	SearchParams steeper = params;
	steeper.futilitySlope += 10;
	steeper.futilityTtSlope += 12;
	check(compute_rfp_margin(6, false, false, steeper) > mNotImpNoTt,
		  "FutilitySlope must control non-TT RFP margin slope");
	check(compute_rfp_margin(6, true, true, steeper) > mImpWithTt, "FutilityTtSlope must control TT RFP margin slope");
}

void test_lmr_research_depth_contracts() {
	check(compute_lmr_research_depth(10, 120, 40) == 12,
		  "large LMR fail-high above bestValue + 45 + 2*newDepth must trigger deeper re-search");
	check(compute_lmr_research_depth(10, 45, 40) == 8,
		  "marginal LMR fail-high below bestValue + newDepth must trigger shallower re-search");
	check(compute_lmr_research_depth(10, 80, 40) == 10, "moderate LMR fail-high must keep nominal newDepth");
	check(compute_lmr_research_depth(10, 100, -VALUE_INFINITE) == 10,
		  "uninitialized bestValue (-VALUE_INFINITE) must not trigger deeper/shallower shift");
	check(compute_lmr_research_depth(10, mate_in(5), 0) == 10, "decisive mate value must keep nominal newDepth");
}

void test_continuation_history_ordering() {
	Position pos(RULE_BOARD_SIZE);
	const Square prev2(7, 7);
	const Square prev1(7, 8);
	play(pos, {prev2, prev1});

	auto c1 = std::make_unique<ContinuationHistory>();
	auto c2 = std::make_unique<ContinuationHistory>();
	for (auto& sideTbl : *c1)
		for (auto& row : sideTbl)
			for (auto& e : row)
				e = 0;
	for (auto& sideTbl : *c2)
		for (auto& row : sideTbl)
			for (auto& e : row)
				e = 0;

	const Square target(5, 5);
	(*c1)[P1][prev1.moveIndex()][target.moveIndex()] = 9000;
	(*c2)[P1][prev2.moveIndex()][target.moveIndex()] = 9000;

	SearchParams params{};
	params.nnuePolicyWeight = 0;
	MovePicker mp(P_main, pos, nullptr, nullptr, Square::NONE, &params, 6, c1.get(), c2.get());
	check(mp.nextMove() == target, "1-ply and 2-ply continuation history must elevate the boosted quiet response");
}

void test_opt_defense_countermove_ordering() {
	Position pos(RULE_BOARD_SIZE);
	// P1 creates an open three (7,7)-(7,8)-(7,9), giving P1 TH4 threats at (7,6) and (7,10).
	const Square lastOppMove(7, 9);
	play(pos, {Square(7, 7), Square(2, 2), Square(7, 8), Square(2, 4), lastOppMove});
	check(pos.side_to_move() == P2 && pos.st().cntT[T5][P1] == 0 && pos.st().cntT[TH4][P1] >= 2,
		  "fixture must present an opponent TH4 (non-T5) defence obligation");

	auto ch = std::make_unique<CounterMoveHistory>();
	for (auto& side : *ch)
		for (auto& entry : side)
			entry = {Square::NONE, TNone};

	SearchParams params{};
	params.nnuePolicyWeight = 0;
	params.counterMoveBonus = 200;

	for (Square preferred : {Square(7, 6), Square(7, 10)}) {
		(*ch)[P1][lastOppMove.moveIndex()] = {preferred, TNone};
		MovePicker mp(P_main, pos, nullptr, ch.get(), Square::NONE, &params, 6);
		check(mp.nextMove() == preferred, "counterMoveHistory must elevate the preferred quiet defense under opTH4");
	}
}

void test_opt_does_not_pollute_tt_eval(SearchHarness& harness) {
	// P1 has an open three (7,7)-(7,9), so P2 faces opTH4 (opT == true, opT5 == false).
	// Search must not write -parentEval into TTEntry.eval.
	const std::vector<Square> opTh4Pos{
		Square(7, 7), Square(1, 1), Square(7, 8), Square(1, 2), Square(7, 9),
	};
	const Value stored = EngineTestAccess::search_and_read_tt_eval(harness.raw_engine(), opTh4Pos, -1234, 2);
	check(stored == VALUE_NONE, "opT node must store VALUE_NONE rather than parent-negated proxy eval in TT");
}

void test_tt_threat_history_contracts() {
	// TT cutoff history bucket selection: threat moves (including legal Renju Black static-Forbid
	// false-forbidden threats classified via Position::isThreatType) route to HIST_THREAT, quiet
	// moves route to HIST_QUIET, and non-threat non-quiet entries are skipped.
	check(select_tt_cutoff_history_bucket(true, TH3) == HIST_THREAT, "TH3 threat TT move must use HIST_THREAT");
	check(select_tt_cutoff_history_bucket(true, T4) == HIST_THREAT, "T4 threat TT move must use HIST_THREAT");
	check(select_tt_cutoff_history_bucket(true, TH4) == HIST_THREAT, "TH4 threat TT move must use HIST_THREAT");
	check(select_tt_cutoff_history_bucket(false, TNone) == HIST_QUIET, "quiet TT move must use HIST_QUIET");
	check(select_tt_cutoff_history_bucket(false, Forbid) == -1, "non-threat Forbid TT entry must skip history update");

	const Position renjuPos(RULE_BOARD_SIZE, true, Rule::Renju);
	check(select_tt_cutoff_history_bucket(renjuPos.isThreatType(P1, Forbid), Forbid) == HIST_THREAT,
		  "Renju Black static-Forbid legal threat must route to HIST_THREAT");
	check(select_tt_cutoff_history_bucket(renjuPos.isThreatType(P2, Forbid), Forbid) == -1,
		  "Renju White non-threat Forbid entry must skip history update");

	// Fail-high margin bonus depth: skip <= 1-ply leaf cutoffs (depth <= 2),
	// reward strong beta cutoffs (> beta + 100) by +2 half-plies at depth >= 3.
	check(compute_history_bonus_depth(1, 500, 100) == 1, "depth-1 leaf cutoff must not get bonus depth");
	check(compute_history_bonus_depth(2, 500, 100) == 2, "depth-2 1-ply leaf cutoff must not get bonus depth");
	check(compute_history_bonus_depth(3, 200, 100) == 3, "exact beta+100 boundary must not get bonus depth");
	check(compute_history_bonus_depth(3, 201, 100) == 5, "depth-3 bestValue > beta+100 must add +2 half-plies");
	check(compute_history_bonus_depth(10, VALUE_MATE - 6, VALUE_INFINITE) == 10,
		  "PV node with beta == VALUE_INFINITE must not get bonus depth");
}

void test_tt_cutoff_contracts() {
	check(can_tt_cutoff(false, 8, 8, 150, 100, BOUND_LOWER),
		  "non-PV exact-depth fail-high TT entry (ttValue > beta) must cut off");
	check(can_tt_cutoff(false, 8, 8, 50, 100, BOUND_UPPER),
		  "non-PV exact-depth fail-low TT entry (ttValue < beta) must cut off");
	check(can_tt_cutoff(false, 10, 8, 100, 100, BOUND_EXACT), "deeper exact TT entry must cut off");
	check(!can_tt_cutoff(true, 10, 8, 150, 100, BOUND_LOWER), "PV node must never take early TT cutoff");
	check(!can_tt_cutoff(false, 7, 8, 150, 100, BOUND_LOWER), "shallower TT entry must not cut off");
	check(!can_tt_cutoff(false, 8, 8, 150, 100, BOUND_UPPER), "mismatched upper bound must not cut off above beta");
	check(!can_tt_cutoff(false, 8, 8, 50, 100, BOUND_LOWER), "mismatched lower bound must not cut off below beta");
	check(!can_tt_cutoff(false, 8, 8, VALUE_NONE, 100, BOUND_EXACT), "invalid TT value must not cut off");
}

void test_root_first_iteration_tt_move_contracts(SearchHarness& harness) {
	// 1. Pure contract checks for select_search_tt_move().
	std::vector<RootMove> rootMoves;
	rootMoves.emplace_back(Square(0, 1));
	rootMoves.emplace_back(Square(7, 7));
	rootMoves.emplace_back(Square(8, 8));

	check(select_search_tt_move(false, 0, 0, rootMoves.size(), true, Square(7, 7), rootMoves) == Square(7, 7),
		  "non-root hit must return probed TT move");
	check(select_search_tt_move(false, 0, 0, rootMoves.size(), false, Square(7, 7), rootMoves) == Square::NONE,
		  "non-root miss must return Square::NONE");
	check(select_search_tt_move(true, 0, 0, rootMoves.size(), false, Square(7, 7), rootMoves) == Square::NONE,
		  "root first iteration with TT miss must not seed unsorted rootMoves[0]");
	check(select_search_tt_move(true, 0, 0, rootMoves.size(), true, Square(7, 7), rootMoves) == Square(7, 7),
		  "root first iteration with eligible TT hit must preserve probed TT move");
	check(select_search_tt_move(true, 0, 0, rootMoves.size(), true, Square(14, 14), rootMoves) == Square::NONE,
		  "root first iteration must ignore probed TT move outside rootMoves");
	check(select_search_tt_move(true, 0, 1, rootMoves.size(), true, Square(7, 7), rootMoves) == Square::NONE,
		  "root first iteration MultiPV pvIdx>0 must not reuse pvIdx=0 TT move");
	check(select_search_tt_move(true, 1, 0, rootMoves.size(), false, Square::NONE, rootMoves) == Square(0, 1),
		  "root after completed iteration must seed pvIdx=0 from sorted rootMoves[0]");
	check(select_search_tt_move(true, 1, 1, rootMoves.size(), true, Square(8, 8), rootMoves) == Square(7, 7),
		  "root after completed iteration must seed MultiPV line from sorted rootMoves[pvIdx]");
	check(select_search_tt_move(true, 1, 3, rootMoves.size(), true, Square(7, 7), rootMoves) == Square::NONE,
		  "out-of-range pvIdx must safely return Square::NONE");

	// 2. End-to-end root depth-1 ordering & IIR immunity (cold TT vs seeded TT vs MultiPV=2).
	const std::vector<Square> moves = {Square(7, 7), Square(7, 8), Square(8, 7), Square(6, 8), Square(8, 8)};
	Position pos(RULE_BOARD_SIZE);
	play(pos, moves);
	const std::vector<Square> rawRootMoves = genRootMove(pos);
	check(rawRootMoves.size() >= 10, "expected non-trivial root candidate set");
	const Square rawFirst = rawRootMoves.front(); // Coordinate-order corner of wide candidate box.

	std::vector<std::pair<int, Square>> iterLog;
	harness.raw_engine().set_on_iter([&](const InfoIteration& info) {
		if (info.depth == 1 && info.currmovenumber == 1)
			iterLog.emplace_back(info.depth, info.currmove);
	});

	// 2a. Cold TT: depth 1 must NOT be skipped by IIR (even with iirReduction=2) and must NOT search rawFirst first.
	const SearchResult cold = harness.run_depth(moves, 1, true);
	check_legal_bestmove(moves, cold, "root depth-1 cold TT");
	check(cold.lastInfoDepth == 1, "root depth-1 cold TT must complete depth 1 without IIR reduction");
	check(!iterLog.empty(), "root depth-1 cold TT must enter root move loop");
	check(iterLog.front().second != rawFirst, "root depth-1 cold TT searched coordinate-order corner " +
												  square_name(rawFirst) + " before MovePicker policy ordering");

	// 2b. Warm TT: depth 1 must try the eligible probed TT move first.
	iterLog.clear();
	harness.clear();
	const Square seededMove = Square(9, 7);
	check(seededMove != rawFirst && pos[seededMove] == Empty && contains_move(rawRootMoves, seededMove),
		  "seededMove must be an eligible non-corner root candidate");
	EngineTestAccess::write_tt(harness.raw_engine(), pos.key(), 40, BOUND_EXACT, 4, seededMove);
	const SearchResult warm = harness.run_depth(moves, 1, false);
	check_legal_bestmove(moves, warm, "root depth-1 warm TT");
	check(!iterLog.empty() && iterLog.front().second == seededMove,
		  "root depth-1 warm TT must try probed TT move " + square_name(seededMove) + " first");

	// 2c. MultiPV=2 on cold TT: both PV lines at depth 1 must run without IIR skipping pvIdx=1,
	//     and PV2's first searched move (second currmovenumber==2 callback) must follow policy order
	//     rather than the coordinate-order corner.
	std::vector<std::pair<size_t, Square>> multiPvIter;
	harness.raw_engine().set_on_iter([&](const InfoIteration& info) {
		if (info.depth == 1 && (info.currmovenumber == 1 || info.currmovenumber == 2))
			multiPvIter.emplace_back(info.currmovenumber, info.currmove);
	});
	harness.configure("MultiPV", 2);
	const SearchResult mpv = harness.run_depth(moves, 1, true);
	harness.configure("MultiPV", 1);
	harness.raw_engine().set_on_iter([](const InfoIteration&) {});
	check_legal_bestmove(moves, mpv, "root depth-1 MultiPV=2 cold TT");
	check(mpv.lastMultiPv2Depth == 1, "root depth-1 MultiPV=2 must publish depth-1 second PV line");
	check(multiPvIter.size() == 3 && multiPvIter[0].first == 1 && multiPvIter[1].first == 2 &&
			  multiPvIter[2].first == 2,
		  "root depth-1 MultiPV=2 must emit currmovenumber sequence [1, 2, 2] across PV1 and PV2");
	check(multiPvIter[2].second != rawFirst && multiPvIter[2].second != mpv.bestMove,
		  "root depth-1 MultiPV=2 PV2 first move must follow MovePicker ordering and exclude PV1 bestmove");

	// 2d. Verify PV TT-move extension (newDepth = max(newDepth, 1)) fires on an eligible warm TT move
	//     but NOT on a cold-TT or ineligible-TT root iteration (with IIRReduction=0 so child depth=1
	//     is not immediately reduced back into qsearch).
	const SearchParams defaultParams;
	harness.configure("IIRReduction", 0);
	const SearchResult coldNoIir = harness.run_depth(moves, 1, true);
	harness.clear();
	EngineTestAccess::write_tt(harness.raw_engine(), pos.key(), 40, BOUND_EXACT, 4, seededMove);
	const SearchResult warmNoIir = harness.run_depth(moves, 1, false);
	harness.clear();
	EngineTestAccess::write_tt(harness.raw_engine(), pos.key(), 40, BOUND_EXACT, 4, Square(0, 0));
	const SearchResult ineligibleWarmNoIir = harness.run_depth(moves, 1, false);
	harness.configure("IIRReduction", static_cast<size_t>(defaultParams.iirReduction));
	check_legal_bestmove(moves, coldNoIir, "root depth-1 cold TT without IIR");
	check_legal_bestmove(moves, warmNoIir, "root depth-1 warm TT without IIR");
	check_legal_bestmove(moves, ineligibleWarmNoIir, "root depth-1 ineligible warm TT without IIR");
	check(warmNoIir.nodes > coldNoIir.nodes,
		  "eligible warm TT move at root depth 1 must trigger PV TT-move extension (more nodes than cold TT)");
	check(ineligibleWarmNoIir.nodes == coldNoIir.nodes,
		  "ineligible warm TT move at root depth 1 must behave identically to cold TT");
}

void test_root_pv_and_aborted_fallback_contracts(SearchHarness& harness) {
	// 1. Completed iterations with an unchanged best move must refresh lastBest (PV, scores,
	//    selDepth, and bound flags) without resetting lastBestMoveDepth, so a later aborted loss
	//    restores the latest completed depth rather than stale depth-1 state.
	std::vector<RootMove> rootMoves;
	rootMoves.emplace_back(Square(7, 7));
	rootMoves.emplace_back(Square(8, 8));
	CompletedBestRootState lastBest;
	int lastBestMoveDepth = 0;

	// Depth 1 completes
	rootMoves[0].pv = {Square(7, 7), Square(7, 8)};
	rootMoves[0].score = rootMoves[0].uciScore = rootMoves[0].averageScore = 15;
	rootMoves[0].selDepth = 2;
	rootMoves[0].scoreLowerbound = rootMoves[0].scoreUpperbound = false;
	check(!reconcile_iteration_best_pv(rootMoves, false, false, 1, lastBest, lastBestMoveDepth),
		  "completed depth 1 should not trigger rollback");
	check(lastBestMoveDepth == 1 && lastBest.score == 15 && lastBest.pv.size() == 2 && lastBest.selDepth == 2,
		  "depth 1 should initialize lastBest and lastBestMoveDepth");

	// Depth 10 completes with the SAME best move (7,7) but deeper PV and updated metadata
	rootMoves[0].pv = {Square(7, 7), Square(7, 8), Square(8, 7), Square(6, 6), Square(9, 9)};
	rootMoves[0].score = rootMoves[0].uciScore = 85;
	rootMoves[0].averageScore = 80;
	rootMoves[0].selDepth = 14;
	rootMoves[0].scoreLowerbound = rootMoves[0].scoreUpperbound = false;
	check(!reconcile_iteration_best_pv(rootMoves, false, false, 10, lastBest, lastBestMoveDepth),
		  "completed depth 10 should not trigger rollback");
	check(lastBestMoveDepth == 1, "unchanged best move must preserve lastBestMoveDepth for time stability");
	check(lastBest.score == 85 && lastBest.uciScore == 85 && lastBest.averageScore == 80 && lastBest.selDepth == 14 &&
			  !lastBest.scoreLowerbound && !lastBest.scoreUpperbound && lastBest.pv.size() == 5,
		  "completed iteration with unchanged best move must refresh all lastBest fields");

	// 2. Same-root-move aborted loss rollback must clear aborted bound flags and restore completed
	//    selDepth / averageScore so SearchManager::pv() never republishes an exact score as upperbound.
	rootMoves[0].pv = {Square(7, 7), Square(6, 7)};
	rootMoves[0].score = mated_in(10);
	rootMoves[0].uciScore = 40;
	rootMoves[0].averageScore = -10000;
	rootMoves[0].selDepth = 22;
	rootMoves[0].scoreUpperbound = true;
	rootMoves[0].scoreLowerbound = false;
	check(reconcile_iteration_best_pv(rootMoves, true, true, 11, lastBest, lastBestMoveDepth),
		  "same-move aborted unproven loss must roll back to last completed exact state");
	check(rootMoves[0].pv.size() == 5 && rootMoves[0].pv[0] == Square(7, 7) && rootMoves[0].score == 85 &&
			  rootMoves[0].uciScore == 85 && rootMoves[0].averageScore == 80 && rootMoves[0].selDepth == 14 &&
			  !rootMoves[0].scoreUpperbound && !rootMoves[0].scoreLowerbound,
		  "same-move rollback must restore exact score, averageScore, selDepth, PV, and clear bound flags");

	const InfoFull republished = EngineTestAccess::publish_root_move_pv(harness.raw_engine(), rootMoves[0], 10);
	check(republished.depth == 10 && republished.selDepth == 14 && republished.score == 85 &&
			  republished.bound.empty() && republished.pv.size() == 5,
		  "republishing a rolled-back worker must emit exact score with restored selDepth and empty bound");

	// 3. Different-root-move aborted loss rollback restores latest completed depth (depth 10), not depth 1.
	rootMoves[1].pv = {Square(8, 8), Square(8, 9)};
	rootMoves[1].score = rootMoves[1].uciScore = mated_in(10);
	rootMoves[1].scoreUpperbound = true;
	rootMoves[1].selDepth = 19;
	std::swap(rootMoves[0], rootMoves[1]);
	check(reconcile_iteration_best_pv(rootMoves, true, true, 11, lastBest, lastBestMoveDepth),
		  "aborted unproven loss on another root move must roll back to last completed best move");
	check(rootMoves[0].pv.size() == 5 && rootMoves[0].pv[0] == Square(7, 7) && rootMoves[0].score == 85 &&
			  rootMoves[0].uciScore == 85 && rootMoves[0].selDepth == 14 && !rootMoves[0].scoreUpperbound,
		  "different-move rollback must restore depth-10 PV, score, and clean metadata");

	// 3b. UCI `stop` or main-thread stopping helpers (`stop=true, abortedSearch=false`) mid-iteration
	//     must also roll back an unproven loss to the latest completed depth.
	rootMoves[0].pv = {Square(7, 7), Square(6, 7)};
	rootMoves[0].score = rootMoves[0].uciScore = mated_in(4);
	rootMoves[0].scoreUpperbound = true;
	rootMoves[0].selDepth = 18;
	check(reconcile_iteration_best_pv(rootMoves, false, true, 11, lastBest, lastBestMoveDepth),
		  "non-aborted stop mid-iteration with unproven loss must also roll back to last completed depth");
	check(rootMoves[0].pv.size() == 5 && rootMoves[0].pv[0] == Square(7, 7) && rootMoves[0].score == 85 &&
			  rootMoves[0].uciScore == 85 && rootMoves[0].selDepth == 14 && !rootMoves[0].scoreUpperbound,
		  "stop=true, abortedSearch=false rollback must restore depth-10 exact score and metadata");

	// 4. Depth 1 stopping before completion with an unproven loss on the first of two legal moves
	//    must keep the legal move while clearing its unproven loss score so it cannot participate in
	//    thread selection or cross-move score tracking (both for abortedSearch=true and stop-only).
	const std::vector<Square> opening{Square(7, 7), Square(7, 8)};
	Position openingPos(RULE_BOARD_SIZE);
	play(openingPos, opening);
	const Square emptyMoveA(8, 7);
	const Square emptyMoveB(8, 8);
	check(!openingPos.notin(emptyMoveA) && openingPos[emptyMoveA] == Empty && !openingPos.notin(emptyMoveB) &&
			  openingPos[emptyMoveB] == Empty,
		  "depth-1 abort fixture moves must be legal empty squares");

	for (bool abortedFlag : {true, false}) {
		std::vector<RootMove> d1Stop;
		d1Stop.emplace_back(emptyMoveA);
		d1Stop.emplace_back(emptyMoveB);
		d1Stop[0].pv = {emptyMoveA, Square(6, 6), Square(9, 9)};
		d1Stop[0].score = d1Stop[0].uciScore = d1Stop[0].averageScore = mated_in(4);
		d1Stop[0].selDepth = 5;
		d1Stop[0].scoreUpperbound = true;
		CompletedBestRootState uninitBest;
		int uninitDepth = 0;
		check(reconcile_iteration_best_pv(d1Stop, abortedFlag, true, 1, uninitBest, uninitDepth),
			  "depth-1 incomplete unproven loss must be cleared");
		check(d1Stop[0].pv.size() == 1 && d1Stop[0].pv[0] == emptyMoveA && d1Stop[0].score == -VALUE_INFINITE &&
				  d1Stop[0].uciScore == -VALUE_INFINITE && d1Stop[0].averageScore == -VALUE_INFINITE &&
				  d1Stop[0].selDepth == 0 && !d1Stop[0].scoreUpperbound && !d1Stop[0].scoreLowerbound,
			  "depth-1 incomplete stop must preserve legal move and clear unproven loss score and metadata");
	}

	std::vector<RootMove> d1Abort;
	d1Abort.emplace_back(emptyMoveA);
	d1Abort.emplace_back(emptyMoveB);
	d1Abort[0].pv = {emptyMoveA, Square(6, 6), Square(9, 9)};
	d1Abort[0].score = d1Abort[0].uciScore = d1Abort[0].averageScore = mated_in(4);
	d1Abort[0].selDepth = 5;
	d1Abort[0].scoreUpperbound = true;
	CompletedBestRootState uninitBest;
	int uninitDepth = 0;
	check(reconcile_iteration_best_pv(d1Abort, true, true, 1, uninitBest, uninitDepth),
		  "depth-1 aborted unproven loss must be cleared");

	// Multi-thread selection must never prefer a cleared depth-1 abort over a scored thread
	// (including when the scored thread has the same move with a 2-ply PV).
	RootMove scoredMove(emptyMoveA);
	scoredMove.pv = {emptyMoveA, Square(6, 6)};
	scoredMove.score = scoredMove.uciScore = scoredMove.averageScore = 20;
	scoredMove.selDepth = 2;
	check(EngineTestAccess::select_best_thread_id(harness.raw_engine(), scoredMove, 1, d1Abort[0], 0) == 0,
		  "get_best_thread must not choose helper thread with cleared depth-1 unproven loss");
	check(EngineTestAccess::select_best_thread_id(harness.raw_engine(), d1Abort[0], 0, scoredMove, 1) == 1,
		  "get_best_thread must prefer scored helper over main thread with cleared depth-1 unproven loss");

	// Cross-move score tracking must not record an unscored / cleared depth-1 abort.
	const auto [bestSq, prevState] =
		EngineTestAccess::run_unscored_aborted_start_searching(harness.raw_engine(), opening, d1Abort[0]);
	check(bestSq == emptyMoveA && !openingPos.notin(bestSq) && openingPos[bestSq] == Empty,
		  "unscored depth-1 abort must return a legal empty root move for the position");
	check(prevState.score == VALUE_INFINITE && prevState.avgScore == VALUE_INFINITE && prevState.side == Empty &&
			  prevState.moves.empty(),
		  "unscored depth-1 abort must reset cross-move score context instead of recording an unproven loss");

	// 5. When the main thread itself rolls back an incomplete iteration's unproven loss to the last
	//    completed depth, start_searching() must republish that completed-depth info before bestmove.
	RootMove restoredMove(emptyMoveA);
	restoredMove.pv = {emptyMoveA, Square(6, 6), Square(9, 9), Square(5, 5), Square(10, 10)};
	restoredMove.score = restoredMove.uciScore = restoredMove.averageScore = -501;
	restoredMove.selDepth = 11;
	restoredMove.scoreLowerbound = restoredMove.scoreUpperbound = false;
	const InfoFull mainRepublished =
		EngineTestAccess::run_main_thread_rolled_back_start_searching(harness.raw_engine(), opening, restoredMove, 8);
	check(mainRepublished.depth == 8 && mainRepublished.selDepth == 11 && mainRepublished.score == -501 &&
			  mainRepublished.bound.empty() && mainRepublished.pv == restoredMove.pv,
		  "main-thread rollback must republish completed depth, exact score, empty bound, and restored PV");

	// End-to-end check on bench position 6 at 317 nodes (classical, Threads=1, Hash=16):
	// the final UCI info line before bestmove must match the final adopted score, bound, and PV.
	const std::vector<Square> rollbackReproPos{
		Square(3, 7), Square(4, 7), Square(0, 0), Square(5, 7), Square(2, 4),
		Square(6, 7), Square(4, 1), Square(7, 6), Square(6, 5), Square(7, 8),
	};
	const SearchResult reproRes = harness.run(rollbackReproPos, 317, true);
	check_legal_bestmove(rollbackReproPos, reproRes, "rollback_repro_pos6_317");
	check(reproRes.gotInfo && reproRes.lastInfoScore == reproRes.score &&
			  reproRes.lastInfoBound == reproRes.finalBound && reproRes.lastInfoPv == reproRes.pv,
		  "final UCI info before bestmove must match adopted score, bound, and PV after rollback");

	// 6. MultiPV=2 rollback must only republish the restored primary PV line at completedDepth
	//    without downgrading an untouched completed secondary PV line to completedDepth - 1.
	RootMove secondaryMove(emptyMoveB);
	secondaryMove.pv = {emptyMoveB, Square(5, 8), Square(8, 5)};
	secondaryMove.score = -VALUE_INFINITE; // not yet updated in the aborted next iteration
	secondaryMove.previousScore = -540;
	secondaryMove.uciScore = -540;
	secondaryMove.selDepth = 9;
	const std::vector<InfoFull> multiPvRepublished = EngineTestAccess::run_multipv_rolled_back_start_searching(
		harness.raw_engine(), opening, {restoredMove, secondaryMove}, 8);
	check(multiPvRepublished.size() == 1 && multiPvRepublished[0].multiPV == 1 && multiPvRepublished[0].depth == 8 &&
			  multiPvRepublished[0].score == -501 && multiPvRepublished[0].bound.empty() &&
			  multiPvRepublished[0].pv == restoredMove.pv,
		  "MultiPV rollback republication must emit only the restored primary line at completedDepth");

	// End-to-end MultiPV=2 check on bench position 6 (both 550 and 1030 nodes):
	// the secondary line's final reported depth must not regress below its completed depth.
	harness.configure("MultiPV", 2);
	for (std::size_t nodeBudget : {std::size_t(550), std::size_t(1030)}) {
		const SearchResult multiPvRes = harness.run(rollbackReproPos, nodeBudget, true);
		check_legal_bestmove(rollbackReproPos, multiPvRes, "rollback_repro_pos6_multipv2");
		check(multiPvRes.gotInfo && multiPvRes.lastInfoScore == multiPvRes.score &&
				  multiPvRes.lastInfoBound == multiPvRes.finalBound && multiPvRes.lastInfoPv == multiPvRes.pv,
			  "MultiPV=2 final primary UCI info must match adopted score, bound, and PV");
		check(multiPvRes.maxMultiPv2Depth > 0 && multiPvRes.lastMultiPv2Depth == multiPvRes.maxMultiPv2Depth,
			  "MultiPV=2 rollback must not downgrade the secondary PV line's reported depth");
	}
	harness.configure("MultiPV", 1);
}

void test_single_forced_move_modes_and_tt_probe(SearchHarness& harness) {
	// 1. Cold-TT clock mode on a single forced defense must return instantly with VALUE_NONE (no bogus depth-1 score).
	const std::vector<Square> singleDefense{
		Square(0, 7), Square(14, 0), Square(1, 7), Square(14, 1), Square(2, 7), Square(14, 2), Square(3, 7),
	};
	const SearchResult coldClock = harness.run_clock(singleDefense, 60000, 60000, 500, 500, true);
	check(coldClock.gotBestmove && !coldClock.noMoves && coldClock.bestMove == Square(4, 7) && !coldClock.pv.empty() &&
			  coldClock.pv.front() == Square(4, 7),
		  "single forced clock move must legally block T5 at (4,7)");
	check(coldClock.nodes == 0 && coldClock.gotInfo && coldClock.lastInfoDepth == 0 &&
			  !is_valid(coldClock.lastInfoScore) && !is_valid(coldClock.score),
		  "cold-TT single forced move in clock mode must report depth=0 and VALUE_NONE score");

	// 2. Clock mode on own immediate winning T5 must still report exact mate_in(0).
	const std::vector<Square> ownWin{
		Square(0, 7), Square(12, 1), Square(1, 7), Square(12, 3),
		Square(2, 7), Square(12, 0), Square(3, 7), Square(12, 2),
	};
	const SearchResult winClock = harness.run_clock(ownWin, 60000, 60000, 500, 500, true);
	check(winClock.gotBestmove && !winClock.noMoves && winClock.bestMove == Square(4, 7) && !winClock.pv.empty() &&
			  winClock.pv.front() == Square(4, 7) && winClock.nodes == 0 && winClock.lastInfoScore == mate_in(0),
		  "immediate T5 single move in clock mode must report exact mate_in(0)");

	// 3. Non-clock mode (nodes/movetime/depth) must search past depth 1 on a forced move to warm TT and get real eval.
	const SearchResult deepNonClock = harness.run(singleDefense, 4096, true);
	check_legal_bestmove(singleDefense, deepNonClock, "single_forced_non_clock");
	check(deepNonClock.bestMove == Square(4, 7) && deepNonClock.lastInfoDepth >= 5 &&
			  is_valid(deepNonClock.lastInfoScore),
		  "non-clock single forced move must search past depth 1 and produce a valid score");

	// 4. Subsequent clock-mode search with a completed deep TT entry reuses the exact TT score at 0 nodes.
	//    Use a fixed-depth warm-up rather than a node-budget abort so the child TT entry is guaranteed
	//    to have resolved its aspiration window (BOUND_EXACT) regardless of minor node-count shifts.
	const SearchResult exactWarm = harness.run_depth(singleDefense, 6, true);
	check_legal_bestmove(singleDefense, exactWarm, "single_forced_exact_warm_depth");
	check(exactWarm.bestMove == Square(4, 7) && exactWarm.lastInfoDepth == 6 && is_valid(exactWarm.lastInfoScore),
		  "fixed-depth forced move search must complete depth 6 with a valid exact score");
	const SearchResult warmClock = harness.run_clock(singleDefense, 60000, 60000, 500, 500, false);
	check(warmClock.gotBestmove && !warmClock.noMoves && warmClock.bestMove == Square(4, 7) && !warmClock.pv.empty() &&
			  warmClock.pv.front() == Square(4, 7) && warmClock.nodes == 0 && warmClock.lastInfoDepth >= 6 &&
			  warmClock.lastInfoScore == exactWarm.lastInfoScore && warmClock.lastInfoBound.empty(),
		  "warm-TT single forced move in clock mode must reuse deep exact TT evaluation at 0 nodes");

	// 5. Guard symmetry: setting timeout_turn alongside clock limits must NOT trigger the clock-only fast path.
	const SearchResult mixedMovetimeClock = harness.run_clock(singleDefense, 60000, 60000, 500, 500, true, 100);
	check_legal_bestmove(singleDefense, mixedMovetimeClock, "single_forced_mixed_movetime_clock");
	check(mixedMovetimeClock.bestMove == Square(4, 7) && mixedMovetimeClock.lastInfoDepth >= 2 &&
			  is_valid(mixedMovetimeClock.lastInfoScore),
		  "mixed clock + movetime must bypass the 0-node clock fast path and search normally");

	// 6. Child checkMate branch: forced block leaves opponent with an unblocked TH4 -> mated_in(3) at 0 nodes.
	const std::vector<Square> childMateDefense{
		Square(0, 7),  Square(14, 0), Square(1, 7),	 Square(14, 2), Square(2, 7),	Square(14, 4), Square(3, 7),
		Square(14, 6), Square(7, 7),  Square(14, 8), Square(7, 8),	Square(14, 10), Square(7, 9),
	};
	{
		Position childMatePos(RULE_BOARD_SIZE);
		play(childMatePos, childMateDefense);
		check(genRootMove(childMatePos) == std::vector<Square>{Square(4, 7)},
			  "child-mate fixture must have sole forced defense (4,7)");
	}
	const SearchResult childMateClock = harness.run_clock(childMateDefense, 60000, 60000, 500, 500, true);
	check(childMateClock.gotBestmove && !childMateClock.noMoves && childMateClock.bestMove == Square(4, 7) &&
			  childMateClock.nodes == 0 && childMateClock.lastInfoDepth == 1 &&
			  childMateClock.lastInfoScore == mated_in(3) && childMateClock.score == mated_in(3),
		  "clock-mode forced defense leaving opponent TH4 must report mated_in(3) at 0 nodes");

	// 7. Full-board draw branch: 224-stone 5-free board with 1 empty square -> VALUE_DRAW at 0 nodes.
	// Pattern color(x, y) = ((x / 2) + y) % 2 has max run length 2 in all 4 directions (113 zeros, 112 ones);
	// omitting (0, 0) leaves 112 P1 + 112 P2 stones with sole non-T5 move (0, 0).
	std::vector<Square> p1Stones;
	std::vector<Square> p2Stones;
	p1Stones.reserve(112);
	p2Stones.reserve(112);
	for (int x = 0; x < RULE_BOARD_SIZE; ++x) {
		for (int y = 0; y < RULE_BOARD_SIZE; ++y) {
			if (x == 0 && y == 0)
				continue;
			if (((x / 2) + y) % 2 == 0)
				p1Stones.emplace_back(x, y);
			else
				p2Stones.emplace_back(x, y);
		}
	}
	check(p1Stones.size() == 112 && p2Stones.size() == 112, "224-stone draw fixture stone counts mismatched");
	std::vector<Square> lastSquareDraw;
	lastSquareDraw.reserve(224);
	for (std::size_t i = 0; i < 112; ++i) {
		lastSquareDraw.push_back(p1Stones[i]);
		lastSquareDraw.push_back(p2Stones[i]);
	}
	{
		Position drawPos(RULE_BOARD_SIZE);
		play(drawPos, lastSquareDraw);
		check(drawPos.type(P1, Square(0, 0)) != T5 && genRootMove(drawPos) == std::vector<Square>{Square(0, 0)},
			  "224-stone draw fixture must have sole non-winning move (0,0)");
	}
	const SearchResult drawClock = harness.run_clock(lastSquareDraw, 60000, 60000, 500, 500, true);
	check(drawClock.gotBestmove && !drawClock.noMoves && drawClock.bestMove == Square(0, 0) && drawClock.nodes == 0 &&
			  drawClock.lastInfoDepth == 1 && drawClock.lastInfoScore == VALUE_DRAW && drawClock.score == VALUE_DRAW,
		  "last-square full-board draw in clock mode must report VALUE_DRAW at 0 nodes");

	// 8. Decisive TT bound inversion: child BOUND_UPPER loss -> root win lowerbound;
	//    child BOUND_LOWER win -> root loss upperbound.
	Position childAfterDefense(RULE_BOARD_SIZE);
	play(childAfterDefense, singleDefense);
	Opening::expandBorderCandidates(childAfterDefense, singleDefense);
	childAfterDefense.make_move(Square(4, 7));
	const Key childKey = childAfterDefense.key();

	harness.clear();
	EngineTestAccess::write_tt(harness.raw_engine(), childKey, mated_in(4), BOUND_UPPER, 8, Square(7, 7));
	const SearchResult lowerBoundClock = harness.run_clock(singleDefense, 60000, 60000, 500, 500, false);
	check(lowerBoundClock.gotBestmove && lowerBoundClock.bestMove == Square(4, 7) && lowerBoundClock.nodes == 0 &&
			  lowerBoundClock.lastInfoDepth == 8 && lowerBoundClock.lastInfoScore == mate_in(5) &&
			  lowerBoundClock.lastInfoBound == "lowerbound" && lowerBoundClock.finalBound == "lowerbound",
		  "child BOUND_UPPER decisive loss must invert to root win lowerbound at 0 nodes");

	harness.clear();
	EngineTestAccess::write_tt(harness.raw_engine(), childKey, mate_in(4), BOUND_LOWER, 9, Square(7, 7));
	const SearchResult upperBoundClock = harness.run_clock(singleDefense, 60000, 60000, 500, 500, false);
	check(upperBoundClock.gotBestmove && upperBoundClock.bestMove == Square(4, 7) && upperBoundClock.nodes == 0 &&
			  upperBoundClock.lastInfoDepth == 9 && upperBoundClock.lastInfoScore == mated_in(5) &&
			  upperBoundClock.lastInfoBound == "upperbound" && upperBoundClock.finalBound == "upperbound",
		  "child BOUND_LOWER decisive win must invert to root loss upperbound at 0 nodes");
}

void test_singular_root_clock_stop(SearchHarness& harness) {
	// 1. Pure guard contracts for should_stop_singular_root.
	check(!should_stop_singular_root(false, 1, 2, 12, 2, 0), "non-clock mode must never singular-stop");
	check(!should_stop_singular_root(true, 2, 2, 12, 2, 0), "MultiPV > 1 must never singular-stop");
	check(!should_stop_singular_root(true, 1, 1, 12, 2, 0), "single root move uses fast path, not singularRoot");
	check(!should_stop_singular_root(true, 1, 2, 7, 1, 0), "must reach minimum confirmation depth before stopping");
	check(!should_stop_singular_root(true, 1, 2, 10, 5, 0), "must confirm for required consecutive iterations");
	check(!should_stop_singular_root(true, 1, 2, 12, 2, mated_in(10)), "proven loss must not singular-stop");
	check(should_stop_singular_root(true, 1, 2, 12, 2, -40),
		  "confirmed singular surviving move in clock mode must stop");

	// 2. Live fixture with 4 root defenses {2,7, 3,7, 7,7, 8,7} against White's TH4 (4,7-5,7-6,7):
	//    blocking anywhere except (7,7) loses immediately to White's TH4/T4H3 at (7,7), leaving (7,7)
	//    as the sole non-mated defense. Clock mode stops after confirmation depth; fixed-depth ignores it.
	const std::vector<Square> singularDefense{
		Square(0, 0), Square(4, 7),	 Square(5, 6), Square(5, 7),   Square(5, 8),
		Square(6, 7), Square(0, 14), Square(7, 6), Square(14, 14), Square(7, 8),
	};
	Position checkPos(RULE_BOARD_SIZE);
	play(checkPos, singularDefense);
	check(move_set(genRootMove(checkPos)) == move_set({Square(2, 7), Square(3, 7), Square(7, 7), Square(8, 7)}),
		  "singularDefense fixture must produce the 4 TH4 defenses {2,7, 3,7, 7,7, 8,7}");

	const SearchResult clockRes = harness.run_clock(singularDefense, 60000, 60000, 500, 500, true);
	check_legal_bestmove(singularDefense, clockRes, "singular_root_clock");
	check(clockRes.bestMove == Square(7, 7) && clockRes.lastInfoDepth >= 8 && clockRes.lastInfoDepth <= 14 &&
			  !is_loss(clockRes.score),
		  "clock mode with sole non-mated root defense must pick (7,7) and stop early after confirmation");

	const SearchResult depthRes = harness.run_depth(singularDefense, 16, true);
	check_legal_bestmove(singularDefense, depthRes, "singular_root_depth");
	check(depthRes.bestMove == Square(7, 7) && depthRes.lastInfoDepth == 16,
		  "fixed-depth mode must ignore singularRoot clock early-stop and reach requested depth");
}

void test_border_opening_candidates_without_swap1(SearchHarness& harness, bool nnueLoaded) {
	// 1. Border opening (7, 1) expands distance-3 candidates (e.g. 7,4) independent of Swap1.
	{
		Position pos(RULE_BOARD_SIZE);
		pos.make_move(Square(7, 1));
		const auto beforeRoot = move_set(genRootMove(pos));
		check(pos.cand(Square(7, 4)), "compact SQUARE2_LINE3 must emit collinear dist=3 (7, 4) from (7, 1)");
		check(!pos.cand(Square(6, 4)) && !pos.cand(Square(8, 4)),
			  "compact SQUARE2_LINE3 should not emit non-collinear dist=3 corners (6, 4)/(8, 4) from (7, 1)");
		check(beforeRoot.count(Square(7, 4)._sq) && beforeRoot.count(Square(6, 4)._sq) &&
				  beforeRoot.count(Square(8, 4)._sq),
			  "wide SQUARE3_LINE4 root must natively include distance-3 replies (6,4), (7,4), (8,4) from (7,1)");
		Opening::expandBorderCandidates(pos, {Square(7, 1)});
		const auto after = move_set(genRootMove(pos));
		check(pos.cand(Square(6, 4)) && pos.cand(Square(8, 4)),
			  "border expansion must also propagate distance-3 corners (6,4)/(8,4) into compact interior candCol");
		check(after.count(Square(7, 4)._sq) && after.count(Square(6, 4)._sq) && after.count(Square(8, 4)._sq),
			  "border expansion must include distance-3 replies (6,4), (7,4), (8,4) from (7,1)");
	}

	// 2. Interior-first openings must be untouched (zero extra candidates, zero TT key change).
	{
		const std::vector<Square> centerFirst{Square(7, 7), Square(7, 1)};
		Position pos(RULE_BOARD_SIZE);
		play(pos, centerFirst);
		const Key keyBefore = pos.key();
		const auto movesBefore = move_set(genRootMove(pos));
		Opening::expandBorderCandidates(pos, centerFirst);
		check(pos.key() == keyBefore && move_set(genRootMove(pos)) == movesBefore,
			  "interior-first opening must not alter candidates or TT key");
	}

	// 3. End-to-end with Swap1=false: NNUE must find the distance-3 refutation (7, 4) against (7, 1).
	if (nnueLoaded) {
		const SearchParams defaults{};
		harness.configure("NNUEPolicyWeight", static_cast<size_t>(defaults.nnuePolicyWeight));
		harness.configure("NNUEValueScale", static_cast<size_t>(defaults.nnueValueScale));
		harness.configure("swap1", 0);
		harness.configure("swapable", 0);
		const SearchResult res = harness.run({Square(7, 1)}, 4096, true);
		check_legal_bestmove({Square(7, 1)}, res, "non_swap1_border_7_1");
		check(res.bestMove == Square(7, 4),
			  "non-Swap1 NNUE search against (7,1) must find distance-3 refutation (7,4), got " +
				  square_name(res.bestMove));
	}
}

void test_shorter_mate_contracts(SearchHarness& harness) {
	// Non-timed fixed-depth search (and go infinite analysis) must NOT stop prematurely on provenWin,
	// while timed clock and movetime searches keep provenWin early-exit intact.
	const std::vector<Square> ownTH4{
		Square(3, 7), Square(14, 0), Square(4, 7), Square(14, 2), Square(5, 7), Square(14, 4),
	};
	const SearchResult depthRes = harness.run_depth(ownTH4, 10, true);
	check_legal_bestmove(ownTH4, depthRes, "shorter_mate_non_timed_depth");
	check(depthRes.lastInfoDepth == 10 && is_win(depthRes.score),
		  "non-timed fixed-depth search on proven win must continue to requested depth instead of stopping early");

	const SearchResult clockRes = harness.run_clock(ownTH4, 60000, 60000, 500, 500, true);
	check_legal_bestmove(ownTH4, clockRes, "shorter_mate_timed_clock");
	check(clockRes.lastInfoDepth <= 4 && is_win(clockRes.score),
		  "timed clock search on proven win must still stop early once rootDepth proves the mate");

	const SearchResult movetimeRes = harness.run_clock(ownTH4, 0, 0, 0, 0, true, 5000);
	check_legal_bestmove(ownTH4, movetimeRes, "shorter_mate_timed_movetime");
	check(movetimeRes.lastInfoDepth <= 4 && is_win(movetimeRes.score),
		  "timed movetime search on proven win must still stop early once rootDepth proves the mate");
}

void test_pv_completion_across_forced_moves_and_tt(SearchHarness& harness) {
	auto ends_in_five = [](const std::vector<Square>& baseMoves, const std::vector<Square>& pv) -> bool {
		if (pv.empty())
			return false;
		Position pos(RULE_BOARD_SIZE);
		play(pos, baseMoves);
		for (std::size_t i = 0; i < pv.size(); ++i) {
			const Square sq = pv[i];
			if (!sq.is_ok() || pos.notin(sq) || pos[sq] != Empty)
				return false;
			const Piece stm = pos.side_to_move();
			const bool wins = pos.type(stm, sq) == T5;
			pos.make_move(sq);
			if (wins)
				return i + 1 == pv.size();
		}
		return false;
	};

	// 1. Warm-TT singleForcedMove in clock mode must extend its PV from TT at 0 nodes instead of truncating to 1 ply.
	const std::vector<Square> singleDefense{
		Square(0, 7), Square(14, 0), Square(1, 7), Square(14, 1), Square(2, 7), Square(14, 2), Square(3, 7),
	};
	const SearchResult exactWarm = harness.run_depth(singleDefense, 6, true);
	check_legal_bestmove(singleDefense, exactWarm, "pv_complete_warm_depth");
	const SearchResult warmClock = harness.run_clock(singleDefense, 60000, 60000, 500, 500, false);
	check(warmClock.gotBestmove && warmClock.bestMove == Square(4, 7) && warmClock.nodes == 0 &&
			  warmClock.lastInfoPv == warmClock.pv && warmClock.pv.size() >= 3,
		  "warm-TT singleForcedMove clock search must extend PV from TT at 0 nodes");
	{
		Position pvPos(RULE_BOARD_SIZE);
		play(pvPos, singleDefense);
		for (Square sq : warmClock.pv) {
			check(sq.is_ok() && !pvPos.notin(sq) && pvPos[sq] == Empty, "warm-TT extended PV move must be legal");
			pvPos.make_move(sq);
		}
	}

	// 2. Own TH4 mate (checkMate mate_in(ply + 2)) must complete all 3 plies to five-in-a-row.
	const std::vector<Square> ownTH4{
		Square(3, 7), Square(14, 0), Square(4, 7), Square(14, 2), Square(5, 7), Square(14, 4),
	};
	const SearchResult th4Res = harness.run_depth(ownTH4, 4, true);
	check_legal_bestmove(ownTH4, th4Res, "pv_complete_th4");
	check(th4Res.pv.size() == 3 && th4Res.lastInfoPv == th4Res.pv && ends_in_five(ownTH4, th4Res.pv),
		  "TH4 forced win PV must complete all 3 plies through forced block to five-in-a-row");

	// 3. Unstoppable T4H3 mate (checkMate mate_in(ply + 4)) must complete all 5 plies to five-in-a-row.
	const std::vector<Square> ownT4H3{
		Square(5, 7),  Square(4, 7), Square(6, 7),	Square(14, 2), Square(8, 7),
		Square(14, 4), Square(7, 6), Square(14, 6), Square(7, 8),  Square(14, 8),
	};
	{
		Position p(RULE_BOARD_SIZE);
		play(p, ownT4H3);
		check(p.type(P1, Square(7, 7)) == T4H3 && p.st().cntT[TH4][P1] == 0,
			  "ownT4H3 fixture must have T4H3 without immediate TH4");
	}
	const SearchResult t4h3Res = harness.run_depth(ownT4H3, 6, true);
	check_legal_bestmove(ownT4H3, t4h3Res, "pv_complete_t4h3");
	check(t4h3Res.pv.size() == 5 && t4h3Res.lastInfoPv == t4h3Res.pv && ends_in_five(ownT4H3, t4h3Res.pv),
		  "T4H3 forced win PV must complete all 5 plies through forced replies to five-in-a-row");

	// 4. Unstoppable TDH3 mate (checkMate mate_in(ply + 4)) must also complete all 5 plies to five-in-a-row.
	const std::vector<Square> ownTDH3{
		Square(6, 7), Square(0, 0),	 Square(8, 7), Square(14, 0),
		Square(7, 6), Square(0, 14), Square(7, 8), Square(14, 14),
	};
	{
		Position p(RULE_BOARD_SIZE);
		play(p, ownTDH3);
		check(p.type(P1, Square(7, 7)) == TDH3 && p.st().cntT[T4][P2] == 0 && p.st().cntT[TH4][P1] == 0,
			  "ownTDH3 fixture must have unstoppable TDH3 without opponent counter-four");
	}
	const SearchResult tdh3Res = harness.run_depth(ownTDH3, 6, true);
	check_legal_bestmove(ownTDH3, tdh3Res, "pv_complete_tdh3");
	check(tdh3Res.pv.size() == 5 && tdh3Res.lastInfoPv == tdh3Res.pv && ends_in_five(ownTDH3, tdh3Res.pv),
		  "TDH3 forced win PV must complete all 5 plies through forced replies to five-in-a-row");

	// 5. Double jump-three (TDH3 producing only 2 TH4 squares after 7,7) must also complete all 5 plies.
	const std::vector<Square> jumpTDH3{
		Square(5, 7), Square(0, 0),	 Square(8, 7), Square(14, 0),
		Square(7, 5), Square(0, 14), Square(7, 8), Square(14, 14),
	};
	{
		Position p(RULE_BOARD_SIZE);
		play(p, jumpTDH3);
		check(p.type(P1, Square(7, 7)) == TDH3 && p.st().cntT[T4][P2] == 0 && p.st().cntT[TH4][P1] == 0,
			  "jumpTDH3 fixture must have unstoppable double jump-three TDH3");
		p.make_move(Square(7, 7));
		check(p.st().cntT[TH4][P1] == 2, "double jump-three after (7,7) must leave exactly 2 TH4 squares");
	}
	const SearchResult jumpTdh3Res = harness.run_depth(jumpTDH3, 10, true);
	check_legal_bestmove(jumpTDH3, jumpTdh3Res, "pv_complete_jump_tdh3");
	check(jumpTdh3Res.pv.size() == 5 && jumpTdh3Res.lastInfoPv == jumpTdh3Res.pv &&
			  ends_in_five(jumpTDH3, jumpTdh3Res.pv),
		  "double jump-three TDH3 forced win PV must complete all 5 plies to five-in-a-row");

	// 6. Display-time PV completion must not mutate raw RootMove::pv or bias multi-thread get_best_thread().
	{
		RootMove mainRm(Square(6, 7));
		mainRm.pv = {Square(6, 7)};
		mainRm.score = mainRm.uciScore = mainRm.previousScore = mate_in(2);
		RootMove helperRm(Square(6, 7));
		helperRm.pv = {Square(6, 7), Square(2, 7)};
		helperRm.score = helperRm.uciScore = helperRm.previousScore = mate_in(2);
		const auto sel =
			EngineTestAccess::publish_and_select_best_thread(harness.raw_engine(), ownTH4, mainRm, 6, helperRm, 6);
		check(sel.publishedPvLen == 3, "published info PV must be completed to 3 plies for ownTH4");
		check(sel.rawMainPvLen == 1, "publishing info PV must not mutate main thread's raw search PV");
		check(sel.selectedThreadId == 1,
			  "display PV completion must not alter get_best_thread() tie-breaking between threads");
	}

	// 7. Read-only TT probe used by PV completion must never refresh TT entry generation.
	{
		const auto ro = EngineTestAccess::check_probe_readonly_generation(harness.raw_engine());
		check(ro.placedInSample, "failed to place TT entry in sampled hashfull buckets");
		check(ro.hashfullAfterNewSearch == 0, "new_search must age previous-generation TT entries out of hashfull(0)");
		check(ro.roHit && ro.roMove == Square(7, 7) && ro.roValue == 42,
			  "probe_readonly must read stored TT entry accurately");
		check(ro.hashfullAfterReadonly == 0, "probe_readonly must not refresh TT entry generation");
		check(ro.rwHit && ro.hashfullAfterMutating > 0, "mutating probe should still refresh TT entry generation");
	}
}

void test_wide_fallback_single_move_policy_consistency() {
	// On (0,2)-(2,2) at depth 8, SQUARE3_LINE4 \ SQUARE2_LINE3 contains only a single
	// square (6,2) after exhausting the 48 compact candidates. Both with and without a
	// prior TT move, lazy wide fallback already follows prior searched moves, so
	// MovePicker::extraScore() must still evaluate NNUE policy consistently for Policy-LMR.
	Position pos(RULE_BOARD_SIZE);
	const std::vector<Square> seq{Square(0, 2), Square(2, 2)};
	play(pos, seq);
	Opening::expandBorderCandidates(pos, seq);
	const SearchParams params{};

	auto runFallback = [&](Square ttMove) -> std::pair<bool, int> {
		MovePicker mp(P_main, pos, nullptr, nullptr, ttMove, &params, 8, nullptr, nullptr, false);
		int compactCount = 0;
		for (Square m = mp.nextMove(); m != Square::NONE; m = mp.nextMove())
			compactCount++;
		check(compactCount == 48, "expected 48 compact SQUARE2_LINE3 candidates on (0,2)-(2,2)");
		check(mp.tryExpandWide(), "lazy wide fallback must expand single remainder (6,2)");
		const Square wideMove = mp.nextMove();
		check(wideMove == Square(6, 2), "expected single wide remainder (6,2), got " + square_name(wideMove));
		const bool hasPol = mp.hasPolicyScore();
		const int score = mp.curMoveScore();
		check(mp.nextMove() == Square::NONE, "wide remainder on (0,2)-(2,2) must contain only one move");
		return {hasPol, score};
	};

	const auto [hasPolNoTt, scoreNoTt] = runFallback(Square::NONE);
	const auto [hasPolWithTt, scoreWithTt] = runFallback(Square(1, 2));
	check(hasPolNoTt && hasPolWithTt,
		  "single-move lazy wide fallback must evaluate NNUE policy with and without ttMove");
	check(scoreNoTt == scoreWithTt, "single-move lazy wide fallback policy score must match with and without ttMove");
}

void test_rule_profile_and_param_overrides(SearchHarness& harness) {
	// Rule enum parsing, bitmask alignment with Rapfi headers, and formatting.
	check(ruleMaskBit(Rule::Freestyle) == 0x1u, "Freestyle rule mask bit must be 0x1");
	check(ruleMaskBit(Rule::Standard) == 0x2u, "Standard rule mask bit must be 0x2");
	check(ruleMaskBit(Rule::Renju) == 0x4u, "Renju rule mask bit must be 0x4");
	check(parseRule("freestyle") == Rule::Freestyle, "parseRule must accept lowercase freestyle");
	check(parseRule("STANDARD") == Rule::Standard, "parseRule must accept uppercase STANDARD");
	check(parseRule("Renju") == Rule::Renju, "parseRule must accept mixed-case Renju");
	check(!parseRule("") && !parseRule("caro"), "parseRule must reject unknown rule names");
	check(formatRuleMask(0) == "none", "formatRuleMask(0) must be 'none'");
	check(formatRuleMask(0x1u) == "freestyle", "formatRuleMask(0x1) must be 'freestyle'");
	check(formatRuleMask(0x3u) == "freestyle, standard", "formatRuleMask(0x3) must list freestyle and standard");
	check(formatRuleMask(0x7u) == "freestyle, standard, renju", "formatRuleMask(0x7) must list all three rules");
	check(formatRuleMask(0x8u) == "other", "formatRuleMask(0x8) must report unknown bits as 'other'");
	check(formatRuleMask(0x9u) == "freestyle, other", "formatRuleMask(0x9) must combine known and unknown bits");

	// Rule metadata invariants.
	check(ruleUsesSymmetricWeights(Rule::Freestyle) && !ruleUsesExactFive(Rule::Freestyle, P1) &&
			  !ruleUsesExactFive(Rule::Freestyle, P2) && ruleZobristSalt(Rule::Freestyle) == 0ULL,
		  "Freestyle rule must be symmetric, 5+ winning, and keep zobristSalt == 0 for NFC");
	check(ruleUsesSymmetricWeights(Rule::Standard) && ruleUsesExactFive(Rule::Standard, P1) &&
			  ruleUsesExactFive(Rule::Standard, P2) && ruleZobristSalt(Rule::Standard) != 0ULL,
		  "Standard rule must be symmetric, exact-5 for both sides, and have non-zero zobristSalt");
	check(!ruleUsesSymmetricWeights(Rule::Renju) && ruleUsesExactFive(Rule::Renju, P1) &&
			  !ruleUsesExactFive(Rule::Renju, P2) && ruleZobristSalt(Rule::Renju) != 0ULL &&
			  ruleZobristSalt(Rule::Renju) != ruleZobristSalt(Rule::Standard),
		  "Renju rule must be asymmetric (Black exact-5, White 5+) and have distinct non-zero zobristSalt");

	// Parameter layering: non-overridden params inherit active rule defaults; explicit overrides stick.
	SearchParams customDefaults = defaultSearchParams(Rule::Renju);
	customDefaults.razorBase = 99;
	customDefaults.policyLmrBias = 320;
	customDefaults.timeMovesToGo = 28;
	const SearchParams resolved = resolveSearchParams(customDefaults, [](std::string_view name) -> std::optional<int> {
		if (name == "RazorBase")
			return 77;
		return std::nullopt;
	});
	check(resolved.razorBase == 77, "explicit override must take precedence over rule default");
	check(resolved.policyLmrBias == 320 && resolved.timeMovesToGo == 28,
		  "non-overridden parameters must inherit active rule defaults");

	// Engine rule switching, unimplemented-rule rejection, and override tracking.
	Engine& engine = harness.raw_engine();
	engine.clear_tune_param_overrides();
	check(engine.rule() == Rule::Freestyle, "Engine must default to Rule::Freestyle");
	check(!engine.has_tune_param_override("RazorBase"), "fresh Engine must have no tune param overrides");

	std::string error;
	check(engine.set_rule(Rule::Freestyle, error) && error.empty(), "setting Freestyle rule must succeed");
	check(engine.set_options("RazorBase", 77), "setting valid tune param RazorBase must succeed");
	check(engine.has_tune_param_override("RazorBase"), "set_options must record tune param override");
	check(!engine.has_tune_param_override("FutilityBase"), "untouched param must not be marked overridden");
	check(engine.get_options()["RazorBase"] == 77, "RazorBase option value must reflect override");

	check(engine.set_rule(Rule::Standard, error) && error.empty(), "setting Standard rule must succeed");
	check(
		engine.rule() == Rule::Standard && engine.get_options()["RazorBase"] == 77 &&
			engine.get_options()["FutilityBase"] == defaultSearchParams(Rule::Standard).futilityBase &&
			defaultSearchParams(Rule::Standard).futilityBase != defaultSearchParams(Rule::Freestyle).futilityBase,
		"switching to Standard must preserve explicit overrides while loading Standard defaults for untouched params");
	check(engine.set_rule(Rule::Renju, error) && error.empty(), "setting Renju rule must succeed");
	check(engine.rule() == Rule::Renju && engine.get_options()["RazorBase"] == 77 &&
			  engine.get_options()["FutilityBase"] == defaultSearchParams(Rule::Renju).futilityBase,
		  "switching to Renju must preserve explicit overrides while loading Renju defaults for untouched params");
	check(engine.set_rule(Rule::Freestyle, error) && error.empty(), "switching back to Freestyle must succeed");
	check(engine.rule() == Rule::Freestyle && engine.get_options()["RazorBase"] == 77 &&
			  engine.get_options()["FutilityBase"] == defaultSearchParams(Rule::Freestyle).futilityBase,
		  "switching back to Freestyle must preserve explicit overrides and restore Freestyle defaults");

	// Explicitly overriding a parameter to the source rule's own default must still mark it overridden,
	// so cross-rule resolution distinguishes explicit overrides from untouched defaults.
	const int fsFutilityBase = defaultSearchParams(Rule::Freestyle).futilityBase;
	check(engine.set_options("FutilityBase", static_cast<size_t>(fsFutilityBase)),
		  "explicitly setting FutilityBase to its Freestyle default must succeed");
	check(engine.has_tune_param_override("FutilityBase"),
		  "explicit set_options equal to default must still set override flag");
	SearchParams targetRuleDefaults = defaultSearchParams(Rule::Standard);
	targetRuleDefaults.futilityBase = fsFutilityBase + 17;
	targetRuleDefaults.policyLmrBias = 310;
	const SearchParams crossRuleResolved =
		resolveSearchParams(targetRuleDefaults, [&](std::string_view name) -> std::optional<int> {
			if (engine.has_tune_param_override(name))
				return static_cast<int>(engine.get_options()[std::string(name)]);
			return std::nullopt;
		});
	check(crossRuleResolved.razorBase == 77 && crossRuleResolved.futilityBase == fsFutilityBase &&
			  crossRuleResolved.policyLmrBias == 310,
		  "cross-rule resolution must inherit explicit overrides (including same-as-default) while keeping target "
		  "rule defaults for untouched parameters");

	// Out-of-range Rule enum values must be rejected without mutating active rule or parameter overrides.
	for (Rule badRule : {static_cast<Rule>(RULE_NB), static_cast<Rule>(255)}) {
		error.clear();
		check(!engine.set_rule(badRule, error) && !error.empty(),
			  "set_rule must reject out-of-range Rule enum values with an error message");
		check(engine.rule() == Rule::Freestyle && engine.has_tune_param_override("RazorBase") &&
				  engine.get_options()["RazorBase"] == 77,
			  "rejected set_rule must preserve active rule and parameter overrides");
	}

	engine.clear_tune_param_overrides();
	check(!engine.has_tune_param_override("RazorBase") && !engine.has_tune_param_override("FutilityBase"),
		  "clear_tune_param_overrides must clear override set");
	check(engine.get_options()["RazorBase"] == defaultSearchParams(Rule::Freestyle).razorBase,
		  "clear_tune_param_overrides must restore active rule defaults");

	// NNUE dual-slot validation without requiring external weight files.
	check(!Nnue::loadPair("<internal>", "nonexistent-white.bin.lz4", error, Rule::Freestyle),
		  "loadPair with only one internal side must fail");
	check(!Nnue::loadSide(P1, "nonexistent-black.bin.lz4", error, Rule::Freestyle),
		  "loadSide with missing file must fail");
	check(Nnue::loadPair("<internal>", "<internal>", error, Rule::Freestyle) && !Nnue::enabled(),
		  "loadPair with both sides internal must unload cleanly");
}

void test_nnue_dual_slot_and_rule_mask(const char* weightPath) {
	const auto hdr = Momoku::NNUE::inspectNetworkHeader(weightPath);
	check((hdr.ruleMask & ruleMaskBit(Rule::Freestyle)) != 0, "fixture weight must declare Freestyle rule bit");
	check((hdr.boardSizeMask & (1u << 14)) != 0, "fixture weight must support 15x15 board");

	std::string error;
	check(Nnue::load(weightPath, error, Rule::Freestyle), error);
	check(Nnue::enabled(), "single-weight load must enable NNUE");
	check(Nnue::supportsRule(Rule::Freestyle), "loaded Freestyle weight must support Freestyle");
	check(!Nnue::supportsRule(Rule::Standard) && !Nnue::supportsRule(Rule::Renju),
		  "Freestyle-only weight must not report Standard or Renju compatibility");
	check(!Nnue::isDualWeight(), "single-weight load must share one Weight across both perspectives");

	Position posBlack(RULE_BOARD_SIZE, false);
	play(posBlack, {Square(7, 7), Square(8, 8), Square(6, 7), Square(8, 7)});
	Position posWhite(RULE_BOARD_SIZE, false);
	play(posWhite, {Square(7, 7), Square(8, 8), Square(6, 7)});
	const Square cands[3] = {Square(7, 6), Square(9, 8), Square(5, 7)};

	const int baseEvalB = Nnue::evaluate(posBlack);
	const int baseEvalW = Nnue::evaluate(posWhite);
	float basePolB[3]{}, basePolW[3]{};
	check(Nnue::evaluatePolicy(posBlack, cands, 3, basePolB), "policy eval must succeed for Black-to-move");
	check(Nnue::evaluatePolicy(posWhite, cands, 3, basePolW), "policy eval must succeed for White-to-move");

	// Loading a Freestyle weight under Standard or Renju must fail without disturbing active weights.
	check(!Nnue::load(weightPath, error, Rule::Standard) && !error.empty(),
		  "loading Freestyle weight for Standard must fail");
	check(!Nnue::load(weightPath, error, Rule::Renju) && !error.empty(),
		  "loading Freestyle weight for Renju must fail");
	check(!Nnue::loadSide(P1, weightPath, error, Rule::Renju) && !error.empty(),
		  "loadSide with incompatible rule must fail");
	check(!Nnue::loadPair(weightPath, weightPath, error, Rule::Renju) && !error.empty(),
		  "loadPair with incompatible rule must fail");
	check(Nnue::enabled() && Nnue::supportsRule(Rule::Freestyle),
		  "failed rule-mismatch loads must preserve previously loaded NNUE weights");

	// Staged dual-slot load: active only after both perspectives are loaded.
	Nnue::unload();
	check(!Nnue::enabled() && Nnue::loadedRuleMask() == 0, "unload must disable NNUE and clear rule mask");
	check(Nnue::loadSide(P1, weightPath, error, Rule::Freestyle), error);
	check(!Nnue::enabled(), "staging only P1 side must leave NNUE inactive until P2 is loaded");
	check(Nnue::loadSide(P2, weightPath, error, Rule::Freestyle), error);
	check(Nnue::enabled() && Nnue::supportsRule(Rule::Freestyle), "loading both perspectives must activate NNUE");
	check(!Nnue::isDualWeight(), "loading identical path into both slots must share cached Weight");
	check(Nnue::evaluate(posBlack) == baseEvalB && Nnue::evaluate(posWhite) == baseEvalW,
		  "two-side staged load must produce identical evaluations");
	float stagedPolB[3]{}, stagedPolW[3]{};
	check(Nnue::evaluatePolicy(posBlack, cands, 3, stagedPolB) && Nnue::evaluatePolicy(posWhite, cands, 3, stagedPolW),
		  "staged two-side load must evaluate policy");
	for (int i = 0; i < 3; ++i)
		check(stagedPolB[i] == basePolB[i] && stagedPolW[i] == basePolW[i],
			  "staged two-side policy logits must match single-weight load");

	// Atomic loadPair with identical paths must also share the Weight and match evals.
	check(Nnue::loadPair(weightPath, weightPath, error, Rule::Freestyle), error);
	check(Nnue::enabled() && !Nnue::isDualWeight(), "loadPair with identical paths must share one Weight");
	check(Nnue::evaluate(posBlack) == baseEvalB && Nnue::evaluate(posWhite) == baseEvalW,
		  "loadPair must produce identical evaluations");

	// T-03b (R6): Direct Nnue::loadPair("<internal>", "<internal>") from an ACTIVE loaded state
	// must genuinely unload both sides, clear loadedRuleMask & isDualWeight, and leave no residual side.
	check(Nnue::loadPair("<internal>", "<internal>", error, Rule::Renju) && error.empty(),
		  "loadPair('<internal>', '<internal>') from active state must succeed");
	check(!Nnue::enabled() && Nnue::loadedRuleMask() == 0 && !Nnue::isDualWeight(),
		  "loadPair('<internal>', '<internal>') from active state must disable NNUE and clear metadata");
	check(Nnue::loadSide(P1, weightPath, error, Rule::Freestyle) && !Nnue::enabled(),
		  "staging P1 alone after loadPair('<internal>', '<internal>') must stay disabled (no residual P2)");
	check(Nnue::loadPair(weightPath, weightPath, error, Rule::Freestyle) && Nnue::enabled(),
		  "reloading Freestyle pair after active-state unload must restore NNUE");

	// If sibling Renju weights are available next to `weightPath`, also verify active dual-weight
	// Renju loadPair -> loadPair("<internal>", "<internal>") unload clears both distinct perspectives.
	{
		const std::filesystem::path wDir = std::filesystem::path(weightPath).parent_path();
		const std::filesystem::path renjuB = wDir / "mix9svqrenju_bs15_black.bin.lz4";
		const std::filesystem::path renjuW = wDir / "mix9svqrenju_bs15_white.bin.lz4";
		if (std::filesystem::is_regular_file(renjuB) && std::filesystem::is_regular_file(renjuW)) {
			check(Nnue::loadPair(renjuB.string(), renjuW.string(), error, Rule::Renju) && Nnue::enabled() &&
					  Nnue::isDualWeight() && (Nnue::loadedRuleMask() & ruleMaskBit(Rule::Renju)) != 0,
				  "active dual-weight Renju loadPair must enable distinct B/W weights");
			check(Nnue::loadPair("<internal>", "<internal>", error, Rule::Renju) && error.empty() && !Nnue::enabled() &&
					  Nnue::loadedRuleMask() == 0 && !Nnue::isDualWeight(),
				  "loadPair('<internal>', '<internal>') must fully unload active dual-weight Renju pair");
			check(Nnue::loadSide(P2, renjuW.string(), error, Rule::Renju) && !Nnue::enabled(),
				  "staging P2 alone after dual-weight Renju unload must stay disabled (no residual P1)");
			check(Nnue::loadPair(weightPath, weightPath, error, Rule::Freestyle) && Nnue::enabled(),
				  "restoring Freestyle weight after Renju dual-weight unload test must succeed");
		}
	}

	// unloadIfIncompatible must retain compatible weights and drop incompatible ones.
	check(!Nnue::unloadIfIncompatible(Rule::Freestyle) && Nnue::enabled(),
		  "unloadIfIncompatible(Freestyle) must keep Freestyle weight loaded");
	check(Nnue::unloadIfIncompatible(Rule::Renju) && !Nnue::enabled(),
		  "unloadIfIncompatible(Renju) must unload Freestyle weight");

	// Overwriting or deleting a weight at the same file path must invalidate the cache
	// (critical for WebAssembly's fixed `/weights.bin.lz4` virtual path and multi-rule switching).
	{
		const auto uniqueTag = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()) ^
							   static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&error));
		const std::filesystem::path tmpPath = std::filesystem::temp_directory_path() /
											  ("momoku_same_path_cache_test_" + std::to_string(uniqueTag) + ".bin.lz4");
		struct TempFileGuard {
			std::filesystem::path path;
			~TempFileGuard() {
				std::error_code ec;
				std::filesystem::remove(path, ec);
			}
		} guard{tmpPath};

		std::filesystem::copy_file(weightPath, tmpPath, std::filesystem::copy_options::overwrite_existing);
		check(Nnue::load(tmpPath.string(), error, Rule::Freestyle), error);
		check(Nnue::enabled() && Nnue::evaluate(posBlack) == baseEvalB,
			  "loading copied weight must match baseline evaluation");

		// Overwrite in-place with invalid content while the previous Weight is still live in cache.
		{
			std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
			out << "corrupted-weight-replacement";
		}
		check(!Nnue::load(tmpPath.string(), error, Rule::Freestyle) && !error.empty(),
			  "reloading an overwritten weight at the same path must not hit stale cache");
		check(Nnue::enabled() && Nnue::evaluate(posBlack) == baseEvalB,
			  "failed reload after same-path overwrite must preserve previously active weight");

		// Deleting the file must also fail instead of returning a cached entry.
		std::filesystem::remove(tmpPath);
		check(!Nnue::load(tmpPath.string(), error, Rule::Freestyle) && !error.empty(),
			  "reloading a deleted weight at the same path must fail");
	}

	// Restore active Freestyle weight for subsequent NNUE tests.
	check(Nnue::load(weightPath, error, Rule::Freestyle), error);

	// ScopedState must restore global weights, rule masks, thread count, and huge-page
	// mode even after incompatible rule unload and failed weight loads.
	{
		const size_t prevThreads = Nnue::threadCount();
		const Nnue::HugePageMode prevHp = Nnue::hugePages();
		{
			const Nnue::ScopedState guard;
			check(Nnue::unloadIfIncompatible(Rule::Standard), "Standard unload must clear Freestyle weight");
			check(!Nnue::enabled(), "NNUE must be disabled inside scope after incompatible rule unload");
			Nnue::setThreadCount(prevThreads + 3);
			Nnue::setHugePages(prevHp == Nnue::HugePageMode::Off ? Nnue::HugePageMode::Auto : Nnue::HugePageMode::Off);
			std::string loadErr;
			check(!Nnue::load(weightPath, loadErr, Rule::Standard) && !loadErr.empty(),
				  "loading Freestyle weight for Standard inside scope must fail");
		}
		check(Nnue::enabled() && Nnue::supportsRule(Rule::Freestyle),
			  "ScopedState destructor must restore Freestyle NNUE weight");
		check(Nnue::threadCount() == prevThreads, "ScopedState destructor must restore NNUE thread count");
		check(Nnue::hugePages() == prevHp, "ScopedState destructor must restore NNUE huge-page mode");
		check(Nnue::evaluate(posBlack) == baseEvalB,
			  "restored Freestyle NNUE weight must reproduce baseline evaluation");
	}
}

void test_standard_exact_five_search_tactics(SearchHarness& harness) {
	Engine& engine = harness.raw_engine();
	std::string error;
	struct RuleResetGuard {
		Engine& eng;
		~RuleResetGuard() {
			std::string err;
			eng.set_rule(Rule::Freestyle, err);
		}
	} resetGuard{engine};

	check(engine.set_rule(Rule::Standard, error) && error.empty(), error);

	// 1. Choose unique exact-5 win (7,10) (with (7,5) blocked by White) over fake 6-in-a-row overline (8,7).
	{
		const std::vector<Square> seq{
			Square(5, 7), Square(7, 5),	 Square(6, 7),	Square(0, 1),  Square(7, 7), Square(0, 3),
			Square(9, 7), Square(14, 0), Square(10, 7), Square(14, 2), Square(7, 6), Square(14, 4),
			Square(7, 8), Square(0, 6),	 Square(7, 9),	Square(0, 8),
		};
		const SearchResult res = harness.run_depth(seq, 4, true);
		check(res.bestMove == Square(7, 10) && is_win(res.score),
			  "Standard search must pick exact-5 win (7,10) over 6-stone overline (8,7), got " +
				  square_name(res.bestMove));
	}

	// 2. Ignore opponent's fake 6-in-a-row overline (8,7) and play winning TH4 at (5,12).
	{
		const std::vector<Square> seq{
			Square(3, 12), Square(5, 7),  Square(4, 12), Square(6, 7),	Square(6, 12),
			Square(7, 7),  Square(14, 0), Square(9, 7),	 Square(14, 1), Square(10, 7),
		};
		const SearchResult res = harness.run_depth(seq, 4, true);
		check(res.bestMove == Square(5, 12) && is_win(res.score),
			  "Standard search must ignore opponent overline (8,7) and win with TH4 at (5,12), got " +
				  square_name(res.bestMove));

		// Sanity contrast: under Freestyle, (8,7) IS a winning threat for White, so Black must block (8,7).
		check(engine.set_rule(Rule::Freestyle, error), error);
		const SearchResult freeRes = harness.run_depth(seq, 4, true);
		check(freeRes.bestMove == Square(8, 7),
			  "Freestyle search must block White's 6-in-a-row threat (8,7), got " + square_name(freeRes.bestMove));
		check(engine.set_rule(Rule::Standard, error), error);
	}

	// 3. Defend opponent's real exact-5 (8,7) instead of opponent's fake overline (3,7).
	{
		// White has O(2,7) _(3,7) O(4,7) O(5,7) O(6,7) O(7,7) _(8,7): (3,7) makes 6 (not a win), (8,7) makes exact 5.
		const std::vector<Square> seq{
			Square(14, 0), Square(2, 7),  Square(14, 1), Square(4, 7),	Square(14, 2),
			Square(5, 7),  Square(14, 3), Square(6, 7),	 Square(14, 4), Square(7, 7),
		};
		const SearchResult res = harness.run_depth(seq, 4, true);
		check(res.bestMove == Square(8, 7),
			  "Standard search must block opponent's unique exact-5 (8,7) instead of overline (3,7), got " +
				  square_name(res.bestMove));
	}
}

void test_renju_search_tactics(SearchHarness& harness) {
	Engine& engine = harness.raw_engine();
	std::string error;
	struct RuleResetGuard {
		Engine& eng;
		~RuleResetGuard() {
			std::string err;
			eng.set_rule(Rule::Freestyle, err);
		}
	} resetGuard{engine};

	check(engine.set_rule(Rule::Renju, error) && error.empty(), error);

	// 1. Black must choose legal exact-5 win (7,10) over forbidden 6-in-a-row overline (8,7).
	{
		const std::vector<Square> seq{
			Square(5, 7), Square(7, 5),	 Square(6, 7),	Square(0, 1),  Square(7, 7), Square(0, 3),
			Square(9, 7), Square(14, 0), Square(10, 7), Square(14, 2), Square(7, 6), Square(14, 4),
			Square(7, 8), Square(0, 6),	 Square(7, 9),	Square(0, 8),
		};
		const SearchResult res = harness.run_depth(seq, 4, true);
		check(res.bestMove == Square(7, 10) && is_win(res.score),
			  "Renju Black must pick exact-5 win (7,10) over forbidden overline (8,7), got " +
				  square_name(res.bestMove));
	}

	// 2. White wins immediately with a 6-in-a-row overline at (8,7) (asymmetric Renju rule).
	{
		const std::vector<Square> seq{
			Square(0, 0), Square(5, 7), Square(0, 2), Square(6, 7),	 Square(0, 4),	Square(7, 7),
			Square(0, 6), Square(9, 7), Square(0, 8), Square(10, 7), Square(14, 0),
		};
		const SearchResult res = harness.run_depth(seq, 4, true);
		check(res.bestMove == Square(8, 7) && is_win(res.score),
			  "Renju White must win immediately with 6-in-a-row overline at (8,7), got " + square_name(res.bestMove));
	}

	// 3. Black exact-5 overrides simultaneous overline at (8,7) and wins immediately
	// (with White blocking (8,2) so (8,7) is the unique exact-5 square, and dummy White
	// stones scattered to avoid premature White lines).
	{
		const std::vector<Square> seq{
			Square(5, 7), Square(8, 2),	 Square(6, 7),	Square(0, 0),  Square(7, 7), Square(0, 2),
			Square(9, 7), Square(0, 4),	 Square(10, 7), Square(0, 6),  Square(8, 3), Square(14, 0),
			Square(8, 4), Square(14, 2), Square(8, 5),	Square(14, 4), Square(8, 6), Square(14, 6),
		};
		const SearchResult res = harness.run_depth(seq, 4, true);
		check(res.bestMove == Square(8, 7) && is_win(res.score),
			  "Renju Black exact-5 must override overline and win at (8,7), got " + square_name(res.bestMove));
	}

	// 4. Regression P1-01 / T-01: White has a SINGLE T5 at (9,7), which is double-three
	// forbidden for Black (14,12 blocks White's other end). Root fallback must still search
	// legal moves (nodes > 0), report proven mated_in(1) (not -VALUE_INFINITE / 0), and play
	// a legal non-forbidden move.
	{
		const std::vector<Square> seq{
			Square(7, 7),	Square(10, 8), Square(8, 7), Square(11, 9),	 Square(9, 5),
			Square(12, 10), Square(9, 6),  Square(0, 0), Square(14, 12), Square(13, 11),
		};
		Position pos(RULE_BOARD_SIZE, true, Rule::Renju);
		play(pos, seq);
		check(pos.side_to_move() == P1 && pos.st().cntT[T5][P2] == 1 && pos.type(P2, Square(9, 7)) == T5 &&
				  pos.isForbidden(Square(9, 7)),
			  "P1-01 fixture must leave White with a unique T5 on Black-forbidden square (9,7)");

		const SearchResult res = harness.run_depth(seq, 4, true);
		check(res.nodes > 0, "P1-01 regression: root fallback searched 0 nodes");
		check(res.bestMove != Square::NONE && res.bestMove != Square(9, 7) && pos.isLegalMove(res.bestMove),
			  "P1-01 regression: Renju Black must play a legal non-forbidden move, got " + square_name(res.bestMove));
		check(res.score != -VALUE_INFINITE && res.score == mated_in(1),
			  "P1-01 regression: expected proven mated_in(1), got score=" + std::to_string(res.score));
	}

	// 5. Regression P1-02: Black T4H3 at (8,8) and (7,8) whose F3->F4 follow-up is double-four
	// BEFORE White's forced block at (7,9) but becomes a LEGAL TH4 AFTER White plays (7,9).
	// White must validate the threat and defend (never blunder into forced mate).
	{
		const std::vector<Square> seq{
			Square(7, 7), Square(1, 11), Square(7, 5),	Square(2, 11), Square(7, 6),
			Square(3, 9), Square(6, 8),	 Square(3, 10), Square(9, 7),  Square(7, 4),
			Square(9, 8), Square(12, 4), Square(10, 6), Square(6, 5),  Square(11, 5),
		};
		Position pos(RULE_BOARD_SIZE, true, Rule::Renju);
		play(pos, seq);
		check(pos.side_to_move() == P2 && pos.type(P1, Square(8, 8)) == T4H3 && pos.type(P1, Square(7, 8)) == T4H3,
			  "P1-02 fixture must leave Black with T4H3 at (8,8) and (7,8)");
		const std::vector<Square> defs = genT4H3Defence(pos);
		check(contains_move(defs, Square(8, 8)) && contains_move(defs, Square(7, 8)) &&
				  contains_move(defs, Square(7, 9)),
			  "P1-02 regression: genT4H3Defence missed real post-reply Black T4H3 defences");

		const SearchResult res = harness.run_depth(seq, 2, true);
		check(res.nodes > 0 && contains_move(defs, res.bestMove),
			  "P1-02 regression: White blundered outside T4H3 defences, got " + square_name(res.bestMove));
		check(!is_loss(res.score), "P1-02 regression: White defence should not be immediately mated at depth 2");
	}

	// 6. Regression P1-03: Renju Black with 0 legal moves on a non-full board (only forbidden
	// empty squares remain) loses immediately (`mated_in(ply)`), NOT draw/static eval.
	// Build a clean 223-ply non-5-in-a-row tiling with 2 empties: (1,0) is overline-forbidden
	// for Black (Black at (0,0),(2,0),(3,0),(4,0),(5,0)), and (14,14) is legal.
	// Playing White (14,14) leaves Black with 0 legal moves -> immediate mate_in(1) for White!
	{
		std::array<std::array<Piece, RULE_BOARD_SIZE>, RULE_BOARD_SIZE> grid{};
		for (int x = 0; x < RULE_BOARD_SIZE; ++x)
			for (int y = 0; y < RULE_BOARD_SIZE; ++y)
				grid[x][y] = (((x / 2) + y) & 1) == 0 ? P1 : P2;

		// Place Black's 6-in-a-row overline around empty (1,0), capped by White at (6,0).
		grid[0][0] = P1;
		grid[1][0] = Empty;
		grid[2][0] = P1;
		grid[3][0] = P1;
		grid[4][0] = P1;
		grid[5][0] = P1;
		grid[6][0] = P2;
		grid[14][14] = Empty;

		// Balance stone counts to 112 Black and 111 White (223 plies -> White to move) without
		// introducing any 5-in-a-row.
		auto countPieces = [&]() {
			int b = 0, w = 0;
			for (int x = 0; x < RULE_BOARD_SIZE; ++x)
				for (int y = 0; y < RULE_BOARD_SIZE; ++y) {
					if (grid[x][y] == P1)
						++b;
					else if (grid[x][y] == P2)
						++w;
				}
			return std::pair<int, int>{b, w};
		};
		auto [bCnt, wCnt] = countPieces();
		// Flip well-separated interior cells on rows y=12..13 if needed to match b=112, w=111.
		for (int x = 1; x < 14 && bCnt != 112; x += 2) {
			if (bCnt > 112 && grid[x][12] == P1) {
				grid[x][12] = P2;
				--bCnt;
				++wCnt;
			} else if (bCnt < 112 && grid[x][12] == P2) {
				grid[x][12] = P1;
				++bCnt;
				--wCnt;
			}
		}
		check(bCnt == 112 && wCnt == 111, "P1-03 fixture must balance to 112 Black and 111 White stones");

		std::vector<Square> blacks, whites;
		for (int x = 0; x < RULE_BOARD_SIZE; ++x)
			for (int y = 0; y < RULE_BOARD_SIZE; ++y) {
				if (grid[x][y] == P1)
					blacks.emplace_back(x, y);
				else if (grid[x][y] == P2)
					whites.emplace_back(x, y);
			}
		std::vector<Square> seq223;
		seq223.reserve(223);
		for (size_t i = 0; i < whites.size(); ++i) {
			seq223.push_back(blacks[i]);
			seq223.push_back(whites[i]);
		}
		seq223.push_back(blacks.back());

		Position pos223(RULE_BOARD_SIZE, true, Rule::Renju);
		play(pos223, seq223);
		check(pos223.cntMove() == 223 && pos223.side_to_move() == P2 && pos223.st().cntT[T5][P1] == 0 &&
				  pos223.st().cntT[T5][P2] == 0 && pos223.isForbidden(Square(1, 0)) &&
				  !pos223.isForbidden(Square(14, 14)),
			  "P1-03 fixture setup invalid (expected 0 T5s, (1,0) forbidden, (14,14) legal)");

		// Depth 1 and Depth 4 must both choose (14,14) with mate_in(1) (never (1,0) draw).
		const SearchResult d1 = harness.run_depth(seq223, 1, true);
		check(d1.bestMove == Square(14, 14) && d1.score == mate_in(1),
			  "P1-03 regression (d1): expected (14,14) mate_in(1), got " + square_name(d1.bestMove) +
				  " score=" + std::to_string(d1.score));
		const SearchResult d4 = harness.run_depth(seq223, 4, true);
		check(d4.bestMove == Square(14, 14) && d4.score == mate_in(1),
			  "P1-03 regression (d4): expected (14,14) mate_in(1), got " + square_name(d4.bestMove) +
				  " score=" + std::to_string(d4.score));

		// Non-root search at ply=1 with window [mate_in(2)-1, mate_in(2)] must recognise
		// White's 1-ply no-legal-move win directly via checkMate / mate-distance pruning.
		const auto [nonPvScore, nonPvNodes] =
			EngineTestAccess::non_pv_search(engine, seq223, mate_in(2) - 1, mate_in(2), 2, false);
		(void)nonPvNodes;
		check(nonPvScore == mate_in(2), "P1-03 regression (mate-distance pruning): expected non-PV mate_in(2), got " +
											std::to_string(nonPvScore));

		// After White plays (14,14), Black has 0 legal moves on a non-full board:
		// qsearch must immediately return -VALUE_MATE (mated_in(0)), and root search must
		// report noMoves with score == -VALUE_MATE (not VALUE_DRAW).
		std::vector<Square> seq224 = seq223;
		seq224.push_back(Square(14, 14));
		check(harness.qsearch(seq224, -VALUE_INFINITE, VALUE_INFINITE) == mated_in(0),
			  "P1-03 regression (qsearch): 0-legal-move Renju Black must return mated_in(0)");
		const SearchResult noMoveRes = harness.run_depth(seq224, 2, true);
		check(noMoveRes.noMoves && noMoveRes.bestMove == Square::NONE && noMoveRes.score == -VALUE_MATE,
			  "P1-03 regression (root no-moves): expected noMoves with -VALUE_MATE");

		// P2-03 regression: 1 ply earlier (222 plies, Black to move, empties {(1,0),(2,0),(14,14)}),
		// playing (2,0) or (1,0) allows White (14,14) leaving Black with 0 legal moves (mated_in(2)).
		// Even at depth 1 (where child White enters qsearch), Black must pick the drawing move (14,14)!
		{
			std::array<std::array<Piece, RULE_BOARD_SIZE>, RULE_BOARD_SIZE> g222{};
			for (int x = 0; x < RULE_BOARD_SIZE; ++x)
				for (int y = 0; y < RULE_BOARD_SIZE; ++y)
					g222[x][y] = ((x + 2 * y) % 4 < 2) ? P1 : P2;
			g222[1][0] = Empty;
			g222[2][0] = Empty;
			g222[14][14] = Empty;
			g222[1][10] = P2;
			g222[3][13] = P2;
			g222[3][0] = P1;
			std::vector<Square> b222{Square(7, 7)}, w222;
			for (int x = 0; x < RULE_BOARD_SIZE; ++x)
				for (int y = 0; y < RULE_BOARD_SIZE; ++y) {
					if (x == 7 && y == 7)
						continue;
					if (g222[x][y] == P1)
						b222.emplace_back(x, y);
					else if (g222[x][y] == P2)
						w222.emplace_back(x, y);
				}
			std::vector<Square> seq222;
			seq222.reserve(222);
			for (size_t i = 0; i < 111; ++i) {
				seq222.push_back(b222[i]);
				seq222.push_back(w222[i]);
			}
			const SearchResult d1Draw = harness.run_depth(seq222, 1, true);
			check(d1Draw.bestMove == Square(14, 14) && !is_loss(d1Draw.score),
				  "P2-03 regression (222-ply d1): Black must pick drawing (14,14) over zugzwang-losing (2,0), got " +
					  square_name(d1Draw.bestMove) + " score=" + std::to_string(d1Draw.score));
			// Verify White's immediate 1-ply zugzwang win is detected directly in qsearch after Black (2,0).
			std::vector<Square> after20 = seq222;
			after20.push_back(Square(2, 0));
			check(harness.qsearch(after20, -VALUE_INFINITE, VALUE_INFINITE) == mate_in(1),
				  "P2-03 regression (qsearch): White 1-ply zugzwang win after (2,0) must return mate_in(1)");
		}

		// P1-02 residual search regression: 17-ply position where White has a pre-attack T4 at
		// (7,9) that Black's T4H3 attack at (8,8) destroys; White at depth 2 must defend instead
		// of blundering (4,10) into forced mate.
		{
			const std::vector<Square> seq17{
				Square(7, 7),  Square(7, 4),  Square(7, 5),	 Square(6, 10), Square(7, 6),  Square(5, 11),
				Square(6, 8),  Square(4, 12), Square(9, 7),	 Square(6, 6),	Square(9, 8),  Square(12, 4),
				Square(10, 6), Square(8, 7),  Square(11, 5), Square(2, 3),	Square(3, 13),
			};
			Position pos17(RULE_BOARD_SIZE, true, Rule::Renju);
			play(pos17, seq17);
			const std::vector<Square> defs17 = genT4H3Defence(pos17);
			check(!defs17.empty() && !contains_move(defs17, Square(4, 10)),
				  "P1-02 residual: (4,10) must not be in T4H3 direct defences");
			const SearchResult res17 = harness.run_depth(seq17, 2, true);
			check(res17.nodes > 0 && contains_move(defs17, res17.bestMove) && res17.bestMove != Square(4, 10),
				  "P1-02 residual: White depth-2 must defend T4H3 instead of blundering (4,10), got " +
					  square_name(res17.bestMove));
		}

		// P1-02 (R3): 14-ply Tengen-start position where Black's (7,6) transitions from forbidden
		// to a legal counter-four after White's (7,5) T4H3, yet its sole F5 square (8,5) extends
		// White's live-3 into an open-four. Depth-2/4 search must defend instead of blundering (6,8).
		{
			const std::vector<Square> seq14{
				Square(7, 7), Square(7, 2), Square(6, 7), Square(7, 3), Square(5, 8),  Square(7, 4), Square(4, 9),
				Square(6, 5), Square(7, 1), Square(9, 5), Square(7, 8), Square(3, 10), Square(7, 9), Square(7, 10),
			};
			Position pos14(RULE_BOARD_SIZE, true, Rule::Renju);
			play(pos14, seq14);
			const std::vector<Square> defs14 = genT4H3Defence(pos14);
			check(!defs14.empty() && contains_move(defs14, Square(7, 5)) && !contains_move(defs14, Square(6, 8)),
				  "P1-02 R3: (6,8) must not be in T4H3 direct defences");
			const SearchResult res14 = harness.run_depth(seq14, 2, true);
			check(res14.nodes > 0 && contains_move(defs14, res14.bestMove) && res14.bestMove != Square(6, 8),
				  "P1-02 R3: Black depth-2 must defend White T4H3 (7,5) instead of blundering (6,8), got " +
					  square_name(res14.bestMove));
		}
	}

	// 7. Regression P2-01 / T-05: White has TWO T5 squares — cached st.T5Square=(9,7) is forbidden
	// for Black while (4,2) is legal. Root generator, MovePicker (main & VCF), and search must
	// recover (4,2) instead of falling back to non-T5 moves.
	{
		const std::vector<Square> seq{
			Square(7, 7), Square(5, 3), Square(8, 7), Square(6, 4),
			Square(9, 5), Square(7, 5), Square(9, 6), Square(8, 6),
		};
		Position pos(RULE_BOARD_SIZE, true, Rule::Renju);
		play(pos, seq);
		check(pos.side_to_move() == P1 && pos.st().cntT[T5][P2] == 2 && pos.st().T5Square == Square(9, 7) &&
				  pos.type(P2, Square(4, 2)) == T5 && !pos.isForbidden(Square(4, 2)) &&
				  pos.type(P2, Square(9, 7)) == T5 && pos.isForbidden(Square(9, 7)),
			  "P2-01 fixture must cache forbidden White T5 (9,7) alongside legal White T5 (4,2)");

		check(move_set(genRootMove(pos)) == move_set({Square(4, 2)}),
			  "P2-01 regression: genRootMove missed legal White T5 (4,2) when cached T5 was forbidden");
		for (PickerMod mode : {P_main, P_VCF}) {
			MovePicker mp(mode, pos, nullptr, nullptr, Square::NONE);
			check(mp.nextMove() == Square(4, 2) && mp.nextMove() == Square::NONE,
				  "P2-01 regression: MovePicker missed legal White T5 (4,2)");
		}
		const SearchResult res = harness.run_depth(seq, 2, true);
		check(res.nodes > 0 && res.bestMove == Square(4, 2) && res.score == mated_in(1),
			  "P2-01 regression: search must play legal T5 block (4,2) with mated_in(1), got " +
				  square_name(res.bestMove));
	}

	// 8. Regression P1-04 (R3): A truly-forbidden Black 4x4 square must NOT be elevated as a legal
	// four threat, whereas a recursively-legal Forbid-masked Black TH4 (cntT[TH4][P1] == 0) MUST
	// trigger checkMate(), genRootMove(), MovePicker, and depth 1..4 search defence.
	{
		// 8a. Truly-forbidden Black 4x4 at (7,7) is excluded from legal four-threat defences.
		const std::vector<Square> seqForbid44{
			Square(4, 7),  Square(3, 7),  Square(5, 7),	 Square(7, 3),	Square(6, 7),	Square(0, 0),
			Square(7, 4),  Square(0, 3),  Square(7, 5),	 Square(0, 6),	Square(7, 6),	Square(14, 0),
			Square(11, 8), Square(14, 3), Square(11, 9), Square(14, 6), Square(11, 10),
		};
		Position pos44(RULE_BOARD_SIZE, true, Rule::Renju);
		play(pos44, seqForbid44);
		check(pos44.type(P1, Square(7, 7)) == Forbid && pos44.isForbidden(Square(7, 7)) &&
				  !pos44.hasLegalFourOrHigherThreat(P1, Square(7, 7)) && !pos44.hasEffectiveTH4(P1, Square(7, 7)),
			  "True 4x4 forbidden (7,7) must not be elevated as a legal Black four/TH4 threat");

		// 8b. 17-ply Tengen-start position: (10,7) is Black's SOLE open-four, statically Forbid
		// (false diagonal jump-three) yet recursively legal -> White must defend at d1..d4 instead
		// of blundering (8,8), and after (8,8) Black's checkMate/qsearch immediately proves mate!
		const std::vector<Square> seqMaskedTH4{
			Square(7, 7),  Square(5, 7),  Square(8, 7),	 Square(9, 10), Square(9, 7), Square(13, 8),
			Square(10, 4), Square(6, 11), Square(10, 6), Square(10, 0), Square(8, 5), Square(6, 8),
			Square(11, 8), Square(0, 0),  Square(9, 8),	 Square(8, 3),	Square(9, 9),
		};
		Position posM(RULE_BOARD_SIZE, true, Rule::Renju);
		play(posM, seqMaskedTH4);
		check(posM.side_to_move() == P2 && posM.st().cntT[TH4][P1] == 0 && posM.type(P1, Square(10, 7)) == Forbid &&
				  !posM.isForbidden(Square(10, 7)) && posM.hasEffectiveTH4(P1, Square(10, 7)) &&
				  posM.effectiveTH4Count(P1) == 1,
			  "P1-04 fixture must have (10,7) as sole recursively-legal Forbid-masked Black TH4");
		const auto rootMoves = genRootMove(posM);
		check(contains_move(rootMoves, Square(10, 7)) && !contains_move(rootMoves, Square(8, 8)),
			  "P1-04 regression: genRootMove must defend masked Black TH4 (10,7) and exclude (8,8)");
		MovePicker mp(P_main, posM, nullptr, nullptr, Square::NONE);
		std::vector<Square> picked;
		for (Square m = mp.nextMove(); m != Square::NONE; m = mp.nextMove())
			picked.push_back(m);
		check(contains_move(picked, Square(10, 7)) && !contains_move(picked, Square(8, 8)),
			  "P1-04 regression: MovePicker must defend masked Black TH4 (10,7) and exclude (8,8)");

		for (int d : {1, 2, 4}) {
			const SearchResult resM = harness.run_depth(seqMaskedTH4, d, true);
			check(resM.nodes > 0 && contains_move(rootMoves, resM.bestMove) && resM.bestMove != Square(8, 8),
				  "P1-04 regression: White depth-" + std::to_string(d) +
					  " must defend masked Black TH4 (10,7) instead of blundering (8,8), got " +
					  square_name(resM.bestMove));
		}

		// After White blunders (8,8), Black's qsearch immediately detects mate_in(2) via checkMate().
		std::vector<Square> seqAfterBlunder = seqMaskedTH4;
		seqAfterBlunder.emplace_back(8, 8);
		const Value qsScore = harness.qsearch(seqAfterBlunder, -VALUE_INFINITE, VALUE_INFINITE);
		check(qsScore == mate_in(2),
			  "P1-04 regression: Black qsearch after (8,8) must return mate_in(2), got " + std::to_string(qsScore));
	}

	// 9. Regression P1-05 (R4): Black's true 4x4 forbidden square (6,7) is White's sole common
	// defence blocking Black's two legal open-fours (10,7) and (6,11). Depth 1/2/4 must play (6,7)
	// and never mis-score as forced loss (-31997).
	{
		const std::vector<Square> seqCommon{
			Square(7, 7), Square(7, 6),	  Square(8, 7), Square(0, 2),	Square(9, 7),  Square(2, 0),
			Square(6, 8), Square(14, 14), Square(6, 9), Square(14, 12), Square(6, 10),
		};
		for (int d : {1, 2, 4}) {
			const SearchResult resC = harness.run_depth(seqCommon, d, true);
			check(resC.nodes > 0 && resC.bestMove == Square(6, 7) && !is_loss(resC.score),
				  "P1-05 R4: White depth-" + std::to_string(d) +
					  " must play unique common defence (6,7) without forced-loss score, got " +
					  square_name(resC.bestMove) + " score=" + std::to_string(resC.score));
		}
	}

	// 10. Regression P1-02 (R4): 20-ply Tengen-start position where Black's (7,6) counter-four
	// against White's (7,5) T4H3 is refuted by White's (8,5) single blocked-four whose sole F5
	// (4,5) is a Black 3x3 forbidden move. Black depth 2/4 must defend instead of blundering (8,7)/(6,9).
	{
		const std::vector<Square> seqForbidKill{
			Square(7, 7), Square(7, 2), Square(6, 7), Square(7, 3), Square(5, 8),  Square(7, 4),  Square(4, 9),
			Square(6, 5), Square(7, 1), Square(5, 5), Square(7, 8), Square(3, 10), Square(7, 9),  Square(7, 10),
			Square(2, 7), Square(0, 0), Square(5, 4), Square(2, 0), Square(9, 5),  Square(0, 14),
		};
		Position posFK(RULE_BOARD_SIZE, true, Rule::Renju);
		play(posFK, seqForbidKill);
		const std::vector<Square> defsFK = genT4H3Defence(posFK);
		check(!defsFK.empty() && contains_move(defsFK, Square(7, 5)) && !contains_move(defsFK, Square(8, 7)) &&
				  !contains_move(defsFK, Square(6, 9)),
			  "P1-02 R4: genT4H3Defence must keep (7,5) defence and exclude blunders (8,7)/(6,9)");
		for (int d : {2, 4}) {
			const SearchResult resFK = harness.run_depth(seqForbidKill, d, true);
			check(resFK.nodes > 0 && !is_loss(resFK.score) && contains_move(defsFK, resFK.bestMove) &&
					  resFK.bestMove != Square(3, 5) && resFK.bestMove != Square(8, 7) &&
					  resFK.bestMove != Square(6, 9) && resFK.bestMove != Square(2, 3) &&
					  resFK.bestMove != Square(0, 9),
				  "P1-02 R4/T-03a: Black depth-" + std::to_string(d) +
					  " must play an effective defence (not losing (3,5)/(8,7)/(6,9)/(2,3)/(0,9)), got " +
					  square_name(resFK.bestMove) + " score=" + std::to_string(resFK.score));
			// Independently verify White has no forced win at depth 8 after Black's chosen defence.
			std::vector<Square> seqAfterDef = seqForbidKill;
			seqAfterDef.push_back(resFK.bestMove);
			const SearchResult resWhiteReply = harness.run_depth(seqAfterDef, 8, true);
			check(resWhiteReply.nodes > 0 && !is_win(resWhiteReply.score),
				  "P1-02 R4/T-03a: White depth-8 must not have forced win after Black defence " +
					  square_name(resFK.bestMove) + ", got score=" + std::to_string(resWhiteReply.score));
		}
		// T-03a negative controls: proven losing moves (3,5), (2,3), and (0,9) lose to White.
		// Note: (0,9) allows a 9-ply forced mate (score=31992, PV 4,6 7,5 7,6 6,4 5,6 4,7 6,6 3,6 8,6);
		// use checkDepth=9 so the negative control matches the exact mate depth under tuned Renju LMPDepthCoeff=12.
		for (Square badSq : {Square(3, 5), Square(2, 3), Square(0, 9)}) {
			std::vector<Square> seqBad = seqForbidKill;
			seqBad.push_back(badSq);
			const int checkDepth = (badSq == Square(3, 5)) ? 2 : (badSq == Square(0, 9) ? 9 : 8);
			const SearchResult resBad = harness.run_depth(seqBad, checkDepth, true);
			check(resBad.nodes > 0 && is_win(resBad.score),
				  "T-03a negative control: after Black " + square_name(badSq) + ", White must find forced win, got " +
					  square_name(resBad.bestMove) + " score=" + std::to_string(resBad.score));
		}
	}

	// 11. T-03b: Direct Nnue::loadPair("<internal>", "<internal>", ...) unloads cleanly for Renju.
	{
		std::string err;
		check(Nnue::loadPair("<internal>", "<internal>", err, Rule::Renju) && !Nnue::enabled() && err.empty(),
			  "Nnue::loadPair('<internal>', '<internal>') must succeed and leave NNUE disabled");
		check(!Nnue::loadPair("<internal>", "nonexistent_white.lz4", err, Rule::Renju) &&
				  err.find("Both black and white NNUE weight paths must be specified") != std::string::npos,
			  "Nnue::loadPair must reject mixing <internal> with an external path");
	}

	// 12. Regression P1-06 (R5): Normal White single-four forbidden-point kill must be recognized
	// directly in checkMate() (both search and qsearch) so Black never blunders (7,10) into mate_in(2).
	{
		const std::vector<Square> seqSingleFourFK{
			Square(7, 7),  Square(7, 5),  Square(8, 7),	  Square(10, 8), Square(9, 5), Square(11, 9),  Square(9, 8),
			Square(14, 2), Square(8, 10), Square(14, 14), Square(6, 9),	 Square(0, 0), Square(10, 10), Square(0, 12),
		};
		for (int d : {1, 2, 4}) {
			const SearchResult res = harness.run_depth(seqSingleFourFK, d, true);
			check(res.nodes > 0 && res.bestMove != Square(7, 10) && !is_loss(res.score),
				  "P1-06 R5: Black depth-" + std::to_string(d) +
					  " must not blunder (7,10) into White single-four forbidden-point kill, got " +
					  square_name(res.bestMove) + " score=" + std::to_string(res.score));
		}

		// After Black blunders (7,10), White qsearch immediately sees mate_in(2) and d1 plays (8,6).
		std::vector<Square> seqAfter710 = seqSingleFourFK;
		seqAfter710.emplace_back(7, 10);
		const Value qsWin = harness.qsearch(seqAfter710, -VALUE_INFINITE, VALUE_INFINITE);
		check(qsWin == mate_in(2),
			  "P1-06 R5: White qsearch after Black (7,10) must return mate_in(2), got " + std::to_string(qsWin));
		const SearchResult resW1 = harness.run_depth(seqAfter710, 1, true);
		check(resW1.nodes > 0 && resW1.bestMove == Square(8, 6) && resW1.score == mate_in(2),
			  "P1-06 R5: White depth-1 after Black (7,10) must play (8,6) with mate_in(2), got " +
				  square_name(resW1.bestMove) + " score=" + std::to_string(resW1.score));

		// After Black defends with (8,6), White faces a forced loss (Black retains forced win).
		std::vector<Square> seqAfter86 = seqSingleFourFK;
		seqAfter86.emplace_back(8, 6);
		const SearchResult resAfter86 = harness.run_depth(seqAfter86, 8, true);
		check(resAfter86.nodes > 0 && is_loss(resAfter86.score),
			  "P1-06 R5: after Black (8,6), White depth-8 must recognize forced loss, got score=" +
				  std::to_string(resAfter86.score));

		// Negative control: ordinary White single-four where sole F5 (9,7) is legal must not return mate_in(2).
		const std::vector<Square> seqLegalBlock{
			Square(7, 7), Square(7, 5), Square(0, 14), Square(10, 8), Square(2, 14), Square(11, 9), Square(4, 14),
		};
		const Value qsNeg = harness.qsearch(seqLegalBlock, -VALUE_INFINITE, VALUE_INFINITE);
		check(!is_win(qsNeg),
			  "P1-06 R5 negative control: ordinary White single-four must not score as forced win in qsearch, got " +
				  std::to_string(qsNeg));
	}

	// 13. Regression T-03a (R5/R6): Independent 21-ply masked-T4H3 search coverage (cntT[T4H3][P1] == 0).
	// Note: this position is a deeper forced loss for White against perfect play, so shallow search must
	// pick an active defence to the immediate masked T4H3 (never unrelated blunder (8,8)) without forbidding
	// a stronger search from reporting the true deep loss score.
	{
		const std::vector<Square> seqMaskedT4H3{
			Square(7, 7), Square(6, 7),	 Square(8, 7),	Square(9, 10), Square(9, 7), Square(13, 8),	 Square(10, 4),
			Square(2, 0), Square(10, 6), Square(10, 0), Square(8, 5),  Square(6, 8), Square(11, 8),	 Square(0, 0),
			Square(9, 8), Square(8, 3),	 Square(9, 9),	Square(8, 4),  Square(9, 4), Square(14, 14), Square(9, 5),
		};
		Position posMT(RULE_BOARD_SIZE, true, Rule::Renju);
		play(posMT, seqMaskedT4H3);
		const std::vector<Square> defsMT = genT4H3Defence(posMT);
		check(!defsMT.empty() && contains_move(defsMT, Square(10, 7)) && !contains_move(defsMT, Square(8, 8)),
			  "T-03a R5/R6: masked T4H3 defence list must contain (10,7) and exclude (8,8)");
		for (int d : {1, 2, 4}) {
			const SearchResult resM = harness.run_depth(seqMaskedT4H3, d, true);
			check(resM.nodes > 0 && contains_move(defsMT, resM.bestMove) && resM.bestMove != Square(8, 8),
				  "T-03a R5/R6: White depth-" + std::to_string(d) +
					  " must play an active defence to masked Black T4H3 (10,7) instead of (8,8), got " +
					  square_name(resM.bestMove) + " score=" + std::to_string(resM.score));
		}
		std::vector<Square> seqAfterBlunder = seqMaskedT4H3;
		seqAfterBlunder.emplace_back(8, 8);
		const SearchResult resWin = harness.run_depth(seqAfterBlunder, 4, true);
		check(resWin.nodes > 0 && resWin.bestMove == Square(10, 7) && is_win(resWin.score),
			  "T-03a R5/R6: Black depth-4 after White blunder (8,8) must win via masked T4H3 (10,7), got " +
				  square_name(resWin.bestMove) + " score=" + std::to_string(resWin.score));
	}

	// 14. Regression P1-07 (R6): Recursive forbidden-status winning defence (8,8) in BOTH masked TH4 and
	// masked T4H3 21-ply positions. White (8,8) flips Black's (7,6) into a true 3x3 forbidden move and
	// launches a proven forced win (+31994/+31996); previously dropped by defence generation.
	{
		const std::vector<Square> seqRecTH4{
			Square(7, 7),  Square(4, 13), Square(5, 8),	 Square(5, 1),	Square(10, 9), Square(2, 6),  Square(4, 9),
			Square(5, 11), Square(8, 10), Square(11, 5), Square(7, 5),	Square(6, 13), Square(5, 10), Square(12, 13),
			Square(6, 9),  Square(6, 10), Square(9, 8),	 Square(10, 6), Square(6, 7),  Square(2, 11), Square(8, 9),
		};
		for (int d : {4, 8}) {
			const SearchResult resTH4 = harness.run_depth(seqRecTH4, d, true);
			const bool scoreOk = (d >= 8) ? is_win(resTH4.score) : !is_loss(resTH4.score);
			check(resTH4.nodes > 0 && resTH4.bestMove == Square(8, 8) && scoreOk,
				  "P1-07 R6 TH4: White depth-" + std::to_string(d) +
					  " must find winning recursive-forbid defence (8,8), got " + square_name(resTH4.bestMove) +
					  " score=" + std::to_string(resTH4.score));
		}

		std::vector<Square> seqRecT4H3 = seqRecTH4;
		seqRecT4H3[1] = Square(3, 10);
		for (int d : {4, 8}) {
			const SearchResult resT4H3 = harness.run_depth(seqRecT4H3, d, true);
			const bool scoreOk = (d >= 8) ? is_win(resT4H3.score) : !is_loss(resT4H3.score);
			check(resT4H3.nodes > 0 && resT4H3.bestMove == Square(8, 8) && scoreOk,
				  "P1-07 R6 T4H3: White depth-" + std::to_string(d) +
					  " must find winning recursive-forbid defence (8,8), got " + square_name(resT4H3.bestMove) +
					  " score=" + std::to_string(resT4H3.score));
		}
	}

	// 15. Regression P1-08 (R7): 28-ply Tengen-start Renju position where Black's unique winning move
	// (7,8) clears Black's 4x4 forbidden move at (10,5) (arming a counter-four TH4 against White's (7,5)
	// T4H3 while blocking White's (7,8)->(5,6) forbidden-point kill). Depth 4 must play non-losing (7,8),
	// and depths 6/8 must return exact mate_in(4) (+31996) on (7,8).
	{
		const std::vector<Square> seqUnforbid{
			Square(7, 7), Square(0, 0),	 Square(1, 6),	Square(0, 6),  Square(2, 6),   Square(1, 13), Square(3, 6),
			Square(4, 5), Square(4, 6),	 Square(6, 4),	Square(6, 6),  Square(6, 7),   Square(7, 6),  Square(7, 10),
			Square(8, 3), Square(8, 5),	 Square(8, 7),	Square(8, 9),  Square(9, 4),   Square(9, 5),  Square(11, 4),
			Square(9, 7), Square(11, 6), Square(11, 5), Square(12, 3), Square(11, 14), Square(12, 5), Square(14, 11),
		};
		for (int d : {4, 6, 8}) {
			const SearchResult resUF = harness.run_depth(seqUnforbid, d, true);
			const bool scoreOk = (d >= 6) ? (resUF.score == mate_in(4)) : !is_loss(resUF.score);
			check(resUF.nodes > 0 && resUF.bestMove == Square(7, 8) && scoreOk,
				  "P1-08 R7: Black depth-" + std::to_string(d) +
					  " must find unique counter-unforbid winning move (7,8), got " + square_name(resUF.bestMove) +
					  " score=" + std::to_string(resUF.score));
		}
	}

	// 16. Regression P1-09 (R8): 25-ply Tengen-start Renju position where White's unique winning prep move
	// (8,4) weakens Black's counter-four refutation TH4 at (8,8) into a single blocked-four, restoring
	// White's (7,8) counter-four against Black's (7,10) T4H3. Depth 12 must find (8,4) with forced win
	// mate_in(8) (+31992) instead of losing (-31989).
	{
		const std::vector<Square> seqPrepWeaken{
			Square(7, 7),  Square(4, 8),  Square(7, 9),	 Square(5, 8),	Square(7, 11), Square(6, 8),  Square(8, 5),
			Square(12, 8), Square(8, 6),  Square(8, 3),	 Square(8, 7),	Square(6, 7),  Square(9, 8),  Square(9, 10),
			Square(10, 8), Square(4, 11), Square(11, 8), Square(10, 4), Square(3, 8),  Square(11, 4), Square(8, 11),
			Square(7, 5),  Square(9, 12), Square(9, 3),	 Square(12, 6),
		};
		const SearchResult resPW = harness.run_depth(seqPrepWeaken, 12, true);
		check(resPW.nodes > 0 && resPW.bestMove == Square(8, 4) && resPW.score == mate_in(8),
			  "P1-09 R8: White depth-12 must find unique winning prep move (8,4) with mate_in(8), got " +
				  square_name(resPW.bestMove) + " score=" + std::to_string(resPW.score));
		std::vector<Square> seqAfter84 = seqPrepWeaken;
		seqAfter84.emplace_back(8, 4);
		const SearchResult resBlackLoss = harness.run_depth(seqAfter84, 8, true);
		check(resBlackLoss.nodes > 0 && is_loss(resBlackLoss.score),
			  "P1-09 R8: Black depth-8 after White (8,4) must recognize forced loss, got score=" +
				  std::to_string(resBlackLoss.score));
	}
}

void run_test(std::string_view name, const std::function<void()>& test) {
	std::cout << "[ RUN      ] " << name << '\n';
	test();
	std::cout << "[       OK ] " << name << '\n';
}

} // namespace

int main(int argc, char** argv) {
	try {
		run_test("nnue_isa_identity", test_nnue_isa_identity);
		run_test("search_time_budget_reserves_protocol_margin", test_search_time_budget_reserves_protocol_margin);
		run_test("position_key_transposition", test_position_key_transposition);
		run_test("transposition_table_probe_and_cluster", test_transposition_table_probe_and_cluster);

		SearchHarness harness;
		run_test("strict_node_budget", [&] { test_strict_node_budget(harness); });
		run_test("search_t5_priority_matrix", [&] { test_t5_priority_matrix(harness); });
		run_test("search_forced_threat_classes", [&] { test_forced_threat_classes(harness); });
		run_test("search_warm_tt_repeat", [&] { test_warm_tt_search_repeat(harness); });
		run_test("search_full_board_terminal_result", [&] { test_full_board_terminal_result(harness); });
		run_test("qsearch_terminal_and_forcing_paths", [&] { test_qsearch_terminal_and_forcing_paths(harness); });
		run_test("qsearch_nonpv_standpat_softening", [&] { test_qsearch_nonpv_standpat_softening(harness); });
		run_test("qsearch_respects_time_limit", [&] { test_qsearch_respects_time_limit(harness); });
		run_test("qsearch_four_counterthreats", [&] { test_qsearch_four_counterthreats(harness); });
		run_test("razoring_skips_opponent_t4h3", [&] { test_razoring_skips_opponent_t4h3(harness); });
		run_test("rfp_skips_opponent_t4h3", [&] { test_rfp_skips_opponent_t4h3(harness); });
		run_test("t4h3_defence_preserves_own_tdh3_win", [&] { test_t4h3_defence_preserves_own_tdh3_win(harness); });
		run_test("multithread_search_smoke", [&] { test_multithread_search_smoke(harness); });
		run_test("tunable_params_roundtrip", [&] { test_tunable_params_roundtrip(harness); });
		run_test("search_params_metadata_and_rule_isolation", test_search_params_metadata_and_rule_isolation);
		run_test("rule_profile_and_param_overrides", [&] { test_rule_profile_and_param_overrides(harness); });
		run_test("standard_exact_five_search_tactics", [&] { test_standard_exact_five_search_tactics(harness); });
		run_test("renju_search_tactics", [&] { test_renju_search_tactics(harness); });
		run_test("clock_time_management_budget", test_clock_time_management_budget);
		run_test("dynamic_time_management_continuity", [&] { test_dynamic_time_management_continuity(harness); });
		run_test("nodestime_deterministic_clock", [&] { test_nodestime_deterministic_clock(harness); });
		run_test("policy_lmr_contracts", test_policy_lmr_contracts);
		run_test("policy_pruning_contracts", test_policy_pruning_contracts);
		run_test("useless_defend_lmr_contracts", test_useless_defend_lmr_contracts);
		run_test("near_b4_ttmove_extension_contracts", test_near_b4_ttmove_extension_contracts);
		run_test("rfp_margin_contracts", test_rfp_margin_contracts);
		run_test("lmr_research_depth_contracts", test_lmr_research_depth_contracts);
		run_test("continuation_history_ordering", test_continuation_history_ordering);
		run_test("opt_defense_countermove_ordering", test_opt_defense_countermove_ordering);
		run_test("opt_does_not_pollute_tt_eval", [&] { test_opt_does_not_pollute_tt_eval(harness); });
		run_test("tt_cutoff_contracts", test_tt_cutoff_contracts);
		run_test("tt_threat_history_contracts", test_tt_threat_history_contracts);
		run_test("root_first_iteration_tt_move_contracts",
				 [&] { test_root_first_iteration_tt_move_contracts(harness); });
		run_test("root_pv_and_aborted_fallback_contracts",
				 [&] { test_root_pv_and_aborted_fallback_contracts(harness); });
		run_test("single_forced_move_modes_and_tt_probe", [&] { test_single_forced_move_modes_and_tt_probe(harness); });
		run_test("singular_root_clock_stop", [&] { test_singular_root_clock_stop(harness); });
		run_test("shorter_mate_contracts", [&] { test_shorter_mate_contracts(harness); });
		run_test("pv_completion_across_forced_moves_and_tt",
				 [&] { test_pv_completion_across_forced_moves_and_tt(harness); });
		run_test("swap1_opening_and_decision_classical", [&] { test_swap1_opening_and_decision(harness, false); });
		run_test("border_opening_candidates_without_swap1_classical",
				 [&] { test_border_opening_candidates_without_swap1(harness, false); });

		if (argc > 1) {
			std::string error;
			check(Nnue::load(argv[1], error), error);
			run_test("nnue_dual_slot_and_rule_mask", [&] { test_nnue_dual_slot_and_rule_mask(argv[1]); });
			run_test("nnue_branch_and_sparse_policy", [&] { test_nnue_branch_and_sparse_policy(argv[1]); });
			run_test("rfp_skips_opponent_t4h3_nnue", [&] { test_rfp_skips_opponent_t4h3(harness); });
			run_test("qsearch_nonpv_standpat_softening_nnue", [&] { test_qsearch_nonpv_standpat_softening(harness); });
			run_test("wide_fallback_single_move_policy_consistency", test_wide_fallback_single_move_policy_consistency);
			std::cout << "NNUE ISA: " << Nnue::isa() << std::endl;
			if (argc > 2)
				check(matches_nnue_isa(argv[2], Nnue::isa()), "NNUE kernel does not match configured ISA");
			for (size_t scale : {size_t(100), size_t(192)}) {
				harness.configure("NNUEValueScale", scale);
				std::cout << "NNUE scale=" << scale << std::endl;
				test_strict_node_budget(harness);
				test_t5_priority_matrix(harness);
				test_forced_threat_classes(harness);
			}
			harness.configure("NNUEValueScale", 100);
			// Verify pruning boundary toggles (disabled Razoring/RFP and wide LMP) under NNUE.
			{
				const SearchParams defaults{};
				harness.configure("RazorMaxDepth", 0);
				harness.configure("FutilityMaxDepth", 0);
				harness.configure("LMPDepthCoeff", 60);
				test_strict_node_budget(harness);
				test_t5_priority_matrix(harness);
				test_forced_threat_classes(harness);
				harness.configure("RazorMaxDepth", static_cast<size_t>(defaults.razorMaxDepth));
				harness.configure("FutilityMaxDepth", static_cast<size_t>(defaults.futilityMaxDepth));
				harness.configure("LMPDepthCoeff", static_cast<size_t>(defaults.lmpDepthCoeff));
			}
			// Verify optional NNUE policy move ordering integration and Policy LMR ablation switch.
			harness.configure("NNUEPolicyWeight", 64);
			test_strict_node_budget(harness);
			test_forced_threat_classes(harness);
			harness.configure("PolicyLmrMax", 0);
			test_strict_node_budget(harness);
			test_forced_threat_classes(harness);
			harness.configure("PolicyLmrMax", 500);
			harness.configure("NNUEPolicyWeight", 0);
			// Verify multithreaded NNUE evaluator isolation and Swap1 NNUE swap decisions.
			test_multithread_search_smoke(harness);
			run_test("swap1_opening_and_decision_nnue", [&] { test_swap1_opening_and_decision(harness, true); });
			run_test("border_opening_candidates_without_swap1_nnue",
					 [&] { test_border_opening_candidates_without_swap1(harness, true); });
			check(Nnue::load("default", error), error);
		}
	} catch (const std::exception& error) {
		std::cerr << "[  FAILED  ] " << error.what() << '\n';
		return 1;
	}

	std::cout << "[  PASSED  ] search and TT verification\n";
	return 0;
}
