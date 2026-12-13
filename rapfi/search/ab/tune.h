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
/// Every knob is a *percentage* of the shipped, tuned value. 100 is the default and means
/// "exactly as tuned", so an engine that never sees `INFO TUNE` is bit-identical to the
/// release build: each call site is a `!= 100` compare away from the original expression.
/// A sweep then costs one build instead of one build per value, which also removes compiler
/// layout noise from the measurement.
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
    KNOB_NB
};

/// Smallest / largest accepted percentage. The band keeps every knob inside the region
/// where it still means the same thing (positive margins, non-negative reduction, a
/// threshold that can still prune something).
constexpr int MinPercent = 20;
constexpr int MaxPercent = 400;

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
    OutOfRange,   ///< The percentage is outside [MinPercent, MaxPercent].
};

/// Apply one knob by name. `name` is matched case-sensitively, so the sweep script and the
/// engine cannot disagree about what was set.
SetResult set(const char *name, int percent) noexcept;

/// Knob name for diagnostics, or nullptr for an out-of-range index.
const char *knobName(Knob k) noexcept;

/// Human-readable list of the knobs that differ from 100, e.g. "lmr=120 lmp=90".
/// Empty when the tuning is untouched. The protocol prints it once per search so a
/// stored match log always says which parameters produced it.
std::string describe();

}  // namespace Search::Tune
