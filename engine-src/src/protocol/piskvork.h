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

#ifndef PROTOCOL_PISKVORK_H
#define PROTOCOL_PISKVORK_H

#include "engine.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// Native Piskvork / Gomocup / Yixin-Board protocol frontend (compatible with
// c-gomoku-cli, test.pikafish.org, Piskvork GUI, and Yixin-Board).
class PiskvorkSession {
  public:
	struct Limits {
		size_t maxHashMb = 8192;
		size_t maxThreads = 128;
	};

	struct Config {
		std::filesystem::path exeDir;
		std::filesystem::path nnueFile;
		std::filesystem::path nnueBlackFile;
		std::filesystem::path nnueWhiteFile;
		Rule initialRule = Rule::Freestyle;
		size_t initialHashMb = 0;
		size_t initialThreads = 0;
	};

	using LineEmitter = std::function<void(const std::string&)>;

	explicit PiskvorkSession(LineEmitter emitLine);
	PiskvorkSession(LineEmitter emitLine, Config config, Limits limits = {8192, 128});
	~PiskvorkSession();

	// Returns true when `line` starts with a Piskvork/Gomocup protocol command
	// (used for zero-config auto-detection on the first CLI command).
	static bool looks_like_piskvork_command(std::string_view line);

	// Process one Piskvork command line. Returns false when END is received.
	bool handle_line(std::string_view rawLine);
	void set_meter_mode(bool on) { meterProto_ = on; }

  private:
	struct BoardEntry {
		Square sq;
		int field; // 1 = self, 2 = opponent
	};

	static size_t initial_hash_bytes(const Config& config, const Limits& limits);
	size_t reserved_memory_mb() const;
	void apply_memory_limit();

	void emit(const std::string& line) const;
	void attach_callbacks();
	void apply_initial_config();
	bool ensure_nnue_loaded(bool forceReload, std::string& errorOut);
	bool try_load_weights_from_dir(const std::filesystem::path& dir, Rule rule);

	void cancel_active_search();
	void handle_start(int width, int height);
	void handle_restart();
	void handle_begin();
	void handle_turn(std::string_view arg);
	void handle_takeback(std::string_view arg);
	void handle_info(std::string_view args);
	void handle_show_forbid() const;
	void handle_board_line(std::string_view trimmed);
	void finalize_board();
	void start_search_async();
	void start_meter_search(int multiPV, bool scanMode, bool advanceBoard, int balanceMode);
	void start_vct_recon(bool foursOnly, int depthArg);
	void meter_apply_weights(bool classic);
	std::vector<Square> compute_cand_filter(int candRange) const;
	void emit_meter_pv_block(const InfoFull& info);
	void emit_meter_pv_block_raw(const InfoFull& info);
	struct MeterFlexSlot {
		bool valid = false;
		int depthPlies = 1;
		int rawDepthPlies = 1;
		int selDepth = 0;
		int64_t nodes = 0;
		int64_t timeMs = 0;
		int64_t nps = 0;
		int score = 0;
		std::vector<Square> pv;
	};
	void reset_meter_flex_state();
	void emit_flex_slot_block_locked(int outSlot, int totalPv, const MeterFlexSlot& s);
	void flush_meter_flex_round_locked(bool forceFlush = false);
	void flush_meter_scan_round_locked(bool allowPartial = false);
	void emit_meter_balance_block(const InfoFull& info);

	Engine engine_;
	LineEmitter emitLine_;
	Config config_;
	Limits limits_;
	mutable std::mutex emitMutex_;
	mutable std::mutex stateMutex_;

	int boardSize_ = RULE_BOARD_SIZE;
	bool started_ = false;
	std::vector<Square> moves_;

	// Multiline BOARD / YXBOARD collection state
	bool readingBoard_ = false;
	bool boardThinkOnDone_ = false;
	bool boardHadError_ = false;
	std::vector<BoardEntry> pendingBoard_;

	// Memory budget state (MAX_MEMORY total cap + optional HASH_SIZE request)
	size_t maxMemoryBudgetBytes_ = 0;
	size_t requestedHashMb_ = 0;
	bool memoryConfigured_ = false;
	// Deferred resource settings when meter live analysis is running (never block the protocol thread).
	int pendingThreads_ = 0;        // 0 = no pending thread count change
	bool pendingMemDirty_ = false;  // true = pending HASH_SIZE / MAX_MEMORY update
	void apply_pending_resources();

