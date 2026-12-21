/*
 *  Rapfi, a Gomoku/Renju playing engine supporting piskvork protocol.
 *  Copyright (C) 2022  Rapfi developers
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "hashtable.h"

#include "../core/compressor.h"
#include "../core/iohelper.h"
#include "../core/platform.h"
#include "../core/utils.h"
#include "searchthread.h"

#include <cassert>
#include <cstring>  // For std::memset
#include <vector>
#ifdef MULTI_THREADING
    #include <thread>
#endif

// Version 002: lock-free atomic access with a checksum that excludes the generation byte.
// (Version 001 dumps embedded the generation in key32 and are intentionally rejected.)
static const char HashDumpMagicString[32] = "RAPFI HASH DUMP VER 002";

namespace Search {

#ifdef GB_YBWC_ROOT
thread_local bool ttStoreSuppressed = false;
#endif

static constexpr int CACHE_LINE_SIZE    = 64;
static constexpr int ENTRIES_PER_BUCKET = 5;

// Relaxed/acquire-release primitives on plain uint32_t storage.  Keeping the fields as
// plain 32-bit words preserves the exact 12-byte on-disk bucket layout (and avoids
// non-trivial std::atomic construction inside the large-page allocation), while the
// compiler builtins give true lock-free, data-race-free access on every thread.
static inline uint32_t atomicLoadRelaxed(const uint32_t *p)
{
    return __atomic_load_n(p, __ATOMIC_RELAXED);
}

static inline uint32_t atomicLoadAcquire(const uint32_t *p)
{
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

static inline void atomicStoreRelaxed(uint32_t *p, uint32_t v)
{
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
}

static inline void atomicStoreRelease(uint32_t *p, uint32_t v)
{
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
}

/// TTEntry struct is a single entry in the transposition table.
/// To achieve the maximum space efficiency, each TTEntry struct
/// is compactly stored, using 12 bytes:
///     key32        32 bit     (low32(zobrist) xor data0 xor (data1 & 0x00ffffff))
///     value        16 bit     (value of search)
///     eval         16 bit     (value of static evaluation)
///     pvNode        1 bit     (is this node pv)
///     bound         2 bit     (the bound of search value)
///     best         13 bit     (best move only uses the lower 10 bits)
///     depth         8 bit     (depth in the search)
///     generation    8 bit     (used to find a best replacement entry)
///
/// The generation byte is deliberately NOT part of the key32 checksum: refreshing
/// an entry's generation in probe() then only needs one atomic CAS on data1 and never
/// needs to read-modify-write key32 (which used to race with concurrent stores).
struct TTEntry
{
    uint32_t key32;  // checksum of hash low32, data0 and the lower 24 bits of data1
    uint32_t data0;  // int16 value | int16 eval << 16
    uint32_t data1;  // uint16 pvBoundBest | uint8 depth << 16 | uint8 generation << 24
};

// Sanity check on TTEntry size
static_assert(sizeof(TTEntry) == 12);

/// TTBucket Struct contains 5 TTEntry (64 bytes), which should be fitted into one cache line.
struct TTBucket
{
    TTEntry entry[ENTRIES_PER_BUCKET];
    char    _padding[4];
};

// Make sure the size of TTBucket can be fitted into one cache line
static_assert(CACHE_LINE_SIZE % sizeof(TTBucket) == 0, "TTBucket not fitted into cache line");

/// Local snapshot of one entry, loaded atomically from shared memory.
struct TTEntryView
{
    uint32_t key32;
    uint32_t data0;
    uint32_t data1;

    uint32_t key() const { return key32 ^ data0 ^ (data1 & 0x00FFFFFFu); }
    int16_t  value16() const { return static_cast<int16_t>(data0 & 0xFFFFu); }
    int16_t  eval16() const { return static_cast<int16_t>(data0 >> 16); }
    uint16_t pvBoundBest16() const { return static_cast<uint16_t>(data1 & 0xFFFFu); }
    uint8_t  depth8() const { return static_cast<uint8_t>((data1 >> 16) & 0xFFu); }
    uint8_t  generation8() const { return static_cast<uint8_t>(data1 >> 24); }
};

/// Read a coherent snapshot: key32 is loaded with acquire semantics FIRST, then the
/// payload words.  A concurrent store writes data0/data1 first and publishes key32
/// last with release semantics; if a probe sees the new key32, the preceding payload
/// stores are visible, and a probe racing with a store sees a mismatching checksum
/// (a harmless miss) instead of a torn entry.
static inline TTEntryView loadTTEntry(const TTEntry &e)
{
    TTEntryView v;
    v.key32 = atomicLoadAcquire(&e.key32);
    v.data0 = atomicLoadRelaxed(&e.data0);
    v.data1 = atomicLoadRelaxed(&e.data1);
    return v;
}

/// Global shared transposition table
HashTable TT {16 * 1024};  // default size is 16 MB

HashTable::HashTable(size_t hashSizeKB) : table(nullptr), numBuckets(0), generation(0)
{
    resize(hashSizeKB);
}

HashTable::~HashTable()
{
    MemAlloc::alignedLargePageFree(table);
}

void HashTable::resize(size_t hashSizeKB)
{
    size_t newNumBuckets = hashSizeKB * (1024 / sizeof(TTBucket));
    newNumBuckets        = std::max<size_t>(newNumBuckets, 1);

    if (numBuckets == newNumBuckets)
        return;

    if (table) {
        Engine.waitForIdle();
        MemAlloc::alignedLargePageFree(table);
        table = nullptr;
    }

    size_t tryNumBuckets = newNumBuckets;
    while (tryNumBuckets) {
        size_t allocSize = sizeof(TTBucket) * tryNumBuckets;
        table            = static_cast<TTBucket *>(MemAlloc::alignedLargePageAlloc(allocSize));

        if (!table)
            tryNumBuckets /= 2;
        else
            break;
    }

    if (tryNumBuckets != newNumBuckets) {
        numBuckets = tryNumBuckets;
        ERRORL("Failed to allocate " << hashSizeKB << " KB for transposition table.");

        // Exit program if failed to allocate 1 cluster
        if (!numBuckets)
            std::exit(EXIT_FAILURE);

        MESSAGEL("Allocated " << (numBuckets * sizeof(TTBucket) >> 10)
                              << " KB for transposition table.");
    }
    else {
        numBuckets = tryNumBuckets;
    }

    clear();
}

void HashTable::clear()
{
#if defined(MULTI_THREADING) && !defined(__EMSCRIPTEN__)
    // Clear hash table in a multi-threaded way
    std::vector<std::thread> threads;
    size_t                   numThreads = std::max<size_t>(Engine.size(), 1);
    size_t                   stride     = numBuckets / numThreads;

    for (size_t idx = 0; idx < numThreads; idx++) {
        threads.emplace_back([=]() {
            // Thread binding gives faster search on systems with a first-touch policy
            if (Engine.size() > 8)
                Numa::bindThisThread(idx);

            // Each thread will zero its part of the hash table
            size_t start = stride * idx;
            size_t len   = idx != numThreads - 1 ? stride : numBuckets - start;

            std::memset(&table[start], 0, len * sizeof(TTBucket));
        });
    }

    for (std::thread &th : threads)
        th.join();
#else
    std::memset(table, 0, numBuckets * sizeof(TTBucket));
#endif

    generation.store(0, std::memory_order_relaxed);
}

TTEntry *HashTable::firstEntry(HashKey key) const
{
    return table[mulhi64(key, numBuckets)].entry;
}

void HashTable::prefetch(HashKey key) const
{
    ::prefetch(firstEntry(key));
}

bool HashTable::probe(HashKey hashKey,
                      Value  &ttValue,
                      Value  &ttEval,
                      bool   &ttIsPv,
                      Bound  &ttBound,
                      Pos    &ttMove,
                      int    &ttDepth,
                      int     ply)
{
    TTEntry *entry = firstEntry(hashKey);
    uint32_t key32 = uint32_t(hashKey);
    uint8_t  gen   = generation.load(std::memory_order_relaxed);

    // Iterate the bucket to find a matched entry
    for (int i = 0; i < ENTRIES_PER_BUCKET; i++) {
        TTEntryView tte = loadTTEntry(entry[i]);

        if (tte.key() == key32) {
            // Refresh generation without touching key32: the checksum excludes the
            // top byte of data1, so a single CAS on data1 cannot invalidate the entry
            // and never races with a concurrent store's publication of key32.
            uint32_t d1 = atomicLoadRelaxed(&entry[i].data1);
            if (uint8_t(d1 >> 24) != gen) {
                for (;;) {
                    uint32_t next = (d1 & 0x00FFFFFFu) | (uint32_t(gen) << 24);
                    if (__atomic_compare_exchange_n(&entry[i].data1,
                                                    &d1,
                                                    next,
                                                    true,
                                                    __ATOMIC_RELAXED,
                                                    __ATOMIC_RELAXED))
                        break;
                }
            }

            ttValue = storedValueToSearchValue(tte.value16(), ply);
            ttEval  = Value(tte.eval16());
            ttIsPv  = bool(tte.pvBoundBest16() >> 15);
            ttBound = Bound((tte.pvBoundBest16() >> 13) & 0x3);
            ttMove  = Pos((tte.pvBoundBest16() & 0x3ff) - 1);
            ttDepth = int(tte.depth8()) + (int)DEPTH_LOWER_BOUND;

            return true;
        }
    }

    return false;
}

void HashTable::store(HashKey hashKey,
                      Value   value,
                      Value   eval,
                      bool    isPv,
                      Bound   bound,
                      Pos     move,
                      int     depth,
                      int     ply)
{
#ifdef GB_YBWC_ROOT
    if (ttStoreSuppressed)
        return;
#endif
    TTEntry *entry        = firstEntry(hashKey);
    uint32_t newKey32     = uint32_t(hashKey);
    uint8_t  gen          = generation.load(std::memory_order_relaxed);
    TTEntry *replace      = &entry[0];
    auto     replaceValue = [gen](const TTEntryView &e) {
        uint8_t relativeAge = uint8_t(gen - e.generation8());
        return int(e.depth8()) - int(relativeAge);
    };

    // Iterate the bucket to find a matched entry or a least valuable entry for replacement
    TTEntryView repView = loadTTEntry(entry[0]);
    int         repVal  = replaceValue(repView);
    bool        matched = (repView.key() == newKey32);
    for (int i = 0; i < ENTRIES_PER_BUCKET; i++) {
        TTEntryView v = loadTTEntry(entry[i]);
        if (v.key() == newKey32) {
            replace = &entry[i];
            repView = v;
            matched = true;
            break;
        }
        int rv = replaceValue(v);
        if (rv < repVal) {
            repVal  = rv;
            replace = &entry[i];
            repView = v;
        }
    }

    uint32_t oldKey32 = repView.key();

    // We only overwrite the same position if the new record has an exact bound
    // or a depth that is nearly as deep as the last one
    if (bound != BOUND_EXACT && newKey32 == oldKey32
        && depth + 2 < int(repView.depth8()) + (int)DEPTH_LOWER_BOUND)
        return;

    assert(value >= VALUE_NONE && value <= VALUE_INFINITE);
    assert(depth > (int)DEPTH_LOWER_BOUND && depth < (int)DEPTH_LOWER_BOUND + 256);

    // Use previous stored best move if we do not have a best move this time
    if (move == Pos::NONE && newKey32 == oldKey32)
        move = Pos((repView.pvBoundBest16() & 0x3ff) - 1);

    // Build the new entry in 32-bit words and publish it lock-free.
    uint32_t nd0 = uint32_t(uint16_t(searchValueToStoredValue(value, ply)))
                 | (uint32_t(uint16_t(eval)) << 16);
    uint16_t pvBoundBest16 = uint16_t(isPv) << 15 | uint16_t(bound) << 13 | uint16_t((int)move + 1);
    uint32_t nd1 = uint32_t(pvBoundBest16)
                 | (uint32_t(uint8_t(depth - (int)DEPTH_LOWER_BOUND)) << 16)
                 | (uint32_t(gen) << 24);
    uint32_t nkc = newKey32 ^ nd0 ^ (nd1 & 0x00FFFFFFu);

    atomicStoreRelaxed(&replace->data0, nd0);
    atomicStoreRelaxed(&replace->data1, nd1);
    atomicStoreRelease(&replace->key32, nkc);
    (void)matched;
}

namespace {
// On-disk entry layout (same 12 bytes as TTEntry, compressed by LZ4 in the dump).
struct DumpEntry
{
    uint32_t key32;
    uint32_t data0;
    uint32_t data1;
};
}  // namespace

void HashTable::dump(std::ostream &outStream) const
{
    Compressor    compressor(outStream, Compressor::Type::LZ4_DEFAULT);
    std::ostream *out = compressor.openOutputStream();
    assert(out);

    uint8_t headerGen = generation.load(std::memory_order_relaxed);

    // Write hash dump magic
    out->write(HashDumpMagicString, sizeof(HashDumpMagicString));
    out->write(reinterpret_cast<const char *>(&numBuckets), sizeof(numBuckets));
    out->write(reinterpret_cast<const char *>(&headerGen), sizeof(headerGen));

    for (size_t i = 0; i < numBuckets; i++) {
        const TTBucket &cluster = table[i];
        uint32_t        words[16] = {};
        for (int j = 0; j < ENTRIES_PER_BUCKET; ++j) {
            const TTEntry &e = cluster.entry[j];
            words[j * 3 + 0] = atomicLoadRelaxed(&e.key32);
            words[j * 3 + 1] = atomicLoadRelaxed(&e.data0);
            words[j * 3 + 2] = atomicLoadRelaxed(&e.data1);
        }
        out->write(reinterpret_cast<const char *>(words), sizeof(words));
    }
}

bool HashTable::load(std::istream &inStream)
{
    Compressor    compressor(inStream, Compressor::Type::LZ4_DEFAULT);
    std::istream *in = compressor.openInputStream();
    if (!in)
        return false;

    // Validate hash dump magic
    char magic[sizeof(HashDumpMagicString)];
    if (!in->read(magic, sizeof(HashDumpMagicString)))
        return false;
    if (std::memcmp(magic, HashDumpMagicString, sizeof(HashDumpMagicString)) != 0)
        return false;

    // Read the header into locals first: a malformed dump must not clobber
    // the live table's state before validation passes.
    size_t  newNumBuckets = 0;
    uint8_t newGeneration = 0;
    in->read(reinterpret_cast<char *>(&newNumBuckets), sizeof(newNumBuckets));
    in->read(reinterpret_cast<char *>(&newGeneration), sizeof(newGeneration));
    // Reject bucket counts whose allocation size could overflow size_t - a
    // wrapped allocSize could succeed as a tiny allocation and the fill loop
    // below would then write far past it. Capping at SIZE_MAX/2 also leaves
    // ample headroom for any page/alignment round-up inside the allocator.
    if (!*in || newNumBuckets == 0 || newNumBuckets > (SIZE_MAX / 2) / sizeof(TTBucket))
        return false;

    // The live table is about to be replaced. A stopped search is drained
    // asynchronously, so wait for all threads to go idle before changing
    // numBuckets or freeing the storage they may still probe (the same
    // discipline as resize()).
    Engine.waitForIdle();

    numBuckets = newNumBuckets;
    generation.store(newGeneration, std::memory_order_relaxed);

    if (table)
        MemAlloc::alignedLargePageFree(table);
    size_t allocSize = sizeof(TTBucket) * numBuckets;
    table            = static_cast<TTBucket *>(MemAlloc::alignedLargePageAlloc(allocSize));
    if (!table) {
        // Allocation failure must not leave the TT unusable (probe/store/
        // prefetch and hashUsage all assume a valid table). Fall back to a
        // fresh table via resize(), which follows the established degradation
        // policy (halve until an allocation succeeds, exit if even one bucket
        // is impossible).
        ERRORL("Failed to allocate " << (allocSize >> 10) << " KB for loading hash table.");
        size_t targetSizeKB = std::max<size_t>(allocSize >> 10, 1);
        numBuckets          = 0;  // force resize() to reallocate
        resize(targetSizeKB);
        return false;
    }

    for (size_t i = 0; i < numBuckets; i++) {
        uint32_t words[16] = {};
        in->read(reinterpret_cast<char *>(words), sizeof(words));
        if (!*in)
            return false;
        TTBucket &cluster = table[i];
        for (int j = 0; j < ENTRIES_PER_BUCKET; ++j) {
            TTEntry &e = cluster.entry[j];
            atomicStoreRelaxed(&e.key32, words[j * 3 + 0]);
            atomicStoreRelaxed(&e.data0, words[j * 3 + 1]);
            atomicStoreRelaxed(&e.data1, words[j * 3 + 2]);
        }
    }
    return *in && in->peek() == std::ios::traits_type::eof();
}

int HashTable::hashUsage() const
{
    size_t  cnt     = 0;
    uint8_t gen     = generation.load(std::memory_order_relaxed);
    // Sample one bucket per 1024 buckets, clamped to at least one so tiny
    // tables (fewer than 1024 buckets, e.g. after a degraded resize) do not
    // divide by zero. numBuckets >= 1 is a class invariant kept by resize().
    size_t testCnt = std::max<size_t>(numBuckets >> 10, 1);

    for (size_t i = 0; i < testCnt; ++i) {
        TTEntry *entry = table[i].entry;
        for (int j = 0; j < ENTRIES_PER_BUCKET; ++j) {
            uint32_t d1 = atomicLoadRelaxed(&entry[j].data1);
            cnt += ((d1 >> 16) & 0xFFu) != 0 && uint8_t(d1 >> 24) == gen;
        }
    }

    return int(cnt * 1000 / (ENTRIES_PER_BUCKET * testCnt));
}

size_t HashTable::hashSizeKB() const
{
    return numBuckets / (1024 / sizeof(TTBucket));
}

}  // namespace Search