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

#ifndef TT
#define TT

#include "common.h"
#include "threads.h"

#include <atomic>
#include <utility>

struct TTEntry;
struct TTBucket;

struct TTData {
	Square move;
	Value value, eval;
	SearchDepth depth;
	Bound bound;
	bool is_pv;

	TTData() = delete;
	TTData(Square move, Value value, Value eval, SearchDepth depth, Bound bound, bool isPv)
		: move(move), value(value), eval(eval), depth(depth), bound(bound), is_pv(isPv) {}
};

struct TTWriter {
  public:
	void write(Key key, Value value, bool pv, Bound bound, SearchDepth depth, Square move, Value eval,
			   uint8_t generation);

  private:
	friend class TranspositionTable;
	TTEntry* entry;
	explicit TTWriter(TTEntry* entry);
};

class TranspositionTable {
	TTBucket* table = nullptr;
	size_t bucketCount = 0;
	std::atomic<uint8_t> generation8{0};

	TTEntry* first_entry(Key key) const;

  public:
	~TranspositionTable() {
		aligned_large_pages_free(table);
	}

	void resize(size_t bytes);
	void clear();
	int hashfull(int maxAge = 0) const;
	size_t size_bytes() const;

	void new_search();
	uint8_t generation() const;
	std::tuple<bool, TTData, TTWriter> probe(Key key) const;
	std::pair<bool, TTData> probe_readonly(Key key) const;
	// Prefetch child TT bucket ahead of make_move (NFC latency hiding).
	void prefetch(Key key) const {
#if defined(__GNUC__) || defined(__clang__)
		__builtin_prefetch(first_entry(key));
#endif
	}
};

#endif
