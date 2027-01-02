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

#include "protocol/piskvork.h"
#include "move.h"
#include "vct.h"
#include "misc.h"
#include "nnue.h"
#include "position.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <thread>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifndef MOMOKU_VERSION
#define MOMOKU_VERSION "0.0.9"
#ifndef METER_ENGINE_VERSION
#define METER_ENGINE_VERSION "27.1.3"
#endif
#endif

namespace {

constexpr size_t MEBIBYTE = 1024ULL * 1024ULL;
constexpr size_t MIN_HASH_MB = 16;
constexpr size_t DEFAULT_PISKVORK_MEMORY_MB = 350;
constexpr int64_t UNLIMITED_TIME_LEFT = 2147483647LL;

std::string_view trim_sv(std::string_view s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
		s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
		s.remove_suffix(1);
	return s;
}

std::string to_upper_ascii(std::string_view s) {
	std::string out;
	out.reserve(s.size());
	for (unsigned char c : s)
		out.push_back(static_cast<char>(std::toupper(c)));
	return out;
}

template <typename T> std::optional<T> parse_int(std::string_view text) {
	text = trim_sv(text);
	if (text.empty())
		return std::nullopt;
	T val{};
	const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), val);
	if (ec != std::errc{} || end != text.data() + text.size())
		return std::nullopt;
	return val;
}

std::vector<std::string_view> split_ws(std::string_view s) {
	std::vector<std::string_view> tokens;
	size_t i = 0;
	while (i < s.size()) {
		while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i])))
			++i;
		if (i >= s.size())
			break;
		const size_t start = i;
		while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i])))
			++i;
		tokens.push_back(s.substr(start, i - start));
	}
	return tokens;
}

bool parse_xy(std::string_view token, int boardSize, Square& out) {
	token = trim_sv(token);
	const size_t comma = token.find(',');
	if (comma == std::string_view::npos || comma == 0 || comma + 1 >= token.size() ||
		token.find(',', comma + 1) != std::string_view::npos)
		return false;
	auto x = parse_int<int>(token.substr(0, comma));
	auto y = parse_int<int>(token.substr(comma + 1));
	if (!x || !y || *x < 0 || *x >= boardSize || *y < 0 || *y >= boardSize)
		return false;
	out = Square(*x, *y);
	return true;
}

std::string format_alg_square(Square sq) {
	if (sq == Square::NONE)
		return "(NONE)";
	return std::string(1, static_cast<char>('A' + sq.x())) + std::to_string(sq.y() + 1);
}

std::string format_ev_value(Value v) {
	if (!is_valid(v))
		return "0";
	if (is_win(v)) {
		const int plies = std::max(1, VALUE_MATE - v);
		return "+M" + std::to_string(plies);
	}
	if (is_loss(v)) {
		const int plies = std::max(1, VALUE_MATE + v);
		return "-M" + std::to_string(plies);
	}
	return std::to_string(v);
}

std::string format_nodes_compact(uint64_t n) {
	if (n >= 1'000'000ULL) {
		std::ostringstream os;
		os << (n / 1'000'000ULL) << '.' << ((n % 1'000'000ULL) / 100'000ULL) << 'M';
		return os.str();
	}
	if (n >= 10'000ULL)
		return std::to_string(n / 1'000ULL) + "K";
	return std::to_string(n);
}

std::filesystem::path env_path(const char* name) {
	const char* v = std::getenv(name);
	if (!v || !*v)
		return {};
	return std::filesystem::path(v);
}

bool is_internal_token(const std::filesystem::path& p) {
	const std::string s = p.string();
	return s == "<internal>" || s == "default";
}

bool is_occupied(const std::vector<Square>& moves, Square sq) {
	return std::find(moves.begin(), moves.end(), sq) != moves.end();
}

} // namespace

size_t PiskvorkSession::initial_hash_bytes(const Config& config, const Limits& limits) {
	// Start at the minimum 16 MiB TT unless --hash was passed explicitly so
	// hosts that immediately send INFO MAX_MEMORY (e.g. 64 MiB) never see an
	// upfront 300 MiB working-set spike on startup.
	const size_t mb =
		(config.initialHashMb > 0) ? std::clamp(config.initialHashMb, MIN_HASH_MB, limits.maxHashMb) : MIN_HASH_MB;
	return mb * MEBIBYTE;
}

bool PiskvorkSession::looks_like_piskvork_command(std::string_view line) {
	line = trim_sv(line);
	if (line.empty())
		return false;
	size_t sp = 0;
	while (sp < line.size() && !std::isspace(static_cast<unsigned char>(line[sp])))
		++sp;
	const std::string cmd = to_upper_ascii(line.substr(0, sp));
	return cmd == "START" || cmd == "RECTSTART" || cmd == "ABOUT" || cmd == "INFO" || cmd == "RESTART" ||
		   cmd == "BEGIN" || cmd == "TURN" || cmd == "BOARD" || cmd == "YXBOARD" || cmd == "TAKEBACK" || cmd == "END" ||
		   cmd == "YXHASHCLEAR" || cmd == "YXSHOWHASHUSAGE" || cmd == "YXSHOWFORBID" || cmd == "YXSTOP" ||
		   cmd == "SWAP2BOARD" || cmd == "YXSETDATABASE" || cmd == "YXSAVEDATABASE" ||
		   cmd == "YXQUERYDATABASEALL" || cmd == "YXQUERYDATABASEONE" || cmd == "YXQUERYDATABASETEXT" ||
		   cmd == "YXQUERYDATABASEALLT" || cmd == "YXEDITTVDDATABASE" || cmd == "YXEDITTEXTDATABASE" ||
		   cmd == "YXEDITLABELDATABASE" || cmd == "YXDELETEDATABASEONE" || cmd == "YXDELETEDATABASEALL" ||
		   cmd == "YXDBTOTXT" || cmd == "YXDBTOTXTALL" || cmd == "YXDBTOLIB" || cmd == "YXDBSPLIT" ||
		   cmd == "YXLIBTODB" || cmd == "YXDBMERGE";
}

PiskvorkSession::PiskvorkSession(LineEmitter emitLine) : PiskvorkSession(std::move(emitLine), Config{}) {}

PiskvorkSession::PiskvorkSession(LineEmitter emitLine, Config config, Limits limits)
	: engine_(initial_hash_bytes(config, limits)), emitLine_(std::move(emitLine)), config_(std::move(config)),
	  limits_(limits) {
	attach_callbacks();
	apply_initial_config();
}

PiskvorkSession::~PiskvorkSession() {
	++vctGen_;
	vctCancel_.store(true, std::memory_order_relaxed);
	if (vctThread_.joinable())
		vctThread_.join();
	cancel_active_search();
}

void PiskvorkSession::emit(const std::string& line) const {
	if (!emitLine_)
		return;
	std::lock_guard<std::mutex> lock(emitMutex_);
	emitLine_(line);
}

size_t PiskvorkSession::reserved_memory_mb() const {
	// Reserve realistic headroom for process image, per-thread search stacks/histories,
	// per-thread dual-perspective NNUE Evaluators (~6.5 MiB for 2x Accumulator),
	// the root-search NNUE policy cache (~1 MiB shared across all workers),
	// and shared Mix9SVQ weights (codebook 16 MiB + mapping_index 1.69 MiB + FC layers:
	// ~22 MiB single network, ~40 MiB dual Renju pair).
	const size_t threads = std::max<size_t>(1, static_cast<size_t>(engine_.get_options()["Threads"]));
	const size_t perThreadMb = explicitClassical_ ? 4 : 8;
	const size_t baseAndThreadsMb = 12 + perThreadMb * threads;
	size_t nnueMb = 0;
	if (!explicitClassical_) {
		const bool dualNetwork = (engine_.rule() == Rule::Renju);
		nnueMb = (dualNetwork ? 40 : 22) + 2;
	}
	return baseAndThreadsMb + nnueMb;
}

void PiskvorkSession::apply_memory_limit() {
	cancel_active_search();
	const size_t reservedMb = reserved_memory_mb();
	size_t targetMb = MIN_HASH_MB;

	if (maxMemoryBudgetBytes_ > 0) {
		const size_t totalMb = maxMemoryBudgetBytes_ / MEBIBYTE;
		const size_t maxAllowedTtMb = (totalMb > reservedMb) ? (totalMb - reservedMb) : MIN_HASH_MB;
		targetMb = (requestedHashMb_ > 0) ? std::min(requestedHashMb_, maxAllowedTtMb) : maxAllowedTtMb;
	} else if (requestedHashMb_ > 0) {
		targetMb = requestedHashMb_;
	} else {
		targetMb = (DEFAULT_PISKVORK_MEMORY_MB > reservedMb) ? (DEFAULT_PISKVORK_MEMORY_MB - reservedMb) : MIN_HASH_MB;
	}

	targetMb = std::clamp(targetMb, MIN_HASH_MB, limits_.maxHashMb);
	if (engine_.hash_size_mb() != targetMb)
		engine_.set_options("max_memory", targetMb * MEBIBYTE);
}

void PiskvorkSession::attach_callbacks() {
	engine_.set_on_update_no_moves([this](const InfoShort& info) {
		if (showDetail_.load(std::memory_order_relaxed) <= 0)
			return;
		std::ostringstream out;
		out << "MESSAGE depth " << info.depth << "-0 ev " << format_ev_value(info.score)
			<< " n 0 n/ms 0 tm 0 pv (NONE)";
		emit(out.str());
	});

	engine_.set_on_iter([](const InfoIteration&) {});

	engine_.set_on_update_full([this](const InfoFull& info) {
		if (meterProto_) {
			if (showDetail_.load(std::memory_order_relaxed) > 0)
				emit_meter_pv_block(info);
			return;
		}
		if (showDetail_.load(std::memory_order_relaxed) <= 0 || info.multiPV > 1)
			return;
		std::ostringstream out;
		out << "MESSAGE depth " << info.depth << '-' << info.selDepth << " ev " << format_ev_value(info.score) << " n "
			<< format_nodes_compact(info.nodes) << " n/ms " << (info.nps / 1000) << " tm " << info.timeMs << " pv";
		if (info.pv.empty()) {
			out << " (NONE)";
		} else {
			for (Square sq : info.pv)
				out << ' ' << format_alg_square(sq);
		}
		emit(out.str());
	});

	engine_.set_on_bestmove([this](const std::vector<RootMove>& rootMoves) {
		const Square bestMove =
			(!rootMoves.empty() && !rootMoves.front().pv.empty()) ? rootMoves.front().pv.front() : Square::NONE;
		if (meterProto_) {
			Square bm = bestMove;
			if (bm == Square::NONE) {
				std::lock_guard<std::mutex> lk(stateMutex_);
				for (int i = 0; i < 225; ++i) {
					Square s(i % 15, i / 15);
					if (!is_occupied(moves_, s)) { bm = s; break; }
				}
				if (bm == Square::NONE) bm = Square(7, 7);
			}
			std::string mreply;
			{
				std::lock_guard<std::mutex> lock(stateMutex_);
				const auto finishedAt = std::chrono::steady_clock::now();
				if (activeSearchHasMatchClock_) {
					const int64_t elapsedMs =
						std::chrono::duration_cast<std::chrono::milliseconds>(finishedAt - activeSearchStartTime_).count();
					timeLeftMs_ = std::max<int64_t>(0, activeSearchEffectiveTimeLeft_ - elapsedMs + activeSearchTimeIncrement_);
					timeLeftSet_ = true;
					timeLeftConsumed_ = true;
				}
				if (!suppressBestMove_.load(std::memory_order_acquire)) {
					if (meterAdvanceBoard_ && !is_occupied(moves_, bm))
						moves_.push_back(bm);
					if (meterBalanceMode_ == 2 && !rootMoves.empty() && rootMoves.front().pv.size() >= 2) {
						// Rapfi BALANCE_TWO terminal reply: `x1,y1 x2,y2` on one line.
						mreply = rootMoves.front().pv[0].gomocupMove() + " " + rootMoves.front().pv[1].gomocupMove();
					} else {
						mreply = bm.gomocupMove();
					}
				}
			}
			if (!mreply.empty()) {
				// Ensure host commits a full, up-to-date candidate table whose top line matches
				// this terminal move (host's ParseLine commits pend on bare move).
				{
					std::lock_guard<std::mutex> outLk(meterOutMutex_);
					if (meterBalanceMode_ == 0) {
						if (meterScanMode_)
							flush_meter_scan_round_locked(true);
						else if (meterFlexUnflushedUpdate_)
							flush_meter_flex_round_locked(true);
					}
				}
				emit(mreply);
			}
			return;
		}
		const auto finishedAt = std::chrono::steady_clock::now();
		std::string reply;
		{
			std::lock_guard<std::mutex> lock(stateMutex_);
			if (activeSearchHasMatchClock_) {
				const int64_t elapsedMs =
					std::chrono::duration_cast<std::chrono::milliseconds>(finishedAt - activeSearchStartTime_).count();
				timeLeftMs_ =
					std::max<int64_t>(0, activeSearchEffectiveTimeLeft_ - elapsedMs + activeSearchTimeIncrement_);
				timeLeftSet_ = true;
				timeLeftConsumed_ = true;
			}
			if (!suppressBestMove_.load(std::memory_order_acquire)) {
				if (bestMove == Square::NONE) {
					reply = "ERROR No legal moves";
				} else {
					moves_.push_back(bestMove);
					reply = bestMove.gomocupMove();
				}
			}
		}
		if (!reply.empty())
			emit(reply);
	});
}

void PiskvorkSession::apply_initial_config() {
	if (config_.initialRule != Rule::Freestyle) {
		std::string err;
		engine_.set_rule(config_.initialRule, err);
	}
	if (config_.initialHashMb > 0) {
		requestedHashMb_ = std::clamp(config_.initialHashMb, MIN_HASH_MB, limits_.maxHashMb);
		memoryConfigured_ = true;
	}
	if (config_.initialThreads > 0) {
		const size_t th = std::clamp(config_.initialThreads, size_t(1), limits_.maxThreads);
		engine_.set_options("Threads", th);
	}
}

bool PiskvorkSession::try_load_weights_from_dir(const std::filesystem::path& dir, Rule rule) {
	if (dir.empty())
		return false;
	std::error_code ec;
	if (!std::filesystem::is_directory(dir, ec))
		return false;

	std::string err;
	if (rule == Rule::Renju) {
		const auto blackPath = dir / "mix9svqrenju_bs15_black.bin.lz4";
		const auto whitePath = dir / "mix9svqrenju_bs15_white.bin.lz4";
		if (std::filesystem::is_regular_file(blackPath, ec) && std::filesystem::is_regular_file(whitePath, ec)) {
			if (engine_.load_nnue_pair(blackPath, whitePath, err)) {
				explicitClassical_ = false;
				emit("MESSAGE Loaded Mix9SVQ NNUE (renju): " + blackPath.filename().string() + " + " +
					 whitePath.filename().string());
				return true;
			}
			emit("MESSAGE Failed to load Renju NNUE: " + err);
		}
		return false;
	}

	const char* fname = (rule == Rule::Standard) ? "mix9svqstandard_bs15.bin.lz4" : "mix9svqfreestyle_bsmix.bin.lz4";
	const auto weightPath = dir / fname;
	if (std::filesystem::is_regular_file(weightPath, ec)) {
		if (engine_.load_nnue(weightPath, err)) {
			explicitClassical_ = false;
			emit("MESSAGE Loaded Mix9SVQ NNUE: " + weightPath.filename().string());
			return true;
		}
		emit("MESSAGE Failed to load NNUE: " + err);
	}
	return false;
}

bool PiskvorkSession::ensure_nnue_loaded(bool forceReload, std::string& errorOut) {
	errorOut.clear();
	const Rule curRule = engine_.rule();
	if (!forceReload && nnueAttemptedForRule_ && nnueAttemptedRule_ == curRule) {
		if (!lastNnueOk_) {
			errorOut = lastNnueError_;
			return false;
		}
		return true;
	}

	nnueAttemptedForRule_ = true;
	nnueAttemptedRule_ = curRule;
	lastNnueOk_ = true;
	lastNnueError_.clear();

	auto failExplicit = [&](std::string msg) {
		lastNnueOk_ = false;
		lastNnueError_ = std::move(msg);
		errorOut = lastNnueError_;
		return false;
	};

	std::string err;
	// 1. Explicit CLI / INFO / environment overrides (fail closed — never fall back silently).
	if (!config_.nnueFile.empty() && is_internal_token(config_.nnueFile)) {
		if (!engine_.load_nnue(config_.nnueFile, err))
			return failExplicit("Failed to switch to classical evaluation: " + err);
		explicitClassical_ = true;
		emit("MESSAGE Using classical evaluation (<internal>)");
		return true;
	}
	if (curRule == Rule::Renju) {
		if (!config_.nnueFile.empty()) {
			if (!engine_.load_nnue(config_.nnueFile, err))
				return failExplicit("Failed to load Renju NNUE: " + err);
			explicitClassical_ = false;
			emit("MESSAGE Loaded Mix9SVQ NNUE: " + config_.nnueFile.filename().string());
			return true;
		}
		const auto b = !config_.nnueBlackFile.empty() ? config_.nnueBlackFile : env_path("MOMOKU_NNUE_BLACK_WEIGHT");
		const auto w = !config_.nnueWhiteFile.empty() ? config_.nnueWhiteFile : env_path("MOMOKU_NNUE_WHITE_WEIGHT");
		if (!b.empty() || !w.empty()) {
			if (b.empty() || w.empty()) {
				return failExplicit(
					"Incomplete Renju NNUE config: both black and white weight paths must be specified");
			}
			if (is_internal_token(b) && is_internal_token(w)) {
				if (!engine_.load_nnue_pair(b, w, err))
					return failExplicit("Failed to switch to classical evaluation: " + err);
				explicitClassical_ = true;
				emit("MESSAGE Using classical evaluation (<internal>)");
				return true;
			}
			if (is_internal_token(b) || is_internal_token(w)) {
				return failExplicit(
					"Invalid Renju NNUE config: specify both weight files or <internal> for both sides");
			}
			if (!engine_.load_nnue_pair(b, w, err))
				return failExplicit("Failed to load Renju NNUE: " + err);
			explicitClassical_ = false;
			emit("MESSAGE Loaded Mix9SVQ NNUE (renju): " + b.filename().string() + " + " + w.filename().string());
			return true;
		}
	} else {
		const auto p = !config_.nnueFile.empty() ? config_.nnueFile : env_path("MOMOKU_NNUE_WEIGHT");
		if (!p.empty()) {
			if (is_internal_token(p)) {
				if (!engine_.load_nnue(p, err))
					return failExplicit("Failed to switch to classical evaluation: " + err);
				explicitClassical_ = true;
				emit("MESSAGE Using classical evaluation (<internal>)");
				return true;
			}
			if (!engine_.load_nnue(p, err))
				return failExplicit("Failed to load NNUE: " + err);
			explicitClassical_ = false;
			emit("MESSAGE Loaded Mix9SVQ NNUE: " + p.filename().string());
			return true;
		}
	}

	if (explicitClassical_)
		return true;
	if (!forceReload && Nnue::enabled() && Nnue::supportsRule(curRule))
		return true;

	// 2. Local directory discovery (MOMOKU_NNUE_DIR -> exeDir -> cwd)
	std::error_code ec;
	const auto cwd = std::filesystem::current_path(ec);
	const std::vector<std::filesystem::path> dirs = {
		env_path("MOMOKU_NNUE_DIR"),
		config_.exeDir,
		config_.exeDir.empty() ? std::filesystem::path{} : config_.exeDir / "weights",
		cwd,
		cwd.empty() ? std::filesystem::path{} : cwd / "weights",
	};
	for (const auto& d : dirs) {
		if (try_load_weights_from_dir(d, curRule))
			return true;
	}
	return true;
}

void PiskvorkSession::cancel_active_search() {
	suppressBestMove_.store(true, std::memory_order_release);
	engine_.stop();
	engine_.wait_for_search_finished();
	reset_meter_flex_state();
	suppressBestMove_.store(false, std::memory_order_release);
}

void PiskvorkSession::handle_start(int width, int height) {
	cancel_active_search();
	if (width != RULE_BOARD_SIZE || height != RULE_BOARD_SIZE) {
		emit("ERROR Unsupported board size (only 15x15 is supported)");
		return;
	}
	std::string nnueErr;
	if (!ensure_nnue_loaded(/*forceReload=*/false, nnueErr)) {
		started_ = false;
		emit("ERROR " + nnueErr);
		return;
	}
	// Keep the initial 16 MiB TT until explicit memory config arrives (c-gomoku-cli
	// sends INFO MAX_MEMORY after START -> OK) or until the first search starts.
	if (memoryConfigured_)
		apply_memory_limit();
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		boardSize_ = width;
		started_ = true;
		moves_.clear();
		if (timeLeftConsumed_) {
			timeLeftSet_ = false;
			timeLeftConsumed_ = false;
		}
	}
	engine_.search_clear();
	emit("OK");
}

void PiskvorkSession::handle_restart() {
	cancel_active_search();
	std::string nnueErr;
	if (!ensure_nnue_loaded(/*forceReload=*/false, nnueErr)) {
		started_ = false;
		emit("ERROR " + nnueErr);
		return;
	}
	if (memoryConfigured_)
		apply_memory_limit();
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		if (!started_) {
			boardSize_ = RULE_BOARD_SIZE;
			started_ = true;
		}
		moves_.clear();
		if (timeLeftConsumed_) {
			timeLeftSet_ = false;
			timeLeftConsumed_ = false;
		}
	}
	engine_.search_clear();
	emit("OK");
}

