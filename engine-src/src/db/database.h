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

#ifndef DATABASE_H
#define DATABASE_H

#include "common.h"
#include "rule.h"

#include <array>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <map>
#include <memory>
#include <mutex>
#if !(defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__))
#include <shared_mutex>
#endif
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class Position;

namespace Database {

// YXDB Trust Model & Integration Contract (matching Rapfi's search/ab/search.cpp):
// - Storage, serialization, and protocol layers strictly validate file framing (LZ4),
//   key invariants (rule, board bounds, duplicate coordinates, pass counts), thread-safe
//   cache invalidation, and harness anti-cheating guardrails.
// - Within search, loaded YXDB records are trusted authoritative evaluations and labels
//   (analogous to NNUE weights or endgame tablebases): search enforces board-level terminal
//   rules (immediate 5-in-a-row / full-board draw) and partial-block write guards, but does
//   not run adversarial contradiction recovery against logically self-contradictory databases
//   (e.g. a parent marked LABEL_WIN whose replies are all LABEL_BLOCKMOVE or blunder a forced
//   counter-mate, or manual LABEL_NONE records populated with mate-magnitude scores).
// - Matching Rapfi, non-local / off-candidate DB moves (e.g. Swap1 & empty-board openings)
//   are expanded at the root (`Engine::go()` / `Worker::start_searching()`), while interior
//   nodes strictly search MovePicker's compact/wide candidates and propagate `-VALUE_BLOCKED`
//   when all generated candidates are marked LABEL_BLOCKMOVE.

/// YXDB rule identifier (binary-compatible with Yixin / Rapfi).
enum class Rule : uint8_t {
	FREESTYLE = 0,
	STANDARD = 1,
	RENJU = 2,
	RULE_NB = 3,
};

static_assert(static_cast<uint8_t>(Rule::FREESTYLE) == static_cast<uint8_t>(::Rule::Freestyle),
			  "YXDB Freestyle rule code must match engine Rule::Freestyle");
static_assert(static_cast<uint8_t>(Rule::STANDARD) == static_cast<uint8_t>(::Rule::Standard),
			  "YXDB Standard rule code must match engine Rule::Standard");
static_assert(static_cast<uint8_t>(Rule::RENJU) == static_cast<uint8_t>(::Rule::Renju),
			  "YXDB Renju rule code must match engine Rule::Renju");

constexpr Rule from_rule(::Rule rule) noexcept {
	switch (rule) {
	case ::Rule::Freestyle:
		return Rule::FREESTYLE;
	case ::Rule::Standard:
		return Rule::STANDARD;
	case ::Rule::Renju:
		return Rule::RENJU;
	}
	return Rule::FREESTYLE;
}

/// One-byte node tag attached to a position record in YXDB.
/// Note Yixin/Rapfi convention: WIN/LOSE labels describe the move that LED to this
/// position (i.e., opponent of sideToMove), whereas `value` is from sideToMove's
/// perspective.
enum DBLabel : int8_t {
	LABEL_NULL = 0,
	LABEL_NONE = -1,
	LABEL_FORCEMOVE = '!',
	LABEL_WIN = 'w',
	LABEL_LOSE = 'l',
	LABEL_DRAW = 'd',
	LABEL_BLOCKMOVE = 'x',
};

constexpr int DB_VALUE_MATE = 30000;
constexpr int DB_VALUE_MATE_IN_MAX_PLY = 29500;
constexpr int DB_MAX_BOARD_SIZE = 22;
constexpr size_t DB_MAX_TEXT_BYTES = 65530;

inline DBLabel normalize_label(DBLabel label) {
	if (label == LABEL_NULL || label == LABEL_NONE)
		return label;
	return static_cast<DBLabel>(std::tolower(static_cast<unsigned char>(label)));
}

inline bool label_equals(DBLabel lhs, DBLabel rhs) {
	return normalize_label(lhs) == normalize_label(rhs);
}

inline bool is_determined_label(DBLabel label) {
	const DBLabel norm = normalize_label(label);
	return norm == LABEL_WIN || norm == LABEL_LOSE || norm == LABEL_DRAW;
}

using DBValue = int16_t;
using DBDepthBound = int16_t;

enum DBRecordMask : uint8_t {
	RECORD_MASK_NONE = 0x0,
	RECORD_MASK_LABEL = 0x1,
	RECORD_MASK_VALUE = 0x2,
	RECORD_MASK_DEPTHBOUND = 0x4,
	RECORD_MASK_TEXT = 0x8,
	RECORD_MASK_LVDB = RECORD_MASK_LABEL | RECORD_MASK_VALUE | RECORD_MASK_DEPTHBOUND,
	RECORD_MASK_ALL = RECORD_MASK_LVDB | RECORD_MASK_TEXT,
};

struct DBSearchRecord {
	DBLabel label = LABEL_NULL;
	DBValue value = 0;
	DBDepthBound depthbound = 0;

