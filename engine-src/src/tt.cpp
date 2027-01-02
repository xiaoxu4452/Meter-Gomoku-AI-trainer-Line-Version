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

#include "tt.h"
#include "misc.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace {

constexpr int TT_BUCKET_ENTRIES = 5;
constexpr int TT_MOVE_BITS = 10;
constexpr uint16_t TT_MOVE_MASK = (1U << TT_MOVE_BITS) - 1;
constexpr int TT_BOUND_SHIFT = 13;
constexpr int TT_PV_SHIFT = 15;

// Pack 10-bit uniform 1/8-ply (0.25 half-ply) depth + 6-bit generation into 16 bits,
// leaving flagsMove bits 0..12 (13 bits) completely untouched for future larger boards:
//   depthCode 0       : empty slot
//   depthCode 1       : DEPTH_UNSEARCHED (-2.0 half-plies)
//   depthCode 2       : DEPTH_QS (0.0 half-plies)
//   depthCode 3..1023 : (code - 2) * 0.25f half-plies -> [0.25 .. 255.25] half-plies (127.625 full plies)
// Fits MAX_PLY - 1 (249 half-plies, DB exact labels) losslessly with zero piecewise branching.
constexpr int TT_DEPTH_BITS = 10;
constexpr uint16_t TT_DEPTH_MASK = (1U << TT_DEPTH_BITS) - 1; // 1023
constexpr int TT_GEN_SHIFT = 10;
constexpr uint8_t TT_GEN_MASK = (1U << (16 - TT_DEPTH_BITS)) - 1; // 63 (64 generations)
constexpr uint16_t TT_CODE_UNSEARCHED = 1;
constexpr uint16_t TT_CODE_QS = 2;

static_assert(TT_CODE_QS + (MAX_PLY - 1) * 4 <= TT_DEPTH_MASK,
			  "10-bit uniform 1/8-ply TT depth must losslessly encode up to MAX_PLY - 1");

inline uint16_t encode_tt_depth(SearchDepth d) {
	if (d < 0.0f)
		return TT_CODE_UNSEARCHED;
	if (d < 0.25f)
		return TT_CODE_QS;
	const int q = int(TT_CODE_QS) + static_cast<int>(std::floor(d * 4.0f));
	return static_cast<uint16_t>(std::min<int>(TT_DEPTH_MASK, q));
}

inline SearchDepth decode_tt_depth(uint16_t code) {
	if (code == 0)
		return static_cast<SearchDepth>(DEPTH_ENTRY_OFFSET);
	if (code == TT_CODE_UNSEARCHED)
		return static_cast<SearchDepth>(DEPTH_UNSEARCHED);
	return static_cast<SearchDepth>(int(code) - int(TT_CODE_QS)) * 0.25f;
}

union TTEntryPayload {
	struct Fields {
		int16_t value;
		int16_t eval;
		uint16_t flagsMove;
		uint16_t depthGen;
	} fields;
	uint32_t words[2];
};

static_assert(sizeof(TTEntryPayload) == 8, "TT payload must use eight bytes");

struct TTEntrySnapshot {
	uint32_t key32 = 0;
	TTEntryPayload payload{};

	uint32_t key() const {
		return key32 ^ payload.words[0] ^ payload.words[1];
	}
	uint16_t depth_code() const {
		return payload.fields.depthGen & TT_DEPTH_MASK;
	}
	bool occupied() const {
		return depth_code() != 0;
	}
	SearchDepth depth() const {
		return decode_tt_depth(depth_code());
	}
	uint8_t generation() const {
		return static_cast<uint8_t>((payload.fields.depthGen >> TT_GEN_SHIFT) & TT_GEN_MASK);
	}
	uint8_t age(uint8_t currentGeneration) const {
		return static_cast<uint8_t>((currentGeneration - generation()) & TT_GEN_MASK);
	}
	int replacement_score(uint8_t currentGeneration) const {
		const uint16_t code = depth_code();
		if (code == 0)
			return std::numeric_limits<int>::min();
		// Preserve exact baseline 2-half-ply (8-unit) gap between DEPTH_QS (code 2) and DEPTH_UNSEARCHED (-6).
		const int depthScore = (code == TT_CODE_UNSEARCHED) ? -6 : int(code);
		return depthScore - int(age(currentGeneration)) * 4;
	}
	Square move() const {
		return Square(int(payload.fields.flagsMove & TT_MOVE_MASK));
	}
	Bound bound() const {
		return Bound((payload.fields.flagsMove >> TT_BOUND_SHIFT) & 0x3);
	}
	bool is_pv() const {
		return bool(payload.fields.flagsMove >> TT_PV_SHIFT);
	}
	TTData read() const {
		return TTData{move(), Value(payload.fields.value), Value(payload.fields.eval), depth(), bound(), is_pv()};
	}
};

} // namespace

