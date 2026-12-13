/*
 *  Rapfi, a Gomoku/Renju engine supporting piskvork protocol.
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

#pragma once

// ---------------------------------------------------------------------------
// Cycle accounting for locating per-node cost. Compiled out entirely unless
// GB_PROFILE is defined, so the shipping binary is untouched.
//
// Counters are plain (non-atomic) uint64: only meaningful in single-thread runs.
// Use it by building with -Extra @("-DGB_PROFILE") and reading the single
// [GBPROF] line the process prints on exit.
// ---------------------------------------------------------------------------
#ifdef GB_PROFILE

    #include <cstdint>
    #include <cstdio>

    #ifdef _MSC_VER
        #include <intrin.h>
    #else
        #include <x86intrin.h>
    #endif

namespace GBProf {

struct Slot
{
    std::uint64_t cycles = 0;
    std::uint64_t calls  = 0;
};

// Defined exactly once in core/platform.cpp so every translation unit accounts
// into the same totals (inline variables are not merged reliably here).
extern std::uint64_t startCyc;
extern Slot          eval, nnue, boardMove, boardUndo, movegen, picker, score, tt;
extern Slot          pickerCtor, cands, pol, polSync, polHead;

/// Accumulates the cycles of one scope into `slot`.
struct Scope
{
    Slot              &slot;
    std::uint64_t      t0;
    explicit Scope(Slot &s) : slot(s), t0(__rdtsc()) { ++s.calls; }
    ~Scope() { slot.cycles += __rdtsc() - t0; }
};

inline void report(const char *name, const Slot &s, std::uint64_t total)
{
    const double pct = total ? 100.0 * static_cast<double>(s.cycles) / static_cast<double>(total) : 0.0;
    std::fprintf(stderr,
                 "[GBPROF] %-10s calls=%10llu  cycles=%10lluM  %6.2f%%  percall=%llu\n",
                 name,
                 static_cast<unsigned long long>(s.calls),
                 static_cast<unsigned long long>(s.cycles / 1000000ULL),
                 pct,
                 static_cast<unsigned long long>(s.calls ? s.cycles / s.calls : 0));
}

struct Dump
{
    ~Dump()
    {
        const std::uint64_t total = __rdtsc() - startCyc;
        std::fprintf(stderr, "[GBPROF] total=%lluMcy\n",
                     static_cast<unsigned long long>(total / 1000000ULL));
        report("eval", eval, total);
        report("  nnue", nnue, total);
        report("move", boardMove, total);
        report("undo", boardUndo, total);
        report("movegen", movegen, total);
        report("picker", picker, total);
        report("  score", score, total);
        report("tt", tt, total);
        report("pickers", pickerCtor, total);
        report("policy", pol, total);
        report("  sync", polSync, total);
        report("  head", polHead, total);
        std::fprintf(stderr, "[GBPROF] scoreCalls=%llu  avg candidates/call=%.1f  perCandidate=%.0fcy\n",
                     static_cast<unsigned long long>(score.calls),
                     cands.calls ? static_cast<double>(cands.cycles) / static_cast<double>(cands.calls) : 0.0,
                     cands.cycles ? static_cast<double>(score.cycles) / static_cast<double>(cands.cycles) : 0.0);
    }
};

extern Dump dump;

}  // namespace GBProf

    #define GBPROF_CAT_(a, b) a##b
    #define GBPROF_CAT(a, b) GBPROF_CAT_(a, b)
    #define GBPROF_SCOPE(slot) \
        GBProf::Scope GBPROF_CAT(gbProfScope, __COUNTER__)(GBProf::slot)

#else

    #define GBPROF_SCOPE(slot) ((void)0)

#endif