void PiskvorkSession::handle_begin() {
	cancel_active_search();
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		if (!started_) {
			emit("ERROR Game not started");
			return;
		}
		if (!moves_.empty()) {
			emit("ERROR Board is not empty");
			return;
		}
	}
	start_search_async();
}

void PiskvorkSession::handle_turn(std::string_view arg) {
	cancel_active_search();
	std::string nnueErr;
	if (!ensure_nnue_loaded(/*forceReload=*/false, nnueErr)) {
		emit("ERROR " + nnueErr);
		return;
	}
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		if (!started_) {
			emit("ERROR Game not started");
			return;
		}
		Square sq = Square::NONE;
		if (!parse_xy(arg, boardSize_, sq)) {
			emit("ERROR Invalid coordinates");
			return;
		}
		if (is_occupied(moves_, sq)) {
			emit("ERROR Square is already occupied");
			return;
		}
		if (engine_.rule() == Rule::Renju && (moves_.size() % 2 == 0)) {
			Position pos(boardSize_, false, Rule::Renju);
			for (Square m : moves_)
				pos.make_move(m);
			if (pos.isForbidden(sq)) {
				emit("ERROR Forbidden move in Renju");
				return;
			}
		}
		moves_.push_back(sq);
	}
	start_search_async();
}

void PiskvorkSession::handle_takeback(std::string_view arg) {
	cancel_active_search();
	std::lock_guard<std::mutex> lock(stateMutex_);
	if (!started_ || moves_.empty()) {
		emit("ERROR Board is empty");
		return;
	}
	Square sq = Square::NONE;
	if (!parse_xy(arg, boardSize_, sq) || moves_.back() != sq) {
		emit("ERROR Takeback square does not match last move");
		return;
	}
	moves_.pop_back();
	emit("OK");
}

