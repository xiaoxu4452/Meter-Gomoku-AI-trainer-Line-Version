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

#ifndef THREADS
#define THREADS

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "position.h"
#include "search.h"

#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
#define MOMOKU_SINGLE_THREAD_INLINE 1
#endif

// Abstraction of a thread. It contains a pointer to the worker and a native thread.
// After construction, the native thread is started with idle_loop()
// waiting for a signal to start searching.
// When the signal is received, the thread starts searching and when
// the search is finished, it goes back to idle_loop() waiting for a new signal.
class Thread {
#ifndef MOMOKU_SINGLE_THREAD_INLINE
	mutable std::mutex mutex;
	std::condition_variable cv;
#endif
	size_t idx;
#ifndef MOMOKU_SINGLE_THREAD_INLINE
	bool exit = false, searching = true; // Set before starting std::thread
	std::thread stdThread;
#endif

  public:
	Thread(SharedState& sharedState, std::unique_ptr<ISearchManager> sm, size_t idx);
	virtual ~Thread();

	void idle_loop();
	void start_searching();
	void clear_worker();
	void run_custom_job(std::function<void()> f);

	// Thread has been slightly altered to allow running custom jobs, so
	// this name is no longer correct. However, this class (and ThreadPool)
	// require further work to make them properly generic while maintaining
	// appropriate specificity regarding search, from the point of view of an
	// outside user, so renaming of this function is left for whenever that happens.
	void wait_for_search_finished();
	bool is_searching() const;
	size_t id() const {
		return idx;
	}

	std::unique_ptr<Worker> worker;
	std::function<void()> jobFunc;
};

// ThreadPool struct handles all the threads-related stuff like init, starting,
// parking and, most importantly, launching a thread. All the access to threads
// is done through this class.
class ThreadPool {

	std::vector<std::unique_ptr<Thread>> threads;
	std::atomic<uint64_t> nodeBudgetRemaining{0};

	uint64_t accumulate(std::atomic<uint64_t> Worker::* member) const {

		uint64_t sum = 0;
		for (auto&& th : threads)
			sum += (th->worker.get()->*member).load(std::memory_order_relaxed);
		return sum;
	}

  public:
	ThreadPool() {}

	~ThreadPool() {
		// destroy any existing thread(s)
		if (threads.size() > 0) {
			main_thread()->wait_for_search_finished();
			for (auto&& th : threads)
				th->wait_for_search_finished();

			threads.clear();
		}
	}

	ThreadPool(const ThreadPool&) = delete;
	ThreadPool(ThreadPool&&) = delete;

	ThreadPool& operator=(const ThreadPool&) = delete;
	ThreadPool& operator=(ThreadPool&&) = delete;

	void start_thinking(const Position&, LimitsType);
	void run_on_thread(size_t threadId, std::function<void()> f);
	void wait_on_thread(size_t threadId);
	void clear();
	void set(SharedState, const SearchManager::UpdateContext&);
	void set_database(Database::YXDBStorage* db);

	SearchManager* main_manager() const;
	Thread* main_thread() const {
		return threads.front().get();
	}
	uint64_t nodes_searched() const;
	uint64_t claim_node_budget(uint64_t maxChunk);
	void release_node_budget(uint64_t unused);
	uint64_t node_budget_remaining() const {
		return nodeBudgetRemaining.load(std::memory_order_relaxed);
	}
	Thread* get_best_thread() const;
	void start_searching();
	void wait_for_search_finished() const;
	bool is_searching() const;

	std::atomic_bool stop, abortedSearch;

	auto cbegin() const noexcept {
		return threads.cbegin();
	}
	auto begin() noexcept {
		return threads.begin();
	}
	auto end() noexcept {
		return threads.end();
	}
	auto cend() const noexcept {
		return threads.cend();
	}
	auto size() const noexcept {
		return threads.size();
	}
	auto empty() const noexcept {
		return threads.empty();
	}
};

#endif
