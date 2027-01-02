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

#include "nnue.h"
#include "protocol/uci.h"

#include <emscripten.h>
#include <memory>
#include <string>

#ifdef __EMSCRIPTEN_PTHREADS__
#include <deque>
#include <emscripten/threading.h>
#include <mutex>
#endif

namespace {

std::unique_ptr<UciSession> gSession;

void deliver_line_js(const std::string& line) {
	// clang-format off
	EM_ASM(
		{
			const text = UTF8ToString($0);
			if (typeof Module !== 'undefined' && typeof Module.onLine === 'function') {
				Module.onLine(text);
			}
		},
		line.c_str());
	// clang-format on
}

#ifdef __EMSCRIPTEN_PTHREADS__
std::mutex gLineQueueMutex;
std::deque<std::string> gLineQueue;
bool gFlushScheduled = false;
bool gDrainingLines = false;

void drain_lines_on_main_thread() {
	if (!emscripten_is_main_runtime_thread() || gDrainingLines)
		return;
	struct DrainGuard {
		bool& flag;
		explicit DrainGuard(bool& f) : flag(f) {
			flag = true;
		}
		~DrainGuard() {
			flag = false;
		}
	} guard(gDrainingLines);

	while (true) {
		std::deque<std::string> batch;
		{
			std::lock_guard<std::mutex> lock(gLineQueueMutex);
			if (gLineQueue.empty()) {
				gFlushScheduled = false;
				return;
			}
			batch.swap(gLineQueue);
		}
		for (const std::string& text : batch) {
			deliver_line_js(text);
		}
	}
}
#endif

void emit_to_js(const std::string& line) {
#ifdef __EMSCRIPTEN_PTHREADS__
	if (emscripten_is_main_runtime_thread()) {
		// Preserve strict FIFO ordering with any previously queued pthread output,
		// then deliver synchronous main-thread replies (uciok/readyok/eval/policy) directly.
		drain_lines_on_main_thread();
		deliver_line_js(line);
		return;
	}

	bool shouldNotify = false;
	{
		std::lock_guard<std::mutex> lock(gLineQueueMutex);
		gLineQueue.push_back(line);
		if (!gFlushScheduled) {
			gFlushScheduled = true;
			shouldNotify = true;
		}
	}
	if (shouldNotify) {
		// Coalesce bursts (e.g. rapid proven-loss depths 1..199) into a single
		// async mailbox wakeup; JS also polls momoku_drain_lines() as a WebKit fallback.
		// clang-format off
		MAIN_THREAD_ASYNC_EM_ASM({
			if (typeof Module !== 'undefined' && typeof Module._momoku_drain_lines === 'function') {
				Module._momoku_drain_lines();
			}
		});
		// clang-format on
	}
#else
	deliver_line_js(line);
#endif
}

constexpr size_t WASM_MAX_HASH_MB = 512;
#ifdef __EMSCRIPTEN_PTHREADS__
#ifdef MOMOKU_WASM_MAX_THREADS
constexpr size_t WASM_MAX_THREADS = MOMOKU_WASM_MAX_THREADS;
#else
constexpr size_t WASM_MAX_THREADS = 32;
#endif
#else
constexpr size_t WASM_MAX_THREADS = 1;
#endif

UciSession& ensure_session() {
	if (!gSession)
		gSession = std::make_unique<UciSession>(emit_to_js, UciSession::Limits{WASM_MAX_HASH_MB, WASM_MAX_THREADS});
	return *gSession;
}

} // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE
void momoku_init() {
	(void)ensure_session();
}

EMSCRIPTEN_KEEPALIVE
void momoku_command(const char* command) {
	if (!command)
		return;
	ensure_session().handle_line(command, false);
}

EMSCRIPTEN_KEEPALIVE
void momoku_stop() {
	if (gSession)
		gSession->stop_async();
}

EMSCRIPTEN_KEEPALIVE
int momoku_has_pthreads() {
#ifdef __EMSCRIPTEN_PTHREADS__
	return 1;
#else
	return 0;
#endif
}

EMSCRIPTEN_KEEPALIVE
const char* momoku_isa() {
	return Nnue::isa();
}

EMSCRIPTEN_KEEPALIVE
int momoku_hash_mb() {
	return static_cast<int>(ensure_session().hash_size_mb());
}

EMSCRIPTEN_KEEPALIVE
void momoku_drain_lines() {
#ifdef __EMSCRIPTEN_PTHREADS__
	drain_lines_on_main_thread();
#endif
}

} // extern "C"