void PiskvorkSession::handle_info(std::string_view args) {
	args = trim_sv(args);
	if (args.empty())
		return;
	size_t sp = 0;
	while (sp < args.size() && !std::isspace(static_cast<unsigned char>(args[sp])))
		++sp;
	const std::string key = to_upper_ascii(args.substr(0, sp));
	const std::string_view val = trim_sv(args.substr(sp));

	if (key == "SHOW_DETAIL") {
		if (auto v = parse_int<int>(val))
			showDetail_.store(std::clamp(*v, 0, 3), std::memory_order_relaxed);
		return;
	}

	// ---- Meter Gomoku fused options (scientific mapping to Momoku parameters) ----
	if (key == "METER_PROTO") {
		if (auto v = parse_int<int>(val)) meterProto_ = (*v != 0);
		return;
	}
	if (key == "CAUTION_FACTOR") {
		if (auto v = parse_int<int>(val)) meterCandRange_ = std::clamp(*v, 0, 5);
		return;
	}
	if (key == "SWAPABLE") {
		if (auto v = parse_int<int>(val)) {
			meterSwapable_ = (*v != 0) ? 1 : 0;
			engine_.set_options("swapable", static_cast<size_t>(meterSwapable_));
		}
		return;
	}
	if (key == "MULTI_PV_DEEP") {
		if (auto v = parse_int<int>(val)) meterMultiPvDeep_ = std::clamp(*v, 1, 64);
		return;
	}
	if (key == "DEEP_ANALYSIS") {
		// Accuracy-first offline analysis (review batches / Exact profile): use the whole
		// budget as a pure movetime limit and suppress the match-play proven-win early stop.
		if (auto v = parse_int<int>(val)) deepAnalysis_ = (*v != 0);
		return;
	}
	if (key == "USEDATABASE") {
		if (auto v = parse_int<int>(val)) {
			cancel_active_search();
			if (*v == 0) {
				// Pause search usage of the session book without destroying the session storage
				// (host sends INFO USEDATABASE 0 to detach engine book while DB stays queryable).
				engine_.set_db_search_enabled(false);
			} else if (engine_.has_database()) {
				engine_.set_db_search_enabled(true);
			} else {
				engine_.enable_auto_book();
			}
		}
		return;
	}
	if (key == "DATABASE_READONLY") {
		if (auto v = parse_int<int>(val)) {
			dbReadonly_ = (*v != 0);
			engine_.set_db_readonly_flag(dbReadonly_);
		}
		return;
	}
	if (key == "DATABASE_FILE") {
		const std::string p(val);
		if (p.empty() || p == "none" || p == "<none>") {
			std::string dberr;
			engine_.close_database(dberr);
		} else {
			engine_.set_options("DatabaseReadonly", 1);
			std::string dberr;
			engine_.load_database(Database::path_from_utf8(p), dberr);
		}
		return;
	}
	if (key == "DATABASE_BOOK_MIN_DEPTH") {
		if (auto v = parse_int<int>(val))
			engine_.set_options("DatabaseBookMinDepth", static_cast<size_t>(std::clamp(*v, 0, 64)));
		return;
	}
	if (key == "DATABASE_QUERY_PLY") {
		if (auto v = parse_int<int>(val))
			engine_.set_options("DatabaseQueryPly", static_cast<size_t>(std::clamp(*v, 0, 32)));
		return;
	}
	if (key == "VCT_RECON" || key == "PONDERING" || key == "ANALYSIS") {
		// Accepted explicitly; Momoku's search derives time/infinite mode from TIMEOUT_TURN/TIMEOUT_MATCH and limits.
		return;
	}
	if (key == "VCT_RECON_DEPTH") {
		if (auto v = parse_int<int>(val)) vctReconDepth_ = std::clamp(*v, 1, 32);
		return;
	}
	if (key == "VCT_RECON_NODES") {
		if (auto v = parse_int<int64_t>(val)) vctReconNodes_ = std::clamp<int64_t>(*v, 65536, 12000000);
		return;
	}
	if (key == "VCT_ATTACKER") {
		if (auto v = parse_int<int>(val)) vctAttacker_ = std::clamp(*v, 0, 2);
		return;
	}
	if (key == "VCT_TIME") {
		if (auto v = parse_int<int>(val)) vctTimeMs_ = std::clamp(*v, 0, 60000);
		return;
	}
	if (key == "VCT_RECON_FOURS") {
		if (auto v = parse_int<int>(val)) vctReconFours_ = (*v != 0) ? 1 : 0;
		return;
	}
	if (key == "WEIGHTS") {
		const std::string w = to_upper_ascii(val);
		if (engine_.is_searching()) {
			// Clean STOP semantics: emit normal terminal best move so the host's ask/drain bookkeeping completes,
			// wait for the worker to exit, then switch weights immediately (never silent-cancel without ack, and
			// never defer into a deadlock for callers synchronously waiting on the switch confirmation).
			engine_.stop();
			engine_.wait_for_search_finished();
		}
		meter_apply_weights(w == "CLASSIC" || w == "0");
		return;
	}

	if (key == "TIMEOUT_TURN") {
		if (auto v = parse_int<int64_t>(val)) {
			std::lock_guard<std::mutex> lock(stateMutex_);
			timeoutTurnMs_ = std::max<int64_t>(0, *v);
			timeoutTurnSet_ = true;
		}
	} else if (key == "TIMEOUT_MATCH") {
		if (auto v = parse_int<int64_t>(val)) {
			std::lock_guard<std::mutex> lock(stateMutex_);
			timeoutMatchMs_ = std::max<int64_t>(0, *v);
			timeoutMatchSet_ = true;
			if (timeLeftConsumed_) {
				timeLeftSet_ = false;
				timeLeftConsumed_ = false;
			}
		}
	} else if (key == "TIME_LEFT") {
		if (auto v = parse_int<int64_t>(val)) {
			std::lock_guard<std::mutex> lock(stateMutex_);
			timeLeftMs_ = *v;
			timeLeftSet_ = true;
			timeLeftConsumed_ = false;
		}
	} else if (key == "TIME_INCREMENT") {
		if (auto v = parse_int<int64_t>(val)) {
			std::lock_guard<std::mutex> lock(stateMutex_);
			timeIncrementMs_ = std::max<int64_t>(0, *v);
		}
	} else if (key == "MAX_DEPTH") {
		if (auto v = parse_int<int>(val)) {
			std::lock_guard<std::mutex> lock(stateMutex_);
			// Gomocup MAX_DEPTH is in full plies; Momoku limits.depth is in half-plies (2x).
			// 0 = unlimited (searches up to MAX_DEPTH_HALF); positive plies clamped to physical 225-ply board limit.
			maxDepth_ = (*v <= 0) ? 0 : std::clamp(*v, 1, 225) * 2;
		}
	} else if (key == "MAX_NODE") {
		// Yixin-Board sends -1 (or ULLONG_MAX) to clear an earlier node limit.
		std::lock_guard<std::mutex> lock(stateMutex_);
		if (auto sv = parse_int<int64_t>(val); sv && *sv < 0) {
			maxNodes_ = 0;
		} else if (auto uv = parse_int<uint64_t>(val)) {
			maxNodes_ = (*uv == std::numeric_limits<uint64_t>::max()) ? 0 : static_cast<size_t>(*uv);
		}
	} else if (key == "MAX_MEMORY") {
		if (auto v = parse_int<int64_t>(val)) {
			maxMemoryBudgetBytes_ = (*v > 0) ? static_cast<size_t>(*v) : 0;
			memoryConfigured_ = true;
			if (meterProto_ && engine_.is_searching()) {
				pendingMemDirty_ = true;
				emit("MESSAGE MAX_MEMORY deferred until next search starts (live analysis keeps running)");
			} else {
				cancel_active_search();
				apply_memory_limit();
			}
		}
	} else if (key == "HASH_SIZE") {
		// Yixin-Board extension: TT size in KiB (still capped by MAX_MEMORY if set).
		if (auto v = parse_int<int64_t>(val); v && *v > 0) {
			requestedHashMb_ = std::clamp(static_cast<size_t>(*v / 1024LL), MIN_HASH_MB, limits_.maxHashMb);
			memoryConfigured_ = true;
			if (meterProto_ && engine_.is_searching()) {
				pendingMemDirty_ = true;
				emit("MESSAGE HASH_SIZE deferred until next search starts (live analysis keeps running)");
			} else {
				cancel_active_search();
				apply_memory_limit();
			}
		}
	} else if (key == "THREAD_NUM") {
		if (auto v = parse_int<int64_t>(val); v && *v >= 1) {
			const int th = std::clamp(static_cast<int>(*v), 1, static_cast<int>(limits_.maxThreads));
			if (meterProto_ && engine_.is_searching()) {
				pendingThreads_ = th;
				emit("MESSAGE THREAD_NUM deferred until next search starts (live analysis keeps running)");
			} else {
				cancel_active_search();
				engine_.set_options("Threads", static_cast<size_t>(th));
				if (memoryConfigured_)
					apply_memory_limit();
			}
		}
	} else if (key == "RULE") {
		if (auto v = parse_int<int>(val)) {
			Rule target = Rule::Freestyle;
			if (*v == 1)
				target = Rule::Standard;
			else if (*v == 2 || *v == 4)
				target = Rule::Renju;
			else
				target = Rule::Freestyle;
			cancel_active_search();
			if (target != engine_.rule()) {
				std::string err;
				engine_.set_rule(target, err);
				{
					std::lock_guard<std::mutex> lock(stateMutex_);
					moves_.clear();
				}
				engine_.search_clear();
				nnueAttemptedForRule_ = false;
				if (started_) {
					std::string nnueErr;
					if (!ensure_nnue_loaded(/*forceReload=*/false, nnueErr))
						emit("ERROR " + nnueErr);
				}
				if (memoryConfigured_)
					apply_memory_limit();
			}
		}
	} else if (key == "NNUE_FILE") {
		if (!val.empty()) {
			cancel_active_search();
			config_.nnueFile = std::filesystem::path(std::string(val));
			explicitClassical_ = is_internal_token(config_.nnueFile);
			nnueAttemptedForRule_ = false;
			if (started_) {
				std::string nnueErr;
				if (!ensure_nnue_loaded(/*forceReload=*/true, nnueErr))
					emit("ERROR " + nnueErr);
				if (memoryConfigured_)
					apply_memory_limit();
			}
		}
	} else if (key == "NNUE_BLACK_FILE") {
		if (!val.empty()) {
			cancel_active_search();
			config_.nnueBlackFile = std::filesystem::path(std::string(val));
			if (!is_internal_token(config_.nnueBlackFile))
				explicitClassical_ = false;
			nnueAttemptedForRule_ = false;
			const auto w =
				!config_.nnueWhiteFile.empty() ? config_.nnueWhiteFile : env_path("MOMOKU_NNUE_WHITE_WEIGHT");
			if (started_ && engine_.rule() == Rule::Renju && !w.empty()) {
				std::string nnueErr;
				if (!ensure_nnue_loaded(/*forceReload=*/true, nnueErr))
					emit("ERROR " + nnueErr);
				if (memoryConfigured_)
					apply_memory_limit();
			}
		}
	} else if (key == "NNUE_WHITE_FILE") {
		if (!val.empty()) {
			cancel_active_search();
			config_.nnueWhiteFile = std::filesystem::path(std::string(val));
			if (!is_internal_token(config_.nnueWhiteFile))
				explicitClassical_ = false;
			nnueAttemptedForRule_ = false;
			const auto b =
				!config_.nnueBlackFile.empty() ? config_.nnueBlackFile : env_path("MOMOKU_NNUE_BLACK_WEIGHT");
			if (started_ && engine_.rule() == Rule::Renju && !b.empty()) {
				std::string nnueErr;
				if (!ensure_nnue_loaded(/*forceReload=*/true, nnueErr))
					emit("ERROR " + nnueErr);
				if (memoryConfigured_)
					apply_memory_limit();
			}
		}
	}
	// Standard Piskvork/Yixin no-op INFO keys (GAME_TYPE, FOLDER, PONDERING, EVALUATE,
	// CAUTION_FACTOR, THREAD_SPLIT_DEPTH, CHECKMATE, NBESTSYM, VCTHREAD, USEDATABASE, SWAPABLE)
	// are accepted silently per protocol.
}

void PiskvorkSession::handle_show_forbid() const {
	std::vector<Square> snapshot;
	bool isStarted = false;
	int bSize = RULE_BOARD_SIZE;
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		snapshot = moves_;
		isStarted = started_;
		bSize = boardSize_;
	}
	std::ostringstream out;
	out << "FORBID ";
	if (isStarted && engine_.rule() == Rule::Renju && (snapshot.size() % 2 == 0)) {
		Position pos(bSize, false, Rule::Renju);
		for (Square m : snapshot)
			pos.make_move(m);
		for (int x = 0; x < bSize; ++x) {
			for (int y = 0; y < bSize; ++y) {
				const Square sq(x, y);
				if (pos[sq] == Empty && pos.isForbidden(sq))
					out << std::setfill('0') << std::setw(2) << x << std::setw(2) << y;
			}
		}
	}
	out << '.';
	emit(out.str());
}

void PiskvorkSession::handle_board_line(std::string_view trimmed) {
	if (to_upper_ascii(trimmed) == "DONE") {
		finalize_board();
		return;
	}
	if (boardHadError_)
		return;

	const size_t c1 = trimmed.find(',');
	if (c1 == std::string_view::npos) {
		boardHadError_ = true;
		return;
	}
	const size_t c2 = trimmed.find(',', c1 + 1);
	if (c2 == std::string_view::npos || trimmed.find(',', c2 + 1) != std::string_view::npos) {
		boardHadError_ = true;
		return;
	}
	auto x = parse_int<int>(trimmed.substr(0, c1));
	auto y = parse_int<int>(trimmed.substr(c1 + 1, c2 - c1 - 1));
	auto field = parse_int<int>(trimmed.substr(c2 + 1));
	if (!x || !y || !field || *x < 0 || *x >= boardSize_ || *y < 0 || *y >= boardSize_ ||
		(*field != 1 && *field != 2)) {
		boardHadError_ = true;
		return;
	}
	pendingBoard_.push_back({Square(*x, *y), *field});
}

void PiskvorkSession::finalize_board() {
	readingBoard_ = false;
	const bool doThink = boardThinkOnDone_;
	boardThinkOnDone_ = false;

	cancel_active_search();

	if (!started_) {
		pendingBoard_.clear();
		boardHadError_ = false;
		emit("ERROR Game not started");
		return;
	}
	if (boardHadError_) {
		pendingBoard_.clear();
		boardHadError_ = false;
		emit("ERROR Invalid BOARD entry");
		return;
	}

	// Build strictly alternating Black/White move sequence.
	// Piskvork convention: field 1 = engine's own stones, field 2 = opponent's stones.
	// In BOARD (doThink == true), it is always field 1 (engine)'s turn after DONE:
	//   - count(f1) == count(f2)     -> field 1 moved first (Black), field 2 is White.
	//   - count(f2) == count(f1) + 1 -> field 2 moved first (Black), field 1 is White.
	// In YXBOARD (doThink == false), arbitrary balanced positions (|f1 - f2| <= 1) are allowed.
	std::vector<Square> f1;
	std::vector<Square> f2;
	f1.reserve(pendingBoard_.size());
	f2.reserve(pendingBoard_.size());
	for (const auto& e : pendingBoard_) {
		if (e.field == 1)
			f1.push_back(e.sq);
		else
			f2.push_back(e.sq);
	}

	const bool balanced = doThink
							  ? (f1.size() == f2.size() || f2.size() == f1.size() + 1)
							  : (f1.size() == f2.size() || f1.size() == f2.size() + 1 || f2.size() == f1.size() + 1);
	if (!balanced) {
		pendingBoard_.clear();
		emit("ERROR Unbalanced BOARD stone counts");
		return;
	}

	int firstField = 1;
	if (f2.size() > f1.size())
		firstField = 2;
	else if (f1.size() > f2.size())
		firstField = 1;
	else if (!doThink && !pendingBoard_.empty())
		firstField = pendingBoard_.front().field;

	bool validAlternating = true;
	for (size_t i = 0; i < pendingBoard_.size(); ++i) {
		const int expected = (i % 2 == 0) ? firstField : (3 - firstField);
		if (pendingBoard_[i].field != expected) {
			validAlternating = false;
			break;
		}
	}

	std::vector<Square> ordered;
	ordered.reserve(pendingBoard_.size());
	if (validAlternating) {
		for (const auto& e : pendingBoard_)
			ordered.push_back(e.sq);
	} else {
		const auto& first = (firstField == 2) ? f2 : f1;
		const auto& second = (firstField == 2) ? f1 : f2;
		for (size_t i = 0; i < first.size(); ++i) {
			ordered.push_back(first[i]);
			if (i < second.size())
				ordered.push_back(second[i]);
		}
	}
	pendingBoard_.clear();

	// Reject duplicate squares
	for (size_t i = 0; i < ordered.size(); ++i) {
		for (size_t j = i + 1; j < ordered.size(); ++j) {
			if (ordered[i] == ordered[j]) {
				emit("ERROR Duplicate square in BOARD");
				return;
			}
		}
	}

	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		moves_ = std::move(ordered);
	}
	// An empty board always means a new game or a cleared board: wipe the transposition table
	// here as a safety net (even when the client did not send YXHASHCLEAR), so entries from
	// the previous game can never accumulate into the next one.
	if (moves_.empty()) {
		engine_.search_clear();
	}
	if (doThink)
		start_search_async();
}

void PiskvorkSession::meter_apply_weights(bool classic) {
	// No-op when the evaluator mode is already active (avoids a second NNUE weight load on every process boot).
	if (classic == explicitClassical_ && (!started_ || classic || Nnue::enabled())) {
		emit("MESSAGE Evaluator is already " + std::string(classic ? "classic." : "nnue."));
		return;
	}
	cancel_active_search();
	if (classic) {
		config_.nnueFile = "<internal>";
		config_.nnueBlackFile.clear();
		config_.nnueWhiteFile.clear();
		explicitClassical_ = true;
	} else {
		// Clear explicit overrides so per-rule weights are auto-discovered in exeDir / cwd:
		// freestyle -> mix9svqfreestyle_bsmix.bin.lz4, standard -> mix9svqstandard_bs15.bin.lz4,
		// renju -> mix9svqrenju_bs15_black/white.bin.lz4 pair.
		config_.nnueFile.clear();
		config_.nnueBlackFile.clear();
		config_.nnueWhiteFile.clear();
		explicitClassical_ = false;
	}
	nnueAttemptedForRule_ = false;
	std::string err;
	if (started_) {
		if (!ensure_nnue_loaded(true, err))
			emit("MESSAGE Weight switch failed: " + err);
		else
			emit("MESSAGE Evaluator set to " + std::string(classic ? "classic" : "nnue") + ".");
	}
}