	int depth() const {
		return int(depthbound) >> 2;
	}
	Bound bound() const {
		return static_cast<Bound>(int(depthbound) & 0b11);
	}
	bool is_null() const {
		return label == LABEL_NULL;
	}
};

struct DBRecord {
	DBLabel label = LABEL_NULL;
	DBValue value = 0;
	DBDepthBound depthbound = 0;
	std::string text;

	int depth() const {
		return int(depthbound) >> 2;
	}
	Bound bound() const {
		return static_cast<Bound>(int(depthbound) & 0b11);
	}
	DBDepthBound set_depth_bound(int fullPlyDepth, Bound b) {
		const int clampedDepth = std::clamp(fullPlyDepth, 0, 8191);
		depthbound = static_cast<int16_t>((clampedDepth << 2) | (static_cast<int>(b) & 0b11));
		return depthbound;
	}
	bool is_null() const {
		return label == LABEL_NULL;
	}
	void update(const DBRecord& rhs, DBRecordMask mask) {
		if (mask & RECORD_MASK_LABEL)
			label = rhs.label;
		if (mask & RECORD_MASK_VALUE)
			value = rhs.value;
		if (mask & RECORD_MASK_DEPTHBOUND)
			depthbound = rhs.depthbound;
		if (mask & RECORD_MASK_TEXT) {
			text = rhs.text;
			if (label == LABEL_NULL && !text.empty())
				label = LABEL_NONE;
		}
	}
};

/// Convert between Momoku search Value (VALUE_MATE=32000, root-relative mate distance)
/// and YXDB DBValue (DB_VALUE_MATE=30000, node-relative mate distance).
DBValue value_to_db(Value v, int ply);
Value value_from_db(DBValue dbv, int ply);

/// Convert between Momoku half-ply search Depth and YXDB full-ply depth.
constexpr int depth_to_db_ply(Depth halfPlyDepth) {
	return halfPlyDepth > 0 ? int(halfPlyDepth) / 2 : 0;
}
constexpr Depth db_ply_to_depth(int fullPlyDepth) {
	return fullPlyDepth > 0 ? Depth(fullPlyDepth * 2) : Depth(0);
}

enum class OverwriteRule : uint8_t {
	Disabled = 0,
	Always = 1,
	BetterLabel = 2,
	BetterValue = 3,
	BetterDepthBound = 4,
	BetterValueDepthBound = 5,
};

bool check_overwrite(const DBRecord& oldRecord, const DBRecord& newRecord, OverwriteRule rule, int exactBias = 3,
					 int depthBoundBias = 1);

struct StonePos {
	int8_t x = 0;
	int8_t y = 0;

