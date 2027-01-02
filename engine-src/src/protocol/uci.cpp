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

#include "protocol/uci.h"
#include "misc.h"
#include "move.h"
#include "nnue.h"
#include "opening.h"
#include "search_params.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr int MIN_BOARD_SIZE = RULE_BOARD_SIZE;
constexpr int MAX_BOARD_SIZE = RULE_BOARD_SIZE;
constexpr size_t MEBIBYTE = 1024ULL * 1024ULL;
constexpr size_t MIN_HASH_MB = 16;
constexpr size_t MAX_MULTIPV = 64;

bool command_with_arguments(std::string_view line, std::string_view command) {
	return line == command || (line.starts_with(command) && line.size() > command.size() &&
							   std::isspace(static_cast<unsigned char>(line[command.size()])));
}

template <typename T> std::optional<T> parse_integer(std::string_view text) {
	T value{};
	const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
	if (error != std::errc{} || end != text.data() + text.size())
		return std::nullopt;
	return value;
}

std::string format_move(Square square) {
	return square == Square::NONE ? "none" : square.gomocupMove();
}

// Escape ASCII control characters (CR/LF/TAB/NUL/etc.) so arbitrary DB comments
// cannot forge extra UCI protocol lines or truncate C-string outputs in WASM.
std::string sanitize_uci_text(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	for (unsigned char c : text) {
		if (c == '\\') {
			out += "\\\\";
		} else if (c == '\n') {
			out += "\\n";
		} else if (c == '\r') {
			out += "\\r";
		} else if (c == '\t') {
			out += "\\t";
		} else if (c == '\0') {
			out += "\\0";
		} else if (c < 0x20 || c == 0x7F) {
			std::ostringstream hex;
			hex << "\\x" << std::hex << std::setw(2) << std::setfill('0') << int(c);
			out += hex.str();
		} else {
			out.push_back(static_cast<char>(c));
		}
	}
	return out;
}

bool is_database_option_name(std::string_view name) {
	return name == "DatabaseFile" || name == "DatabaseReadonly" || name == "DatabaseCompress" ||
		   name == "DatabaseQueryPly" || name == "DatabaseBookMinDepth" || name == "DatabaseWritePly" ||
		   name == "DatabaseWriteMinDepth" || name == "DatabaseBackups";
}

bool parse_move_token(const std::string& token, Square& out, int boardSize) {
	const size_t comma = token.find(',');
	if (comma == std::string::npos || comma == 0 || comma + 1 >= token.size() ||
		token.find(',', comma + 1) != std::string::npos)
		return false;

	auto x = parse_integer<int>(std::string_view(token).substr(0, comma));
	auto y = parse_integer<int>(std::string_view(token).substr(comma + 1));
	if (!x || !y || *x < 0 || *x >= boardSize || *y < 0 || *y >= boardSize)
		return false;

	out = Square(*x, *y);
	return true;
}

bool parse_position(const std::string& line, int boardSize, std::vector<Square>& moves, std::string& error) {
	std::istringstream input(line);
	std::string command;
	std::string token;
	input >> command >> token;
	if (token != "startpos") {
		error = "position only supports 'position startpos [moves x,y ...]'";
		return false;
	}

	std::vector<bool> occupied(static_cast<size_t>(boardSize * boardSize), false);
	std::vector<Square> parsedMoves;
	if (!(input >> token)) {
		moves = std::move(parsedMoves);
		return true;
	}
	if (token != "moves") {
		error = "expected 'moves' after startpos";
		return false;
	}

	while (input >> token) {
		Square square;
		if (!parse_move_token(token, square, boardSize)) {
			error = "invalid move '" + token + "'";
			return false;
		}

		const size_t index = static_cast<size_t>(square.x() * boardSize + square.y());
		if (occupied[index]) {
			error = "duplicate move '" + token + "'";
			return false;
		}
		occupied[index] = true;
		parsedMoves.push_back(square);
	}

	moves = std::move(parsedMoves);
	return true;
}

bool parse_setoption(const std::string& line, std::string& name, std::string& value) {
	std::istringstream input(line);
	std::string token;
	input >> token >> token;
	if (token != "name")
		return false;

	name.clear();
	while (input >> token && token != "value") {
		if (!name.empty())
			name += ' ';
		name += token;
	}
	if (token != "value")
		return false;

	std::getline(input, value);
	const size_t first = value.find_first_not_of(" \t\r\n");
	if (first == std::string::npos)
		return false;
	const size_t last = value.find_last_not_of(" \t\r\n");
	value = value.substr(first, last - first + 1);

	return !name.empty();
}

std::optional<bool> parse_bool(std::string_view text) {
	std::string lowered;
	lowered.reserve(text.size());
	for (unsigned char c : text)
		lowered.push_back(static_cast<char>(std::tolower(c)));
	if (lowered == "true" || lowered == "1" || lowered == "on")
		return true;
	if (lowered == "false" || lowered == "0" || lowered == "off")
		return false;
	return std::nullopt;
}