std::vector<Square> PiskvorkSession::compute_cand_filter(int candRange) const {
	std::vector<Square> out;
	std::vector<Square> snap;
	{
		std::lock_guard<std::mutex> lock(const_cast<std::mutex&>(stateMutex_));
		snap = moves_;
	}
	if (snap.empty()) return out;

	// O(1) occupancy / color-parity grid + summed-area prefix for square counts; avoids O(225 * N * lines)
	// linear scans over moves_ on every search start for non-default candidate ranges.
	int stoneParity[225];
	for (int& v : stoneParity) v = -1;
	int pref[16][16] = {};
	for (size_t mi = 0; mi < snap.size(); ++mi) {
		const int sx = snap[mi].x(), sy = snap[mi].y();
		if (sx < 0 || sx >= 15 || sy < 0 || sy >= 15) continue;
		if (stoneParity[sy * 15 + sx] < 0)
			stoneParity[sy * 15 + sx] = int(mi & 1u);
	}
	for (int y = 0; y < 15; ++y)
		for (int x = 0; x < 15; ++x)
			pref[y + 1][x + 1] = pref[y][x + 1] + pref[y + 1][x] - pref[y][x] + (stoneParity[y * 15 + x] >= 0 ? 1 : 0);
	auto boxCount = [&](int x0, int y0, int x1, int y1) {
		x0 = std::max(x0, 0); y0 = std::max(y0, 0);
		x1 = std::min(x1, 14); y1 = std::min(y1, 14);
		if (x0 > x1 || y0 > y1) return 0;
		return pref[y1 + 1][x1 + 1] - pref[y0][x1 + 1] - pref[y1 + 1][x0] + pref[y0][x0];
	};
	auto occ = [&](int x, int y) { return stoneParity[y * 15 + x] >= 0; };
	auto near = [&](int x, int y, int r) { return boxCount(x - r, y - r, x + r, y + r) > 0; };
	auto lineNear = [&](int x, int y, int r) {
		for (int dy = -r; dy <= r; ++dy)
			for (int dx = -r; dx <= r; ++dx) {
				const int ax = std::abs(dx), ay = std::abs(dy);
				if (!(dx == 0 || dy == 0 || ax == ay)) continue;
				const int nx = x + dx, ny = y + dy;
				if (nx >= 0 && nx < 15 && ny >= 0 && ny < 15 && stoneParity[ny * 15 + nx] >= 0) return true;
			}
		return false;
	};
	auto lineNear3 = [&](int x, int y) { return lineNear(x, y, 3); };
	auto lineNear4 = [&](int x, int y) { return lineNear(x, y, 4); };
	auto threatSquare = [&](int x, int y) {
		const int dirs[4][2] = {{1,0},{0,1},{1,1},{1,-1}};
		for (int d = 0; d < 4; ++d) {
			for (int colorPass = 0; colorPass < 2; ++colorPass) {
				int cnt = 1;
				for (int sgn = -1; sgn <= 1; sgn += 2) {
					for (int k = 1; k <= 4; ++k) {
						const int nx = x + sgn * k * dirs[d][0], ny = y + sgn * k * dirs[d][1];
						if (nx < 0 || nx >= 15 || ny < 0 || ny >= 15) break;
						if (stoneParity[ny * 15 + nx] != colorPass) break;
						++cnt;
					}
				}
				if (cnt >= 4) return true;
			}
		}
		return false;
	};
	for (int y = 0; y < 15; ++y) {
		for (int x = 0; x < 15; ++x) {
			if (occ(x, y)) continue;
			bool inRange = false;
			switch (candRange) {
				case 0: inRange = near(x, y, 2); break;
				case 1: inRange = near(x, y, 2) || lineNear3(x, y); break;
				case 2: inRange = near(x, y, 3); break;
				case 3: inRange = near(x, y, 3) || lineNear4(x, y); break;
				case 4: inRange = near(x, y, 4); break; // SQUARE4: exact 9x9 square per Rapfi CandidateRange
				default: inRange = true; break;
			}
			if (inRange || threatSquare(x, y)) out.push_back(Square(x, y));
		}
	}
	return out;
}

void PiskvorkSession::apply_pending_resources() {
	if (pendingThreads_ > 0) {
		const size_t th = static_cast<size_t>(std::clamp(pendingThreads_, 1, static_cast<int>(limits_.maxThreads)));
		engine_.set_options("Threads", th);
		pendingThreads_ = 0;
	}
	if (pendingMemDirty_) {
		if (memoryConfigured_)
			apply_memory_limit();
		pendingMemDirty_ = false;
	}
}

void PiskvorkSession::start_meter_search(int multiPV, bool scanMode, bool advanceBoard, int balanceMode) {
	++vctGen_;
	vctCancel_.store(true, std::memory_order_relaxed);
	cancel_active_search();
	if (vctThread_.joinable()) vctThread_.join();
	vctCancel_.store(false, std::memory_order_relaxed);

	apply_pending_resources();
	std::string nnueErr;
	if (!ensure_nnue_loaded(false, nnueErr)) {
		emit("ERROR " + nnueErr);
		return;
	}
	if (!memoryConfigured_) {
		apply_memory_limit();
		memoryConfigured_ = true;
	}

	int64_t turnMs = 0, incMs = 0, effTimeLeft = UNLIMITED_TIME_LEFT;
	bool turnSet = false, hasMatchClock = false;
	size_t nodeLim = 0;
	int depthLim = 0, bSize = boardSize_;
	std::vector<Square> snapshot;
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		const bool matchLimited = !timeoutMatchSet_ || timeoutMatchMs_ > 0;
		effTimeLeft = timeLeftSet_ ? timeLeftMs_
								  : (timeoutMatchSet_ && timeoutMatchMs_ > 0 ? timeoutMatchMs_ : UNLIMITED_TIME_LEFT);
		hasMatchClock = matchLimited && effTimeLeft < UNLIMITED_TIME_LEFT;
		turnMs = timeoutTurnMs_;
		turnSet = timeoutTurnSet_;
		incMs = std::max<int64_t>(0, timeIncrementMs_);
		nodeLim = maxNodes_;
		depthLim = maxDepth_;
		snapshot = moves_;
		bSize = boardSize_;
	}

	// Unbounded live analysis: TIMEOUT_MATCH 0 + TIMEOUT_TURN 0 explicitly set, or streaming scan with no clock.
	const bool unbounded = (!hasMatchClock && ((turnSet && turnMs == 0) || (scanMode && turnMs <= 0)));
	// Accuracy-first deep analysis (review batches / Exact profile): drop the match clock so the
	// requested budget becomes a pure movetime limit, and let the engine use all of it without
	// the match-play proven-win early exit. Balance keeps its official fixed behaviour.
	const bool deepA = deepAnalysis_ && !unbounded && balanceMode == 0;
	// Long-range vision for strong evaluation (live analysis, scans, multi-point analysis and
	// deep review): widens candidates to Box4 U Line5 around every stone so distant advantage
	// points beyond the native two-cell compact range are evaluated. Timed single-PV play and
	// balance inspections keep the native candidate geometry untouched.
	const bool wideVision = (balanceMode == 0) && (unbounded || deepA || multiPV > 1);

	if (hasMatchClock && !unbounded && !deepA) {
		const size_t clk = static_cast<size_t>(std::max<int64_t>(1, effTimeLeft));
		engine_.set_options("clock_p1", clk);
		engine_.set_options("clock_p2", clk);
		engine_.set_options("inc_p1", static_cast<size_t>(incMs));
		engine_.set_options("inc_p2", static_cast<size_t>(incMs));
		if (turnSet && turnMs > 0 && turnMs < effTimeLeft)
			engine_.set_options("timeout_turn", static_cast<size_t>(turnMs));
		else
			engine_.set_options("timeout_turn", 0);
	} else {
		engine_.set_options("clock_p1", 0);
		engine_.set_options("clock_p2", 0);
		engine_.set_options("inc_p1", 0);
		engine_.set_options("inc_p2", 0);
		if (unbounded) engine_.set_options("timeout_turn", 0);
		else if (turnSet && turnMs > 0) engine_.set_options("timeout_turn", static_cast<size_t>(turnMs));
		else if (nodeLim == 0 && depthLim == 0) engine_.set_options("timeout_turn", 1000);
		else engine_.set_options("timeout_turn", 0);
	}
	engine_.set_options("nodes_limit", nodeLim);
	engine_.set_options("depth_limit", static_cast<size_t>(depthLim > 0 ? std::min(depthLim, MAX_DEPTH_HALF) : 0));
	engine_.set_options("swap1", 0);
	engine_.set_options("swapable", static_cast<size_t>(meterSwapable_));

	Position pos(bSize, !Nnue::enabled(), engine_.rule());
	for (Square sq : snapshot) pos.make_move(sq);
	const std::vector<Square> legalRoots = genRootMove(pos, wideVision);

	// Candidate range (INFO CAUTION_FACTOR) follows the host setting for normal analysis:
	//   0..2 narrow the native root set; 3 is the native Square3+Line4 box; 4 = 9x9 and
	//   5 = full board, adding legal points outside genRootMove()'s local box.
	// Balance always uses the latest Rapfi native candidate range (RANGE_SQUARE3_LINE4,
	// tier 3), independent of the user's normal-analysis range setting, so ONE/TWO stay
	// identical across CAUTION_FACTOR 3/4/5 and keep a compact local pair window.
	const int effCandRange = (balanceMode != 0) ? 3 : meterCandRange_;
	std::vector<Square> rootFilter;
	if (effCandRange != 3)
		rootFilter = compute_cand_filter(effCandRange);
	// Balance never extends outside the bounded window: the two-point root list and
	// balance2First/balance2Index then guarantee every candidate stays inside the native box.
	const bool extendRoots = (balanceMode == 0 && effCandRange >= 4);

	// Count effective roots; wide ranges are a union (native roots + legal filter points).
	size_t effRootCount = legalRoots.size();
	if (!rootFilter.empty()) {
		if (extendRoots) {
			for (const Square& sq : rootFilter) {
				if (pos.isLegalMove(sq) &&
					std::find(legalRoots.begin(), legalRoots.end(), sq) == legalRoots.end())
					++effRootCount;
			}
		} else {
			effRootCount = 0;
			for (const Square& sq : rootFilter) {
				if (std::find(legalRoots.begin(), legalRoots.end(), sq) != legalRoots.end())
					++effRootCount;
			}
			if (effRootCount == 0) { rootFilter.clear(); effRootCount = legalRoots.size(); }
		}
	}
	// Defend scan must cover every candidate point of the chosen range (up to the 512-slot
	// protocol limit / the 225-cell board), not a fixed 96-point slice.
	const int reqMp = balanceMode != 0 ? 1 : (scanMode ? 512 : (multiPV < 1 ? 1 : (multiPV > 64 ? 64 : multiPV)));
	const int actualMp = std::max(1, std::min<int>(reqMp, effRootCount > 0 ? static_cast<int>(effRootCount) : 1));

	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		meterScanMode_ = scanMode;
		meterAdvanceBoard_ = advanceBoard;
		meterBalanceMode_ = balanceMode;
		activeSearchHasMatchClock_ = hasMatchClock && !unbounded;
		activeSearchEffectiveTimeLeft_ = effTimeLeft;
		activeSearchTimeIncrement_ = incMs;
		activeSearchStartTime_ = std::chrono::steady_clock::now();
	}
	meterSlotCount_.store(actualMp, std::memory_order_relaxed);
	reset_meter_flex_state();
	suppressBestMove_.store(false, std::memory_order_release);
	engine_.set_options("MultiPV", static_cast<size_t>(actualMp));
	engine_.go(bSize, std::move(snapshot), static_cast<size_t>(actualMp), rootFilter, unbounded, extendRoots,
			   balanceMode, meterBalanceBias_, wideVision, deepA);
}

void PiskvorkSession::reset_meter_flex_state() {
	std::lock_guard<std::mutex> outLk(meterOutMutex_);
	for (auto& sl : meterFlexLatest_)
		sl.valid = false;
	for (auto& sl : meterFlexEmitted_)
		sl.valid = false;
	meterFlexEmittedCount_ = 0;
	meterFlexLastEmitMs_ = 0;
	meterFlexBatchOpen_ = false;
	meterFlexBatchSeen_.fill(false);
	meterFlexBatchSeenCount_ = 0;
	meterFlexUnflushedUpdate_ = false;
	meterFlexScanDepth_ = -1;
	meterFlexScanHas_.fill(false);
	meterFlexScanCount_ = 0;
	meterFlexScanFirstMs_ = 0;
}

void PiskvorkSession::emit_flex_slot_block_locked(int outSlot, int totalPv, const MeterFlexSlot& s) {
	Value v = static_cast<Value>(s.score);
	const std::string evalStr = format_ev_value(v);
	double wr = 0.5;
	if (is_win(v)) wr = 1.0;
	else if (is_loss(v)) wr = 0.0;
	else {
		// mix9svq NNUE weights use ScalingFactor = 200.0 (measured from Rapfi INFO EVAL/WINRATE on all 3 rules);
		// classical evaluator uses ~116.37. Hardcoding 116.37 for NNUE distorted displayed win rates by up to 9 pp.
		const double scale = (!explicitClassical_ && Nnue::enabled()) ? 200.0 : 116.37;
		wr = 1.0 / (1.0 + std::exp(-static_cast<double>(v) / scale));
	}
	char wrBuf[32];
	std::snprintf(wrBuf, sizeof(wrBuf), "%.4f", wr);

	const int selPlies = std::max(s.depthPlies, s.selDepth);
	std::ostringstream out;
	out << "INFO PV " << outSlot << "\n";
	out << "INFO NUMPV " << totalPv << "\n";
	out << "INFO DEPTH " << s.depthPlies << "\n";
	out << "INFO SELDEPTH " << selPlies << "\n";
	out << "INFO NODES " << s.nodes << "\n";
	out << "INFO TOTALNODES " << s.nodes << "\n";
	out << "INFO TOTALTIME " << s.timeMs << "\n";
	out << "INFO SPEED " << s.nps << "\n";
	out << "INFO EVAL " << evalStr << "\n";
	out << "INFO WINRATE " << wrBuf << "\n";
	out << "INFO BESTLINE";
	for (Square sq : s.pv)
		out << ' ' << sq.gomocupMove();
	out << "\nINFO PV DONE";
	emit(out.str());
}

