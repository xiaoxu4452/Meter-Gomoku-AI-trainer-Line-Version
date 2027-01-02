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

#include "threads.h"
#include "common.h"
#include "engine.h"
#include "move.h"
#include "search.h"
#include "time_management.h"

#include <algorithm>
#include <cassert>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>

#ifdef MOMOKU_SINGLE_THREAD_INLINE

Thread::Thread(SharedState& sharedState, std::unique_ptr<ISearchManager> sm, size_t idx)
	: idx(idx), worker(std::make_unique<Worker>(sharedState, std::move(sm), idx)) {}

Thread::~Thread() = default;

void Thread::start_searching() {
	assert(worker != nullptr);
	worker->start_searching();
}

void Thread::clear_worker() {
	assert(worker != nullptr);
	worker->clear();
}

void Thread::wait_for_search_finished() {}

bool Thread::is_searching() const {
	return false;
}

void Thread::run_custom_job(std::function<void()> f) {
	if (f)
		f();
}

void Thread::idle_loop() {}

#else

// Constructor launches the thread and waits until it goes to sleep
// in idle_loop(). Note that 'searching' and 'exit' should be already set.
Thread::Thread(SharedState& sharedState, std::unique_ptr<ISearchManager> sm, size_t idx)
	: idx(idx), stdThread(&Thread::idle_loop, this) {
	wait_for_search_finished();

	run_custom_job(
		[this, &sharedState, &sm, idx]() { this->worker = std::make_unique<Worker>(sharedState, std::move(sm), idx); });

	wait_for_search_finished();
}

// Destructor wakes up the thread in idle_loop() and waits
// for its termination. Thread should be already waiting.
Thread::~Thread() {
	{
		std::lock_guard<std::mutex> lk(mutex);
		assert(!searching);
		exit = true;
		searching = true;
	}
	cv.notify_one();
	stdThread.join();
}

// Wakes up the thread that will start the search
void Thread::start_searching() {
	assert(worker != nullptr);
	run_custom_job([this]() { worker->start_searching(); });
}

// Clears the histories for the thread worker (usually before a new game)
void Thread::clear_worker() {
	assert(worker != nullptr);
	run_custom_job([this]() { worker->clear(); });
}

// Blocks on the condition variable until the thread has finished searching
void Thread::wait_for_search_finished() {

	std::unique_lock<std::mutex> lk(mutex);
	cv.wait(lk, [&] { return !searching; });
}

bool Thread::is_searching() const {
	std::lock_guard<std::mutex> lk(mutex);
	return searching;
}

// Launching a function in the thread
void Thread::run_custom_job(std::function<void()> f) {
	{
		std::unique_lock<std::mutex> lk(mutex);
		cv.wait(lk, [&] { return !searching; });
		jobFunc = std::move(f);
		searching = true;
	}
	cv.notify_one();
}

// Thread gets parked here, blocked on the condition variable
// when the thread has no work to do.
void Thread::idle_loop() {

	while (true) {

		std::unique_lock<std::mutex> lk(mutex);
		searching = false;
		cv.notify_all(); // Wake up all waiters (e.g. main thread and external wait calls)
		cv.wait(lk, [&] { return searching; });

		if (exit)
			return;

		std::function<void()> job = std::move(jobFunc);
		jobFunc = nullptr;

		lk.unlock();

		if (job)
			job();
	}
}

#endif

SearchManager* ThreadPool::main_manager() const {
	return main_thread()->worker->main_manager();
}

uint64_t ThreadPool::nodes_searched() const {
	return accumulate(&Worker::nodes);
}

uint64_t ThreadPool::claim_node_budget(uint64_t maxChunk) {
	const uint64_t denom = 4ULL * std::max<uint64_t>(1ULL, static_cast<uint64_t>(threads.size()));
	uint64_t rem = nodeBudgetRemaining.load(std::memory_order_relaxed);
	while (rem > 0) {
		const uint64_t scaled = std::max<uint64_t>(1ULL, rem / denom);
		const uint64_t take = std::min({rem, std::max<uint64_t>(1ULL, maxChunk), scaled});
		if (nodeBudgetRemaining.compare_exchange_weak(rem, rem - take, std::memory_order_relaxed))
			return take;
	}
	return 0;
}

void ThreadPool::release_node_budget(uint64_t unused) {
	if (unused > 0)
		nodeBudgetRemaining.fetch_add(unused, std::memory_order_relaxed);
}