std::optional<Nnue::HugePageMode> parse_huge_page_mode(std::string_view text) {
	std::string lowered;
	lowered.reserve(text.size());
	for (unsigned char c : text)
		lowered.push_back(static_cast<char>(std::tolower(c)));
	if (lowered == "auto")
		return Nnue::HugePageMode::Auto;
	if (lowered == "on" || lowered == "true" || lowered == "1")
		return Nnue::HugePageMode::On;
	if (lowered == "off" || lowered == "false" || lowered == "0")
		return Nnue::HugePageMode::Off;
	return std::nullopt;
}

bool set_option(Engine& engine, const UciSession::Limits& limits, int& boardSize, bool& swapableOption,
				const std::string& name, const std::string& value, std::string& error) {
	if (const TuneParamDesc* tune = findTuneParam(name)) {
		auto parsed = parse_integer<int64_t>(value);
		if (!parsed || *parsed < tune->minValue || *parsed > tune->maxValue) {
			const std::string lo = std::to_string(tune->minValue);
			const std::string hi = std::to_string(tune->maxValue);
			error = name + " must be in [" + lo + ", " + hi + "]";
			return false;
		}
		return engine.set_options(tune->name, static_cast<size_t>(*parsed));
	}
	if (name == "Rule") {
		auto parsed = parseRule(value);
		if (!parsed) {
			error = "Rule must be one of: freestyle, standard, renju";
			return false;
		}
		return engine.set_rule(*parsed, error);
	}
	if (name == "NNUEFile") {
		if (boardSize != 15) {
			error = "Rapfi NNUE requires BoardSize 15";
			return false;
		}
		return engine.load_nnue(value, error);
	}
	if (name == "NNUEBlackFile" || name == "NNUEWhiteFile") {
		if (boardSize != 15) {
			error = "Rapfi NNUE requires BoardSize 15";
			return false;
		}
		const Piece side = name == "NNUEBlackFile" ? P1 : P2;
		return engine.load_nnue_side(side, value, error);
	}
	if (name == "NNUEHugePages") {
		auto mode = parse_huge_page_mode(value);
		if (!mode) {
			error = "NNUEHugePages must be auto, on/true, or off/false";
			return false;
		}
		engine.set_nnue_huge_pages(*mode);
		return true;
	}
	if (name == "Threads") {
		auto threads = parse_integer<size_t>(value);
		return threads && *threads >= 1 && *threads <= limits.maxThreads && engine.set_options("Threads", *threads);
	}
	if (name == "Hash") {
		auto hashMb = parse_integer<size_t>(value);
		return hashMb && *hashMb >= MIN_HASH_MB && *hashMb <= limits.maxHashMb &&
			   engine.set_options("max_memory", *hashMb * MEBIBYTE);
	}
	if (name == "MultiPV") {
		auto multiPv = parse_integer<size_t>(value);
		return multiPv && *multiPv >= 1 && *multiPv <= MAX_MULTIPV && engine.set_options("MultiPV", *multiPv);
	}
	if (name == "nodestime") {
		auto v = parse_integer<size_t>(value);
		if (!v || *v > 10000) {
			error = "nodestime must be in [0, 10000]";
			return false;
		}
		return engine.set_options("nodestime", *v);
	}
	if (name == "BoardSize") {
		auto size = parse_integer<int>(value);
		if (!size || *size < MIN_BOARD_SIZE || *size > MAX_BOARD_SIZE)
			return false;
		if (Nnue::enabled() && *size != 15) {
			error = "Rapfi NNUE requires BoardSize 15";
			return false;
		}
		boardSize = *size;
		return true;
	}
	if (name == "Swap1") {
		auto flag = parse_bool(value);
		if (!flag) {
			error = "Swap1 must be true/false or 1/0";
			return false;
		}
		return engine.set_options("swap1", *flag ? 1 : 0);
	}
	if (name == "Swapable") {
		auto flag = parse_bool(value);
		if (!flag) {
			error = "Swapable must be true/false or 1/0";
			return false;
		}
		swapableOption = *flag;
		return engine.set_options("swapable", *flag ? 1 : 0);
	}
	if (name == "EvalFile" || name == "PolicyFile") {
		const Eval::WeightTableKind kind =
			name == "EvalFile" ? Eval::WeightTableKind::EmptyPoint : Eval::WeightTableKind::Policy;
		return engine.load_weight_table(kind, value, error);
	}
	if (name == "DatabaseFile") {
		return engine.load_database(Database::path_from_utf8(value), error);
	}
	if (name == "DatabaseReadonly") {
		auto flag = parse_bool(value);
		if (!flag) {
			error = "DatabaseReadonly must be true/false or 1/0";
			return false;
		}
		return engine.set_database_readonly(*flag, error);
	}
	if (name == "DatabaseCompress") {
		auto flag = parse_bool(value);
		if (!flag) {
			error = "DatabaseCompress must be true/false or 1/0";
			return false;
		}
		return engine.set_options("DatabaseCompress", *flag ? 1 : 0);
	}
	if (name == "DatabaseQueryPly") {
		auto v = parse_integer<size_t>(value);
		if (!v || *v > 32) {
			error = "DatabaseQueryPly must be in [0, 32]";
			return false;
		}
		return engine.set_options("DatabaseQueryPly", *v);
	}
	if (name == "DatabaseBookMinDepth") {
		auto v = parse_integer<size_t>(value);
		if (!v || *v > 64) {
			error = "DatabaseBookMinDepth must be in [0, 64]";
			return false;
		}
		return engine.set_options("DatabaseBookMinDepth", *v);
	}
	if (name == "DatabaseWritePly") {
		auto v = parse_integer<size_t>(value);
		if (!v || *v > 16) {
			error = "DatabaseWritePly must be in [0, 16]";
			return false;
		}
		return engine.set_options("DatabaseWritePly", *v);
	}
	if (name == "DatabaseWriteMinDepth") {
		auto v = parse_integer<size_t>(value);
		if (!v || *v < 2 || *v > 60) {
			error = "DatabaseWriteMinDepth must be in [2, 60]";
			return false;
		}
		return engine.set_options("DatabaseWriteMinDepth", *v);
	}
	if (name == "DatabaseBackups") {
		auto v = parse_integer<size_t>(value);
		if (!v || *v > 5) {
			error = "DatabaseBackups must be in [0, 5]";
			return false;
		}
		return engine.set_options("DatabaseBackups", *v);
	}
	error = "unsupported option or invalid value: " + name + "=" + value;
	return false;
}