	// Time & search options configured via INFO
	int64_t timeoutTurnMs_ = 5000;
	bool timeoutTurnSet_ = false;
	int64_t timeoutMatchMs_ = 0;
	bool timeoutMatchSet_ = false;
	int64_t timeLeftMs_ = 2147483647LL;
	bool timeLeftSet_ = false;
	bool timeLeftConsumed_ = false;
	int64_t timeIncrementMs_ = 0;
	std::atomic<int> showDetail_{2};
	size_t maxNodes_ = 0;
	int maxDepth_ = 0;

	// Weight configuration / auto-discovery state
	bool nnueAttemptedForRule_ = false;
	Rule nnueAttemptedRule_ = Rule::Freestyle;
	bool explicitClassical_ = false;
	bool lastNnueOk_ = true;
	std::string lastNnueError_;

	// Active async search metadata (protected by stateMutex_)
	std::atomic<bool> suppressBestMove_{false};
	bool activeSearchHasMatchClock_ = false;
	int64_t activeSearchEffectiveTimeLeft_ = 0;
	int64_t activeSearchTimeIncrement_ = 0;
	std::chrono::steady_clock::time_point activeSearchStartTime_{};

	// Meter Gomoku fused protocol bridge state
	bool meterProto_ = false;
	int meterCandRange_ = 3;
	bool deepAnalysis_ = false;
	int meterMultiPvDeep_ = 8;
	int meterSwapable_ = 0;
	bool meterScanMode_ = false;
	bool meterAdvanceBoard_ = true;
	int meterBalanceMode_ = 0;
	int meterBalanceBias_ = 0;   // target root value for YXBALANCE* (root side-to-move POV, same as Rapfi's A-POV pair target)
	std::mutex meterBalanceMutex_;
	struct MeterBalanceSlot {
		bool valid = false;
		int depth = 0;
		int score = 0;
		int selDepth = 0;
		size_t nodes = 0;
		size_t timeMs = 0;
		size_t nps = 0;
		std::vector<Square> pv;
	};
	std::array<MeterBalanceSlot, 512> meterBalanceSlots_{};
	int meterBalanceCollectDepth_ = -1;
	int meterBalanceCollectCount_ = 0;
	int meterBalanceEmittedDepth_ = -1;
	std::atomic<int> meterSlotCount_{1};
	mutable std::mutex meterOutMutex_;
	mutable std::array<int64_t, 512> meterSlotLastMs_{};
	mutable std::array<int, 512> meterSlotLastDepth_{};
	// Meter flexible analysis-stream armor: NO score rewriting (no EMA) and NO best-move
	// hysteresis. Per-slot latest snapshots are packed into complete, gap-free rounds so
	// host round-based parsers never drop distant candidates or stall waiting for PV 0.
	mutable std::array<MeterFlexSlot, 512> meterFlexLatest_{};
	mutable std::array<MeterFlexSlot, 512> meterFlexEmitted_{};
	mutable int meterFlexEmittedCount_ = 0;
	mutable int64_t meterFlexLastEmitMs_ = 0;
	mutable bool meterFlexBatchOpen_ = false;
	mutable std::array<bool, 512> meterFlexBatchSeen_{};
	mutable int meterFlexBatchSeenCount_ = 0;
	mutable bool meterFlexUnflushedUpdate_ = false;
	mutable int meterFlexScanDepth_ = -1;
	mutable std::array<MeterFlexSlot, 512> meterFlexScanData_{};
	mutable std::array<bool, 512> meterFlexScanHas_{};
	mutable int meterFlexScanCount_ = 0;
	mutable int64_t meterFlexScanFirstMs_ = 0;
	int vctReconDepth_ = 12;
	int64_t vctReconNodes_ = 2000000;
	int vctAttacker_ = 0;
	int vctTimeMs_ = 0;
	int vctReconFours_ = 0;
	std::atomic<bool> vctCancel_{false};
	std::atomic<uint64_t> vctGen_{0};
	std::thread vctThread_;

	// Session opening book (YXSETDATABASE) state. Storage itself is owned by engine_
	// so search and protocol queries share one YXDBStorage instance. Default readonly.
	bool dbReadonly_ = true;
	// Pending two-line DB edit commands (YXEDITTVDDATABASE / YXEDITLABELDATABASE):
	// parameters arrive on the command line, coordinates + DONE on the following line(s).
	// pendingDbKind_: 0 = none, 1 = YXEDITTVDDATABASE, 2 = YXEDITLABELDATABASE.
	int pendingDbKind_ = 0;
	std::string pendingDbParams_;
	std::string pendingDbTextRaw_;
	std::string pendingDbPosArgs_;

	bool handle_yx_db_command(const std::string& cmd, std::string_view rest);
	void db_edit_tvd(std::string_view params4, std::string_view posArgs);
	void db_edit_label(std::string_view markToken, std::string_view textRaw, std::string_view posArgs);
	void flush_pending_db_edit();
};

#endif
