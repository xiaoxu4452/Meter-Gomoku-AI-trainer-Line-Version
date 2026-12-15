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

#include "history.h"

#include "../../game/board.h"
#include "../searchthread.h"
#include "searcher.h"
#include "searchstack.h"
#include "tune.h"

#include <limits>

namespace {

/// History and stats update bonus, based on depth
int statBonus(Rule rule, Depth d)
{
    constexpr int StatBonusQuadratic[RULE_NB] = {29, 24, 23};
    const int     bonus =
        std::min(static_cast<int>(StatBonusQuadratic[rule] * d * d + 99 * d - 164), 8927);
    // Sweep hook: how much each cutoff teaches the history table. 100 is the shipped curve;
    // the cap and the linear term move with it so the shape is preserved.
    const int pct = Search::Tune::get(Search::Tune::H_BONUS);
    return pct == 100 ? bonus : bonus * pct / 100;
}

// All four entries are the shipped tuning. A sweep of `INFO TUNE hattack` did report 80%
// finishing depth 13 on 5.1% fewer nodes over 16 positions, but the effect did not survive
// held-out data: on the other 34 positions of the same corpus it costs +0.2% nodes with
// identical quality (-0.05 pp). Picking the best of a dozen variants on a set where the
// per-position spread is ~12% is a winner's-curse selection, not an improvement, so the
// default stays. The corpus needs ~150 positions to resolve a 2% effect.
constexpr int MainHistoryAttackWeight[RULE_NB + 1] = {492, 531, 511, 520};
constexpr int MainHistoryQuietWeight[RULE_NB + 1]  = {265, 270, 270, 268};
constexpr int CounterMoveBonus[RULE_NB + 1]        = {38, 33, 31, 33};

constexpr int historyTableIndex(Rule rule, Color sideToMove)
{
    return int(rule) + (rule == RENJU ? int(sideToMove) : 0);
}

static_assert(std::numeric_limits<int>::max() >= 1LL * 10692 * 2048);

}  // namespace