struct GoLimits {
	std::optional<TimePoint> moveTime;
	std::optional<size_t> nodes;
	std::optional<int> depth;
	// Sudden-death clock in ms. Black (first player) is P1, White is P2.
	std::optional<TimePoint> time[2];
	std::optional<TimePoint> inc[2];
	bool swapable = false;
};

std::optional<TimePoint>* clock_field(GoLimits& limits, const std::string& token) {
	if (token == "btime")
		return &limits.time[P1];
	if (token == "wtime")
		return &limits.time[P2];
	if (token == "binc")
		return &limits.inc[P1];
	if (token == "winc")
		return &limits.inc[P2];
	return nullptr;
}

bool parse_go(const std::string& line, GoLimits& limits, std::string& error) {
	std::istringstream input(line);
	std::string token;
	input >> token;
	while (input >> token) {
		if (token == "infinite") {
			limits.moveTime = TimePoint(0);
			continue;
		}
		if (token == "swapable") {
			limits.swapable = true;
			continue;
		}
		std::optional<TimePoint>* clock = clock_field(limits, token);
		if (!clock && token != "movetime" && token != "nodes" && token != "depth") {
			error = "unsupported go argument '" + token + "'";
			return false;
		}

		std::string value;
		if (!(input >> value)) {
			error = "missing value after '" + token + "'";
			return false;
		}
		if (clock) {
			// Clocks may legitimately be negative after a flag; clamp instead of rejecting.
			auto ms = parse_integer<TimePoint>(value);
			if (!ms) {
				error = token + " must be an integer number of milliseconds";
				return false;
			}
			*clock = std::max(TimePoint(0), *ms);
		} else if (token == "movetime") {
			auto moveTime = parse_integer<TimePoint>(value);
			if (!moveTime || *moveTime <= 0) {
				error = "movetime must be a positive integer";
				return false;
			}
			limits.moveTime = *moveTime;
		} else if (token == "nodes") {
			auto nodes = parse_integer<size_t>(value);
			if (!nodes || *nodes == 0) {
				error = "nodes must be a positive integer";
				return false;
			}
			limits.nodes = *nodes;
		} else {
			auto depth = parse_integer<int>(value);
			if (!depth || *depth <= 0 || *depth >= MAX_PLY) {
				error = "depth must be in [1, " + std::to_string(MAX_PLY - 1) + "]";
				return false;
			}
			limits.depth = *depth;
		}
	}
	if ((limits.time[P1] || limits.time[P2]) && (limits.moveTime || limits.nodes || limits.depth)) {
		error = "btime/wtime cannot be combined with movetime, nodes, depth or infinite";
		return false;
	}
	return true;
}

} // namespace

UciSession::UciSession(LineEmitter emitLine, Limits limits)
	: engine_(), emitLine_(std::move(emitLine)), limits_(limits) {
	attach_callbacks();
}

void UciSession::emit(const std::string& line) const {
	if (!emitLine_)
		return;
	std::lock_guard<std::mutex> lock(emitMutex_);
	emitLine_(line);
}

void UciSession::attach_callbacks() {
	engine_.set_on_update_no_moves([this](const InfoShort& info) {
		std::ostringstream out;
		out << "info depth " << info.depth << " score cp " << info.score;
		emit(out.str());
	});

	engine_.set_on_iter([](const InfoIteration&) {});

	engine_.set_on_update_full([this](const InfoFull& info) {
		std::ostringstream out;
		out << "info depth " << info.depth;
		if (info.selDepth)
			out << " seldepth " << info.selDepth;
		if (info.multiPV > 0)
			out << " multipv " << info.multiPV;
		if (is_valid(info.score)) {
			out << " score cp " << info.score;
			if (!info.bound.empty())
				out << ' ' << info.bound;
		}
		out << " nodes " << info.nodes << " nps " << info.nps << " time " << info.timeMs << " pv";
		for (Square move : info.pv)
			out << ' ' << format_move(move);
		emit(out.str());
	});

	engine_.set_on_bestmove([this](const std::vector<RootMove>& rootMoves) {
		emit("info nodes " + std::to_string(engine_.nodes_searched()));
		if (rootMoves.empty() || rootMoves.front().pv.empty()) {
			emit("bestmove none");
		} else if (rootMoves.front().swap) {
			emit("bestmove swap");
		} else {
			emit("bestmove " + format_move(rootMoves.front().pv.front()));
		}
	});
}

