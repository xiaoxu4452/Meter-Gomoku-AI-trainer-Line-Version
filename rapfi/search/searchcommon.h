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

#include "../core/pos.h"
#include "../core/types.h"
#include "../core/utils.h"

#include <cassert>
#include <cstdlib>
#include <vector>

class Board;

namespace Search {

/// Make a balanced value from original value and balance bias.
/// @param value The original value.
/// @param bias Value bias for balanced value.
/// @return Comparable balanced value.
inline Value balancedValue(Value value, int bias)
{
    return Value(-std::abs((int)value - bias) + bias);
}

/// Balance2Move struct stores a move pair in balance2 move mode.
struct Balance2Move
{
    Pos move1, move2;

    bool operator==(const Balance2Move &m) const { return move1 == m.move1 && move2 == m.move2; }

    /// A hasher is implemented for using Balance2Move as a key in std::unordered_map.
    struct Hash
    {
        size_t operator()(const Balance2Move &m) const noexcept
        {
            return std::hash<size_t> {}((size_t)m.move1 << 16 | (size_t)m.move2);
        }
    };
};

/// RootMove struct is used for moves at the root of the tree. For each root
/// move we store a value and a PV (really a refutation in the case of moves
/// which fail low). Value is set at -VALUE_INFINITE for all non-pv moves
/// before each iteration so that pv are.
struct RootMove
{
    RootMove(Pos pos) : pv(1, pos), previousPv(pv) {}
    RootMove(Balance2Move m) : pv {m.move1, m.move2}, previousPv(pv) {}
    bool operator==(const Pos &m) const { return pv[0] == m; }
    bool operator==(const Balance2Move &m) const
    {
        assert(pv.size() >= 2);
        return pv[0] == m.move1 && pv[1] == m.move2;
    }

    Value    value          = VALUE_NONE;
    Value    previousValue  = VALUE_NONE;
    int      selDepth       = 0;
    float    winRate        = std::numeric_limits<float>::quiet_NaN();
    float    drawRate       = std::numeric_limits<float>::quiet_NaN();
    float    policyPrior    = std::numeric_limits<float>::quiet_NaN();
    float    utilityStdev   = std::numeric_limits<float>::quiet_NaN();
    float    lcbValue       = std::numeric_limits<float>::quiet_NaN();
    float    selectionValue = std::numeric_limits<float>::quiet_NaN();
    uint64_t numNodes       = 0;

    std::vector<Pos> pv, previousPv;
};

using RootMoves = std::vector<RootMove>;

/// RootMoveValueComparator compares two root moves according to their value, and
/// sorts them in descending order.
struct RootMoveValueComparator
{
    bool operator()(const RootMove &a, const RootMove &b) const;
};

/// BalanceMoveValueComparator compares two root moves according to their
/// distance to the balanced eval in balance move mode.
struct BalanceMoveValueComparator
{
    int bias = 0;

    /// Compare two root moves in balance mode.
    bool operator()(const RootMove &a, const RootMove &b) const;
};

/// SearchOptions stores information sent by GUI, including game rule,
/// maximum depth/time/node, analysis mode, searched pv count, etc.
struct SearchOptions
{
    // Game rules
    GameRule rule = {Rule::FREESTYLE, GameRule::FREEOPEN};
    // Whether current move is swapable.
    // If true, when current position matches opening rule, swap is considered
    bool swapable = false;
    /// Turn off opening book probing.
    bool disableOpeningQuery = false;
    /// Use the deep opening book (`book.txt` next to the executable) for exact
    /// positions of the move history in play mode. Off switch: INFO BOOK 0.
    bool openingBook = true;
    /// Enable background pondering after each search.
    bool pondering = false;
    /// Enable time control information to terminate search.
    bool timeLimit = false;

    /// Output realtime thinking process.
    enum InfoMode : uint8_t {
        INFO_NONE                = 0b00,
        INFO_REALTIME            = 0b01,
        INFO_DETAIL              = 0b10,
        INFO_REALTIME_AND_DETAIL = 0b11,
    } infoMode = INFO_NONE;

    // Time control
    Time     turnTime   = 0;
    Time     matchTime  = 0;
    Time     timeLeft   = 0;
    uint64_t maxNodes   = 0;  // (0 means no limits)
    int      maxDepth   = 99;
    /// True when the GUI pinned a depth limit (INFO MAX_DEPTH). The root-split
    /// prototype uses this to restrict itself to the fixed-depth domain.
    bool     maxDepthSet = false;
    int      startDepth = 2;
    /// Offline Review / deep-analysis mode (INFO DEEP_ANALYSIS 1): ignore the
    /// match-play early stops (mate / singular-root iteration caps and the 0.9
    /// advanced_stop_ratio cutoff) and keep deepening until the engine's hard
    /// time limit (TIMEOUT_TURN - turnTimeReserved). Live play / analysis keep 0.
    bool     deepAnalysis = false;