	bool operator==(const StonePos& rhs) const {
		return x == rhs.x && y == rhs.y;
	}
	bool operator<(const StonePos& rhs) const {
		return x != rhs.x ? x < rhs.x : y < rhs.y;
	}
};

/// Canonical D4-invariant position key binary-compatible with Yixin / Rapfi YXDB.
struct DBKey {
	Rule rule = Rule::FREESTYLE;
	int8_t boardWidth = RULE_BOARD_SIZE;
	int8_t boardHeight = RULE_BOARD_SIZE;
	Piece sideToMove = P1;
	uint16_t numBlackStones = 0;
	uint16_t numWhiteStones = 0;
	std::vector<StonePos> stones;

	size_t num_stones() const {
		return size_t(numBlackStones) + size_t(numWhiteStones);
	}
	bool operator<(const DBKey& rhs) const;
	bool operator==(const DBKey& rhs) const;
};

/// Normalize `key` to its lexicographically smallest D4-symmetric representation.
void to_smallest_key(DBKey& key);

/// Construct a canonical D4-invariant DBKey from a Momoku Position (defaults to `from_rule(pos.rule())`).
DBKey construct_key(const Position& pos);
DBKey construct_key(const Position& pos, Rule rule);

/// Build a canonical child DBKey by adding `sq` for `pos.side_to_move()` without mutating `pos`.
DBKey construct_child_key(const DBKey& rawParent, Square sq);

/// Construct a non-canonical raw key from `pos` (for fast batched child queries).
DBKey construct_raw_key(const Position& pos);
DBKey construct_raw_key(const Position& pos, Rule rule);

struct SearchConfig {
	bool readonly = true;
	int queryPly = 3;
	int queryPvIterPerPly = 2;
	int queryNonPvIterPerPly = 4;
	int bookMinDepth = 0; // Min full-ply exact DB depth for instant root book move (0 = Rapfi search-driven mode)
	int writePly = 2;
	int writeMinDepth = 12; // Momoku half-ply (12 half-ply = 6 full ply)
	int writeValueRange = 1500;
	int mateWritePly = 4;
	int mateWriteMinStep = 5;
	bool mandatoryParentWrite = true;
	OverwriteRule overwriteRule = OverwriteRule::BetterValueDepthBound;
};

/// Convert between UTF-8 protocol strings and native filesystem paths (avoiding ACP mojibake on Windows).
std::filesystem::path path_from_utf8(std::string_view utf8);
std::string path_to_utf8(const std::filesystem::path& path);

/// Thread-safe Yixin/Rapfi-compatible `.db` (YXDB) storage supporting both raw and LZ4 frame formats.
class YXDBStorage {
	struct DiskBaseline {
		bool existed = false;
		uint64_t size = 0;
		uint64_t hashLo = 0;
		uint64_t hashHi = 0;

		bool operator==(const DiskBaseline& rhs) const {
			return existed == rhs.existed && size == rhs.size && hashLo == rhs.hashLo && hashHi == rhs.hashHi;
		}
		bool operator!=(const DiskBaseline& rhs) const {
			return !(*this == rhs);
		}
	};

	friend class DBClient;
	std::filesystem::path filePath;
	bool compressedSave = true;
	int numBackups = 1;
	bool dirty = false;
	DiskBaseline diskBaseline{};
	std::atomic<uint16_t> maxStones{0};
	std::array<std::atomic<uint16_t>, static_cast<size_t>(Rule::RULE_NB)> maxStonesByRule{};
	std::atomic<uint64_t> version{0};
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
	mutable std::mutex mutex;
	using SharedLock = std::unique_lock<std::mutex>;
	using UniqueLock = std::unique_lock<std::mutex>;
#else
	mutable std::shared_mutex mutex;
	using SharedLock = std::shared_lock<std::shared_mutex>;
	using UniqueLock = std::unique_lock<std::shared_mutex>;
#endif
	std::map<DBKey, DBRecord> recordsMap;