void UciSession::stop_async() {
	engine_.stop();
}

void UciSession::print_uci_options() const {
	const Options& options = engine_.get_options();
	emit("id name momoku");
	emit("id author momoku-team");
	emit(std::string("info string nnue_isa ") + Nnue::isa());
	emit("option name Threads type spin default " + std::to_string(options["Threads"]) + " min 1 max " +
		 std::to_string(limits_.maxThreads));
	emit("option name Hash type spin default " + std::to_string(options["max_memory"] / MEBIBYTE) + " min " +
		 std::to_string(MIN_HASH_MB) + " max " + std::to_string(limits_.maxHashMb));
	emit("option name MultiPV type spin default " + std::to_string(options["MultiPV"]) + " min 1 max " +
		 std::to_string(MAX_MULTIPV));
	emit("option name nodestime type spin default " + std::to_string(options["nodestime"]) + " min 0 max 10000");
	emit("option name BoardSize type spin default 15 min " + std::to_string(MIN_BOARD_SIZE) + " max " +
		 std::to_string(MAX_BOARD_SIZE));
	const SearchParams& defaults = defaultSearchParams(engine_.rule());
	std::string ruleOption = "option name Rule type combo default " + std::string(ruleName(engine_.rule()));
	for (Rule candidate : ALL_RULES)
		ruleOption += " var " + std::string(ruleName(candidate));
	emit(ruleOption);
	emit("option name Swap1 type check default false");
	emit("option name Swapable type check default false");
	emit("option name NNUEFile type string default <internal>");
	emit("option name NNUEBlackFile type string default <internal>");
	emit("option name NNUEWhiteFile type string default <internal>");
	emit("option name NNUEHugePages type combo default auto var auto var on var off");
	emit("option name EvalFile type string default <internal>");
	emit("option name PolicyFile type string default <internal>");
	emit("option name DatabaseFile type string default <none>");
	emit("option name DatabaseReadonly type check default true");
	emit("option name DatabaseCompress type check default true");
	emit("option name DatabaseQueryPly type spin default " + std::to_string(options["DatabaseQueryPly"]) +
		 " min 0 max 32");
	emit("option name DatabaseBookMinDepth type spin default " + std::to_string(options["DatabaseBookMinDepth"]) +
		 " min 0 max 64");
	emit("option name DatabaseWritePly type spin default " + std::to_string(options["DatabaseWritePly"]) +
		 " min 0 max 16");
	emit("option name DatabaseWriteMinDepth type spin default " + std::to_string(options["DatabaseWriteMinDepth"]) +
		 " min 2 max 60");
	emit("option name DatabaseBackups type spin default " + std::to_string(options["DatabaseBackups"]) +
		 " min 0 max 5");
	forEachTuneParam([&](const TuneParamDesc& desc) {
		emit("option name " + std::string(desc.name) + " type spin default " + std::to_string(defaults.*(desc.field)) +
			 " min " + std::to_string(desc.minValue) + " max " + std::to_string(desc.maxValue));
	});
	emit("uciok");
}

void UciSession::print_tune_params_json() const {
	const Options& options = engine_.get_options();
	const SearchParams& defaults = defaultSearchParams(engine_.rule());
	std::ostringstream out;
	out << "[";
	bool first = true;
	forEachTuneParam([&](const TuneParamDesc& desc) {
		if (!first)
			out << ",";
		first = false;
		out << "{\"name\":\"" << desc.name << "\",\"default\":" << defaults.*(desc.field)
			<< ",\"min\":" << desc.minValue << ",\"max\":" << desc.maxValue << ",\"step\":" << desc.step
			<< ",\"category\":\"" << desc.category << "\",\"group\":\"" << desc.tuneGroup << "\",\"scope\":\""
			<< desc.tuneScope << "\",\"value\":" << options[desc.name] << "}";
	});
	out << "]";
	emit(out.str());
}

void UciSession::print_eval() const {
	const bool useNnue = Nnue::supportsRule(engine_.rule());
	Position pos(boardSize_, !useNnue, engine_.rule());
	for (Square sq : moves_)
		pos.make_move(sq);

	int cp = 0;
	int w = 500;
	int d = 0;
	int l = 500;
	if (useNnue) {
		float wdl[3] = {0.5f, 0.0f, 0.5f};
		cp = Nnue::evaluate(pos, wdl);
		w = std::clamp(static_cast<int>(std::lround(wdl[0] * 1000.0f)), 0, 1000);
		d = std::clamp(static_cast<int>(std::lround(wdl[1] * 1000.0f)), 0, 1000 - w);
		l = 1000 - w - d;
	} else {
		cp = pos.side_to_move() == P1 ? pos.st().valueP1 : -pos.st().valueP1;
		const double prob = 1.0 / (1.0 + std::exp(-static_cast<double>(cp) / 200.0));
		w = std::clamp(static_cast<int>(std::lround(prob * 1000.0)), 0, 1000);
		d = 0;
		l = 1000 - w;
	}

	std::ostringstream out;
	out << "info eval cp " << cp << " wdl " << w << ' ' << d << ' ' << l << " nnue " << (useNnue ? 1 : 0);
	emit(out.str());
}