// A TT entry uses a 32-bit checksum of its complete payload rather than a
// short partial key. Each 32-bit word is accessed through relaxed atomics so
// concurrent Lazy SMP reads/writes are free of C++ data races; a torn read
// fails the XOR checksum with overwhelming probability and is treated as a miss.
struct TTEntry {
  private:
	friend class TranspositionTable;
	friend struct TTWriter;

	std::atomic<uint32_t> key32{0};
	std::atomic<uint32_t> word0{0};
	std::atomic<uint32_t> word1{0};

	TTEntrySnapshot load() const {
		TTEntrySnapshot snap;
		snap.key32 = key32.load(std::memory_order_relaxed);
		snap.payload.words[0] = word0.load(std::memory_order_relaxed);
		snap.payload.words[1] = word1.load(std::memory_order_relaxed);
		return snap;
	}

	void store(const TTEntrySnapshot& snap) {
		key32.store(snap.key32, std::memory_order_relaxed);
		word0.store(snap.payload.words[0], std::memory_order_relaxed);
		word1.store(snap.payload.words[1], std::memory_order_relaxed);
	}

  public:
	void save(Key key, Value value, bool pv, Bound bound, SearchDepth depth, Square move, Value eval,
			  uint8_t generation);
};

static_assert(std::atomic<uint32_t>::is_always_lock_free, "TTEntry requires lock-free 32-bit atomics");
static_assert(sizeof(TTEntry) == 12, "TT entry must use twelve bytes");

struct TTBucket {
	TTEntry entry[TT_BUCKET_ENTRIES];
	char padding[4];
};

static_assert(sizeof(TTBucket) == 64, "TT bucket must occupy one cache line");

void TTEntry::save(Key key, Value value, bool pv, Bound bound, SearchDepth depth, Square move, Value eval,
				   uint8_t generation) {

	const TTEntrySnapshot previous = load();
	const uint32_t newKey = uint32_t(key);
	const bool sameKey = previous.occupied() && previous.key() == newKey;

	// Keep a substantially deeper non-exact entry for the same position,
	// updating only its move if a new non-empty move was discovered.
	if (bound != BOUND_EXACT && sameKey && depth + 2.0f < previous.depth()) {
		if (move != Square::NONE && move != previous.move()) {
			assert(move._sq >= 0 && move._sq <= TT_MOVE_MASK);
			TTEntrySnapshot updated = previous;
			updated.payload.fields.flagsMove = (updated.payload.fields.flagsMove & ~TT_MOVE_MASK) | uint16_t(move._sq);
			updated.key32 = newKey ^ updated.payload.words[0] ^ updated.payload.words[1];
			store(updated);
		}
		return;
	}

	if (move == Square::NONE && sameKey)
		move = previous.move();

	const uint16_t encodedDepth = encode_tt_depth(depth);
	assert(encodedDepth != 0);
	assert(move._sq >= 0 && move._sq <= TT_MOVE_MASK);
	assert(value >= -VALUE_INFINITE && value <= VALUE_NONE);
	assert(eval >= -VALUE_INFINITE && eval <= VALUE_NONE);

	TTEntrySnapshot replacement{};
	replacement.payload.fields.value = int16_t(value);
	replacement.payload.fields.eval = int16_t(eval);
	replacement.payload.fields.flagsMove =
		uint16_t(move._sq) | uint16_t(bound) << TT_BOUND_SHIFT | uint16_t(pv) << TT_PV_SHIFT;
	replacement.payload.fields.depthGen = encodedDepth | (uint16_t(generation & TT_GEN_MASK) << TT_GEN_SHIFT);
	replacement.key32 = newKey ^ replacement.payload.words[0] ^ replacement.payload.words[1];

	store(replacement);
}

TTWriter::TTWriter(TTEntry* entry) : entry(entry) {}

void TTWriter::write(Key key, Value value, bool pv, Bound bound, SearchDepth depth, Square move, Value eval,
					 uint8_t generation) {
	entry->save(key, value, pv, bound, depth, move, eval, generation);
}

