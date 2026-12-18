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
#include "../core/time.h"
#include "../core/types.h"

#include <cstdint>
#include <vector>

class Board;

namespace Search {

/// VCT / VCF threat-space reconnaissance.
///
/// The search only follows *forcing* attacking moves: fours (a single five point for the
/// opponent to block) and open threes (a single cell that would turn into an open four).
/// For such a move the defender has exactly one non-losing reply -- occupy the single cell
/// that completes the attacker's five / open four -- unless the defender can make five
/// first (then the attacker's line fails) or the attacker has two forcing cells at once
/// (double threat: the defender cannot block both, so the line is already won).
///
/// This is the standard VCT defence-set argument: any other defender move leaves the
/// forcing cell available, and the attacker wins immediately (five, or open four -> five).
/// Because every defender reply is forced, the tree collapses to a single line per
/// attacker move and no defender-branch enumeration is needed.
///
/// The returned line alternates attacker / defender moves, starts with the attacker, and
/// its LAST entry is the attacker's winning five (a move to play, not yet played).
namespace VCT {

struct Limits
{
    int      maxDepth  = 12;       ///< Attacker moves in the deepest line tried.
    uint64_t maxNodes  = 2000000;  ///< Attack nodes before giving up (0 = unlimited).
    Time     timeLimit = 0;        ///< Wall-clock cap in ms (0 = unlimited, checked every 1024 nodes).
    bool     foursOnly = false;    ///< Restrict attacker moves to fours (VCF), no three-threats.
};

struct Result
{
    bool             win     = false;
    bool             aborted = false;  ///< Node cap hit before the deepest iteration finished.
    int              depth   = 0;      ///< Iteration depth that produced `line`.
    uint64_t         nodes   = 0;
    std::vector<Pos> line;             ///< Attacker/defender alternation, last = winning five.
};

/// Solve the current position for the side to move with a VCF/VCT threat-space search.
/// The board is left untouched (every probe move is undone).
Result solve(Board &board, Rule rule, const Limits &limits);

/// Audit a line against a fresh copy of the position: every move legal and alternating,
/// the defender never makes five, and the last attacker move really completes a five.
bool auditLine(const Board &board, Rule rule, const std::vector<Pos> &line, Color attacker);

}  // namespace VCT

}  // namespace Search