// Emit a complete round of the latest known value of every active PV slot.
// INFO NUMPV always carries the configured MultiPV count (numPv) so the host never
// mistakes a partial batch for a 1-PV round; slots are emitted contiguously 0..k-1.
void PiskvorkSession::flush_meter_flex_round_locked(bool forceFlush) {
	const int numPv = std::max(1, std::min(512, meterSlotCount_.load(std::memory_order_relaxed)));
	MeterFlexSlot roundSlots[512];
	int k = 0;
	for (int i = 0; i < numPv; ++i) {
		if (meterFlexLatest_[i].valid)
			roundSlots[k++] = meterFlexLatest_[i];
	}
	if (k == 0)
		return;

	// Fingerprint: for non-mate lines compare (depth, score, pv); for proven-mate lines
	// compare (score, pv) so searching faster mates / new mate routes emits immediately
	// while identical mate-spin iterations collapse into zero extra output.
	bool identical = (meterFlexEmittedCount_ == k && k > 0);
	if (identical) {
		for (int i = 0; i < k; ++i) {
			const MeterFlexSlot& a = roundSlots[i];
			const MeterFlexSlot& b = meterFlexEmitted_[i];
			const bool mateA = (a.score >= 31750 || a.score <= -31750);
			// Proven-mate repeats with identical score and PV are pure TT spin iterations
			// (8 nodes/layer); collapse them, but emit faster mates / new lines instantly.
			if (a.score != b.score || a.pv != b.pv || (!mateA && a.depthPlies != b.depthPlies)) {
				identical = false;
				break;
			}
		}
	}
	const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
	if (identical) {
		// Heartbeat on unchanged lines (e.g. proven-mate TT spin): at most one progress
		// frame every 250 ms so UI liveness is visible without flooding duplicate frames.
		if (!forceFlush && meterFlexLastEmitMs_ != 0 && nowMs - meterFlexLastEmitMs_ >= 250)
			identical = false;
		else {
			meterFlexUnflushedUpdate_ = false;
			return;
		}
	}
	if (!forceFlush && k > 1 && meterFlexLastEmitMs_ != 0 && nowMs - meterFlexLastEmitMs_ < 8)
		return; // merge sub-8ms multi-slot bursts only; single PV never throttled
	meterFlexLastEmitMs_ = nowMs;

	for (int i = 0; i < k; ++i) {
		const int savedDepth = roundSlots[i].depthPlies;
		// Non-scan single/multi-PV: depthPlies already carries display depth; emit directly.
		emit_flex_slot_block_locked(i, numPv, roundSlots[i]);
		roundSlots[i].depthPlies = savedDepth;
		meterFlexEmitted_[i] = roundSlots[i];
	}
	meterFlexEmittedCount_ = k;
	meterFlexUnflushedUpdate_ = false;
}

// Defend-scan mode (host livePv=true): emit one fully completed layer as a contiguous
// batch whose DEPTH fields are all the layer's true search depth, so the host's
// round-end filter (`cd.depth >= cur.depth`) keeps every candidate, incl. mates.
void PiskvorkSession::flush_meter_scan_round_locked(bool allowPartial) {
	const int numPv0 = std::max(1, std::min(512, meterSlotCount_.load(std::memory_order_relaxed)));
	if (meterFlexScanCount_ <= 0 || (!allowPartial && meterFlexScanCount_ < numPv0))
		return;

	const int numPv = std::max(1, std::min(512, meterSlotCount_.load(std::memory_order_relaxed)));
	MeterFlexSlot items[512];
	int k = 0;
	int layerRawDepth = 1;
	for (int i = 0; i < numPv; ++i) {
		if (meterFlexScanHas_[i]) {
			items[k++] = meterFlexScanData_[i];
			layerRawDepth = meterFlexScanData_[i].rawDepthPlies;
		}
	}
	if (k == numPv && k > 0) {
		bool identical = (meterFlexEmittedCount_ == k);
		if (identical) {
			for (int i = 0; i < k; ++i) {
				if (items[i].score != meterFlexEmitted_[i].score || items[i].pv != meterFlexEmitted_[i].pv) {
					identical = false;
					break;
				}
			}
		}
		if (!identical) {
			for (int i = 0; i < k; ++i) {
				// Unify reported DEPTH across the scan round so host never prunes mates
				// or slower-scored slots of the same completed layer.
				items[i].depthPlies = layerRawDepth;
				emit_flex_slot_block_locked(i, numPv, items[i]);
				meterFlexEmitted_[i] = items[i];
			}
			meterFlexEmittedCount_ = k;
			meterFlexLastEmitMs_ = std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now().time_since_epoch()).count();
		}
	}
	meterFlexScanHas_.fill(false);
	meterFlexScanCount_ = 0;
	meterFlexScanDepth_ = -1;
	meterFlexScanFirstMs_ = 0;
}

void PiskvorkSession::emit_meter_pv_block_raw(const InfoFull& info) {
	// Cancelled searches must never leak stale lines into the next command's output.
	if (suppressBestMove_.load(std::memory_order_acquire))
		return;
	if (info.pv.empty() && !info.forcePublish)
		return;

	const int slot = static_cast<int>(info.multiPV) - 1;
	if (slot < 0 || slot >= 512)
		return;
	const int numPv = std::max(1, std::min(512, meterSlotCount_.load(std::memory_order_relaxed)));

	MeterFlexSlot cur;
	cur.valid = true;
	// Report true search depth verbatim (Rapfi's INFO DEPTH convention; mate distance
	// is already expressed in EVAL +M/-M). Never clamp depth to PV size.
	cur.rawDepthPlies = std::max(1, static_cast<int>(std::lround(info.depth * 0.5)));
	cur.depthPlies = cur.rawDepthPlies;
	const int scoreInt = static_cast<int>(info.score);
	cur.selDepth = info.selDepth;
	cur.nodes = info.nodes;
	cur.timeMs = info.timeMs;
	cur.nps = info.nps;
	cur.score = scoreInt;
	cur.pv = info.pv;

	std::lock_guard<std::mutex> outLk(meterOutMutex_);

	// Balance root: single flexible line, raw search value, immediate.
	if (meterBalanceMode_ != 0) {
		if (!info.completedIteration && !info.forcePublish)
			return;
		bool same = (meterFlexEmittedCount_ == 1 &&
			meterFlexEmitted_[0].score == cur.score &&
			meterFlexEmitted_[0].pv == cur.pv &&
			meterFlexEmitted_[0].depthPlies == cur.depthPlies);
		if (same && !info.forcePublish)
			return;
		emit_flex_slot_block_locked(0, 1, cur);
		meterFlexEmitted_[0] = cur;
		meterFlexEmittedCount_ = 1;
		return;
	}

	if (slot >= numPv)
		return;

	meterFlexLatest_[slot] = cur;
	meterFlexUnflushedUpdate_ = true;

	if (meterScanMode_) {
		if (!info.completedIteration && !info.forcePublish)
			return;
		const int internalDepth = static_cast<int>(info.depth);
		if (meterFlexScanDepth_ != internalDepth) {
			// Layer changed: emit previous layer only if complete, then start fresh.
			flush_meter_scan_round_locked(false);
			meterFlexScanDepth_ = internalDepth;
			meterFlexScanHas_.fill(false);
			meterFlexScanCount_ = 0;
			meterFlexScanFirstMs_ = 0;
		}
		if (meterFlexScanCount_ == 0)
			meterFlexScanFirstMs_ = std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now().time_since_epoch()).count();
		if (!meterFlexScanHas_[slot]) {
			meterFlexScanHas_[slot] = true;
			++meterFlexScanCount_;
		}
		meterFlexScanData_[slot] = cur;
		if (meterFlexScanCount_ >= numPv) {
			flush_meter_scan_round_locked(false);
		} else {
			const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now().time_since_epoch()).count();
			if (nowMs - meterFlexScanFirstMs_ >= 500)
				flush_meter_scan_round_locked(true);
		}
		return;
	}

	if (numPv == 1) {
		// Single-line analysis: Rapfi-native real-time feel.
		flush_meter_flex_round_locked(info.forcePublish);
		return;
	}

	// Multi-PV analysis (YXNBEST N / YXTURN x,y N).
	if (info.forcePublish) {
		const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now().time_since_epoch()).count();
		if (meterFlexLastEmitMs_ == 0 || nowMs - meterFlexLastEmitMs_ >= 40)
			flush_meter_flex_round_locked(true);
		return;
	}
	if (info.completedIteration) {
		if (slot == 0) {
			meterFlexBatchSeen_.fill(false);
			meterFlexBatchSeenCount_ = 0;
			meterFlexBatchOpen_ = true;
		}
		if (!meterFlexBatchSeen_[slot]) {
			meterFlexBatchSeen_[slot] = true;
			++meterFlexBatchSeenCount_;
		}
		// Full MultiPV batch completed -> emit full gap-free round immediately.
		if (meterFlexBatchSeenCount_ >= numPv || (slot + 1 >= numPv && meterFlexBatchSeenCount_ >= numPv)) {
			meterFlexBatchOpen_ = false;
			flush_meter_flex_round_locked(true);
			return;
		}
		// Flexible early feedback: if a deep root candidate delays the full batch,
		// surface the current best lines already known (at most once per 200 ms),
		// always carrying the fixed NUMPV tag and contiguous slots.
		const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now().time_since_epoch()).count();
		if (meterFlexBatchSeen_[0] && nowMs - meterFlexLastEmitMs_ >= 200)
			flush_meter_flex_round_locked(true);
	} else {
		const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now().time_since_epoch()).count();
		if (nowMs - meterFlexLastEmitMs_ >= 90)
			flush_meter_flex_round_locked(false);
	}
}

void PiskvorkSession::emit_meter_pv_block(const InfoFull& info) {
	if (meterBalanceMode_ != 0) {
		emit_meter_balance_block(info);
		return;
	}
	emit_meter_pv_block_raw(info);
}

// Restored YXBALANCE* semantics (cf. Rapfi command/gomocup.cpp balance() +
// BalanceMoveValueComparator): the reported top PV is the candidate move whose
// searched value is closest to the target bias, instead of the highest-scoring move.
// All MultiPV slots are collected at the current deepest iterative-deepening layer;
// the closest-to-target slot is emitted as slot 0 (INFO BESTLINE).
void PiskvorkSession::emit_meter_balance_block(const InfoFull& info) {
	if (meterBalanceMode_ == 0) {
		emit_meter_pv_block_raw(info);
		return;
	}
	// The engine now runs a dedicated balance root (utility window |bias|-|v-bias|,
	// same as Rapfi): it emits one completed-layer result per depth, already the
	// closest-to-target move (ONE) or move/reply pair (TWO) with the root-perspective
	// evaluation of the resulting position.
	if (!info.completedIteration) return;
	InfoFull chosen = info;
	chosen.multiPV = 1;
	emit_meter_pv_block_raw(chosen);
}

void PiskvorkSession::start_vct_recon(bool foursOnly, int depthArg) {
	++vctGen_;
	vctCancel_.store(true, std::memory_order_relaxed);
	cancel_active_search();
	if (vctThread_.joinable()) vctThread_.join();

	const uint64_t myGen = vctGen_.load(std::memory_order_relaxed);
	vctCancel_.store(false, std::memory_order_relaxed);

	std::vector<Square> snap;
	int bSize = boardSize_, attackerSide = vctAttacker_;
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		snap = moves_;
		bSize = boardSize_;
	}
	Piece attacker = (attackerSide == 1) ? P1 : (attackerSide == 2) ? P2 : ((snap.size() % 2 == 0) ? P1 : P2);
	const int maxDepth = std::clamp(depthArg > 0 ? depthArg : vctReconDepth_, 1, 32);
	const int maxNodes = static_cast<int>(std::clamp<int64_t>(vctReconNodes_, 65536, 12000000));
	const int threeBranch = foursOnly ? 1 : (vctReconFours_ ? 4 : 12);

	// The VCT/VCF proof engine models Freestyle 15x15 (overlines win, no forbidden moves).
	// Never emit a "proven" VCT win under Standard or Renju rules.
	if (engine_.rule() != Rule::Freestyle) {
		vctCancel_.store(false, std::memory_order_relaxed);
		emit("MESSAGE VCT/VCF threat-space solver only applies to Freestyle rule (RULE 0); no kill line claimed");
		std::ostringstream noneMsg;
		noneMsg << "YXVCTNONE " << maxDepth << " 0";
		emit(noneMsg.str());
		return;
	}

	vctThread_ = std::thread([this, snap, bSize, attacker, maxDepth, maxNodes, threeBranch, myGen]() {
		Position pos(bSize, false, engine_.rule());
		for (Square s : snap) pos.make_move(s);
		vct::Solver solver;
		solver.set_cancel_flag(&vctCancel_);
		if (vctTimeMs_ > 0) solver.set_time_budget_ms(vctTimeMs_);
		const auto res = solver.solve(pos, attacker, maxDepth, maxNodes, threeBranch);
		if (myGen != vctGen_.load(std::memory_order_relaxed)) return;
		std::ostringstream out;
		if (res.win && res.move != Square::NONE && !vctCancel_.load(std::memory_order_relaxed)) {
			out << "YXVCTLINE " << maxDepth << ' ' << res.move.gomocupMove();
			// Emit full principal variation (skipping index 0 which equals res.move) so the host
			// reports the real mate length and UI displays accurate N-ply winning lines.
			if (res.pv.size() >= 2)
				for (size_t k = 1; k < res.pv.size(); ++k) out << ' ' << res.pv[k].gomocupMove();
		} else {
			out << "YXVCTNONE " << maxDepth << ' ' << ((res.hitCap || vctCancel_.load(std::memory_order_relaxed)) ? 1 : 0);
		}
		emit(out.str());
	});
}