void UciSession::print_policy() const {
	const bool useNnue = Nnue::supportsRule(engine_.rule());
	Position pos(boardSize_, !useNnue, engine_.rule());
	for (Square sq : moves_)
		pos.make_move(sq);

	std::ostringstream out;
	out << "info policy nnue " << (useNnue ? 1 : 0);
	if (pos.cntMove() == 0) {
		const int mid = boardSize_ / 2;
		out << ' ' << mid << ',' << mid << ":1000";
		emit(out.str());
		return;
	}

	std::vector<Square> squares;
	std::vector<float> logits;
	if (useNnue) {
		squares.reserve(static_cast<size_t>(boardSize_ * boardSize_));
		for (int y = 0; y < boardSize_; ++y) {
			for (int x = 0; x < boardSize_; ++x) {
				Square sq(x, y);
				if (pos.isLegalMove(sq))
					squares.push_back(sq);
			}
		}
		if (squares.empty()) {
			emit(out.str());
			return;
		}
		logits.resize(squares.size());
		Nnue::evaluatePolicy(pos, squares.data(), static_cast<int>(squares.size()), logits.data());
	} else {
		Opening::expandBorderCandidates(pos, moves_);
		squares = genRootMove(pos);
		if (squares.empty()) {
			emit(out.str());
			return;
		}
		logits.resize(squares.size());
		const Piece stm = pos.side_to_move();
		for (size_t i = 0; i < squares.size(); ++i)
			logits[i] = static_cast<float>(pos.policyScore(stm, squares[i])) / 150.0f;
	}

	const float maxLogit = *std::max_element(logits.begin(), logits.end());
	std::vector<double> probs(squares.size());
	double sum = 0.0;
	for (size_t i = 0; i < squares.size(); ++i) {
		probs[i] = std::exp(static_cast<double>(logits[i] - maxLogit));
		sum += probs[i];
	}
	if (sum > 0.0) {
		for (double& p : probs)
			p /= sum;
	}

	std::vector<size_t> order(squares.size());
	std::iota(order.begin(), order.end(), 0);
	std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return probs[a] > probs[b]; });

	size_t emitted = 0;
	for (size_t idx : order) {
		const int pm = static_cast<int>(std::lround(probs[idx] * 1000.0));
		if (pm < 1 && emitted >= 12)
			break;
		out << ' ' << format_move(squares[idx]) << ':' << std::max(pm, 0);
		if (++emitted >= 48)
			break;
	}
	emit(out.str());
}

