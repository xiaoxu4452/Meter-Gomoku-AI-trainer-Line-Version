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

#ifndef PROTOCOL_UCI_H
#define PROTOCOL_UCI_H

#include "engine.h"

#include <cstddef>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

// Host-agnostic UCI protocol session shared by the native CLI and WebAssembly entrypoints.
class UciSession {
  public:
	struct Limits {
		size_t maxHashMb = 8192;
		size_t maxThreads = 128;
	};

	using LineEmitter = std::function<void(const std::string&)>;

	explicit UciSession(LineEmitter emitLine, Limits limits = {8192, 128});

	// Process one UCI command line. Returns false on "quit".
	// Set blockingStop=false when the caller thread must not wait for search threads to join.
	bool handle_line(const std::string& rawLine, bool blockingStop = true);

	// Non-blocking search interruption.
	void stop_async();

	// Stop any active search and flush a dirty writable database before CLI exit.
	bool flush_database_on_exit(std::string& error);

	size_t hash_size_mb() const {
		return engine_.hash_size_mb();
	}

	static int run_builtin_bench(const Engine* inheritedEngine, int depthLimit, size_t nodesPerPos,
								 const std::string& nnuePath, Rule rule = Rule::Freestyle,
								 const std::string& nnueBlackPath = {}, const std::string& nnueWhitePath = {});

  private:
	void attach_callbacks();
	void emit(const std::string& line) const;
	void print_uci_options() const;
	void print_tune_params_json() const;
	void print_eval() const;
	void print_policy() const;

	Engine engine_;
	LineEmitter emitLine_;
	Limits limits_;
	mutable std::mutex emitMutex_;
	int boardSize_ = RULE_BOARD_SIZE;
	bool swapableOption_ = false;
	std::vector<Square> moves_;
};

#endif