void PiskvorkSession::start_search_async() {
	cancel_active_search();
	meterScanMode_ = false;
	meterAdvanceBoard_ = true;
	meterBalanceMode_ = 0;
	meterSlotCount_.store(1, std::memory_order_relaxed);
	reset_meter_flex_state();
	apply_pending_resources();
	std::string nnueErr;
	if (!ensure_nnue_loaded(/*forceReload=*/false, nnueErr)) {
		emit("ERROR " + nnueErr);
		return;
	}
	if (!memoryConfigured_) {
		apply_memory_limit();
		memoryConfigured_ = true;
	}

	int64_t effectiveTimeLeft = UNLIMITED_TIME_LEFT;
	bool hasMatchClock = false;
	int64_t turnMs = 0;
	bool turnSet = false;
	int64_t incMs = 0;
	size_t nodeLim = 0;
	int depthLim = 0;
	std::vector<Square> snapshot;
	int bSize = RULE_BOARD_SIZE;
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		const bool matchLimited = !timeoutMatchSet_ || timeoutMatchMs_ > 0;
		effectiveTimeLeft = timeLeftSet_
								? timeLeftMs_
								: (timeoutMatchSet_ && timeoutMatchMs_ > 0 ? timeoutMatchMs_ : UNLIMITED_TIME_LEFT);
		hasMatchClock = matchLimited && effectiveTimeLeft < UNLIMITED_TIME_LEFT;
		turnMs = timeoutTurnMs_;
		turnSet = timeoutTurnSet_;
		incMs = std::max<int64_t>(0, timeIncrementMs_);
		nodeLim = maxNodes_;
		depthLim = maxDepth_;
		activeSearchHasMatchClock_ = hasMatchClock;
		activeSearchEffectiveTimeLeft_ = effectiveTimeLeft;
		activeSearchTimeIncrement_ = incMs;
		activeSearchStartTime_ = std::chrono::steady_clock::now();
		snapshot = moves_;
		bSize = boardSize_;
	}

	if (hasMatchClock) {
		const size_t clk = static_cast<size_t>(std::max<int64_t>(1, effectiveTimeLeft));
		const size_t inc = static_cast<size_t>(incMs);
		engine_.set_options("clock_p1", clk);
		engine_.set_options("clock_p2", clk);
		engine_.set_options("inc_p1", inc);
		engine_.set_options("inc_p2", inc);
		// If timeout_turn is a tighter per-move cap than remaining match time, enforce both;
		// otherwise keep timeout_turn=0 so full game-clock mode (singleForcedMove, singularRootStop) applies.
		if (turnSet && turnMs > 0 && turnMs < effectiveTimeLeft)
			engine_.set_options("timeout_turn", static_cast<size_t>(turnMs));
		else
			engine_.set_options("timeout_turn", 0);
	} else {
		engine_.set_options("clock_p1", 0);
		engine_.set_options("clock_p2", 0);
		engine_.set_options("inc_p1", 0);
		engine_.set_options("inc_p2", 0);
		if (turnSet && turnMs > 0) {
			engine_.set_options("timeout_turn", static_cast<size_t>(turnMs));
		} else if (turnSet && turnMs == 0 && nodeLim == 0 && depthLim == 0) {
			// Piskvork: timeout_turn=0 without match/node/depth limits means "play as fast as possible".
			engine_.set_options("timeout_turn", 50);
		} else if (nodeLim == 0 && depthLim == 0) {
			engine_.set_options("timeout_turn", static_cast<size_t>(std::max<int64_t>(100, turnMs)));
		} else {
			engine_.set_options("timeout_turn", 0);
		}
	}

	engine_.set_options("nodes_limit", nodeLim);
	engine_.set_options("depth_limit", static_cast<size_t>(depthLim));
	engine_.set_options("MultiPV", 1);
	engine_.set_options("swap1", 0);
	engine_.set_options("swapable", 0);

	// Meter host play path: BOARD/TURN (incremental play) must honour the same
	// Candidate Range setting as the YX analysis commands. Non-meter Gomocup play
	// keeps the stock native candidates so tournament behaviour is untouched.
	std::vector<Square> rootFilter;
	if (meterProto_ && meterCandRange_ != 3)
		rootFilter = compute_cand_filter(meterCandRange_);
	const bool extendRoots = meterProto_ && (meterCandRange_ >= 4);

	suppressBestMove_.store(false, std::memory_order_release);
	engine_.go(bSize, std::move(snapshot), 0, rootFilter, false, extendRoots);
}

bool PiskvorkSession::handle_line(std::string_view rawLine) {
	const std::string_view trimmed = trim_sv(rawLine);
	if (trimmed.empty())
		return true;

	if (readingBoard_) {
		handle_board_line(trimmed);
		return true;
	}

	size_t sp = 0;
	while (sp < trimmed.size() && !std::isspace(static_cast<unsigned char>(trimmed[sp])))
		++sp;
	const std::string cmd = to_upper_ascii(trimmed.substr(0, sp));
	const std::string_view rest = trim_sv(trimmed.substr(sp));

	if (pendingDbKind_ != 0 && cmd != "END") {
		// Second line(s) of YXEDITTVDDATABASE / YXEDITLABELDATABASE: positions until DONE.
		if (!pendingDbPosArgs_.empty())
			pendingDbPosArgs_.push_back(' ');
		pendingDbPosArgs_.append(trimmed);
		const auto toks = split_ws(trimmed);
		bool doneHere = false;
		for (std::string_view t : toks) {
			const std::string u = to_upper_ascii(t);
			if (u == "DONE" || (u.size() > 4 && u.compare(u.size() - 4, 4, "DONE") == 0)) {
				doneHere = true;
				break;
			}
		}
		if (doneHere || pendingDbPosArgs_.size() > 131072)
			flush_pending_db_edit();
		return true;
	}
	if (pendingDbKind_ != 0)
		pendingDbKind_ = 0; // cancelled by END

	if (cmd == "END") {
		++vctGen_;
		vctCancel_.store(true, std::memory_order_relaxed);
		if (vctThread_.joinable()) vctThread_.join();
		cancel_active_search();
		return false;
	}
	if (cmd == "YXSTOP" || cmd == "STOP") {
		if (vctThread_.joinable()) vctCancel_.store(true, std::memory_order_relaxed);
		// Interrupt any running search immediately without blocking the protocol thread;
		// the search worker will emit its best move via on_bestmove.
		engine_.stop();
		return true;
	}
	if (cmd == "ABOUT") {
		if (meterProto_) {
			// Meter host sets ready on the exact prefix `name="Rapfi"`; keep upstream attribution after it.
			emit("name=\"Rapfi\", version=\"" METER_ENGINE_VERSION "\", author=\"Meter Gomoku engine contributors (Rapfi GPL-3.0)\"");
		} else {
			emit("name=\"MeterEngine\", version=\"" METER_ENGINE_VERSION
				 "\", author=\"Meter Gomoku engine contributors\", country=\"CN\"");
		}
		return true;
	}
	if (cmd == "START") {
		const auto tokens = split_ws(rest);
		if (tokens.size() == 1) {
			auto sz = parse_int<int>(tokens[0]);
			handle_start(sz ? *sz : -1, sz ? *sz : -1);
		} else if (tokens.size() == 2) {
			auto w = parse_int<int>(tokens[0]);
			auto h = parse_int<int>(tokens[1]);
			handle_start(w ? *w : -1, h ? *h : -1);
		} else {
			handle_start(-1, -1);
		}
		return true;
	}
	if (cmd == "RECTSTART") {
		const size_t comma = rest.find(',');
		if (comma != std::string_view::npos) {
			auto w = parse_int<int>(rest.substr(0, comma));
			auto h = parse_int<int>(rest.substr(comma + 1));
			if (w && h && *w == RULE_BOARD_SIZE && *h == RULE_BOARD_SIZE) {
				handle_start(*w, *h);
				return true;
			}
		}
		emit("ERROR Rectangular board is not supported");
		return true;
	}
	if (cmd == "RESTART") {
		handle_restart();
		return true;
	}
	if (cmd == "BEGIN") {
		handle_begin();
		return true;
	}
	if (cmd == "TURN") {
		handle_turn(rest);
		return true;
	}
	if (cmd == "TAKEBACK") {
		handle_takeback(rest);
		return true;
	}
	if (cmd == "BOARD" || cmd == "YXBOARD") {
		cancel_active_search();
		readingBoard_ = true;
		boardThinkOnDone_ = (cmd == "BOARD");
		boardHadError_ = false;
		pendingBoard_.clear();
		// Support both native multiline board (entries on following lines) and Meter host's
		// single-line inline board: "YXBOARD x1,y1,f1 x2,y2,f2 ... DONE".
		if (!rest.empty()) {
			std::istringstream iss{std::string(rest)};
			std::string tok;
			while (iss >> tok) {
				// Strip trailing commas if any
				while (!tok.empty() && tok.back() == ',') tok.pop_back();
				if (tok.empty()) continue;
				handle_board_line(tok);
				if (!readingBoard_) break; // DONE consumed
			}
		}
		return true;
	}
	if (cmd == "YXNBEST") {
		int n = 1;
		if (auto v = parse_int<int>(rest)) n = std::clamp(*v, 1, 64);
		start_meter_search(n, false, false, 0);
		return true;
	}
	if (cmd == "YXSEARCHDEFEND") {
		start_meter_search(96, true, false, 0);
		return true;
	}
	if (cmd == "YXBALANCEONE" || cmd == "YXBALANCETWO") {
		const bool one = (cmd == "YXBALANCEONE");
		int bias = 0;
		if (auto v = parse_int<int>(rest)) bias = *v;
		// Both modes target the same root-perspective value: ONE wants the move whose
		// resulting value is closest to bias; TWO's pair (move, reply) has exactly that
		// move value after the reply, so the same selection yields the balanced pair.
		meterBalanceBias_ = bias;
		{
			std::lock_guard<std::mutex> lk(meterBalanceMutex_);
			for (auto& sl : meterBalanceSlots_) sl = MeterBalanceSlot{};
			meterBalanceCollectDepth_ = -1;
			meterBalanceCollectCount_ = 0;
			meterBalanceEmittedDepth_ = -1;
		}
		// Balance must consider the whole candidate range, not a fixed top slice:
		// 16/24-line MultiPV often contains only winning moves far from the target.
		start_meter_search(512, false, false, one ? 1 : 2);
		return true;
	}
	if (cmd == "YXTURN") {
		// YXTURN x,y <pv> : advance board by one stone, run analysis with MultiPV=pv (pv=0 -> scan)
		const size_t comma = rest.find(',');
		if (comma != std::string_view::npos) {
			const size_t sp2 = rest.find_first_of(" \t", comma);
			auto xv = parse_int<int>(rest.substr(0, comma));
			auto yv = parse_int<int>(rest.substr(comma + 1, (sp2 == std::string_view::npos ? rest.size() : sp2) - comma - 1));
			int pv = 1;
			if (sp2 != std::string_view::npos) {
				if (auto nv = parse_int<int>(rest.substr(sp2 + 1))) pv = std::max(0, *nv);
			}
			if (xv && yv && *xv >= 0 && *xv < boardSize_ && *yv >= 0 && *yv < boardSize_) {
				{
					std::lock_guard<std::mutex> lock(stateMutex_);
					Square s(*xv, *yv);
					if (!is_occupied(moves_, s)) moves_.push_back(s);
				}
				if (pv <= 0) start_meter_search(96, true, false, 0);
				else start_meter_search(pv, false, false, 0);
			} else {
				emit("ERROR Invalid YXTURN coordinates");
			}
			return true;
		}
		emit("ERROR Invalid YXTURN");
		return true;
	}
	if (cmd == "YXVCT" || cmd == "YXVCF") {
		int d = 0;
		if (auto v = parse_int<int>(rest)) d = std::clamp(*v, 1, 32);
		start_vct_recon(cmd == "YXVCF", d);
		return true;
	}
	if (cmd == "RELOADCONFIG") {
		const std::string u = to_upper_ascii(rest);
		meter_apply_weights(u.find("CLASSIC") != std::string::npos);
		return true;
	}
	if (cmd == "INFO") {
		handle_info(rest);
		return true;
	}
	if (cmd == "YXHASHCLEAR") {
		cancel_active_search();
		engine_.search_clear();
		emit("MESSAGE Transposition table cleared.");
		return true;
	}
	if (cmd == "YXSHOWHASHUSAGE") {
		emit("MESSAGE Transposition table size: " + std::to_string(engine_.hash_size_mb()) + " MB");
		return true;
	}
	if (cmd == "YXSHOWFORBID") {
		cancel_active_search();
		handle_show_forbid();
		return true;
	}
	if (handle_yx_db_command(cmd, rest))
		return true;

	emit("UNKNOWN Unsupported command: " + std::string(trimmed));
	return true;
}

namespace {

Database::Rule session_db_rule(::Rule rule) {
	return Database::from_rule(rule);
}

void apply_db_coord_tokens(std::string_view args, Position& pos) {
	for (std::string_view tok : split_ws(args)) {
		const std::string u = to_upper_ascii(tok);
		bool stopAfter = false;
		if (u == "DONE")
			break;
		if (u.size() > 4 && u.compare(u.size() - 4, 4, "DONE") == 0) {
			tok = tok.substr(0, tok.size() - 4);
			stopAfter = true;
		}
		Square sq;
		if (parse_xy(tok, pos.gameSize(), sq) && pos[sq] == Empty) {
			pos.make_move(sq);
		}
		if (stopAfter)
			break;
	}
}

std::string consume_ws_token(std::string_view& s) {
	size_t i = 0;
	while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i])))
		++i;
	s.remove_prefix(i);
	size_t j = 0;
	while (j < s.size() && !std::isspace(static_cast<unsigned char>(s[j])))
		++j;
	std::string tok(s.substr(0, j));
	s.remove_prefix(j);
	return tok;
}

std::string read_db_path_arg(std::string_view rest) {
	std::string path = std::string(trim_sv(rest));
	if (path.size() >= 2 && path.front() == '"' && path.back() == '"')
		path = path.substr(1, path.size() - 2);
	return path;
}

std::string format_quoted_acp(std::string_view utf8) {
	std::ostringstream os;
	os << std::quoted(Database::utf8_to_acp(utf8));
	return os.str();
}

std::string single_line_text(std::string s) {
	for (char& c : s) {
		if (c == '\n' || c == '\r')
			c = ' ';
	}
	return s;
}

Database::DBLabel parse_tvd_label_token(std::string_view tok) {
	if (tok.empty())
		return Database::LABEL_NONE;
	if (auto num = parse_int<int>(tok)) {
		const int v = *num;
		switch (v) {
		case 'W': return Database::LABEL_WIN;
		case 'L': return Database::LABEL_LOSE;
		case 'D': return Database::LABEL_DRAW;
		case 'X': return Database::LABEL_BLOCKMOVE;
		default: break;
		}
		return static_cast<Database::DBLabel>(static_cast<int8_t>(v & 0xFF));
	}
	const std::string u = to_upper_ascii(tok);
	if (u == "NONE")
		return Database::LABEL_NONE;
	switch (u[0]) {
	case 'W': return Database::LABEL_WIN;
	case 'L': return Database::LABEL_LOSE;
	case 'D': return Database::LABEL_DRAW;
	case 'X': return Database::LABEL_BLOCKMOVE;
	case '!': return Database::LABEL_FORCEMOVE;
	default: break;
	}
	return static_cast<Database::DBLabel>(static_cast<int8_t>(static_cast<unsigned char>(tok[0])));
}

} // namespace