bool UciSession::handle_line(const std::string& rawLine, bool blockingStop) {
	std::string line = rawLine;
	if (!line.empty() && line.back() == '\r')
		line.pop_back();

	if (line == "uci") {
		print_uci_options();
	} else if (line == "tuneparams") {
		print_tune_params_json();
	} else if (line == "isready") {
		emit("readyok");
	} else if (line == "ucinewgame") {
		moves_.clear();
		engine_.search_clear();
	} else if (line == "eval") {
		print_eval();
	} else if (line == "policy") {
		print_policy();
	} else if (command_with_arguments(line, "bench")) {
		std::istringstream input(line);
		std::string cmd;
		int depthLimit = 12;
		size_t nodesPerPos = 0;
		std::string nnuePath;
		std::string nnueBlackPath;
		std::string nnueWhitePath;
		Rule benchRule = engine_.rule();
		input >> cmd;
		std::string tok;
		while (input >> tok) {
			if (tok == "--nodes") {
				if (!(input >> tok)) {
					emit("info string missing value for --nodes");
					return true;
				}
				if (auto v = parse_integer<size_t>(tok); v && *v > 0)
					nodesPerPos = *v;
			} else if (tok == "--depth") {
				if (!(input >> tok)) {
					emit("info string missing value for --depth");
					return true;
				}
				if (auto v = parse_integer<int>(tok); v && *v > 0)
					depthLimit = *v;
			} else if (tok == "--rule") {
				if (!(input >> tok)) {
					emit("info string missing value for --rule");
					return true;
				}
				if (auto parsed = parseRule(tok)) {
					benchRule = *parsed;
				} else {
					emit("info string unsupported bench rule '" + tok + "'");
					return true;
				}
			} else if (tok == "--nnue") {
				if (!(input >> tok)) {
					emit("info string missing value for --nnue");
					return true;
				}
				nnuePath = tok;
			} else if (tok == "--nnue-black") {
				if (!(input >> tok)) {
					emit("info string missing value for --nnue-black");
					return true;
				}
				nnueBlackPath = tok;
			} else if (tok == "--nnue-white") {
				if (!(input >> tok)) {
					emit("info string missing value for --nnue-white");
					return true;
				}
				nnueWhitePath = tok;
			} else if (auto v = parse_integer<int>(tok); v && *v > 0) {
				if (*v <= 30)
					depthLimit = *v;
				else
					nodesPerPos = static_cast<size_t>(*v);
			} else {
				nnuePath = tok;
			}
		}
		engine_.stop();
		engine_.wait_for_search_finished();
		run_builtin_bench(&engine_, depthLimit, nodesPerPos, nnuePath, benchRule, nnueBlackPath, nnueWhitePath);
	} else if (command_with_arguments(line, "setoption")) {
		std::string name;
		std::string value;
		std::string error;
		if (!parse_setoption(line, name, value)) {
			emit("info string invalid option: " + line);
		} else {
			if (is_database_option_name(name) && engine_.is_searching()) {
				if (!blockingStop) {
					emit("info string db error cannot modify database while searching");
					return true;
				}
				engine_.stop();
				engine_.wait_for_search_finished();
			}
			if (!set_option(engine_, limits_, boardSize_, swapableOption_, name, value, error))
				emit("info string " + (error.empty() ? "invalid option: " + line : error));
		}
	} else if (command_with_arguments(line, "position")) {
		std::vector<Square> parsedMoves;
		std::string error;
		if (!parse_position(line, boardSize_, parsedMoves, error))
			emit("info string " + error);
		else
			moves_ = std::move(parsedMoves);
	} else if (command_with_arguments(line, "go")) {
		GoLimits limits;
		std::string error;
		if (!parse_go(line, limits, error)) {
			emit("info string " + error);
			return true;
		}

		engine_.set_options("timeout_turn", limits.moveTime.value_or(TimePoint(0)));
		engine_.set_options("nodes_limit", limits.nodes.value_or(0));
		engine_.set_options("depth_limit", static_cast<size_t>(limits.depth.value_or(0)));
		engine_.set_options("clock_p1", limits.time[P1].value_or(0));
		engine_.set_options("clock_p2", limits.time[P2].value_or(0));
		engine_.set_options("inc_p1", limits.inc[P1].value_or(0));
		engine_.set_options("inc_p2", limits.inc[P2].value_or(0));
		engine_.set_options("swapable", (swapableOption_ || limits.swapable) ? 1 : 0);
		engine_.go(boardSize_, moves_);
	} else if (line == "dbinfo") {
		if (!engine_.has_database()) {
			emit("info string db unloaded");
		} else {
			const Database::YXDBStorage* db = engine_.get_database();
			const Options& opts = engine_.get_options();
			std::ostringstream out;
			out << "info string db loaded " << Database::path_to_utf8(db->path()) << " records " << db->size()
				<< " dirty " << (db->is_dirty() ? 1 : 0) << " readonly " << (opts["DatabaseReadonly"] != 0 ? 1 : 0)
				<< " compress " << (db->is_compressed() ? 1 : 0);
			emit(out.str());
		}
	} else if (line == "dbquery") {
		if (!engine_.has_database()) {
			emit("info string db error no database loaded");
		} else {
			Database::DBRecord rec;
			if (!engine_.db_query(boardSize_, moves_, rec)) {
				emit("info string db miss");
			} else {
				std::ostringstream out;
				out << "info string db hit label " << Database::format_label(rec.label) << " value " << int(rec.value)
					<< " depth " << rec.depth() << " bound " << Database::format_bound(rec.bound());
				if (!rec.text.empty())
					out << " text " << sanitize_uci_text(rec.text);
				emit(out.str());
			}
		}
	} else if (line == "dbchildren") {
		if (!engine_.has_database()) {
			emit("info string db error no database loaded");
		} else {
			const auto children = engine_.db_query_children(boardSize_, moves_);
			for (const auto& [sq, rec] : children) {
				std::ostringstream out;
				out << "info string dbchild " << format_move(sq) << " label " << Database::format_label(rec.label)
					<< " value " << int(rec.value) << " depth " << rec.depth() << " bound "
					<< Database::format_bound(rec.bound());
				if (!rec.text.empty())
					out << " text " << sanitize_uci_text(rec.text);
				emit(out.str());
			}
			emit("info string dbchildren count " + std::to_string(children.size()));
		}
	} else if (command_with_arguments(line, "dbput")) {
		if (engine_.is_searching()) {
			if (!blockingStop) {
				emit("info string db error cannot modify database while searching");
				return true;
			}
			engine_.stop();
			engine_.wait_for_search_finished();
		}
		std::istringstream input(line);
		std::string cmd;
		input >> cmd;
		Database::DBRecord rec;
		rec.label = Database::LABEL_NONE;
		int fullPlyDepth = 0;
		Bound bound = BOUND_EXACT;
		bool hasLabel = false;
		bool parseOk = true;
		std::string tok;
		while (input >> tok) {
			if (tok == "label") {
				std::string lv;
				if (!(input >> lv) || !Database::parse_label(lv, rec.label)) {
					emit("info string db error invalid label");
					parseOk = false;
					break;
				}
				hasLabel = true;
			} else if (tok == "value") {
				std::string vv;
				auto parsed = (input >> vv) ? parse_integer<int>(vv) : std::nullopt;
				if (!parsed || *parsed < -Database::DB_VALUE_MATE || *parsed > Database::DB_VALUE_MATE) {
					emit("info string db error value must be in [-30000, 30000]");
					parseOk = false;
					break;
				}
				rec.value = static_cast<Database::DBValue>(*parsed);
			} else if (tok == "depth") {
				std::string dv;
				auto parsed = (input >> dv) ? parse_integer<int>(dv) : std::nullopt;
				if (!parsed || *parsed < 0 || *parsed > 8191) {
					emit("info string db error depth must be in [0, 8191]");
					parseOk = false;
					break;
				}
				fullPlyDepth = *parsed;
			} else if (tok == "bound") {
				std::string bv;
				if (!(input >> bv) || !Database::parse_bound(bv, bound)) {
					emit("info string db error invalid bound");
					parseOk = false;
					break;
				}
			} else if (tok == "text") {
				std::string rest;
				std::getline(input, rest);
				if (!rest.empty() && rest.front() == ' ')
					rest.erase(rest.begin());
				if (rest.size() > Database::DB_MAX_TEXT_BYTES) {
					emit("info string db error text exceeds maximum " + std::to_string(Database::DB_MAX_TEXT_BYTES) +
						 " bytes");
					parseOk = false;
					break;
				}
				rec.text = std::move(rest);
				break;
			} else {
				emit("info string db error unknown dbput token: " + tok);
				parseOk = false;
				break;
			}
		}
		if (parseOk) {
			if (!hasLabel) {
				emit("info string db error dbput requires label");
			} else {
				rec.set_depth_bound(fullPlyDepth, bound);
				std::string error;
				if (!engine_.db_put(boardSize_, moves_, rec, error))
					emit("info string db error " + error);
				else
					emit("info string db put ok records " + std::to_string(engine_.get_database()->size()));
			}
		}
	} else if (line == "dbdel") {
		if (engine_.is_searching()) {
			if (!blockingStop) {
				emit("info string db error cannot modify database while searching");
				return true;
			}
			engine_.stop();
			engine_.wait_for_search_finished();
		}
		bool existed = false;
		std::string error;
		if (!engine_.db_del(boardSize_, moves_, existed, error))
			emit("info string db error " + error);
		else
			emit(std::string("info string db del ") + (existed ? "removed" : "miss") + " records " +
				 std::to_string(engine_.get_database()->size()));
	} else if (line == "dbsave") {
		if (engine_.is_searching()) {
			if (!blockingStop) {
				emit("info string db error cannot modify database while searching");
				return true;
			}
			engine_.stop();
			engine_.wait_for_search_finished();
		}
		std::string error;
		if (!engine_.save_database(error))
			emit("info string db error " + error);
		else
			emit("info string db saved " + Database::path_to_utf8(engine_.get_database()->path()) + " records " +
				 std::to_string(engine_.get_database()->size()));
	} else if (line == "stop") {
		engine_.stop();
		if (blockingStop)
			engine_.wait_for_search_finished();
	} else if (line == "quit") {
		engine_.stop();
		engine_.wait_for_search_finished();
		return false;
	} else if (!line.empty()) {
		emit("info string unknown command: " + line);
	}
	return true;
}

