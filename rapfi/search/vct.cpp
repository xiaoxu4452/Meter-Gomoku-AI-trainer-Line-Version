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

#include "vct.h"

#include "../game/board.h"
#include "../game/scopedmove.h"

#include <algorithm>
#include <array>

namespace Search::VCT {
namespace {

constexpr size_t MaxLineLen = 64;

struct Candidate
{
    Pos pos;
    int p4;  ///< Pattern4 strength, higher is better (filled first).
};

/// Find one empty candidate cell whose Pattern4 for `side` equals `p4`.
/// Scanning the full empty-candidate set (not the box-clipped one) keeps the found cell
/// consistent with the p4 histogram counts the caller just read.
Pos findPattern4Cell(const Board &board, Color side, Pattern4 p4)
{
    FOR_EVERY_EMPTY_CAND_POS(&board, pos)
    {
        if (board.pattern4(pos, side) == p4)
            return pos;
    }
    return Pos::NONE;
}

/// Bound on "no forced win within depth d from this position" results.
/// The solver is a pure AND/OR tree over forced attacker moves; the same position is
/// reached by many move orders (different four/threat sequences), so without a table the
/// node budget is spent re-proving the same failures. Only failures are stored, and only
/// from completed (non-aborted) subtrees, so a hit can never hide a win.
struct FailTable
{
    struct Entry
    {
        uint64_t key   = 0;
        int16_t  depth = -1;  // -1 = empty; otherwise the proven "no win within depth"
    };
    std::vector<Entry> e;