	void update_max_stones(Rule rule, uint16_t keyStones);
	std::map<DBKey, DBRecord>::const_iterator find_canonical_locked(const DBKey& key) const;
	bool get_canonical(const DBKey& canonicalKey, DBRecord& record, DBRecordMask mask = RECORD_MASK_ALL) const;
	bool get_canonical_versioned(const DBKey& canonicalKey, DBRecord& record, DBRecordMask mask,
								 uint64_t& outVersion) const;
	bool load_stream(std::istream& is, bool ignoreCorrupted, std::string& error);
	bool save_stream(std::ostream& os, std::string& error) const;

  public:
	YXDBStorage() = default;

	bool open(const std::filesystem::path& path, bool compress, int backups, bool ignoreCorrupted, std::string& error);
	bool flush(std::string& error);

	bool get(const DBKey& key, DBRecord& record, DBRecordMask mask = RECORD_MASK_ALL) const;
	bool get_child(const DBKey& rawParent, Square sq, DBRecord& record, DBRecordMask mask = RECORD_MASK_ALL) const;

	/// Pre-validated raw parent key for repeated child lookups without re-validating rawParent.
	class ParentQueryContext {
		DBKey rawParent;
		bool valid = false;
		friend class YXDBStorage;

	  public:
		bool is_valid() const {
			return valid;
		}
	};
	ParentQueryContext make_parent_context(const DBKey& rawParent) const;
	bool get_child(const ParentQueryContext& parent, Square sq, DBRecord& record,
				   DBRecordMask mask = RECORD_MASK_ALL) const;
	bool get_versioned(const DBKey& key, DBRecord& record, DBRecordMask mask, uint64_t& outVersion) const;
	void set(const DBKey& key, const DBRecord& record, DBRecordMask mask = RECORD_MASK_ALL);
	bool save_with_rule(const DBKey& key, const DBRecord& record, OverwriteRule rule,
						DBRecordMask mask = RECORD_MASK_LVDB);
	bool del(const DBKey& key);

	size_t size() const;
	uint16_t max_stones() const {
		return maxStones.load(std::memory_order_relaxed);
	}
	uint16_t max_stones(Rule rule) const {
		const size_t idx = static_cast<size_t>(rule);
		return idx < maxStonesByRule.size() ? maxStonesByRule[idx].load(std::memory_order_relaxed) : 0;
	}
	uint64_t storage_version() const {
		return version.load(std::memory_order_acquire);
	}
	bool is_dirty() const;
	bool is_compressed() const;
	void set_compressed(bool compress);
	void set_backups(int backups);
	std::filesystem::path path() const;

	/// Thread-safe read-only snapshot of all records (sorted by canonical DBKey).
	std::vector<std::pair<DBKey, DBRecord>> snapshot() const;
	/// Batch erase of canonical keys; returns number of records removed.
	size_t erase_keys(const std::vector<DBKey>& keys);
};

/// Per-worker thread-local cache wrapper over a shared YXDBStorage.
class DBClient {
	static constexpr size_t CACHE_SIZE = 32768;
	struct CacheSlot {
		Key zobrist = 0;
		DBLabel label = LABEL_NULL;
		uint8_t state = 0; // 0 = empty, 1 = miss, 2 = hit
		DBValue value = 0;
		DBDepthBound depthbound = 0;
	};

	YXDBStorage* storage = nullptr;
	uint64_t cachedVersion = 0;
	std::vector<CacheSlot> cache;

  public:
	explicit DBClient(YXDBStorage* s = nullptr) {
		attach(s);
	}

	void attach(YXDBStorage* s) {
		storage = s;
		if (storage) {
			if (cache.size() != CACHE_SIZE)
				cache.assign(CACHE_SIZE, CacheSlot{});
			else
				clear_cache();
			cachedVersion = storage->storage_version();
		} else {
			cache.clear();
			cache.shrink_to_fit();
			cachedVersion = 0;
		}
	}
	YXDBStorage* get_storage() const {
		return storage;
	}
	bool attached() const {
		return storage != nullptr;
	}
	void clear_cache() {
		for (auto& slot : cache)
			slot.state = 0;
	}