// Creates/destroys threads to match the requested number.
// Created and launched threads will immediately go to sleep in idle_loop.
// Upon resizing, threads are recreated to allow for binding if necessary.
void ThreadPool::set(SharedState sharedState, const SearchManager::UpdateContext& updateContext) {

	if (threads.size() > 0) { // destroy any existing thread(s)
		main_thread()->wait_for_search_finished();
		for (auto&& th : threads)
			th->wait_for_search_finished();

		threads.clear();
	}

#ifdef MOMOKU_SINGLE_THREAD_INLINE
	const size_t requested = sharedState.options["Threads"] > 0 ? 1 : 0;
#else
	const size_t requested = sharedState.options["Threads"];
#endif

	if (requested > 0) { // create new thread(s)

		while (threads.size() < requested) {
			const size_t threadId = threads.size();
			auto manager = threadId == 0
							   ? std::unique_ptr<ISearchManager>(std::make_unique<SearchManager>(updateContext))
							   : std::make_unique<NullSearchManager>();

			threads.emplace_back(std::make_unique<Thread>(sharedState, std::move(manager), threadId));
		}

		clear();

		main_thread()->wait_for_search_finished();
	}
}

// Sets threadPool data to initial values
void ThreadPool::clear() {
	if (threads.size() == 0)
		return;

	for (auto&& th : threads)
		th->clear_worker();

	for (auto&& th : threads)
		th->wait_for_search_finished();

	// These two affect the time taken on the first move of a game:
	main_manager()->bestPreviousAverageScore = VALUE_INFINITE;

	main_manager()->callsCnt = 0;
	main_manager()->bestPreviousScore = VALUE_INFINITE;
	main_manager()->bestPreviousSide = Empty;
	main_manager()->previousTimeReduction = 1.0;
	main_manager()->previousRootMoves.clear();
}

void ThreadPool::set_database(Database::YXDBStorage* db) {
	if (threads.empty())
		return;
	main_thread()->wait_for_search_finished();
	wait_for_search_finished();
	for (auto&& th : threads)
		th->worker->dbClient.attach(db);
}

void ThreadPool::run_on_thread(size_t threadId, std::function<void()> f) {
	assert(threads.size() > threadId);
	threads[threadId]->run_custom_job(std::move(f));
}

void ThreadPool::wait_on_thread(size_t threadId) {
	assert(threads.size() > threadId);
	threads[threadId]->wait_for_search_finished();
}