bool UciSession::flush_database_on_exit(std::string& error) {
	error.clear();
	engine_.stop();
	engine_.wait_for_search_finished();
	if (engine_.get_database() && engine_.get_database()->is_dirty() && engine_.get_options()["DatabaseReadonly"] == 0)
		return engine_.save_database(error);
	return true;
}

// Stockfish-style deterministic benchmark suite across diverse 15x15 freestyle positions.
// Fixed-depth mode (nodesPerPos == 0) yields a Stockfish-style exact node-count signature
// that immediately detects any functional change in search, pruning, ordering, or eval.
int UciSession::run_builtin_bench(const Engine* inheritedEngine, int depthLimit, size_t nodesPerPos,
								  const std::string& nnuePath, Rule rule, const std::string& nnueBlackPath,
								  const std::string& nnueWhitePath) {
	// Snapshot and restore process-global NNUE weights, rule masks, huge-page mode,
	// and thread count so cross-rule or custom-weight `bench` (including failures)
	// never alters the parent UCI session's active NNUE state.
	const Nnue::ScopedState restoreNnue;
	const bool hasPairPaths = !nnueBlackPath.empty() || !nnueWhitePath.empty();
	if (hasPairPaths && !nnuePath.empty()) {
		std::cerr << "bench: --nnue cannot be combined with --nnue-black / --nnue-white\n";
		return 1;
	}
	if (nnueBlackPath.empty() != nnueWhitePath.empty()) {
		std::cerr << "bench: both --nnue-black and --nnue-white must be specified together\n";
		return 1;
	}
	if (nnuePath.empty() && !hasPairPaths && Nnue::enabled() && !Nnue::supportsRule(rule)) {
		std::cerr << "bench: loaded NNUE weight does not support rule '" << ruleName(rule)
				  << "'; pass --nnue (or --nnue-black/--nnue-white) or unload NNUE first\n";
		return 1;
	}
	Engine benchEngine(16ULL * MEBIBYTE);
	{
		std::string error;
		if (!benchEngine.set_rule(rule, error)) {
			std::cerr << "bench failed to set rule: " << error << '\n';
			return 1;
		}
	}
	if (inheritedEngine) {
		const Options& inheritedOptions = inheritedEngine->get_options();
		forEachTuneParam([&](const TuneParamDesc& desc) {
			if (inheritedEngine->has_tune_param_override(desc.name))
				benchEngine.set_options(desc.name, static_cast<size_t>(inheritedOptions[desc.name]));
		});
	}
	if (hasPairPaths) {
		std::string error;
		if (!benchEngine.load_nnue_pair(nnueBlackPath, nnueWhitePath, error)) {
			std::cerr << "bench failed to load NNUE pair: " << error << '\n';
			return 1;
		}
	} else if (!nnuePath.empty()) {
		std::string error;
		if (!benchEngine.load_nnue(nnuePath, error)) {
			std::cerr << "bench failed to load NNUE: " << error << '\n';
			return 1;
		}
	}

	static const std::vector<std::vector<Square>> SUITE{
		// 1. Opening 3-ply diagonal
		{Square(7, 7), Square(8, 8), Square(6, 7)},
		// 2. Swap1 corner-balance 1-ply
		{Square(2, 11)},
		// 3. Balanced 5-ply freestyle skirmish (rapfi-balanced-18-5ply)
		{Square(10, 13), Square(10, 10), Square(11, 13), Square(12, 12), Square(10, 11)},
		// 4. Balanced 8-ply fighting midgame
		{Square(7, 7), Square(7, 8), Square(8, 7), Square(6, 7), Square(8, 8), Square(6, 8), Square(9, 6),
		 Square(7, 6)},
		// 5. Asymmetric 10-ply multi-wing position
		{Square(7, 7), Square(8, 6), Square(6, 8), Square(7, 6), Square(8, 8), Square(8, 7), Square(9, 7), Square(6, 6),
		 Square(6, 7), Square(9, 9)},
		// 6. Tactical T4H3 defense test
		{Square(3, 7), Square(4, 7), Square(0, 0), Square(5, 7), Square(2, 4), Square(6, 7), Square(4, 1), Square(7, 6),
		 Square(6, 5), Square(7, 8)},
		// 7. Spread 4-ply Rapfi-screened opening
		{Square(5, 13), Square(6, 12), Square(7, 11), Square(6, 11)},
		// 8. Balanced 6-ply freestyle position (rapfi-balanced-21-6ply)
		{Square(2, 9), Square(2, 11), Square(6, 12), Square(4, 8), Square(1, 12), Square(5, 12)},
	};

	benchEngine.set_options("Threads", 1);
	benchEngine.set_options("max_memory", 16ULL * MEBIBYTE);
	benchEngine.set_options("MultiPV", 1);
	benchEngine.set_options("timeout_turn", 0);
	benchEngine.set_options("nodes_limit", nodesPerPos);
	benchEngine.set_options("depth_limit", static_cast<size_t>(nodesPerPos == 0 ? depthLimit : 0));

	std::mutex benchMutex;
	Square lastBest = Square::NONE;
	Value lastScore = 0;

	benchEngine.set_on_update_no_moves([](const InfoShort&) {});
	benchEngine.set_on_iter([](const InfoIteration&) {});
	benchEngine.set_on_update_full([](const InfoFull&) {});
	benchEngine.set_on_bestmove([&](const std::vector<RootMove>& rootMoves) {
		std::lock_guard<std::mutex> lock(benchMutex);
		if (!rootMoves.empty() && !rootMoves.front().pv.empty()) {
			lastBest = rootMoves.front().pv.front();
			lastScore = rootMoves.front().uciScore;
		} else {
			lastBest = Square::NONE;
			lastScore = 0;
		}
	});

	constexpr uint64_t FNV_OFFSET = 1469598103934665603ULL;
	constexpr uint64_t FNV_PRIME = 1099511628211ULL;
	auto mix = [&](uint64_t h, uint64_t v) { return (h ^ v) * FNV_PRIME; };

	uint64_t totalNodes = 0;
	uint64_t moveSig = FNV_OFFSET;
	const auto t0 = std::chrono::steady_clock::now();

	for (size_t i = 0; i < SUITE.size(); ++i) {
		benchEngine.search_clear();
		benchEngine.go(RULE_BOARD_SIZE, SUITE[i]);
		benchEngine.wait_for_search_finished();

		const uint64_t nodes = benchEngine.nodes_searched();
		totalNodes += nodes;
		Square bm;
		Value sc;
		{
			std::lock_guard<std::mutex> lock(benchMutex);
			bm = lastBest;
			sc = lastScore;
		}
		moveSig = mix(moveSig, uint64_t(bm._sq));
		moveSig = mix(moveSig, uint64_t(uint32_t(sc)));
		moveSig = mix(moveSig, nodes);

		std::cerr << "Position " << (i + 1) << "/" << SUITE.size() << ": bestmove " << format_move(bm) << " score "
				  << sc << " nodes " << nodes << '\n';
	}

	const auto t1 = std::chrono::steady_clock::now();
	const double elapsedSec = std::max(1e-6, std::chrono::duration<double>(t1 - t0).count());
	const uint64_t nps = static_cast<uint64_t>(double(totalNodes) / elapsedSec);

	std::cerr << "\n===========================\n"
			  << "Rule                : " << ruleName(rule) << '\n'
			  << "NNUE enabled        : " << (Nnue::supportsRule(rule) ? "yes" : "no") << " (" << Nnue::isa() << ")\n"
			  << "Total time (ms)     : " << static_cast<uint64_t>(elapsedSec * 1000.0) << '\n'
			  << "Nodes searched      : " << totalNodes << '\n'
			  << "Nodes/second        : " << nps << '\n'
			  << "Bench signature     : 0x" << std::hex << moveSig << std::dec << '\n';
	return 0;
}
