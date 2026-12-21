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

#pragma once

#include <atomic>
#include <string>

/// Runtime scale factors for a parameter sweep of the search heuristics.
///
/// Most knobs are a *percentage* of the shipped, tuned value, with 100 meaning "exactly as
/// tuned". A few are absolute quantities (a margin floor, a ply shift) whose identity value is
/// 0 rather than 100; `DefaultValues` below holds the identity for every knob. An engine that
/// never sees `INFO TUNE` is bit-identical to the release build: each call site is one
/// compile-time compare against the default away from the original expression, which also
/// means a sweep costs one build instead of one build per value and carries no compiler
/// layout noise.
///
/// Threading: a knob is written only from the protocol thread between searches (the Gomocup
/// command loop is single-threaded while the engine is idle) and read by every worker inside
/// the search. Relaxed atomics keep that formally race-free without paying for ordering; on
/// x86-64 a relaxed load is a plain load, so the default path costs nothing.
///
/// Usage (Gomocup protocol): `INFO TUNE lmr 120`
namespace Search::Tune {

enum Knob {
    LMR,        ///< Shape term of the LMR reduction table (parameter.h `reduction()`).
    RAZOR,      ///< Shallow razoring margin (search.cpp step 7).
    FUTILITY,   ///< Static futility margin (search.cpp step 8).
    ASPIRATION, ///< Initial aspiration window width; the expansion rule is untouched.
    POLICY_RED, ///< Policy-score-driven LMR term (`policyReduction()`).
    LMP,        ///< Move-count pruning limit (search.cpp step 12).
    H_ATTACK,   ///< Main-history weight for attacking moves in the move-ordering score.
    H_QUIET,    ///< Main-history weight for quiet moves in the move-ordering score.
    H_COUNTER,  ///< Counter-move bonus in the move-ordering score.
    H_BONUS,    ///< History *update* bonus (statBonus), i.e. how fast history saturates.
    FUT_SLOPE,  ///< Percent of the futility margin's per-ply slope.
    FUT_BASE,   ///< Absolute futility margin floor, in eval units (0 = shipped shape).
    FUT_SHIFT,  ///< Plies of depth that are free before the slope starts counting.
    H_CONT1,    ///< Continuation history (1-ply) weight, percent of the main-history weight.
    H_CONT2,    ///< Continuation history (2-ply) weight, percent of the main-history weight.
    CORR,       ///< Correction history (static eval correction) scale, percent (0 = disabled).
    KNOB_NB
};

/// Identity value of each knob: what "the shipped engine" means for that knob. Call sites
/// compare against this rather than a literal, so a knob whose identity is 0 stays correct.
inline constexpr int DefaultValues[KNOB_NB] = {
    100,  // LMR
    100,  // RAZOR
    100,  // FUTILITY
    100,  // ASPIRATION
    100,  // POLICY_RED
    100,  // LMP
    100,  // H_ATTACK
    100,  // H_QUIET
    100,  // H_COUNTER
    100,  // H_BONUS
    100,  // FUT_SLOPE
    0,    // FUT_BASE
    0,    // FUT_SHIFT
    100,  // H_CONT1 (same weight scaling as the main history, as in momoku PR #50)
    100,  // H_CONT2
    100,  // CORR
};

/// Accepted range per knob. The band keeps every knob inside the region where it still means
/// the same thing: margins stay positive, reductions stay non-negative, a limit can still
/// prune something, and the shape knobs stay in a form whose behaviour is interpretable.
struct Range {
    int lo;
    int hi;
};

inline constexpr Range Ranges[KNOB_NB] = {
    {20, 400},  // LMR
    {20, 400},  // RAZOR
    {20, 400},  // FUTILITY
    {20, 400},  // ASPIRATION
    {20, 400},  // POLICY_RED
    {20, 400},  // LMP
    {20, 400},  // H_ATTACK
    {20, 400},  // H_QUIET
    {20, 400},  // H_COUNTER
    {20, 400},  // H_BONUS
    {10, 200},  // FUT_SLOPE
    {0, 400},   // FUT_BASE
    {0, 4},     // FUT_SHIFT
    {0, 400},   // H_CONT1
    {0, 400},   // H_CONT2
    {0, 400},   // CORR
};

/// Backing storage, defined once in searchconfig.cpp. Indexed by Knob.
extern std::atomic<int> values[KNOB_NB];

/// Read one knob. Relaxed because the value is published before the search starts.
inline int get(Knob k) noexcept
{
    return values[k].load(std::memory_order_relaxed);
}

enum class SetResult {
    Ok,
    UnknownKnob,  ///< The name is not part of the sweep.
    OutOfRange,   ///< The value is outside the knob's accepted range.
};

/// Apply one knob by name. `name` is matched case-sensitively, so the sweep script and the
/// engine cannot disagree about what was set.
SetResult set(const char *name, int value) noexcept;

/// Knob name for diagnostics, or nullptr for an out-of-range index.
const char *knobName(Knob k) noexcept;

/// All knob names, comma separated, for diagnostics.
std::string names();

/// Human-readable list of the knobs that differ from their default, e.g. "lmr=120 lmp=90".
/// Empty when the tuning is untouched. The protocol prints it once per search so a
/// stored match log always says which parameters produced it.
std::string describe();

}  // namespace Search::Tune
