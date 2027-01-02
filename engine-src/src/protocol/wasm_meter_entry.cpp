// WebAssembly entry point for the Meter Gomoku web bridge.
//
// The browser worker expects the classic Rapfi factory contract:
//   const mod = await Rapfi({ onReceiveStdout, onReceiveStderr, ... });
//   mod.sendCommand("START 15");
// This wrapper keeps that contract while delegating protocol handling to the
// native PiskvorkSession in meter mode. Search runs on Emscripten pthreads and
// output lines are marshalled back to the main runtime thread in FIFO order.

#include "protocol/piskvork.h"

#include <emscripten.h>
#include <deque>
#include <memory>
#include <mutex>
#include <string>

#ifdef __EMSCRIPTEN_PTHREADS__
#include <emscripten/threading.h>
#endif

namespace {

std::unique_ptr<PiskvorkSession> gSession;

void deliver_line_js(const std::string& line) {
	// clang-format off
	EM_ASM(
		{
			const text = UTF8ToString($0);
			if (typeof Module !== 'undefined') {
				if (typeof Module.onReceiveStdout === 'function') Module.onReceiveStdout(text);
				else if (typeof Module.onLine === 'function') Module.onLine(text);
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
		explicit DrainGuard(bool& f) : flag(f) { flag = true; }
		~DrainGuard() { flag = false; }
	} guard(gDrainingLines);

	for (;;) {
		std::deque<std::string> batch;
		{
			std::lock_guard<std::mutex> lock(gLineQueueMutex);
			if (gLineQueue.empty()) {
				gFlushScheduled = false;
				return;
			}
			batch.swap(gLineQueue);
		}
		for (const std::string& text : batch)
			deliver_line_js(text);
	}
}
#endif

// PiskvorkSession emits some replies (notably INFO PV blocks) as one string with
// embedded newlines. The web worker parses stdout strictly line by line, so split
// every payload here and deliver each logical line as its own callback.
void emit_single_line(const std::string& line) {
	if (line.empty())
		return;
#ifdef __EMSCRIPTEN_PTHREADS__
	if (emscripten_is_main_runtime_thread()) {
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
		// clang-format off
		MAIN_THREAD_ASYNC_EM_ASM({
			if (typeof Module !== 'undefined' && typeof Module._meter_drain_lines === 'function') {
				Module._meter_drain_lines();
			}
		});
		// clang-format on
	}
#else
	deliver_line_js(line);
#endif
}

void emit_to_js(const std::string& payload) {
	size_t start = 0;
	while (start <= payload.size()) {
		const size_t nl = payload.find('\n', start);
		const size_t end = (nl == std::string::npos) ? payload.size() : nl;
		size_t len = end - start;
		while (len > 0 && payload[start + len - 1] == '\r')
			--len;
		if (len > 0)
			emit_single_line(payload.substr(start, len));
		if (nl == std::string::npos)
			break;
		start = nl + 1;
	}
}

PiskvorkSession& ensure_session() {
	if (!gSession) {
		PiskvorkSession::Config cfg;
		// Emscripten preloads the weight package at the MEMFS root.
		cfg.exeDir = "/";
		cfg.initialHashMb = 64;
		cfg.initialThreads = 1;
		PiskvorkSession::Limits limits;
		limits.maxHashMb = 1024;
		limits.maxThreads = 32;
		gSession = std::make_unique<PiskvorkSession>(emit_to_js, std::move(cfg), limits);
		gSession->set_meter_mode(true);
	}
	return *gSession;
}

} // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE
void meter_init() {
	(void)ensure_session();
}

EMSCRIPTEN_KEEPALIVE
void meter_command(const char* command) {
	if (!command)
		return;
	ensure_session().handle_line(command);
}

EMSCRIPTEN_KEEPALIVE
void meter_drain_lines() {
#ifdef __EMSCRIPTEN_PTHREADS__
	drain_lines_on_main_thread();
#endif
}

EMSCRIPTEN_KEEPALIVE
int meter_has_pthreads() {
#ifdef __EMSCRIPTEN_PTHREADS__
	return 1;
#else
	return 0;
#endif
}

} // extern "C"