    FailTable() : e(1u << 16) {}
    bool probe(uint64_t k, int depth) const
    {
        const Entry &x = e[k & (e.size() - 1)];
        return x.depth >= 0 && x.key == k && x.depth >= depth;
    }
    void store(uint64_t k, int depth)
    {
        Entry &x = e[k & (e.size() - 1)];
        if (x.key != k || x.depth < depth) {
            x.key   = k;
            x.depth = int16_t(depth);
        }
    }
};

struct Context
{
    Color           attacker;
    Rule            rule;
    uint64_t        nodes     = 0;
    uint64_t        maxNodes  = 0;
    Time            deadline  = 0;  // absolute steady-clock ms (0 = no wall-clock cap)
    bool            aborted   = false;
    bool            foursOnly = false;
    FailTable      *fail      = nullptr;
    std::vector<Pos> line;
};

/// Whether `move` by `color` completes a five, using the engine's own five definition
/// (exactly five under Standard/Renju, at least five under Freestyle).
bool completesFive(const Board &board, Pos move, Color color, Rule rule)
{
    for (const Direction &dir : DIRECTION) {
        int run = 1;
        for (int sign = -1; sign <= 1; sign += 2) {
            Pos p = move;
            for (int k = 1; k < 6; k++) {
                p = p + dir * sign;
                if (p.x() < 0 || p.y() < 0 || p.x() >= board.size() || p.y() >= board.size())
                    break;
                if (board.get(p) != color)
                    break;
                run++;
            }
        }
        if (rule == Rule::FREESTYLE ? run >= 5 : run == 5)
            return true;
    }
    return false;
}

/// Append a completed open-four win for the attacker at an attack node: play the open-four
/// cell, the defender blocks one five point, the attacker takes the other.
/// On failure the board and line are restored.
template <Rule R>
bool appendOpenFourWin(Board &board, Context &ctx)
{
    Pos openFour = findPattern4Cell(board, ctx.attacker, B_FLEX4);
    if (openFour == Pos::NONE)
        return false;

    size_t mark = ctx.line.size();
    ctx.line.push_back(openFour);
    board.move<R, Board::MoveType::NO_EVAL>(openFour);
    // The open four must now offer two distinct five points; otherwise the "open four"
    // pattern was degenerate (blocked at one end) and this is not a forced win.
    if (board.p4Count(ctx.attacker, A_FIVE) < 2) {
        board.undo<R, Board::MoveType::NO_EVAL>();
        ctx.line.resize(mark);
        return false;
    }

    Pos block = findPattern4Cell(board, ctx.attacker, A_FIVE);
    if (block == Pos::NONE || (ctx.rule == Rule::RENJU && ~ctx.attacker == BLACK
                               && board.checkForbiddenPoint(block))) {
        board.undo<R, Board::MoveType::NO_EVAL>();
        ctx.line.resize(mark);
        return false;
    }
    ctx.line.push_back(block);
    board.move<R, Board::MoveType::NO_EVAL>(block);

    Pos five = findPattern4Cell(board, ctx.attacker, A_FIVE);
    // Undo both probes: the caller must see the original position whether this succeeds
    // or not (the winning five itself is reported as a move, never played here).
    board.undo<R, Board::MoveType::NO_EVAL>();
    board.undo<R, Board::MoveType::NO_EVAL>();
    if (five == Pos::NONE) {
        ctx.line.resize(mark);
        return false;
    }
    ctx.line.push_back(five);  // winning five, not played
    return true;
}

/// Attack node: the attacker is to move. Returns true with a complete line when a forced
/// win is proven; the board is restored on failure.
template <Rule R>
bool attackNode(Board &board, int depth, Context &ctx)
{
    if (ctx.aborted)
        return false;
    if (ctx.maxNodes && ++ctx.nodes > ctx.maxNodes) {
        ctx.aborted = true;
        return false;
    }
    if (ctx.deadline && (ctx.nodes & 1023u) == 0 && now() >= ctx.deadline) {
        ctx.aborted = true;
        return false;
    }
    if (ctx.line.size() + 8 > MaxLineLen)
        return false;

    const uint64_t key = board.zobristKey();
    if (ctx.fail && ctx.fail->probe(key, depth))
        return false;

    const Color atk = ctx.attacker, def = ~atk;

    // Immediate five for the attacker: append it and stop.
    if (board.p4Count(atk, A_FIVE)) {
        Pos five = findPattern4Cell(board, atk, A_FIVE);
        if (five == Pos::NONE)
            return false;
        if (ctx.rule == Rule::RENJU && atk == BLACK && board.checkForbiddenPoint(five))
            return false;
        ctx.line.push_back(five);
        return true;
    }

    // An open-four point wins in three plies regardless of remaining depth.
    if (board.p4Count(atk, B_FLEX4)) {
        if (appendOpenFourWin<R>(board, ctx))
            return true;
    }

    if (depth <= 0)
        return false;

    // The defender already has two five points: the attacker is lost unless he wins now,
    // which the immediate checks above have ruled out.
    if (board.p4Count(def, A_FIVE) >= 2) {
        if (ctx.fail)
            ctx.fail->store(key, depth);
        return false;
    }

    // Collect forcing attacker moves: fours and open threes (Pattern4 >= H_FLEX3).
    std::array<Candidate, MAX_MOVES> cands;
    size_t                           n = 0;
    FOR_EVERY_CAND_POS(&board, pos)
    {
        Pattern4 p4 = board.pattern4(pos, atk);
        if (p4 < (ctx.foursOnly ? E_BLOCK4 : H_FLEX3) || p4 >= A_FIVE)
            continue;
        if (ctx.rule == Rule::RENJU && atk == BLACK && board.checkForbiddenPoint(pos))
            continue;
        if (n < cands.size())
            cands[n++] = {pos, int(p4)};
    }
    std::sort(cands.begin(), cands.begin() + n, [](const Candidate &a, const Candidate &b) {
        return a.p4 != b.p4 ? a.p4 > b.p4 : a.pos < b.pos;
    });

    for (size_t i = 0; i < n; i++) {
        if (ctx.aborted)
            return false;
        const Pos  move = cands[i].pos;
        const size_t mark = ctx.line.size();

        ctx.line.push_back(move);
        board.move<R, Board::MoveType::NO_EVAL>(move);

        bool ok = false;
        // The defender must not be able to make five or an open four of his own.
        const int defFive = board.p4Count(def, A_FIVE);
        const int atkFive = board.p4Count(atk, A_FIVE);
        const int atkFour = board.p4Count(atk, B_FLEX4);
        if (defFive == 0 && (atkFive > 0 || board.p4Count(def, B_FLEX4) == 0)
            && atkFive + atkFour > 0) {
            // Forcing cells: an A_FIVE point (the defender must occupy it or lose to a five)
            // or a B_FLEX4 point (occupy it or the attacker makes an open four). With two or
            // more such cells the defender cannot block them all -- but blocking one may
            // destroy the other (two open-four points on the same line), so every candidate
            // block is played out and the move only counts when all of them lose.
            Pos blocks[5];
            int nBlocks = 0;
            FOR_EVERY_EMPTY_CAND_POS(&board, pos)
            {
                if (nBlocks >= 5)
                    break;
                if (board.pattern4(pos, atk) == A_FIVE || board.pattern4(pos, atk) == B_FLEX4)
                    blocks[nBlocks++] = pos;
            }

            std::vector<Pos> tail;
            bool             allLose = nBlocks > 0;
            for (int bi = 0; bi < nBlocks; bi++) {
                Pos block = blocks[bi];
                // A forbidden point cannot be played by a black defender; he has no defence
                // there, but the alternation cannot be shown, so this line is not reported.
                if (ctx.rule == Rule::RENJU && def == BLACK && board.checkForbiddenPoint(block))
                    continue;

                ctx.line.push_back(block);
                board.move<R, Board::MoveType::NO_EVAL>(block);
                size_t tailMark = ctx.line.size();
                bool   branchOk = attackNode<R>(board, depth - 1, ctx);
                // Keep the defender's block at the head of the recorded line: the tail
                // starts right after it, but the line must alternate attacker/defender
                // (dropping the block made every multi-block proof fail auditLine).
                if (branchOk && tail.empty())
                    tail.assign(ctx.line.begin() + (tailMark - 1), ctx.line.end());
                board.undo<R, Board::MoveType::NO_EVAL>();
                ctx.line.resize(tailMark - 1);
                if (!branchOk) {
                    allLose = false;
                    break;
                }
            }
            if (allLose && !tail.empty()) {
                ctx.line.insert(ctx.line.end(), tail.begin(), tail.end());
                ok = true;
            }
        }

        if (ok) {
            board.undo<R, Board::MoveType::NO_EVAL>();
            return true;
        }

        board.undo<R, Board::MoveType::NO_EVAL>();
        ctx.line.resize(mark);
    }
    if (ctx.fail && !ctx.aborted)
        ctx.fail->store(key, depth);
    return false;
}

template <Rule R>
Result solveImpl(Board &board, const Limits &limits)
{
    Result result;
    const  Color attacker   = board.sideToMove();
    const  Time  startTime  = now();
    const  Time  deadline   = limits.timeLimit > 0 ? startTime + limits.timeLimit : 0;
    // One table across all iterative-deepening rounds: a "no win in d" proven at depth d
    // also holds for every shallower re-search of the same position.
    FailTable failTable;

    for (int depth = 1; depth <= limits.maxDepth; depth++) {
        if ((limits.maxNodes && result.nodes >= limits.maxNodes)
            || (deadline && now() >= deadline)) {
            result.aborted = true;
            break;
        }
        Context ctx;
        ctx.attacker  = attacker;
        ctx.rule      = R;
        // The cap is global across iterative-deepening rounds, not per round.
        ctx.maxNodes  = limits.maxNodes ? limits.maxNodes - result.nodes : 0;
        ctx.deadline  = deadline;
        ctx.foursOnly = limits.foursOnly;
        ctx.fail      = &failTable;

        if (attackNode<R>(board, depth, ctx)) {
            // Audit against a pristine copy: a line that fails here would be worse than no
            // line at all, so it is dropped instead of reported.
            if (auditLine(board, R, ctx.line, attacker)) {
                result.win   = true;
                result.depth = depth;
                result.nodes = ctx.nodes;
                result.line  = ctx.line;
                return result;
            }
        }
        result.nodes += ctx.nodes;
        if (ctx.aborted) {
            result.aborted = true;
            break;
        }
        // Deepest iteration fully proven without a win (so YXVCTNONE can report it).
        result.depth = depth;
    }
    return result;
}

}  // namespace

bool auditLine(const Board &board, Rule rule, const std::vector<Pos> &line, Color attacker)
{
    if (line.empty() || line.size() > MaxLineLen)
        return false;

    Board clone(board, nullptr);
    Color expected = attacker;
    Pos   last     = Pos::NONE;

    for (size_t i = 0; i < line.size(); i++) {
        Pos move = line[i];
        if (!move.valid() || move == Pos::PASS)
            return false;
        if (clone.get(move) != EMPTY || !clone.isLegal(move))
            return false;
        if (rule == Rule::RENJU && expected == BLACK && clone.checkForbiddenPoint(move))
            return false;

        clone.move(rule, move);
        // A defender move that completes a five means the attacker's line was not forced.
        if (expected != attacker && completesFive(clone, move, expected, rule))
            return false;
        last     = move;
        expected = ~expected;
    }

    return line.size() % 2 == 1 && completesFive(clone, last, attacker, rule);
}

Result solve(Board &board, Rule rule, const Limits &limits)
{
    switch (rule) {
    case Rule::FREESTYLE: return solveImpl<Rule::FREESTYLE>(board, limits);
    case Rule::STANDARD: return solveImpl<Rule::STANDARD>(board, limits);
    case Rule::RENJU: return solveImpl<Rule::RENJU>(board, limits);
    default: break;
    }
    return {};
}

}  // namespace Search::VCT