void TranspositionTable::resize(size_t bytes) {

	const size_t requestedBuckets = std::max<size_t>(bytes / sizeof(TTBucket), 1);
	if (table && requestedBuckets == bucketCount)
		return;

	aligned_large_pages_free(table);
	table = nullptr;
	bucketCount = 0;

	for (size_t candidateBuckets = requestedBuckets; candidateBuckets; candidateBuckets /= 2) {
		const size_t allocationSize = candidateBuckets * sizeof(TTBucket);
		table = static_cast<TTBucket*>(aligned_large_pages_alloc(allocationSize));
		if (table) {
			bucketCount = candidateBuckets;
			break;
		}
	}

	if (!table) {
		std::cerr << "Failed to allocate a transposition table for " << bytes << " bytes." << std::endl;
		std::exit(EXIT_FAILURE);
	}

	clear();
}

void TranspositionTable::clear() {
	generation8.store(0, std::memory_order_relaxed);
	if (table && bucketCount)
		std::memset(static_cast<void*>(table), 0, bucketCount * sizeof(TTBucket));
}

int TranspositionTable::hashfull(int maxAge) const {

	if (!table || !bucketCount)
		return 0;

	const uint8_t currentGen = generation();
	const size_t sampleBuckets = std::min<size_t>(1'000, bucketCount);
	size_t occupied = 0;
	for (size_t index = 0; index < sampleBuckets; ++index) {
		for (int slot = 0; slot < TT_BUCKET_ENTRIES; ++slot) {
			const TTEntrySnapshot entry = table[index].entry[slot].load();
			occupied += entry.occupied() && entry.age(currentGen) <= maxAge;
		}
	}

	return int(occupied * 1000 / (sampleBuckets * TT_BUCKET_ENTRIES));
}

size_t TranspositionTable::size_bytes() const {
	return bucketCount * sizeof(TTBucket);
}

void TranspositionTable::new_search() {
	generation8.fetch_add(1, std::memory_order_relaxed);
}

uint8_t TranspositionTable::generation() const {
	return static_cast<uint8_t>(generation8.load(std::memory_order_relaxed) & TT_GEN_MASK);
}

std::tuple<bool, TTData, TTWriter> TranspositionTable::probe(Key key) const {

	const uint8_t currentGen = generation();
	TTEntry* const entries = first_entry(key);
	const uint32_t key32 = uint32_t(key);
	TTEntry* replacement = &entries[0];
	int replacementScore = std::numeric_limits<int>::max();

	for (int slot = 0; slot < TT_BUCKET_ENTRIES; ++slot) {
		const TTEntrySnapshot snapshot = entries[slot].load();
		if (snapshot.occupied() && snapshot.key() == key32) {
			// Skip writing back when the entry already belongs to the current
			// generation; this avoids dirtying shared cache lines on hot TT hits.
			if (snapshot.generation() != currentGen) {
				TTEntrySnapshot refreshed = snapshot;
				refreshed.payload.fields.depthGen = snapshot.depth_code() | (uint16_t(currentGen) << TT_GEN_SHIFT);
				refreshed.key32 = key32 ^ refreshed.payload.words[0] ^ refreshed.payload.words[1];
				entries[slot].store(refreshed);
			}
			return {true, snapshot.read(), TTWriter(&entries[slot])};
		}

		const int score = snapshot.replacement_score(currentGen);
		if (score < replacementScore) {
			replacement = &entries[slot];
			replacementScore = score;
		}
	}

	return {
		false,
		TTData{Square::NONE, VALUE_NONE, VALUE_NONE, static_cast<SearchDepth>(DEPTH_ENTRY_OFFSET), BOUND_NONE, false},
		TTWriter(replacement)};
}

std::pair<bool, TTData> TranspositionTable::probe_readonly(Key key) const {
	const TTEntry* const entries = first_entry(key);
	const uint32_t key32 = uint32_t(key);
	for (int slot = 0; slot < TT_BUCKET_ENTRIES; ++slot) {
		const TTEntrySnapshot snapshot = entries[slot].load();
		if (snapshot.occupied() && snapshot.key() == key32)
			return {true, snapshot.read()};
	}
	return {false, TTData{Square::NONE, VALUE_NONE, VALUE_NONE, static_cast<SearchDepth>(DEPTH_ENTRY_OFFSET),
						  BOUND_NONE, false}};
}

TTEntry* TranspositionTable::first_entry(Key key) const {
	return table[mulhi64(key, bucketCount)].entry;
}