    /// VCT/VCF threat-space reconnaissance run once at the root, before the regular
    /// search. A proven forced win is returned directly (the rest of the search would
    /// only have to rediscover it). Off by default: the host enables it explicitly with
    /// `INFO VCT_RECON 1` where the extra root cost is acceptable.
    bool     vctRecon      = false;
    /// Fours-only (VCF) instead of the full four + open-three (VCT) threat space when
    /// the style switch enables root reconnaissance. Host sends INFO VCT_RECON_FOURS.
    bool     vctReconFours = false;
    /// Rank root and interior moves with the NNUE policy head instead of the classical
    /// pattern score (momoku's largest single gain). Off by default: the shipped search
    /// stays bit-identical until this wins its own match.
    bool     policyOrder    = false;
    /// Order moves with the classical pattern policy instead of the NNUE policy head.
    /// The two are alternatives, not layers: the NNUE head costs a full forward pass per
    /// node (~15 k cycles, ~20% of runtime), the classical table merges into the same scan
    /// that already reads pcode and pattern4. Selecting the head is the default so that
    /// switching this flag can never be mistaken for a strength change by accident.
    bool     classicalOrder = false;
    int      vctReconDepth = 12;       ///< Attacker moves in the deepest line tried.
    uint64_t vctReconNodes = 2000000;  ///< Attack-node cap for the reconnaissance.
    /// Explicit attacker for the one-shot `YXVCT`/`YXVCF` solver (0 = side to move,
    /// 1 = black/first, 2 = white/second). Lets composed endgames with unbalanced
    /// stone counts be searched from the requested side instead of the YXBOARD parity.
    int      vctAttacker   = 0;
    /// Wall-clock cap in ms for the one-shot `YXVCT`/`YXVCF` solver (0 = no cap).
    int      vctTimeLimit  = 0;

    /// MultiPV mode, normally set to 1
    uint16_t multiPV = 1;
    /// Number of leading PV lines that keep the full iterative deepening when
    /// multiPV is large. Lines after this prefix are searched only in the
    /// shallow enumeration phase. 0 disables the split.
    uint16_t multiPVDeep = 8;
    /// Depth of the first iteration that enumerates all requested multiPV
    /// lines; deeper iterations keep only the leading block except periodic
    /// catch-up rounds.
    int multiPVWideDepth = 6;
    /// Re-enumerate all requested lines every this many depths so the tail
    /// keeps improving within a couple of plies of the leading block instead
    /// of freezing at the first wide snapshot. 0 keeps the single-snapshot
    /// schedule.
    int multiPVWideInterval = 2;
    /// Use the hierarchical schedule for wide multiPV requests. Analysis asks
    /// (YXNBEST/YXTURN with pv>0) keep it on; YXSEARCHDEFEND turns it off so
    /// every scanned point keeps deepening like the reference scan.
    bool multiPVHierarchical = true;
    /// Playing strength control (0~100, 100 for maximum strength level)
    uint16_t strengthLevel = 100;
    /// Balance mode (default is BALANCE_NONE)
    enum BalanceMode {
        BALANCE_NONE,
        BALANCE_ONE,
        BALANCE_TWO,
    } balanceMode = BALANCE_NONE;
    /// Value bias for balance move (default is 0)
    int balanceBias = 0;
    /// How many of the balance root candidates take part in the confirmation pass,
    /// which re-scores each candidate on the resulting position with an independent
    /// full-window plain search (balance-two: pairs, balance-one: single moves).
    /// 0 disables the pass.
    int balanceVerifyCount = 8;
    /// Fixed search depth of one confirmation search. It should go beyond the depth of
    /// the balance root, otherwise the confirmation only re-reads the transposition
    /// table entries of the balance search and cannot correct it. 0 means "depth-free",
    /// i.e. the per-candidate time budget alone decides how deep the confirmation goes.
    /// 16 measured ~1.5-4 s wall for 8 candidates (one per thread) even on dense
    /// mid-game boards; 18/22 could hold a multi-second click for 5-10 s. Still a
    /// full-window plain search under the session rule, so it removes the narrow-window
    /// bound of the balance root rather than chasing a few extra plies.
    int balanceVerifyDepth = 16;
    /// Share (in percent) of the balance search budget that the whole confirmation
    /// pass may spend.
    int balanceVerifyBudgetPct = 80;
    /// How much more even (in search value units) a candidate pair has to look than the
    /// pair of the balance search before it replaces it. The confirmation values are
    /// noisy, so without a margin the pass would often trade a good pair for a slightly
    /// luckier-looking one (winner's curse of taking the smallest noisy estimate); with
    /// it only a pair that clearly looks off can be replaced.
    int balanceVerifyMargin = 25;
    /// Max game ply for the search tree to grow
    int maxMoves = INT32_MAX;
    /// The result returned after reaching the max game ply
    enum DrawResult {
        RES_DRAW,
        RES_BLACK_WIN,
        RES_WHITE_WIN,
    } drawResult = RES_DRAW;

    /// Blocked moves, which are filtered out before searching
    std::vector<Pos> blockMoves;

    /// Checks if we are in analysis mode.
    bool isAnalysisMode() const { return !timeLimit && !maxNodes; }
    /// Set time control config according to the rule:
    ///     MatchTime (ms) |              TurnTime (ms)
    ///                    | less than 0 | equal to 0 | more than 0
    ///        less than 0 |  Infinite   |  Infinite  | Turn only
    ///         equal to 0 |  Infinite   |  Infinite  | Turn only
    ///        more than 0 |  Match only | Match only | Match+Turn
    void setTimeControl(int64_t turnTime, int64_t matchTime);
};

/// Get the theoretical game value after reaching the max game ply.
Value getDrawValue(const Board &board, const SearchOptions &options, int ply);

}  // namespace Search