// Wakes up main thread waiting in idle_loop() and returns immediately.
// Main thread will wake up other threads and start the search.
void ThreadPool::start_thinking(const Position& pos, LimitsType limits) {

	main_thread()->wait_for_search_finished();

	stop = abortedSearch = false;

	std::vector<RootMove> rootMoves;
	const auto legalmoves = genRootMove(pos, limits.wideVision);

	if (!limits.searchmoves.empty() && limits.extendSearchmoves) {
		// Wide candidate ranges (Square4 / FullBoard): the caller's range is authoritative
		// and may include legal empty points outside genRootMove()'s local candidate box.
		// Union with the native roots so forced-tactical moves are never lost.
		for (const auto& m : legalmoves)
			rootMoves.emplace_back(m);
		for (const auto& sq : limits.searchmoves) {
			if (!pos.isLegalMove(sq))
				continue;
			if (std::find(legalmoves.begin(), legalmoves.end(), sq) != legalmoves.end())
				continue;
			rootMoves.emplace_back(sq);
		}
	} else {
		for (const auto& sq : limits.searchmoves) {
			if (std::find(legalmoves.begin(), legalmoves.end(), sq) != legalmoves.end())
				rootMoves.emplace_back(sq);
		}
	}

	if (rootMoves.empty())
		for (const auto& m : legalmoves)
			rootMoves.emplace_back(m);

	// Synchronize root LABEL_BLOCKMOVE exclusions across all worker threads before dispatching.
	const DbSearch::RootFilterResult dbFilter =
		DbSearch::filter_root_moves(main_thread()->worker->dbClient.get_storage(), pos, limits, rootMoves);

	// Balance root candidates (Rapfi generateRootMoves): ONE = candidate moves; TWO = (m1, m2) pairs
	// where m1 is from the root candidate set and m2 is legal after m1 and also from that original set.
	if (limits.balanceMode == 2) {
		std::vector<Square> candSq;
		candSq.reserve(rootMoves.size());
		for (const auto& rm : rootMoves) {
			if (!rm.pv.empty())
				candSq.push_back(rm.pv[0]);
		}
		std::vector<RootMove> pairs;
		Position tmp(pos);
		for (Square m1 : candSq) {
			if (!tmp.isLegalMove(m1))
				continue;
			tmp.make_move(m1);
			for (Square m2 : candSq) {
				if (!tmp.isLegalMove(m2))
					continue;
				// Convergence: keep the two balance points within a 9x9 neighbourhood
				// (Chebyshev distance <= 8) so pairs never sprawl across the board.
				if (std::max(std::abs(m1.x() - m2.x()), std::abs(m1.y() - m2.y())) > 8)
					continue;
				RootMove rm(m1);
				rm.pv = {m1, m2};
				rm.balancePair = true;
				pairs.push_back(std::move(rm));
			}
			tmp.undo();
		}
		rootMoves = std::move(pairs);
	} else if (limits.balanceMode == 1) {
		for (auto& rm : rootMoves)
			rm.balancePair = false;
	}

	SearchParams snapshotParams;
	forEachTuneParam([&](const TuneParamDesc& desc) {
		snapshotParams.*(desc.field) = static_cast<int>(main_thread()->worker->options[desc.name]);
	});

	const uint64_t nodeBatchSize = compute_mt_node_batch_size(limits.nodes, threads.size());
	nodeBudgetRemaining.store(limits.nodes, std::memory_order_relaxed);

	for (auto&& th : threads) {
		Thread* thread = th.get();
		thread->run_custom_job([&, thread]() {
			thread->worker->limits = limits;
			thread->worker->params = snapshotParams;
			thread->worker->nodes.store(0, std::memory_order_relaxed);
			thread->worker->bestMoveChanges.store(0, std::memory_order_relaxed);
			thread->worker->qnodes = 0;
			thread->worker->localNodeAllowance = 0;
			thread->worker->nodeBatchSize = nodeBatchSize;
			thread->worker->rootDepth = 0;
			thread->worker->completedDepth.store(0, std::memory_order_relaxed);
			thread->worker->completedRootScore = VALUE_NONE;
			thread->worker->rolledBackBestPv = false;
			thread->worker->rootAllBlockedByDb = dbFilter.allBlocked;
			thread->worker->rootFilteredByDb = dbFilter.filtered;
			thread->worker->rootHasDbFallbackMoves = dbFilter.hasFallbackMoves;
			thread->worker->activeMultiPV = 0;
			thread->worker->rootMoves.assign(rootMoves.begin(), rootMoves.end());
			thread->worker->rootPos = pos;
		});
	}

	for (auto&& th : threads)
		th->wait_for_search_finished();

	main_thread()->start_searching();
}

