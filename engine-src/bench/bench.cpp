// SPDX-License-Identifier: GPL-3.0-only
//
// Copyright (C) 2024-2026 Momoku contributors
//
// This file is part of Momoku.

#include "engine.h"
#include "move.h"
#include "nnue.h"
#include "tt.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <numeric>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <sched.h>
#include <unistd.h>
#endif

namespace {

constexpr std::size_t BENCH_HASH_BYTES = 16ULL * 1024ULL * 1024ULL;
constexpr uint64_t FNV_OFFSET = 1469598103934665603ULL;
constexpr uint64_t FNV_PRIME = 1099511628211ULL;

volatile uint64_t benchmarkSink = 0;

struct Config {
	int samples = 5;
	int scale = 1;
	int searchTimeMs = 1'000;
	int cpu = -1;
	std::string nnuePath;
	size_t searchBatchNodes = 0;
};

struct Sample {
	double seconds = 0.0;
	uint64_t operations = 0;
	uint64_t signature = FNV_OFFSET;
	Square bestMove = Square::NONE;
};

uint64_t mix(uint64_t hash, uint64_t value) {
	hash ^= value;
	hash *= FNV_PRIME;
	return hash;
}

double median(std::vector<double> values) {
	std::sort(values.begin(), values.end());
	const std::size_t middle = values.size() / 2;
	return values.size() % 2 ? values[middle] : (values[middle - 1] + values[middle]) / 2.0;
}

double minimum(const std::vector<double>& values) {
	return *std::min_element(values.begin(), values.end());
}

double maximum(const std::vector<double>& values) {
	return *std::max_element(values.begin(), values.end());
}

std::vector<Square> shuffled_sequence(uint32_t seed, int count) {
	std::vector<Square> moves;
	moves.reserve(RULE_BOARD_SIZE * RULE_BOARD_SIZE);
	for (int x = 0; x < RULE_BOARD_SIZE; ++x)
		for (int y = 0; y < RULE_BOARD_SIZE; ++y)
			moves.emplace_back(x, y);

	std::mt19937 rng(seed);
	std::shuffle(moves.begin(), moves.end(), rng);
	moves.resize(count);
	return moves;
}

const std::vector<Square>& quiet_midgame() {
	static const std::vector<Square> moves{
		Square(7, 7), Square(8, 8), Square(6, 7), Square(8, 7), Square(7, 6),
		Square(9, 8), Square(6, 6), Square(9, 7), Square(7, 8), Square(8, 6),
	};
	return moves;
}

const std::vector<Square>& fighting_midgame() {
	static const std::vector<Square> moves{
		Square(7, 7), Square(7, 8), Square(8, 7), Square(6, 7), Square(8, 8), Square(6, 8), Square(9, 6), Square(7, 6),
	};
	return moves;
}

const std::vector<Square>& opponent_t4h3() {
	static const std::vector<Square> moves{
		Square(3, 7), Square(4, 7), Square(0, 0), Square(5, 7), Square(2, 4),
		Square(6, 7), Square(4, 1), Square(7, 6), Square(6, 5), Square(7, 8),
	};
	return moves;
}

void play(Position& position, const std::vector<Square>& moves) {
	for (Square move : moves)
		position.make_move(move);
}

template <typename Work> std::vector<Sample> sample_work(int samples, Work&& work) {
	std::vector<Sample> result;
	result.reserve(samples);
	for (int sample = 0; sample < samples; ++sample)
		result.push_back(work());
	return result;
}

uint64_t print_metric(std::string_view name, const std::vector<Sample>& samples) {
	std::vector<double> rates;
	rates.reserve(samples.size());
	const uint64_t signature = samples.front().signature;
	const bool signaturesMatch = std::all_of(
		samples.begin(), samples.end(), [signature](const Sample& sample) { return sample.signature == signature; });
	for (const Sample& sample : samples) {
		rates.push_back(double(sample.operations) / sample.seconds);
	}

	const double medianRate = median(rates);
	std::cout << std::left << std::setw(22) << name << " median " << std::fixed << std::setprecision(2)
			  << (medianRate / 1'000'000.0) << " Mops/s"
			  << "  range " << (minimum(rates) / 1'000'000.0) << '-' << (maximum(rates) / 1'000'000.0)
			  << "  signature 0x" << std::hex << signature << std::dec << (signaturesMatch ? "" : " (sample mismatch)")
			  << '\n';
	return signature;
}

uint64_t print_timed_search_metric(std::string_view name, const std::vector<Sample>& samples, int targetMs) {
	std::vector<double> nodes;
	std::vector<double> rates;
	std::vector<double> elapsedMs;
	nodes.reserve(samples.size());
	rates.reserve(samples.size());
	elapsedMs.reserve(samples.size());

	const uint64_t signature = samples.front().signature;
	const bool signaturesMatch = std::all_of(
		samples.begin(), samples.end(), [signature](const Sample& sample) { return sample.signature == signature; });
	for (const Sample& sample : samples) {
		nodes.push_back(double(sample.operations));
		rates.push_back(double(sample.operations) / sample.seconds);
		elapsedMs.push_back(sample.seconds * 1'000.0);
	}

	std::cout << std::left << std::setw(22) << name << " median " << std::fixed << std::setprecision(0) << median(nodes)
			  << " nodes / " << targetMs << "ms"
			  << "  elapsed " << std::setprecision(1) << median(elapsedMs) << "ms"
			  << "  throughput " << std::setprecision(2) << (median(rates) / 1'000'000.0) << " Mnps"
			  << "  nodes range " << std::setprecision(0) << minimum(nodes) << '-' << maximum(nodes) << "  signature 0x"
			  << std::hex << signature << std::dec << (signaturesMatch ? "" : " (sample mismatch)") << '\n';
	return signature;
}

Sample bench_position_initialization(int scale) {
	const int iterations = 3'000 * scale;
	uint64_t signature = FNV_OFFSET;
	const auto start = std::chrono::steady_clock::now();
	for (int index = 0; index < iterations; ++index) {
		Position position(RULE_BOARD_SIZE);
		signature = mix(signature, position.st().key ^ uint64_t(position.st().valueP1));
	}
	const auto finish = std::chrono::steady_clock::now();
	benchmarkSink ^= signature;
	return {std::chrono::duration<double>(finish - start).count(), uint64_t(iterations), signature};
}

Sample bench_make_undo(int scale) {
	const std::vector<Square> sequence = shuffled_sequence(0x51A7E123U, 64);
	const int iterations = 8'000 * scale;
	Position position(RULE_BOARD_SIZE);
	uint64_t signature = FNV_OFFSET;

	const auto start = std::chrono::steady_clock::now();
	for (int iteration = 0; iteration < iterations; ++iteration) {
		for (Square move : sequence)
			position.make_move(move);
		signature = mix(signature, position.key());
		for (std::size_t index = 0; index < sequence.size(); ++index)
			position.undo();
	}
	const auto finish = std::chrono::steady_clock::now();
	benchmarkSink ^= signature;
	return {std::chrono::duration<double>(finish - start).count(), uint64_t(iterations) * sequence.size() * 2ULL,
			signature};
}

Sample bench_move_picker(int scale) {
	const int iterations = 100'000 * scale;
	Position position(RULE_BOARD_SIZE);
	play(position, quiet_midgame());
	uint64_t signature = FNV_OFFSET;
	uint64_t generated = 0;

	const auto start = std::chrono::steady_clock::now();
	for (int iteration = 0; iteration < iterations; ++iteration) {
		MovePicker picker(P_main, position, nullptr, nullptr, Square::NONE);
		for (Square move = picker.nextMove(); move != Square::NONE; move = picker.nextMove()) {
			signature = mix(signature, uint64_t(move._sq));
			++generated;
		}
	}
	const auto finish = std::chrono::steady_clock::now();
	benchmarkSink ^= signature;
	return {std::chrono::duration<double>(finish - start).count(), generated, signature};
}

Sample bench_t4h3_defence_picker(int scale) {
	const int iterations = 100'000 * scale;
	Position position(RULE_BOARD_SIZE);
	play(position, opponent_t4h3());
	uint64_t signature = FNV_OFFSET;

	const auto start = std::chrono::steady_clock::now();
	for (int iteration = 0; iteration < iterations; ++iteration) {
		MovePicker picker(P_main, position, nullptr, nullptr, Square::NONE);
		for (Square move = picker.nextMove(); move != Square::NONE; move = picker.nextMove()) {
			signature = mix(signature, uint64_t(move._sq));
		}
	}
	const auto finish = std::chrono::steady_clock::now();
	benchmarkSink ^= signature;
	return {std::chrono::duration<double>(finish - start).count(), uint64_t(iterations), signature};
}

Sample bench_tt_probe_write(int scale) {
	constexpr int keyCount = 16'384;
	const int rounds = 512 * scale;
	std::vector<Key> keys;
	keys.reserve(keyCount);
	PRNG rng(0xC0FFEE123456789ULL);
	for (int index = 0; index < keyCount; ++index)
		keys.push_back(rng.rand<Key>());

	TranspositionTable table;
	table.resize(BENCH_HASH_BYTES);
	table.clear();
	for (Key key : keys) {
		auto [hit, data, writer] = table.probe(key);
		writer.write(key, 0, false, BOUND_NONE, DEPTH_UNSEARCHED, Square::NONE, 0, table.generation());
	}

	uint64_t signature = FNV_OFFSET;
	const auto start = std::chrono::steady_clock::now();
	for (int round = 0; round < rounds; ++round) {
		for (Key key : keys) {
			auto [hit, data, writer] = table.probe(key);
			signature = mix(signature, uint64_t(hit) | (uint64_t(uint16_t(data.depth)) << 1));
			writer.write(key, Value(round), false, BOUND_LOWER, 4, Square::NONE, Value(-round), table.generation());
		}
	}
	const auto finish = std::chrono::steady_clock::now();
	benchmarkSink ^= signature;
	return {std::chrono::duration<double>(finish - start).count(), uint64_t(rounds) * keys.size(), signature};
}

class SearchBench {
	std::mutex mutex;
	Square bestMove = Square::NONE;
	Engine engine;
	bool nnueLoaded = false;

  public:
	explicit SearchBench(const std::string& nnuePath) : engine(BENCH_HASH_BYTES) {
		engine.set_on_update_no_moves([](const InfoShort&) {});
		engine.set_on_update_full([](const InfoFull&) {});
		engine.set_on_iter([](const InfoIteration&) {});
		engine.set_on_bestmove([this](const std::vector<RootMove>& rootMoves) {
			std::lock_guard lock(mutex);
			bestMove = rootMoves.empty() || rootMoves.front().pv.empty() ? Square::NONE : rootMoves.front().pv.front();
		});
		engine.set_options("Threads", 1);
		engine.set_options("timeout_turn", 0);
		if (!nnuePath.empty()) {
			std::string error;
			if (!engine.load_nnue(nnuePath, error)) {
				std::cerr << "Failed to load NNUE for bench: " << error << '\n';
				std::exit(2);
			}
			nnueLoaded = true;
		}
	}

	Sample run(int minimumSearchTimeMs, size_t batchNodesOverride) {
		const size_t batchNodes = batchNodesOverride > 0 ? batchNodesOverride : (nnueLoaded ? 20'000 : 100'000);
		engine.set_options("nodes_limit", batchNodes);
		engine.set_options("timeout_turn", 0);

		std::chrono::duration<double> activeSearchTime{};
		uint64_t nodes = 0;
		Square sampleBestMove = Square::NONE;
		bool bestMoveMatches = true;
		do {
			// Clearing happens outside the timed region: the metric is search
			// work, while each iteration remains independent and cold.
			engine.search_clear();
			{
				std::lock_guard lock(mutex);
				bestMove = Square::NONE;
			}

			const auto start = std::chrono::steady_clock::now();
			engine.go(RULE_BOARD_SIZE, fighting_midgame());
			engine.wait_for_search_finished();
			const auto finish = std::chrono::steady_clock::now();
			activeSearchTime += finish - start;
			nodes += engine.nodes_searched();

			std::lock_guard lock(mutex);
			if (sampleBestMove == Square::NONE)
				sampleBestMove = bestMove;
			else if (sampleBestMove != bestMove)
				bestMoveMatches = false;
		} while (activeSearchTime < std::chrono::milliseconds(minimumSearchTimeMs));

		const Square signatureMove = bestMoveMatches ? sampleBestMove : Square::NONE;
		const uint64_t signature = mix(FNV_OFFSET, uint64_t(signatureMove._sq));
		benchmarkSink ^= signature;
		return {activeSearchTime.count(), nodes, signature, signatureMove};
	}
};

Config parse_config(int argc, char* argv[]) {
	Config config;
	for (int index = 1; index < argc; ++index) {
		const std::string argument = argv[index];
		if (argument == "--samples" && index + 1 < argc)
			config.samples = std::max(1, std::atoi(argv[++index]));
		else if (argument == "--scale" && index + 1 < argc)
			config.scale = std::max(1, std::atoi(argv[++index]));
		else if (argument == "--search-time-ms" && index + 1 < argc)
			config.searchTimeMs = std::max(1, std::atoi(argv[++index]));
		else if (argument == "--cpu" && index + 1 < argc)
			config.cpu = std::max(0, std::atoi(argv[++index]));
		else if (argument == "--nnue" && index + 1 < argc)
			config.nnuePath = argv[++index];
		else if (argument == "--batch-nodes" && index + 1 < argc)
			config.searchBatchNodes = static_cast<size_t>(std::max(1, std::atoi(argv[++index])));
		else {
			std::cerr << "usage: momoku_bench [--samples N] [--scale N] [--search-time-ms N] [--cpu N] [--nnue PATH] "
						 "[--batch-nodes N]\n";
			std::exit(2);
		}
	}
	return config;
}

void pin_to_cpu(int cpu) {
	if (cpu < 0)
		return;

#if defined(_WIN32)
	if (cpu >= int(sizeof(DWORD_PTR) * 8)) {
		std::cerr << "CPU index " << cpu << " cannot be represented by this Windows processor group\n";
		std::exit(2);
	}
	const DWORD_PTR mask = DWORD_PTR(1) << cpu;
	if (!SetProcessAffinityMask(GetCurrentProcess(), mask)) {
		std::cerr << "Failed to pin benchmark to logical CPU " << cpu << " (Windows error " << GetLastError() << ")\n";
		std::exit(2);
	}
#elif defined(__linux__)
	cpu_set_t set;
	CPU_ZERO(&set);
	CPU_SET(cpu, &set);
	if (sched_setaffinity(0, sizeof(set), &set) != 0) {
		std::cerr << "Failed to pin benchmark to logical CPU " << cpu << '\n';
		std::exit(2);
	}
#else
	std::cerr << "--cpu is not supported on this platform\n";
	std::exit(2);
#endif
}

} // namespace

int main(int argc, char* argv[]) {
	const Config config = parse_config(argc, argv);
	pin_to_cpu(config.cpu);

	std::cout << "momoku bench v1\n";
#if defined(__clang__)
	std::cout << "compiler: clang " << __clang_version__ << '\n';
#elif defined(__GNUC__)
	std::cout << "compiler: gcc " << __VERSION__ << '\n';
#endif
	std::cout << "build: " << MOMOKU_BUILD_LABEL << '\n';
	std::cout << "config: cpu=" << config.cpu << " threads=1 hash=16MiB samples=" << config.samples
			  << " scale=" << config.scale << " search_time_ms=" << config.searchTimeMs << '\n';

	// One warm-up of each non-search microbenchmark stabilizes code pages and
	// allocator state. Search warm-up is intentionally omitted: every measured
	// search starts from cleared TT/history state.
	bench_position_initialization(1);
	bench_make_undo(1);
	bench_move_picker(1);
	bench_t4h3_defence_picker(1);
	bench_tt_probe_write(1);

	const auto positionInitSamples =
		sample_work(config.samples, [&] { return bench_position_initialization(config.scale); });
	const auto makeUndoSamples = sample_work(config.samples, [&] { return bench_make_undo(config.scale); });
	const auto movePickerSamples = sample_work(config.samples, [&] { return bench_move_picker(config.scale); });
	const auto t4h3DefenceSamples =
		sample_work(config.samples, [&] { return bench_t4h3_defence_picker(config.scale); });
	const auto ttSamples = sample_work(config.samples, [&] { return bench_tt_probe_write(config.scale); });

	uint64_t suiteSignature = FNV_OFFSET;
	suiteSignature = mix(suiteSignature, print_metric("position_init", positionInitSamples));
	suiteSignature = mix(suiteSignature, print_metric("make_undo", makeUndoSamples));
	suiteSignature = mix(suiteSignature, print_metric("move_picker", movePickerSamples));
	suiteSignature = mix(suiteSignature, print_metric("t4h3_defence_picker", t4h3DefenceSamples));
	suiteSignature = mix(suiteSignature, print_metric("tt_probe_write", ttSamples));

	SearchBench searchBench(config.nnuePath);
	const auto searchSamples =
		sample_work(config.samples, [&] { return searchBench.run(config.searchTimeMs, config.searchBatchNodes); });
	const uint64_t searchSignature = print_timed_search_metric("timed_cold_search", searchSamples, config.searchTimeMs);
	suiteSignature = mix(suiteSignature, searchSignature);
	const Square searchBestMove = searchSamples.front().bestMove;
	const bool searchBestMoveMatches =
		std::all_of(searchSamples.begin(), searchSamples.end(),
					[searchBestMove](const Sample& sample) { return sample.bestMove == searchBestMove; });

	std::cout << "sink: 0x" << std::hex << benchmarkSink << std::dec << '\n';
	std::cout << "search_bestmove: " << searchBestMove.gomocupMove()
			  << (searchBestMoveMatches ? "" : " (sample mismatch)") << '\n';
	std::cout << "bench_signature: 0x" << std::hex << suiteSignature << std::dec << '\n';
	std::cout << "search_signature: 0x" << std::hex << searchSignature << std::dec << '\n';
	return 0;
}