namespace Search::AB {

MoveHistoryScoring makeMoveHistoryScoring(Rule                      rule,
                                          Color                     sideToMove,
                                          const MainHistory        &mainHistory,
                                          const CounterMoveHistory &counterMoveHistory,
                                          const ContinuationHistory &cont1History,
                                          const ContinuationHistory &cont2History,
                                          Pos                        prevMove1,
                                          Pos                        prevMove2)
{
    int table = historyTableIndex(rule, sideToMove);

    // Sweep hooks: the three terms are percentages of the tuned weights, so 100 reproduces
    // the shipped ordering exactly. They matter because move ordering is worth far more than
    // its own cost here (dropping the NNUE policy ranking for the classical one cost 135 Elo),
    // and these are the only free weights in the ordering score.
    auto scale = [](int weight, Tune::Knob knob) {
        const int pct = Tune::get(knob);
        return pct == 100 ? weight : weight * pct / 100;
    };

    // Continuation history (1-ply / 2-ply), default 100 = the same weight scaling as the
    // main history (momoku PR #50). TUNE hcont1/hcont2 0 restores the old ordering exactly.
    const int cont1Pct = Tune::get(Tune::H_CONT1);
    const int cont2Pct = Tune::get(Tune::H_CONT2);

    return {&mainHistory,
            &counterMoveHistory,
            scale(MainHistoryAttackWeight[table], Tune::H_ATTACK),
            scale(MainHistoryQuietWeight[table], Tune::H_QUIET),
            scale(CounterMoveBonus[table], Tune::H_COUNTER),
            &cont1History,
            &cont2History,
            cont1Pct ? contHistoryIndex(prevMove1) : -1,
            cont2Pct ? contHistoryIndex(prevMove2) : -1,
            cont1Pct,
            cont2Pct};
}

void HistoryTracker::addSearchedMove(Pos move, Pos currentBestMove)
{
    if (move == currentBestMove)
        return;

    Color self = board.sideToMove(), oppo = ~self;
    bool  oppo5 = board.p4Count(oppo, A_FIVE);

    // Quiet defense history is recorded whenever the opponent has no immediate five
    // (momoku PR #64: gate on !oppo5 instead of !oppo4). With the continuation tables the
    // forced-defense replies land in context-specific rows instead of polluting the global
    // quiet history, which is what makes opening the gate pay off.
    if (searchStack->moveP4[self] >= H_FLEX3 && attackCount < MAX_ATTACKS)
        attacksSearched[attackCount++] = move;
    else if (!oppo5 && searchStack->moveP4[self] < H_FLEX3 && quietCount < MAX_QUIETS)
        quietsSearched[quietCount++] = move;
}

void HistoryTracker::updateBestmoveStats(Depth depth, Pos bestMove, Value bestValue)
{
    Color    self = board.sideToMove(), oppo = ~self;
    bool     oppo5  = board.p4Count(oppo, A_FIVE);
    Pattern4 selfP4 = board.pattern4(bestMove, self);
    int      bonus  = statBonus(board.thisThread()->options().rule, depth);

    if (selfP4 >= H_FLEX3) {
        searchData->mainHistory[self][bestMove][HIST_ATTACK] << bonus;
        updateContStats(bestMove, bonus);
    }
    else if (!oppo5 && selfP4 < H_FLEX3) {
        updateQuietStats(bestMove, bonus);

        // Decrease stats for all the other played non-best quiet moves
        for (int i = 0; i < quietCount; i++) {
            searchData->mainHistory[self][quietsSearched[i]][HIST_QUIET] << -bonus;
            updateContStats(quietsSearched[i], -bonus);
        }
    }

    // Decrease stats for all the other played non-best attack moves
    for (int i = 0; i < attackCount; i++) {
        searchData->mainHistory[self][attacksSearched[i]][HIST_ATTACK] << -bonus;
        updateContStats(attacksSearched[i], -bonus);
    }

    // Update counter move history if last move is valid (not a pass)
    // Only update if last opponent move is not a four (otherwise we only have one possible reply)
    if (Pos lastMove = board.getLastMove(); !oppo5 && board.isInBoard(lastMove)) {
        searchData->counterMoveHistory[oppo][lastMove.moveIndex()] =
            std::make_pair(bestMove, selfP4);
    }
}

void HistoryTracker::updateTTMoveStats(Depth depth, Pos ttMove, Value ttValue, Value beta)
{
    // Validate ttMove first. A TT probe can decode Pos::PASS from an aliased
    // empty entry; isLegal accepts PASS as passable, but it addresses no
    // board cell and has no history slot.
    if (ttMove == Pos::PASS || !board.isLegal(ttMove))
        return;

    Color    self = board.sideToMove(), oppo = ~self;
    bool     oppo5  = board.p4Count(oppo, A_FIVE);
    Pattern4 selfP4 = board.pattern4(ttMove, self);
    int      bonus  = statBonus(board.thisThread()->options().rule, depth);

    if (!oppo5 && selfP4 < H_FLEX3) {
        // Bonus for a quiet ttMove that fails high
        if (ttValue >= beta)
            updateQuietStats(ttMove, bonus);
        // Penalty for a quiet ttMove that fails low
        else {
            searchData->mainHistory[self][ttMove][HIST_QUIET] << -bonus;
            updateContStats(ttMove, -bonus);
        }
    }
}

void HistoryTracker::updateQuietStats(Pos move, int bonus)
{
    Color self = board.sideToMove();

    searchData->mainHistory[self][move][HIST_QUIET] << bonus;
    updateContStats(move, bonus);
    searchStack->setKiller(move);  // Update killer heuristic move
}

void HistoryTracker::updateContStats(Pos move, int bonus)
{
    const int pct1 = Tune::get(Tune::H_CONT1);
    const int pct2 = Tune::get(Tune::H_CONT2);
    if (!pct1 && !pct2)
        return;
    const int mi = contHistoryIndex(move);
    if (mi < 0)
        return;

    Color self = board.sideToMove();
    if (pct1) {
        if (const int pi = contHistoryIndex(board.getRecentMove(0)); pi >= 0)
            searchData->cont1History[self][pi][mi] << bonus;
    }
    if (pct2) {
        if (const int pi = contHistoryIndex(board.getRecentMove(1)); pi >= 0)
            searchData->cont2History[self][pi][mi] << bonus;
    }
}

}  // namespace Search::AB