Thread* ThreadPool::get_best_thread() const {

	Thread* bestThread = threads.front().get();
	int minNonDecisiveScore = VALUE_INFINITE;
	Depth maxNonLossDepth = -1;
	Thread* bestWinThread = nullptr;
	Thread* bestLossThread = nullptr;
	Depth bestLossDepth = -1;
	Depth maxLossDepth = -1;

	// Among proven losses, prefer longest resistance (higher score = more plies before mate),
	// breaking ties by deeper completedDepth and longer PV.
	auto is_better_loss = [](const Thread* candidate, Depth candDepth, const Thread* current, Depth curDepth) {
		if (!current)
			return true;
		const Value candScore = candidate->worker->rootMoves[0].score;
		const Value curScore = current->worker->rootMoves[0].score;
		if (candScore != curScore)
			return candScore > curScore;
		if (candDepth != curDepth)
			return candDepth > curDepth;
		return candidate->worker->rootMoves[0].pv.size() > current->worker->rootMoves[0].pv.size();
	};

	for (auto&& th : threads) {
		const Value score = th->worker->rootMoves[0].score;
		if (score == -VALUE_INFINITE)
			continue;
		const Depth doneDepth = th->worker->completedDepth.load(std::memory_order_relaxed);
		if (is_win(score)) {
			if (!bestWinThread || score > bestWinThread->worker->rootMoves[0].score ||
				(score == bestWinThread->worker->rootMoves[0].score &&
				 th->worker->rootMoves[0].pv.size() > bestWinThread->worker->rootMoves[0].pv.size()))
				bestWinThread = th.get();
		} else if (is_loss(score)) {
			maxLossDepth = std::max(maxLossDepth, doneDepth);
			if (is_better_loss(th.get(), doneDepth, bestLossThread, bestLossDepth)) {
				bestLossThread = th.get();
				bestLossDepth = doneDepth;
			}
		} else {
			minNonDecisiveScore = std::min(minNonDecisiveScore, score);
			maxNonLossDepth = std::max(maxNonLossDepth, doneDepth);
		}
	}

	// 1. Any proven win beats all non-wins (shortest mate selected above).
	if (bestWinThread)
		return bestWinThread;

	// 2. If no non-decisive thread exists, return the longest-resistance proven loss
	//    (or main thread if no thread produced any valid score).
	if (minNonDecisiveScore == VALUE_INFINITE)
		return bestLossThread ? bestLossThread : bestThread;

	// 3. If any thread completed a strictly deeper iteration and proved every root move
	//    loses, pick the longest-resistance defense among those strictly deeper proven-loss
	//    threads rather than falling back to shallower threads that have not seen the mate.
	if (bestLossThread && maxLossDepth > maxNonLossDepth) {
		Thread* bestDeepLoss = nullptr;
		Depth bestDeepLossDepth = -1;
		for (auto&& th : threads) {
			const Value score = th->worker->rootMoves[0].score;
			if (score == -VALUE_INFINITE || !is_loss(score))
				continue;
			const Depth doneDepth = th->worker->completedDepth.load(std::memory_order_relaxed);
			if (doneDepth > maxNonLossDepth && is_better_loss(th.get(), doneDepth, bestDeepLoss, bestDeepLossDepth)) {
				bestDeepLoss = th.get();
				bestDeepLossDepth = doneDepth;
			}
		}
		if (bestDeepLoss)
			return bestDeepLoss;
	}

	// 4. Vote among non-decisive scored threads with centipawn baseline isolated from mates.
	auto thread_voting_value = [minNonDecisiveScore](Thread* th) {
		const Value score = th->worker->rootMoves[0].score;
		if (score == -VALUE_INFINITE || is_decisive(score))
			return int64_t(0);
		const int depthWeight = std::max<int>(1, th->worker->completedDepth.load(std::memory_order_relaxed));
		return int64_t(score - minNonDecisiveScore + 14) * int64_t(depthWeight);
	};

	std::unordered_map<int, int64_t> votes(2 * std::min(size(), bestThread->worker->rootMoves.size()));
	for (auto&& th : threads) {
		const Value score = th->worker->rootMoves[0].score;
		if (score != -VALUE_INFINITE && !is_decisive(score))
			votes[th->worker->rootMoves[0].pv[0]._sq] += thread_voting_value(th.get());
	}

	Thread* bestNonLoss = nullptr;
	for (auto&& th : threads) {
		const Value score = th->worker->rootMoves[0].score;
		if (score == -VALUE_INFINITE || is_decisive(score))
			continue;
		if (!bestNonLoss) {
			bestNonLoss = th.get();
			continue;
		}
		const auto& bestPV = bestNonLoss->worker->rootMoves[0].pv;
		const auto& newPV = th->worker->rootMoves[0].pv;
		const int64_t bestVote = votes[bestPV[0]._sq];
		const int64_t newVote = votes[newPV[0]._sq];
		const int64_t bestIndiv = thread_voting_value(bestNonLoss) * (bestPV.size() > 2 ? 2 : 1);
		const int64_t newIndiv = thread_voting_value(th.get()) * (newPV.size() > 2 ? 2 : 1);

		if (newVote > bestVote || (newVote == bestVote && newIndiv > bestIndiv))
			bestNonLoss = th.get();
	}

	return bestNonLoss ? bestNonLoss : bestThread;
}

// Start non-main threads.
// Will be invoked by main thread after it has started searching.
void ThreadPool::start_searching() {

	for (auto&& th : threads)
		if (th != threads.front())
			th->start_searching();
}

// Wait for non-main threads
void ThreadPool::wait_for_search_finished() const {

	for (auto&& th : threads)
		if (th != threads.front())
			th->wait_for_search_finished();
}

bool ThreadPool::is_searching() const {
	return !threads.empty() && main_thread()->is_searching();
}