void PiskvorkSession::flush_pending_db_edit() {
	const int kind = pendingDbKind_;
	const std::string params = pendingDbParams_;
	const std::string textRaw = pendingDbTextRaw_;
	const std::string posArgs = pendingDbPosArgs_;
	pendingDbKind_ = 0;
	pendingDbParams_.clear();
	pendingDbTextRaw_.clear();
	pendingDbPosArgs_.clear();

	if (kind == 1)
		db_edit_tvd(params, posArgs);
	else if (kind == 2)
		db_edit_label(params, textRaw, posArgs);
}

void PiskvorkSession::db_edit_tvd(std::string_view params4, std::string_view posArgs) {
	std::string_view p = params4;
	const std::string maskTok = consume_ws_token(p);
	const std::string labelTok = consume_ws_token(p);
	const std::string valueTok = consume_ws_token(p);
	const std::string depthTok = consume_ws_token(p);

	int mask = parse_int<int>(maskTok).value_or(1);
	if (mask <= 0)
		mask = 1;
	const Database::DBLabel newLabel = parse_tvd_label_token(labelTok);
	const int rawValue = parse_int<int>(valueTok).value_or(0);
	const Database::DBValue newValue = static_cast<Database::DBValue>(std::clamp(rawValue, -32768, 32767));
	const int newDepth = std::max(0, parse_int<int>(depthTok).value_or(0));

	Position pos(boardSize_, false, engine_.rule());
	apply_db_coord_tokens(posArgs, pos);

	auto* storage = engine_.get_database();
	if (storage && !dbReadonly_) {
		const Database::Rule dbRule = session_db_rule(engine_.rule());
		const Database::DBKey key = Database::construct_key(pos, dbRule);
		Database::DBRecord rec;
		if (!storage->get(key, rec, Database::RECORD_MASK_ALL))
			rec = Database::DBRecord{Database::LABEL_NONE};
		if (rec.label == Database::LABEL_NULL)
			rec.label = Database::LABEL_NONE;
		const int m = mask & 0xFF;
		if (m & Database::RECORD_MASK_LABEL)
			rec.label = newLabel;
		if (m & Database::RECORD_MASK_VALUE)
			rec.value = newValue;
		if (m & Database::RECORD_MASK_DEPTHBOUND)
			rec.set_depth_bound(newDepth, BOUND_EXACT);
		storage->set(key, rec, Database::RECORD_MASK_ALL);
	}

	// Meter editDatabaseTVD finishes by emitting queryDatabaseOne(ctx, false).
	Database::DBRecord rec;
	if (storage && storage->get(Database::construct_key(pos, session_db_rule(engine_.rule())), rec,
								Database::RECORD_MASK_ALL)) {
		std::ostringstream out;
		out << "MESSAGE DATABASE ONE " << int(rec.label) << ' ' << int(rec.value) << ' ' << rec.depth() << ' '
			<< int(rec.bound()) << ' ' << Database::display_label(rec);
		emit(out.str());
	} else {
		emit("MESSAGE DATABASE ONE 0 0 0 0");
	}
}

void PiskvorkSession::db_edit_label(std::string_view markToken, std::string_view textRaw, std::string_view posArgs) {
	Position pos(boardSize_, false, engine_.rule());
	apply_db_coord_tokens(posArgs, pos);

	Square markSq;
	if (!parse_xy(markToken, pos.gameSize(), markSq) || pos[markSq] != Empty) {
		emit("MESSAGE Database board label skipped (invalid target coordinate).");
		return;
	}

	auto* storage = engine_.get_database();
	if (!storage || dbReadonly_) {
		emit("MESSAGE Database is read-only, board label edit skipped.");
		return;
	}

	const Database::Rule dbRule = session_db_rule(engine_.rule());
	const Database::DBKey rawParent = Database::construct_raw_key(pos, dbRule);
	const Database::DBKey parentKey = Database::construct_key(pos, dbRule);
	Database::DBRecord parentRec;
	if (!storage->get(parentKey, parentRec, Database::RECORD_MASK_ALL))
		parentRec = Database::DBRecord{Database::LABEL_NONE};
	const std::string textUtf8 = Database::acp_to_utf8(textRaw);
	const Database::StonePos canonPt =
		Database::canonical_pos_for_point(rawParent, parentKey, markSq.x(), markSq.y());
	Database::record_set_board_text(parentRec.text, canonPt.x, canonPt.y, textUtf8);
	storage->set(parentKey, parentRec, Database::RECORD_MASK_ALL);

	// Meter DBClient::setBoardText also ensures a LABEL_NONE child record exists for non-empty text.
	std::string trimmedText(textUtf8);
	trimmedText.erase(std::remove_if(trimmedText.begin(), trimmedText.end(),
									[](unsigned char c) { return std::isspace(c); }),
					  trimmedText.end());
	if (!trimmedText.empty()) {
		const Database::DBKey childKey = Database::construct_child_key(rawParent, markSq);
		Database::DBRecord tmp;
		if (!storage->get(childKey, tmp, Database::RECORD_MASK_NONE))
			storage->set(childKey, Database::DBRecord{Database::LABEL_NONE}, Database::RECORD_MASK_ALL);
	}
	emit("MESSAGE Board label updated.");
}

namespace {
bool db_args_has_done(std::string_view text) {
	for (std::string_view t : split_ws(text)) {
		const std::string u = to_upper_ascii(t);
		if (u == "DONE" || (u.size() > 4 && u.compare(u.size() - 4, 4, "DONE") == 0))
			return true;
	}
	return false;
}
} // namespace