	bool query(const Position& pos, DBRecord& out);
	bool query(const Position& pos, DBRecord& out, Rule rule);
	bool query_search(const Position& pos, DBSearchRecord& out);
	bool query_search(const Position& pos, DBSearchRecord& out, Rule rule);
	std::vector<std::pair<Square, DBRecord>> query_children(const Position& pos,
															DBRecordMask mask = RECORD_MASK_LVDB) const;
	std::vector<std::pair<Square, DBRecord>> query_children(const Position& pos, Rule rule,
															DBRecordMask mask = RECORD_MASK_LVDB) const;
	bool save(const Position& pos, const DBRecord& record, OverwriteRule owRule, DBRecordMask mask = RECORD_MASK_LVDB);
	bool save(const Position& pos, const DBRecord& record, OverwriteRule owRule, Rule rule,
			  DBRecordMask mask = RECORD_MASK_LVDB);
};

std::string format_label(DBLabel label);
bool parse_label(std::string_view token, DBLabel& out);
std::string format_bound(Bound bound);
bool parse_bound(std::string_view token, Bound& out);

// ---- YX*DATABASE* protocol helpers (Meter 4.64 / Rapfi compatible) ----

/// Convert between console ANSI (CP_ACP) byte strings and UTF-8.
std::string acp_to_utf8(std::string_view text);
std::string utf8_to_acp(std::string_view utf8);

/// Extract plain UTF-8 comment from a YXDB raw text field (skips @BTXT@ segment, \b -> '\n').
std::string record_comment(const std::string& rawText);
/// Replace comment portion of a YXDB raw text field, preserving the @BTXT@ segment.
void record_set_comment(std::string& rawText, std::string_view commentUtf8);

/// Return all board text pairs stored in the @BTXT@ segment (canonical coordinates -> UTF-8 text).
std::vector<std::pair<StonePos, std::string>> record_board_texts(const std::string& rawText);
/// Insert/replace (or clear when empty) one canonical board text slot in a YXDB raw text field.
void record_set_board_text(std::string& rawText, int cx, int cy, std::string_view textUtf8);
void record_clear_board_texts(std::string& rawText);

/// Map a board coordinate (x, y) to its canonical board-text slot in canonicalParentKey,
/// given rawParentKey before canonicalization (Meter CanonicalPosMapper).
StonePos canonical_pos_for_point(const DBKey& rawParentKey, const DBKey& canonicalParentKey, int x, int y);

/// Meter DBRecord::displayLabel() string ("w*", "l12", "45%", etc.).
std::string display_label(const DBRecord& record);
/// Meter DBKey text serialization used by CSV export.
std::string format_db_key(const DBKey& key);

/// Export records as Meter-compatible CSV. When filterCurrentRule is true, only records
/// matching `rule` and `boardSize` are exported.
void export_csv(const YXDBStorage& storage, std::ostream& out, Rule rule, bool filterCurrentRule, int boardSize);
/// Merge all records of `src` into `dst` using overwrite rule and board-text/comment union.
size_t merge_storage(YXDBStorage& dst, const YXDBStorage& src, OverwriteRule owRule);
/// Copy reachable subtree from `startPos` (and path from root to it) from `src` into `dst`.
size_t split_storage(const YXDBStorage& src, YXDBStorage& dst, const Position& startPos, Rule rule);
/// Import Renlib `.lib` game tree into `dst`.
size_t import_lib(YXDBStorage& dst, std::istream& in, Rule rule, int boardSize);
/// Export Renlib `.lib` game tree reachable from `startPos` from `src`.
size_t export_lib(const YXDBStorage& src, std::ostream& out, const Position& startPos, Rule rule);

} // namespace Database

#endif // DATABASE_H
