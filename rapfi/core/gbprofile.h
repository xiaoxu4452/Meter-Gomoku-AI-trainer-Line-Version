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
extern std::uint64_t polCellCount;
extern Slot          eval, nnue, boardMove, boardUndo, movegen, picker, score, tt;
extern Slot          pickerCtor, cands, pol, polSync, polHead;
// Finer split of the policy head into its once-per-call stages plus the per-cell
// scan. polCellCount is the number of cells actually scored, so polCells.cycles
// divided by it is the true per-cell cost.
extern Slot          polSum, polL1, polL2, polCells;
// Value head body (without the accumulator sync, which the caller already counts) and
// the number of syncs that actually had queued changes to apply.
extern Slot          vfwd, syncNonEmpty;
// Queued changes actually applied: syncMoves.calls = stone placements, syncUndos.calls =
// reversions. Together they are the real "accumulator update" population, so the per-move
// cost can be attributed to the right denominator.
extern Slot          syncMoves, syncUndos;
// Phases of one accumulator stone placement: the version/value-sum copies, the ray walk
// that rebuilds mapSum and scatters conv deltas, and the grouped commit that pushes the
// new conv features into valueSum.
extern Slot          accVerCopy, accShape, accVSumCopy, accRay, accCommit;
// One iteration of the move picker: everything the stage machine does to hand back a single
// move, minus the one-off generate/score work at the start of a stage.
extern Slot          pickOne;
// Renju forbidden-point checking (game/board.cpp). `forbid` is the whole recursive check,
// `forbidProbe` is the ScopedMove it places the stone with (which itself pays a board move),
// and forbidCalls counts the recursive entries so the average nesting is visible.
extern Slot          forbid, forbidProbe;
extern std::uint64_t forbidCalls;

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
        report("    vfwd", vfwd, total);
        report("  accVerCopy", accVerCopy, total);
        report("  accShape", accShape, total);
        report("  accVSumCopy", accVSumCopy, total);
        report("  accRay", accRay, total);
        report("  accCommit", accCommit, total);
        std::fprintf(stderr, "[GBPROF] accUpdate=%llu  perMove=%.0fcy\n",
                     static_cast<unsigned long long>(syncMoves.calls),
                     syncMoves.calls ? static_cast<double>(accVerCopy.cycles + accShape.cycles
                                                          + accVSumCopy.cycles + accRay.cycles
                                                          + accCommit.cycles)
                                           / static_cast<double>(syncMoves.calls)
                                     : 0.0);
        const std::uint64_t syncAll =
            polSync.cycles + (nnue.cycles > vfwd.cycles ? nnue.cycles - vfwd.cycles : 0);
        const std::uint64_t syncUpdates = syncMoves.calls + syncUndos.calls;
        std::fprintf(stderr,
                     "[GBPROF] syncAll=%.2f%%  calls=%llu  nonEmpty=%llu  updates=%llu (=%llu "
                     "moves + %llu undos)  perUpdate=%.0fcy\n",
                     100.0 * static_cast<double>(syncAll) / static_cast<double>(total),
                     static_cast<unsigned long long>(polSync.calls + nnue.calls),
                     static_cast<unsigned long long>(syncNonEmpty.calls),
                     static_cast<unsigned long long>(syncUpdates),
                     static_cast<unsigned long long>(syncMoves.calls),
                     static_cast<unsigned long long>(syncUndos.calls),
                     syncUpdates
                         ? static_cast<double>(syncAll) / static_cast<double>(syncUpdates)
                         : 0.0);
        report("move", boardMove, total);
        report("undo", boardUndo, total);
        report("movegen", movegen, total);
        report("picker", picker, total);
        report("  score", score, total);
        report("  pickOne", pickOne, total);
        report("forbid", forbid, total);
        report("  forbidProbe", forbidProbe, total);
        std::fprintf(stderr,
                     "[GBPROF] forbidCalls=%llu  avg/call=%.0fcy  probeShare=%.1f%%\n",
                     static_cast<unsigned long long>(forbidCalls),
                     forbidCalls ? static_cast<double>(forbid.cycles) / static_cast<double>(forbidCalls)
                                 : 0.0,
                     forbid.cycles ? 100.0 * static_cast<double>(forbidProbe.cycles)
                                         / static_cast<double>(forbid.cycles)
                                   : 0.0);
        report("tt", tt, total);
        report("pickers", pickerCtor, total);
        report("policy", pol, total);
        report("  sync", polSync, total);
        report("  head", polHead, total);
        if (polHead.calls) {
            report("    sum", polSum, total);
            report("    l1", polL1, total);
            report("    l2", polL2, total);
            report("    cells", polCells, total);
            std::fprintf(stderr,
                         "[GBPROF] scoredCells=%llu  avg/call=%.1f  perCell=%.0fcy\n",
                         static_cast<unsigned long long>(polCellCount),
                         polHead.calls
                             ? static_cast<double>(polCellCount) / static_cast<double>(polHead.calls)
                             : 0.0,
                         polCellCount
                             ? static_cast<double>(polCells.cycles) / static_cast<double>(polCellCount)
                             : 0.0);
        }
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