bool PiskvorkSession::handle_yx_db_command(const std::string& cmd, std::string_view rest) {
	auto* storage = engine_.get_database();
	const Database::Rule dbRule = session_db_rule(engine_.rule());

	auto emitQueryOne = [&](const Position& pos) {
		Database::DBRecord rec;
		if (storage && storage->get(Database::construct_key(pos, dbRule), rec, Database::RECORD_MASK_ALL)) {
			std::ostringstream out;
			out << "MESSAGE DATABASE ONE " << int(rec.label) << ' ' << int(rec.value) << ' ' << rec.depth() << ' '
				<< int(rec.bound()) << ' ' << Database::display_label(rec);
			emit(out.str());
		} else {
			emit("MESSAGE DATABASE ONE 0 0 0 0");
		}
	};

	auto emitQueryText = [&](const Position& pos) {
		Database::DBRecord rec;
		if (storage && storage->get(Database::construct_key(pos, dbRule), rec, Database::RECORD_MASK_ALL) &&
			!rec.is_null()) {
			const std::string cmt = single_line_text(Database::record_comment(rec.text));
			emit("MESSAGE DATABASE TEXT " + format_quoted_acp(cmt));
		} else {
			emit("MESSAGE DATABASE TEXT \"\"");
		}
	};

	auto emitQueryAll = [&](const Position& pos) {
		emit("MESSAGE DATABASE REFRESH");
		if (storage) {
			const int n = pos.gameSize();
			const Database::DBKey rawParent = Database::construct_raw_key(pos, dbRule);
			const Database::DBKey canonParent = Database::construct_key(pos, dbRule);
			const auto parentCtx = storage->make_parent_context(rawParent);

			Database::DBRecord parentRec;
			const bool hasParent = storage->get(canonParent, parentRec, Database::RECORD_MASK_ALL);
			std::map<std::pair<int, int>, std::string> boardTextByCanon;
			if (hasParent) {
				for (const auto& kv : Database::record_board_texts(parentRec.text))
					boardTextByCanon[{kv.first.x, kv.first.y}] = kv.second;
			}

			const bool skipForbiddenBlack = (engine_.rule() == Rule::Renju && pos.side_to_move() == P1);
			for (int y = 0; y < n; ++y) {
				for (int x = 0; x < n; ++x) {
					const Square sq(x, y);
					if (pos[sq] != Empty)
						continue;
					const bool canChild = !skipForbiddenBlack || pos.isLegalEmpty(sq);

					Database::DBRecord childRec{};
					bool hasChild = false;
					if (canChild)
						hasChild = storage->get_child(parentCtx, sq, childRec, Database::RECORD_MASK_ALL);

					std::string boardTextUtf8;
					if (canChild && !boardTextByCanon.empty()) {
						const Database::StonePos canonPt =
							Database::canonical_pos_for_point(rawParent, canonParent, x, y);
						auto it = boardTextByCanon.find({canonPt.x, canonPt.y});
						if (it != boardTextByCanon.end())
							boardTextUtf8 = it->second;
					}

					if (hasChild || !boardTextUtf8.empty()) {
						int32_t displayLabelValue = -1;
						if (hasChild) {
							std::string dl = Database::display_label(childRec);
							if (!dl.empty()) {
								if (dl.size() > 4)
									dl.resize(4);
								uint32_t packed = 0;
								for (unsigned char c : dl)
									packed = (packed << 8) | static_cast<uint32_t>(c);
								displayLabelValue = static_cast<int32_t>(packed);
							}
						}
						const int hasCmt =
							(hasChild && !Database::record_comment(childRec.text).empty()) ? 1 : 0;
						std::ostringstream line;
						line << "MESSAGE DATABASE " << x << ' ' << y << ' ' << displayLabelValue << ' '
							 << int(childRec.value) << ' ' << childRec.depth() << ' ' << int(childRec.bound())
							 << ' ' << hasCmt << ' ' << Database::utf8_to_acp(boardTextUtf8);
						emit(line.str());
					}
				}
			}

			// Meter inserts a LABEL_NONE record for non-root positions in writable mode.
			if (!dbReadonly_ && pos.cntMove() > 0) {
				Database::DBRecord existing;
				if (!storage->get(canonParent, existing, Database::RECORD_MASK_NONE))
					storage->set(canonParent, Database::DBRecord{Database::LABEL_NONE}, Database::RECORD_MASK_ALL);
			}
		}
		emit("MESSAGE DATABASE DONE");
	};

	if (cmd == "YXSETDATABASE") {
		const std::string pathStr = read_db_path_arg(rest);
		if (pathStr.empty()) {
			emit("ERROR YXSETDATABASE requires a database path");
			return true;
		}
		cancel_active_search();
		engine_.reset_database_storage();

		const std::filesystem::path dbPath = Database::path_from_utf8(pathStr);
		std::error_code ec;
		const bool existed = std::filesystem::is_regular_file(dbPath, ec) && !ec;
		const auto t0 = std::chrono::steady_clock::now();
		emit("MESSAGE Opening yixin database at " + pathStr + " ...");

		auto openOne = [&](bool ignoreCorrupted) {
			auto s = std::make_unique<Database::YXDBStorage>();
			std::string err;
			if (s->open(dbPath, /*compress=*/true, /*backups=*/0, ignoreCorrupted, err))
				return s;
			return std::unique_ptr<Database::YXDBStorage>{};
		};

		std::unique_ptr<Database::YXDBStorage> s = openOne(false);
		if (!s)
			s = openOne(true);
		if (!s) {
			emit("ERROR Failed to create yixin database: unable to open " + pathStr);
			return true;
		}
		const auto t1 = std::chrono::steady_clock::now();
		const long long ms = existed
								 ? std::max<long long>(1, std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count())
								 : 0LL;
		const size_t count = s->size();
		engine_.adopt_database(std::move(s), dbReadonly_, /*searchEnabled=*/true);
		emit("MESSAGE Loaded Yixin database (" + std::to_string(count) + " records) using " + std::to_string(ms) + " ms.");
		return true;
	}

	if (cmd == "YXSAVEDATABASE") {
		if (!storage) {
			emit("ERROR DATABASE SAVE FAILED no database loaded");
			return true;
		}
		const auto t0 = std::chrono::steady_clock::now();
		std::string err;
		if (!storage->flush(err)) {
			emit("ERROR DATABASE SAVE FAILED " + err);
			return true;
		}
		const auto t1 = std::chrono::steady_clock::now();
		const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
		emit("MESSAGE Saved database file using " + std::to_string(ms) + " ms.");
		emit("MESSAGE DATABASE SAVE DONE (saved " + std::to_string(storage->size()) + " records)");
		return true;
	}

	if (cmd == "YXQUERYDATABASEALL" || cmd == "YXQUERYDATABASEONE" || cmd == "YXQUERYDATABASETEXT" ||
		cmd == "YXQUERYDATABASEALLT") {
		// Read-only thread-safe queries; do not stop an ongoing game/live-analysis search.
		Position pos(boardSize_, false, engine_.rule());
		apply_db_coord_tokens(rest, pos);
		if (cmd == "YXQUERYDATABASEONE") {
			emitQueryOne(pos);
		} else if (cmd == "YXQUERYDATABASETEXT") {
			emitQueryText(pos);
		} else if (cmd == "YXQUERYDATABASEALLT") {
			emitQueryAll(pos);
			emitQueryText(pos);
		} else {
			emitQueryAll(pos);
		}
		return true;
	}

	if (cmd == "YXEDITTVDDATABASE") {
		std::string_view p = rest;
		const std::string m = consume_ws_token(p);
		const std::string l = consume_ws_token(p);
		const std::string v = consume_ws_token(p);
		const std::string d = consume_ws_token(p);
		if (m.empty() || l.empty() || v.empty() || d.empty()) {
			// Not enough parameter tokens on this line; consume until we have params? Treat malformed.
			emit("ERROR Malformed YXEDITTVDDATABASE, expected mask label value depth.");
			return true;
		}
		const std::string params4 = m + " " + l + " " + v + " " + d;
		if (db_args_has_done(p)) {
			db_edit_tvd(params4, p);
		} else {
			pendingDbKind_ = 1;
			pendingDbParams_ = params4;
			pendingDbTextRaw_.clear();
			pendingDbPosArgs_ = std::string(trim_sv(p));
		}
		return true;
	}

	if (cmd == "YXEDITTEXTDATABASE") {
		std::istringstream iss{std::string(rest)};
		std::string newTextAcp;
		iss >> std::ws >> std::quoted(newTextAcp);
		std::string posArgs;
		std::getline(iss, posArgs);

		Position pos(boardSize_, false, engine_.rule());
		apply_db_coord_tokens(posArgs, pos);

		if (storage && !dbReadonly_) {
			const Database::DBKey key = Database::construct_key(pos, dbRule);
			Database::DBRecord rec;
			if (!storage->get(key, rec, Database::RECORD_MASK_ALL))
				rec = Database::DBRecord{Database::LABEL_NONE};
			Database::record_set_comment(rec.text, Database::acp_to_utf8(newTextAcp));
			storage->set(key, rec, Database::RECORD_MASK_ALL);
		}
		return true;
	}

	if (cmd == "YXEDITLABELDATABASE") {
		std::string_view p = rest;
		const std::string markToken = consume_ws_token(p);
		const std::string_view textRaw = p.substr(std::min<size_t>(1, p.size())); // Meter ignore(1) after mark
		if (markToken.empty()) {
			emit("ERROR Malformed YXEDITLABELDATABASE, expected mark and text.");
			return true;
		}
		pendingDbKind_ = 2;
		pendingDbParams_ = markToken;
		pendingDbTextRaw_ = std::string(textRaw);
		pendingDbPosArgs_.clear();
		return true;
	}

	if (cmd == "YXDELETEDATABASEONE") {
		Position pos(boardSize_, false, engine_.rule());
		apply_db_coord_tokens(rest, pos);
		if (storage && !dbReadonly_) {
			const Database::DBKey key = Database::construct_key(pos, dbRule);
			storage->del(key);
			// Also remove parent record's board text slot for the last move (Meter DBClient::del).
			if (pos.cntMove() > 0) {
				const Square lastSq = pos.moveAt(pos.cntMove() - 1);
				Position parentPos(pos);
				parentPos.undo();
				const Database::DBKey parentRaw = Database::construct_raw_key(parentPos, dbRule);
				const Database::DBKey parentKey = Database::construct_key(parentPos, dbRule);
				Database::DBRecord parentRec;
				if (storage->get(parentKey, parentRec, Database::RECORD_MASK_TEXT)) {
					const Database::StonePos canonPt =
						Database::canonical_pos_for_point(parentRaw, parentKey, lastSq.x(), lastSq.y());
					Database::record_set_board_text(parentRec.text, canonPt.x, canonPt.y, "");
					storage->set(parentKey, parentRec, Database::RECORD_MASK_TEXT);
				}
			}
		}
		return true;
	}

	if (cmd == "YXDELETEDATABASEALL") {
		// Collect all tokens before DONE.
		std::vector<std::string> toks;
		for (std::string_view t : split_ws(rest)) {
			const std::string u = to_upper_ascii(t);
			if (u == "DONE")
				break;
			if (u.size() > 4 && u.compare(u.size() - 4, 4, "DONE") == 0) {
				toks.push_back(std::string(t.substr(0, t.size() - 4)));
				break;
			}
			toks.emplace_back(t);
		}

		size_t idx = 0;
		bool hasType = false;
		bool recursiveKeep = false;
		int step = 0;
		std::string baseType;
		if (!toks.empty() && toks[0].find(',') == std::string::npos) {
			std::string u0 = to_upper_ascii(toks[0]);
			if (u0.size() > 9 && u0.compare(u0.size() - 9, 9, "RECURSIVE") == 0) {
				recursiveKeep = true;
				u0.resize(u0.size() - 9);
			}
			static const std::set<std::string> knownTypes = {
				"W", "L", "WL", "WLD", "NONWL", "NONWLD", "WLNOSTEP", "WLINSTEP", "LABEL", "VALUE", "ALL"};
			if (knownTypes.count(u0)) {
				hasType = true;
				baseType = u0;
				idx = 1;
			}
		}
		if (idx < toks.size() && to_upper_ascii(toks[idx]) == "RECURSIVE") {
			recursiveKeep = true;
			++idx;
		}
		if (hasType && baseType == "WLINSTEP" && idx < toks.size() && toks[idx].find(',') == std::string::npos) {
			step = std::atoi(toks[idx].c_str());
			++idx;
		}

		Position pos(boardSize_, false, engine_.rule());
		for (; idx < toks.size(); ++idx) {
			Square sq;
			if (parse_xy(toks[idx], pos.gameSize(), sq) && pos[sq] == Empty)
				pos.make_move(sq);
		}

		if (storage && !dbReadonly_) {
			const auto t0 = std::chrono::steady_clock::now();
			emit("MESSAGE Deleting child records, this might take a while...");
			const uint16_t maxStones = storage->max_stones(dbRule);
			const int n = pos.gameSize();
			size_t removedCount = 0;

			std::set<Database::DBKey> seenSubDel;
			std::function<void(Position&)> delSub = [&](Position& p) {
				if (p.cntMove() >= static_cast<int>(maxStones))
					return;
				for (int y = 0; y < n; ++y) {
					for (int x = 0; x < n; ++x) {
						const Square sq(x, y);
						if (!p.isLegalMove(sq))
							continue;
						p.make_move(sq);
						const Database::DBKey k = Database::construct_key(p, dbRule);
						if (seenSubDel.insert(k).second) {
							Database::DBRecord r;
							if (storage->get(k, r, Database::RECORD_MASK_LVDB)) {
								storage->del(k);
								++removedCount;
								delSub(p);
							}
						}
						p.undo();
					}
				}
			};

			auto labelMatches = [&](const Database::DBRecord& r) -> bool {
				const Database::DBLabel lbl = Database::normalize_label(r.label);
				const int mateVal = -int(r.value);
				if (baseType == "W")
					return lbl == Database::LABEL_WIN;
				if (baseType == "L")
					return lbl == Database::LABEL_LOSE;
				if (baseType == "WL")
					return lbl == Database::LABEL_WIN || lbl == Database::LABEL_LOSE;
				if (baseType == "WLD")
					return Database::is_determined_label(lbl);
				if (baseType == "NONWL")
					return !(lbl == Database::LABEL_WIN || lbl == Database::LABEL_LOSE);
				if (baseType == "NONWLD")
					return !Database::is_determined_label(lbl);
				if (baseType == "WLNOSTEP")
					return (lbl == Database::LABEL_WIN && mateVal <= 29500) ||
						   (lbl == Database::LABEL_LOSE && mateVal >= -29500);
				if (baseType == "WLINSTEP")
					return ((lbl == Database::LABEL_WIN && mateVal > 29500) ||
							(lbl == Database::LABEL_LOSE && mateVal < -29500)) &&
						   (30001 - std::abs(mateVal)) <= step;
				if (baseType == "LABEL")
					return lbl != Database::LABEL_NONE;
				if (baseType == "VALUE")
					return r.value != 0;
				return true; // ALL or unknown
			};

			if (!hasType || baseType == "ALL") {
				delSub(pos);
			} else {
				std::set<Database::DBKey> seenFilter;
				std::function<void(Position&)> delFilterWalk = [&](Position& p) {
					if (p.cntMove() >= static_cast<int>(maxStones))
						return;
					for (int y = 0; y < n; ++y) {
						for (int x = 0; x < n; ++x) {
							const Square sq(x, y);
							if (!p.isLegalMove(sq))
								continue;
							p.make_move(sq);
							const Database::DBKey k = Database::construct_key(p, dbRule);
							if (seenFilter.insert(k).second) {
								Database::DBRecord r;
								if (storage->get(k, r, Database::RECORD_MASK_LVDB)) {
									if (labelMatches(r)) {
										storage->del(k);
										++removedCount;
										delSub(p);
									} else if (recursiveKeep) {
										delFilterWalk(p);
									}
								}
							}
							p.undo();
						}
					}
				};
				delFilterWalk(pos);
			}

			// Meter delChildren clears board texts on the parent board record.
			const Database::DBKey parentKey = Database::construct_key(pos, dbRule);
			Database::DBRecord parentRec;
			if (storage->get(parentKey, parentRec, Database::RECORD_MASK_ALL) &&
				Database::record_board_texts(parentRec.text).size() > 0) {
				Database::record_clear_board_texts(parentRec.text);
				storage->set(parentKey, parentRec, Database::RECORD_MASK_ALL);
			}

			const auto t1 = std::chrono::steady_clock::now();
			const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
			emit("MESSAGE Done deleting " + std::to_string(removedCount) + " records using " +
				 std::to_string(ms) + " ms.");
			emitQueryAll(pos);
		}
		return true;
	}

	if (cmd == "YXDBTOTXT" || cmd == "YXDBTOTXTALL") {
		const std::string pathStr = read_db_path_arg(rest);
		const bool currentOnly = (cmd == "YXDBTOTXT");
		if (!storage) {
			emit("ERROR No database loaded");
			return true;
		}
		const std::filesystem::path outPath = Database::path_from_utf8(pathStr);
		{
			std::ofstream txtout(outPath, std::ios::binary | std::ios::trunc);
			if (!txtout.is_open() || !txtout) {
				emit("ERROR Unable to open file " + pathStr + " for writing.");
				return true;
			}
			Database::export_csv(*storage, txtout, dbRule, currentOnly, boardSize_);
			txtout.flush();
			if (!txtout.good()) {
				emit("ERROR Failed writing csv file " + pathStr);
				return true;
			}
		}
		emit("MESSAGE Wrote " + std::string(currentOnly ? "(current boardsize and rule)" : "(all)") +
			 " database to csv-format text file " + pathStr);
		return true;
	}

	if (cmd == "YXDBTOLIB") {
		const std::string pathStr = read_db_path_arg(rest);
		if (!storage) {
			emit("ERROR No database loaded");
			return true;
		}
		emit("MESSAGE Exporting to lib file " + pathStr + ", this might take a while...");
		const auto t0 = std::chrono::steady_clock::now();
		const std::filesystem::path outPath = Database::path_from_utf8(pathStr);
		try {
			size_t nodeCount = 0;
			{
				std::ofstream libStream(outPath, std::ios::binary | std::ios::trunc);
				if (!libStream.is_open() || !libStream) {
					emit("ERROR Unable to open file " + pathStr + " for writing.");
					return true;
				}
				Position rootPos(boardSize_, false, engine_.rule());
				nodeCount = Database::export_lib(*storage, libStream, rootPos, dbRule);
				libStream.flush();
				if (!libStream.good()) {
					emit("ERROR Failed writing lib file " + pathStr);
					return true;
				}
			}
			const auto t1 = std::chrono::steady_clock::now();
			const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
			emit("MESSAGE Exported " + std::to_string(nodeCount) + " nodes to lib file using " + std::to_string(ms) + " ms.");
		} catch (const std::exception& e) {
			emit("ERROR Failed export to lib file: " + std::string(e.what()));
		}
		return true;
	}

	if (cmd == "YXLIBTODB") {
		const std::string pathStr = read_db_path_arg(rest);
		if (!storage) {
			emit("ERROR No database loaded");
			return true;
		}
		emit("MESSAGE Importing from lib file " + pathStr + ", this might take a while...");
		const auto t0 = std::chrono::steady_clock::now();
		const std::filesystem::path libPath = Database::path_from_utf8(pathStr);
		std::ifstream libStream(libPath, std::ios::binary);
		if (!libStream.is_open() || !libStream) {
			emit("ERROR Unable to open file " + pathStr + " for reading.");
			return true;
		}
		try {
			const size_t writeCount = Database::import_lib(*storage, libStream, dbRule, boardSize_);
			const auto t1 = std::chrono::steady_clock::now();
			const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
			emit("MESSAGE Imported " + std::to_string(writeCount) + " records from lib file using " +
				 std::to_string(ms) + " ms.");
		} catch (const std::exception& e) {
			emit("ERROR Failed to import lib file: " + std::string(e.what()));
		}
		return true;
	}

	if (cmd == "YXDBSPLIT") {
		const std::string pathStr = read_db_path_arg(rest);
		if (!storage) {
			emit("ERROR No database loaded");
			return true;
		}
		const auto t0 = std::chrono::steady_clock::now();
		const std::filesystem::path outPath = Database::path_from_utf8(pathStr);
		auto dst = std::make_unique<Database::YXDBStorage>();
		std::string err;
		if (!dst->open(outPath, /*compress=*/true, /*backups=*/0, /*ignoreCorrupted=*/true, err)) {
			emit("ERROR Failed to create split database: " + err);
			return true;
		}
		try {
			Position rootPos(boardSize_, false, engine_.rule());
			const size_t writeCount = Database::split_storage(*storage, *dst, rootPos, dbRule);
			if (!dst->flush(err)) {
				emit("ERROR Failed to save split database: " + err);
				return true;
			}
			const auto t1 = std::chrono::steady_clock::now();
			const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
			emit("MESSAGE Write " + std::to_string(writeCount) + " records into the split database using " +
				 std::to_string(ms) + " ms.");
		} catch (const std::exception& e) {
			emit("ERROR Split database failed: " + std::string(e.what()));
		}
		return true;
	}

	if (cmd == "YXDBMERGE") {
		const std::string pathStr = read_db_path_arg(rest);
		if (!storage) {
			emit("ERROR No database loaded");
			return true;
		}
		const std::filesystem::path srcPath = Database::path_from_utf8(pathStr);
		std::error_code ec;
		if (!std::filesystem::is_regular_file(srcPath, ec) || ec) {
			emit("ERROR Merge source database file does not exist: " + pathStr);
			return true;
		}
		Database::YXDBStorage src;
		std::string err;
		if (!src.open(srcPath, /*compress=*/true, /*backups=*/0, /*ignoreCorrupted=*/true, err)) {
			emit("ERROR Failed to open merge source database: " + err);
			return true;
		}
		try {
			const size_t srcSize = src.size();
			const size_t writeCount =
				Database::merge_storage(*storage, src, Database::OverwriteRule::BetterValueDepthBound);
			emit("MESSAGE Merged " + std::to_string(writeCount) + " out of " + std::to_string(srcSize) +
				 " records into the database.");
		} catch (const std::exception& e) {
			emit("ERROR Failed to merge database: " + std::string(e.what()));
		}
		return true;
	}

	return false;
}
