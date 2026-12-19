// ---- balance points: one uninterrupted balance search, picks live on the board ----------------
// Rapfi's YXBALANCETWO is a search, not a "compute N times" API: with a long INFO TIMEOUT_TURN it
// simply keeps deepening and streams INFO PV blocks while it runs. So the page starts ONE search
// (op=balance with live=1, so the host does not cap the budget) and rebuilds the marks from every
// tick - the picks drift exactly like the official bundle, and nothing ever restarts. Pressing the
// key a second time stops the search and keeps the last picks as static marks; the user plays them
// personally, each mark clears when a stone of its own colour lands on it (undo restores it).
var BAL = { on: false, job: null, acc: [], cur: [], need: 2, depth: 0, t0: 0,
            logT: 0, logD: -1, fails: 0, stageT: 0, lastPaint: 0, watch: 0,
            lastEv: null, lastWr: null, lastEvRaw: '', curLine: null, best: null,
            cands: [], verify: null, verifyWant: 0 };


var BAL_POINT_N = (function () {
  try { var v = parseInt(localStorage.getItem('gb_bal_point_n') || '2', 10); return (v === 1) ? 1 : 2; }
  catch (e) { return 2; }
})();
function balPN() { return BAL_POINT_N; }
function balPNLabel() {
  if (!els.btn_an_baln) return;
  els.btn_an_baln.textContent = T('balPtBtn').replace('{n}', String(BAL_POINT_N));
  els.btn_an_baln.title = T('balPtHint');
  els.btn_an_baln.classList.toggle('on', !!(BAL && BAL.on));
}
function balPNSet(n) {
  BAL_POINT_N = (n === 1) ? 1 : 2;
  try { localStorage.setItem('gb_bal_point_n', String(BAL_POINT_N)); } catch (e) {}
  balPNLabel();
}
function balUI() {
  if (!els.btn_an_bal) return;
  var on = !!(typeof BAL !== 'undefined' && BAL && BAL.on);
  els.btn_an_bal.classList.toggle('on', on);
  els.btn_an_bal.textContent = on ? T('balStopShow') : T('anBalBtn');
  els.btn_an_bal.title = on ? T('balRunTip') : T('balTip');
  if (els.btn_an_baln) els.btn_an_baln.disabled = on;
  balPNLabel();
}

// A balance mark disappears only when a stone of the colour printed on it sits on that point.
// Visibility is re-derived from the board every paint, so undoing that stone brings the mark back;
// the other mark is untouched, and all of them are gone only once every colour matches.
function balMarkMatched(m) {
  if (!m || m.x == null || m.y == null) return true;
  var row = G.board[m.y];
  var v = row ? (row[m.x] | 0) : 0;
  if (!v) return false;
  var want = (m.color === 'w') ? 2 : (m.color === 'b' ? 1 : 0);
  return want ? v === want : true;   // legacy mark without colour: any stone counts
}
function balMarksLeft() {
  var n = 0;
  for (var i = 0; i < G.ana.marks.length; i++)
    if (!balMarkMatched(G.ana.marks[i])) n++;
  return n;
}

function balAbort() {
  if (typeof BAL === 'undefined' || !BAL || !BAL.on) return;
  BAL.on = false; BAL.acc = []; BAL.cur = []; BAL.curLine = null; BAL.best = null;
  BAL.cands = []; BAL.verifyWant = 0;
  balLiveStop();
  if (els.btn_an_baln) els.btn_an_baln.disabled = false;
  balUI();
}

// A real move (human or AI) invalidates the picks - stop quietly instead of leaving a dead job.
function balBoardChanged() {
  if (typeof BAL === 'undefined' || !BAL || !BAL.on) return;
  balAbort();
}

// One log line per visible improvement (or every 6 s): the engine log has 60 lines of history, and
// a live search ticks several times a second.
function balLogStat() {
  var now = Date.now();
  if (now - BAL.logT < 6000 && (BAL.depth || 0) <= BAL.logD) return;
  BAL.logT = now; BAL.logD = BAL.depth || 0;
  renderAna(T('balRunStat')
    .replace('{d}', String(BAL.depth || 0))
    .replace('{t}', String(Math.max(0, Math.round((now - BAL.t0) / 1000)))));
}

function balLiveStop() {
  if (BAL.watch) { clearTimeout(BAL.watch); BAL.watch = 0; }
  if (BAL.job) { try { BAL.job.stop(); } catch (e) {} BAL.job = null; }
}

function balLiveRun(body, onTick, onEnd) {
  return LocalAI.balanceLive(body, onTick, onEnd);
}

// The board the current stage searches: the real position plus the points already committed.
function balStageBoard() {
  var b = G.board.map(function (r) { return r.slice(); });
  for (var i = 0; i < BAL.acc.length; i++) {
    var m = BAL.acc[i];
    if (m && m.x != null) b[m.y][m.x] = (m.color === 'b') ? 1 : 2;
  }
  return b;
}

// BALANCE_TWO answers with a pair: the root move plus its balanced reply, which are the first two
// coordinates of the streamed BESTLINE.
function balPairOf(res) {
  var c = (res && res.candidates) ? res.candidates[0] : null;
  if (!c || !c.line || c.line.length < 2) return null;
  var a = c.line[0], b = c.line[1];
  if (!a || !b) return null;
  var bd = balStageBoard();
  if (!bd[a[1]] || !bd[b[1]]) return null;
  if (bd[a[1]][a[0]] || bd[b[1]][b[0]]) return null;
  return [a, b];
}

function balMarksAll() {
  var out = BAL.acc.slice();
  var base = G.moves.length + out.length;
  for (var i = 0; i < BAL.cur.length; i++) {
    var p = BAL.cur[i];
    out.push({ x: p[0], y: p[1], seq: String(out.length + 1),
               color: ((base + i) % 2 === 0) ? 'b' : 'w' });
  }
  // Never show more points than the user asked for (the pair can overshoot by one).
  return out.slice(0, Math.max(1, BAL.need || out.length));
}

function balCommitCur() {
  if (!BAL.cur.length) return;
  BAL.acc = balMarksAll();
  BAL.cur = [];
}

// Balance accuracy: the search is no longer capped by MAX_NODE (see host BuildAskCmds), so paired results keep updating as depth grows; stopping keeps the deepest frame, matching the marks on screen (typically depth 28-32 vs 24-25 when the reference bundle was capped at 2.5M nodes).
function balKeepBest(pr, evn) {
  if (!pr || !pr.length) return;
  BAL.best = { pv: pr.slice(), depth: BAL.depth || 0, ev: (typeof evn === 'number') ? evn : null };
}

// Every distinct pair the live search streamed is kept (newest last, six at most). The stop path
// re-ranks them with independent deep searches instead of trusting the last frame: the balance
// search only optimises |balanced value| at its own (shallow) depth, so its final pair is not
// necessarily the one that still looks even when both halves are re-searched on their own.
function balNotePair(p) {
  if (!p || p.length < 2) return;
  var key = (p[0][0] | 0) + ',' + (p[0][1] | 0) + '-' + (p[1][0] | 0) + ',' + (p[1][1] | 0);
  for (var i = 0; i < BAL.cands.length; i++) if (BAL.cands[i].key === key) return;
  BAL.cands.push({ key: key, pv: [[p[0][0] | 0, p[0][1] | 0], [p[1][0] | 0, p[1][1] | 0]],
                   depth: BAL.depth || 0 });
  if (BAL.cands.length > 6) BAL.cands.shift();
}

function balOnTick(res, gen, bv) {
  if (!BAL.on || gen !== G.ana.gen) return;
  if (BAL.watch) { clearTimeout(BAL.watch); BAL.watch = 0; }
  if (G.moves.length !== bv) { balLiveStop(); return; }
  var d = (res && res.depth) || 0;
  if (d > BAL.depth) { BAL.depth = d; BAL.stageT = Date.now(); }
  
  var c0b = (res && res.candidates && res.candidates[0]) || null;
  if (c0b) {
    
    if (typeof c0b.eval === 'string' && c0b.eval) BAL.lastEvRaw = c0b.eval;
    var evn = evalNum(c0b.eval);
    if (!isNaN(evn)) BAL.lastEv = evn;
        if (c0b.wrKnown && typeof c0b.winrate === 'number') BAL.lastWr = c0b.winrate;
  }
  
  if (c0b && c0b.line && c0b.line.length)
    BAL.curLine = c0b.line.map(function (q) { return [q[0] | 0, q[1] | 0]; });
  var pr = balPairOf(res);
  var now = Date.now();
  if (pr) {
    BAL.cur = pr;
    balNotePair(pr);
    balKeepBest(pr, evalNum((c0b && c0b.eval) || ''));
    if (now - BAL.lastPaint >= 150) {
      BAL.lastPaint = now;
      balSetMarks(balMarksAll());
      paint();
    }
  }
  balLogStat();
  balMaybeAdvance(gen);
}

// More points than one pair: once the current stage has stopped improving for a few seconds, take
// its pair, extend the board and let the same live search continue on the new position. Invisible
// to the user (no round counter), and never triggered for the default 2-point setting.
function balMaybeAdvance(gen) {
  if (BAL.acc.length + 2 >= BAL.need) return;
  if (!BAL.cur.length) return;
  if (Date.now() - BAL.stageT < 4000) return;
  balCommitCur();
  balSetMarks(balMarksAll());
  paint();
  balLiveStop();
  balLiveStart(gen);
}

function balLiveStart(gen) {
  var bv = G.moves.length;                 // the real game must not move under us
  var mvN = bv + BAL.acc.length;
  var side = (mvN % 2 === 0) ? 1 : 2;
  BAL.cur = [];
  BAL.best = null;
  BAL.stageT = Date.now();
  // ---- the balance lane is its own channel ----
  // n:1 + mode 'two' -> host sends YXBALANCETWO (topN is forced to 1 there: the pair *is* the
  // result, not a multi-PV list), turnMs is the full per-turn budget so nothing can scale it down
  // with the analysis point count (nbest), bias 0 = the plain "closest to dead even" objective,
  // and the candidate range is forwarded verbatim (no widening: the reference generator searches
  // the user's own Candidate Range too).
  BAL.job = balLiveRun({
    board: balStageBoard(), moveList: [], n: 1, mode: 'two', rule: engineRule(), bias: 0,
    turnMs: 3600000,
    live: 1, side: side, lane: 'main', cid: 'calc-bal-live-' + mvN + '-' + BAL.acc.length,
  }, function (res) { balOnTick(res, gen, bv); }, function (ev) { balOnEnd(ev, gen); });
  // Safety net: if the engine does not stream anything within a few seconds, this build's
  // answer path is one-shot - fall back to plain pair requests instead of sitting there silently.
  // The host now publishes every `MESSAGE Depth | Eval | PV` line as a tick, so the first one arrives
  // well under a second; the window is generous only because the machine may be saturated.
  if (BAL.watch) clearTimeout(BAL.watch);
  BAL.watch = setTimeout(function () {
    BAL.watch = 0;
    if (!BAL.on || gen !== G.ana.gen) return;
    if (BAL.depth || BAL.cur.length) return;
    balLiveStop();
    BAL.fails = 99;
    balFallback(gen);
  }, 6000);
}

// Fell back to one-shot pair requests (engine did not stream): same picks, no live drift.
async function balFallback(gen) {
  var need = BAL.need;
  var bm = balStageBoard();
  var ply = G.moves.length + BAL.acc.length;
  var out = BAL.acc.slice();
  var depth = BAL.depth;
  while (out.length < need && BAL.on && gen === G.ana.gen) {
    var cur = out.length;
    var j = null;
    try {
      j = await apiBalance({
        board: bm, moveList: [], n: 1, mode: 'two', rule: engineRule(),
        turnMs: 1200, lane: 'main', cid: 'calc-bal-fb-' + ply + '-' + cur,
        side: ((ply + cur) % 2 === 0) ? 1 : 2,
      }, 30000);
    } catch (e) { j = null; }
    if (!BAL.on || gen !== G.ana.gen) return;
    if (!j || !j.moves || !j.moves.length) break;
    depth = Math.max(depth, j.depth || 0);
    var added = 0;
    for (var k = 0; k < j.moves.length && out.length < need; k++) {
      var p = j.moves[k];
      if (!p || bm[p[1]][p[0]]) continue;
      var sideK = ((ply + out.length) % 2 === 0) ? 1 : 2;
      bm[p[1]][p[0]] = sideK;
      out.push({ x: p[0], y: p[1], seq: String(out.length + 1), color: sideK === 1 ? 'b' : 'w' });
      added++;
    }
    if (!added) break;
  }
  if (!BAL.on || gen !== G.ana.gen) return;
  BAL.acc = out;
  BAL.depth = depth;
  balSetMarks(balMarksAll());
  paint();
  balLogStat();
  if (!out.length) { balFinish(); renderAna(T('anBalNoEngine')); paint(); }
}

// Official balance window: Rapfi's opening generator only accepts |eval| <= 50.
function balOutOfWindow() {
  var v = BAL.lastEv;
  return (typeof v === 'number' && isFinite(v) && Math.abs(v) > 50);
}
function balNoFitMsg() {
  var v = (typeof BAL.lastEv === 'number' && isFinite(BAL.lastEv))
    ? Math.abs(Math.round(BAL.lastEv)) : '>50';
  return T('anBalNoFit').replace('{v}', String(v));
}
/* ---------------- independent verification of a balance pair ----------------
   The balance search only knows its own (shallow, |balanced value| driven) verdict, and the
   win rate it prints belongs to that balanced value - ~50 % by construction, not the real
   score of the position. So the stop path re-searches the pair it can see:
     wr1 = plain deep search of  board + A          (opponent to move)
     wr2 = plain deep search of  board + A + B      (the pair's first side to move)
   and keeps the pair that survives both checks best:
     even = |wr2 - 0.5|         the pair must leave the game dead even      (this is the score)
     dev  = |(1 - wr1) - wr2|   "A's equity == 1 - B's equity", reported only: with BALANCE_TWO
                                the first point is a deliberately losing move that the reply
                                compensates, so 1 - wr1 is near 0 by design and cannot reach wr2
   The marks then carry those measured numbers instead of the balance-value ones. */
var BAL_VERIFY_MS = 2200;      // per verification search
var BAL_VERIFY_MAX = 2;        // candidate pairs re-searched at most (keeps the stop path < 9 s)
var BAL_VERIFY_GOOD = 0.05;    // stop early once the deepest pair is this even
var BAL_VERIFY_TIE = 0.02;     // measured evenness this close counts as a tie -> keep the deeper pair
var BAL_VERIFY_TRUST = 0.12;   // only repaint the badges when the measured pair is this balanced

// base = the position the balance search worked on (before the picks were committed), side = the
// side to move there. Both are captured on stop, so verification never sees the picks as stones.
function balBoardPlus(base, side, pv, n) {
  var b = base.map(function (r) { return r.slice(); });
  for (var i = 0; i < n && i < pv.length; i++) {
    var p = pv[i];
    if (!b[p[1]] || b[p[1]][p[0]]) return null;      // stale pair (a stone already sits there)
    b[p[1]][p[0]] = (i % 2 === 0) ? side : (3 - side);
  }
  return b;
}
function balWrOf(res) {
  var c = (res && res.candidates && res.candidates[0]) || null;
  if (!c) return null;
  if (c.wrKnown && typeof c.winrate === 'number') return c.winrate;
  var ev = evalNum(c.eval);
  return isNaN(ev) ? null : 1 / (1 + Math.exp(-ev / 200));
}
function balVerifyAsk(bd, side, tag) {
  return LocalAI.analyze({
    board: bd, moveList: [], topN: 1, rule: engineRule(), turnMs: BAL_VERIFY_MS,
    side: side, noPonder: true, key: 0, cid: 'calc-bal-ver-' + tag + '-' + Date.now(),
  }, BAL_VERIFY_MS + 12000);
}

async function balVerifyPairs(gen) {
  var base = BAL.verifyBase, side = BAL.verifySide || 1;
  if (!base) return null;
  var list = BAL.cands.slice(-BAL_VERIFY_MAX).reverse();   // newest (deepest) first
  var rows = [], tried = 0;
  for (var k = 0; k < list.length; k++) {
    if (gen !== G.ana.gen || !BAL.verifyWant) return null;
    // the user started something else (analysis / a move): never preempt it with a verification ask
    if (G.ana.busy) return null;
    var cd = list[k];
    var bA = balBoardPlus(base, side, cd.pv, 1), bAB = balBoardPlus(base, side, cd.pv, 2);
    if (!bA || !bAB) continue;
    var r1 = null, r2 = null;
    try { r1 = await balVerifyAsk(bA, 3 - side, 'a' + tried); } catch (e1) { r1 = null; }
    if (gen !== G.ana.gen || !BAL.verifyWant) return null;
    try { r2 = await balVerifyAsk(bAB, side, 'b' + tried); } catch (e2) { r2 = null; }
    if (gen !== G.ana.gen || !BAL.verifyWant) return null;
    tried++;
    var wr1 = balWrOf(r1), wr2 = balWrOf(r2);
    if (wr1 == null && wr2 == null) continue;
    var dev  = (wr1 != null && wr2 != null) ? Math.abs((1 - wr1) - wr2) : 1;
    var even = (wr2 != null) ? Math.abs(wr2 - 0.5) : 1;
    var c2 = (r2 && r2.candidates && r2.candidates[0]) || null;
    rows.push({ pv: cd.pv, wr1: wr1, wr2: wr2, dev: dev, even: even, score: even,
                depth: cd.depth, ev2: (c2 && typeof c2.eval === 'string') ? c2.eval : '' });
    // early out only when the *deepest* pair already measures well: otherwise the deeper pair
    // must stay in the running (a shallow pair can look even by luck)
    var cur = rows[rows.length - 1];
    if (cur.score <= BAL_VERIFY_GOOD && k === 0) return cur;
  }
  if (!rows.length) return null;
  // Pick by measured evenness; when two pairs are indistinguishable at this depth, keep the
  // deeper one - the balance search's own verdict is more trustworthy at higher depth.
  var best = rows[0];
  for (var i = 1; i < rows.length; i++) {
    var r = rows[i];
    if (r.score < best.score - BAL_VERIFY_TIE) best = r;
    else if (Math.abs(r.score - best.score) <= BAL_VERIFY_TIE && (r.depth || 0) > (best.depth || 0)) best = r;
  }
  return best;
}

// Re-apply the picks with the measured numbers. `row` may be null (engine gone) - then the
// engine's own pair stands and only the status line changes.
function balPaintVerified(gen, row) {
  if (gen !== G.ana.gen) return;
  var picks = BAL.acc.slice(0, BAL.need);
  if (!picks.length) return;
  var side = BAL.verifySide || 1;
  // The verified winner is not always the pair that was on screen when the search stopped:
  // re-attach the marks to the chosen pair so the numbers and the coordinates belong together.
  if (row && row.pv && picks.length >= 2 &&
      (picks[0].x !== row.pv[0][0] || picks[0].y !== row.pv[0][1] ||
       picks[1].x !== row.pv[1][0] || picks[1].y !== row.pv[1][1])) {
    picks = [{ x: row.pv[0][0], y: row.pv[0][1], seq: '1', color: side === 1 ? 'b' : 'w' },
             { x: row.pv[1][0], y: row.pv[1][1], seq: '2', color: side === 1 ? 'w' : 'b' }];
    BAL.acc = picks;
  }
  // Only rewrite the badges when the measurement is confident enough to beat the search's own
  // number (a 2.5 s re-search is not authoritative on its own); a wide spread is reported in the
  // status line instead of being painted as fact.
  var confident = !!(row && row.even != null && row.even <= BAL_VERIFY_TRUST);
  if (row) {
    BAL.verified = row;
    if (confident) for (var i = 0; i < picks.length && i < 2; i++) {
      var mine = (i === 0) ? side : (3 - side);
      var wr2 = row.wr2;
      picks[i].wr = null;
      picks[i].wrFinal = (wr2 == null) ? null : (mine === side ? wr2 : 1 - wr2);
      picks[i].ev = null;
      picks[i].evRaw = row.ev2 || '';
    }
  }
  balSetMarks(picks);
  G.ana.kind = 'bal';
  paint();
  var txt = balDoneMsg(picks.length, picks.map(function (m) { return coordName(m.x, m.y); }), null);
  if (row) {
    var eq = (row.wr2 == null) ? '–' : Math.round(row.wr2 * 100) + '%';
    txt += T(confident ? 'balVerified' : 'balVerifyWarn')
      .replace('{wr}', eq)
      .replace('{dev}', (row.even * 100).toFixed(1))
      .replace('{d}', String(row.depth || BAL.depth || 0));
  } else {
    txt += T('balVerifyFail');
  }
  renderAna(txt + T('anBalColor') + T('balKept'));
}

function balFinalizePicks(gen) {
  if (gen !== G.ana.gen) return;
  // 停止时用最深一帧（与屏幕一致）；balKeepBest 维护的就是它。
  if (BAL.best && BAL.best.pv && BAL.best.pv.length >= 2) {
    BAL.cur = BAL.best.pv.slice(0, 2);
    if (typeof BAL.best.ev === 'number') BAL.lastEv = BAL.best.ev;
  }
  balCommitCur();
  var picks = BAL.acc.slice(0, BAL.need);
  balFinish();
  if (!picks.length || balOutOfWindow()) {
    renderAna(picks.length ? balNoFitMsg() : T('anBalNoEngine'));
    paint();
    return;
  }
  balSetMarks(picks);
  G.ana.kind = 'bal';
  paint();
  renderAna(balDoneMsg(picks.length, picks.map(function (m) { return coordName(m.x, m.y); }), null) +
    T('anBalColor') + T('balKept'));
  // Independent deep re-search of the streamed pairs: the marks end up carrying measured
  // win rates, and a pair that only looked balanced at the search's own depth is replaced by
  // the one that still is when both halves are searched again. The base position is captured
  // before the picks are committed so verification never mistakes them for played stones.
  if (picks.length >= 2 && BAL.cands.length && !BAL.verified && !BAL.verifyWant) {
    BAL.verifyBase = balStageBoard();   // BAL.acc still holds only the earlier stages here
    BAL.verifySide = (G.moves.length % 2 === 0) ? 1 : 2;
    BAL.verifyWant = gen;
    renderAna(balDoneMsg(picks.length, picks.map(function (m) { return coordName(m.x, m.y); }), null) +
      T('balVerifying'));
    balVerifyPairs(gen).then(function (row) {
      if (gen !== G.ana.gen || BAL.verifyWant !== gen) return;
      BAL.verifyWant = 0;
      balPaintVerified(gen, row);
    }, function () { BAL.verifyWant = 0; });
  }
}

function balOnEnd(ev, gen) {
  BAL.job = null;
  if (!BAL.on || gen !== G.ana.gen) return;
  // Node-capped official balance search finished by itself: finalize with the window check.
  if (ev && !ev.error && !ev.superseded && !ev.stopped &&
      ev.candidates && ev.candidates.length) {
    balFinalizePicks(gen);
    return;
  }
  // Superseded by a move / the AI, or the engine dropped the search: retry, then report.
  if (++BAL.fails <= 2) {
    setTimeout(function () { if (BAL.on && gen === G.ana.gen && !BAL.job) balLiveStart(gen); }, 400);
    return;
  }
  balFinish();
  renderAna(T('anBalNoEngine'));
  paint();
}

function balFinish() {
  BAL.on = false;
  balUI();
  if (els.btn_an_baln) els.btn_an_baln.disabled = false;
  balPNLabel();
  /* Marks / routes stay; the stop path re-attaches them as static marks (kind 'bal'). */
  G.ana.busy = false; G.ana.kind = '';
  anaMark(null);
}

// Empty board: the balanced opening comes from the official opening chain, not from a deep search,
// so it is a single quick pass.
async function balOpenStart(gen) {
  var marksE = [];
  try { marksE = await openBalChain(engineRule(), engineTurnMs(Math.max(2000, S.turnMs || 2000)), gen); } catch (e) { marksE = []; }
  if (!BAL.on || gen !== G.ana.gen) return;
  if (marksE.length < 3) {
    var cyB = (N - 1) >> 1;
    marksE = [{ x: cyB, y: cyB, color: 'b', seq: '1' }];
    var fbk = BAL_OPEN_TJ[Math.floor(Math.random() * BAL_OPEN_TJ.length)];
    marksE.push({ x: fbk[1][0], y: fbk[1][1], color: 'w', seq: '2' });
    marksE.push({ x: fbk[2][0], y: fbk[2][1], color: 'b', seq: '3' });
  }
  BAL.acc = marksE.slice(0, BAL.need);
  balSetMarks(BAL.acc);
  paint();
  renderAna(T('balOpenDone'));
}

function balToggle() {
  if (BAL.on) {
    var stopGen = ++G.ana.gen;
    BAL.on = false;
    balLiveStop();
    balFinalizePicks(stopGen);
    return;
  }
  if (!anaGuard(0)) return;
      if (BATCH.running && !BATCH.pause) batchPauseForManual();
  if (RVA_JOB) { try { rvaJobStopAll(); } catch (eJB) {} }
  else { try { rvaJobCancelQueueOnly(); } catch (eJQ) {} }
  anaSolo('bal');
  aiStandDown();
  BAL.on = true; BAL.acc = []; BAL.cur = []; BAL.depth = 0; BAL.curLine = null; BAL.best = null;
  BAL.cands = []; BAL.verified = null; BAL.verifyWant = 0;
  BAL.lastEv = null; BAL.lastWr = null; BAL.lastEvRaw = '';
  BAL.t0 = Date.now(); BAL.logT = 0; BAL.logD = -1; BAL.fails = 0; BAL.lastPaint = 0;
    BAL.need = !G.moves.length ? 3 : Math.max(1, Math.min(2, balPN()));
  var gen = ++G.ana.gen;
  if (els.btn_an_baln) els.btn_an_baln.disabled = true;
  G.ana.busy = true; G.ana.kind = 'bal';
  G.ana.marks = []; G.ana.rows = [];
  setPvLine([]);
  anaMark(els.btn_an_bal);
  balUI();
  renderAna(T('balStart'));
  paint();
  if (!G.moves.length) balOpenStart(gen); else balLiveStart(gen);
}

function balSetMarks(arr) {
  var WHITE_DISC = 'rgba(70,190,255,.95)';
  G.ana.balBase = G.moves.length;   // these marks belong to THIS board state
  
  var raw = (typeof BAL.lastEvRaw === 'string' && BAL.lastEvRaw) ? BAL.lastEvRaw : '';
  var baseEv = (typeof BAL.lastEv === 'number') ? BAL.lastEv : null;
  var baseWr = (typeof BAL.lastWr === 'number') ? BAL.lastWr : null;
  var line0 = (BAL && BAL.curLine && BAL.curLine.length > 1)
    ? BAL.curLine.map(function (q) { return [q[0] | 0, q[1] | 0]; }) : null;
  var vals = arr.map(function (m, i) {
    var flip = (i % 2 === 1);
    var evOwn = (typeof m.ev === 'number') ? m.ev : null;
    var ev = evOwn != null ? (flip ? -evOwn : evOwn) : baseEv;
    var sc = '';
    if (typeof m.evRaw === 'string' && m.evRaw) sc = flip ? flipEvalText(m.evRaw) : fmtEval(m.evRaw);
    else if (raw) sc = flip ? flipEvalText(raw) : fmtEval(raw);
    else if (ev != null) sc = fmtEval(ev);
    var wrv = (typeof m.wr === 'number') ? m.wr : baseWr;
    var wrNum = (typeof m.wrFinal === 'number') ? m.wrFinal
                             : (wrv != null) ? (flip ? 1 - wrv : wrv)
                             : (ev == null ? null : 1 / (1 + Math.exp(-ev / 200)));
    return { sc: sc, wrNum: wrNum };
  });
  G.ana.marks = arr.map(function (m, i) {
    var wrv = vals[i].wrNum, scv = vals[i].sc;
    return { x: m.x, y: m.y, badge: m.seq || String(i + 1),
             label: (wrv == null) ? '…' : (Math.round(wrv * 100) + '%'),
             sub: scv || (wrv == null ? '' : '–'),
             tier: -1, inline: true,
             color: (m.color === 'w') ? 'w' : 'b',
             col: m.color === 'b' ? null : WHITE_DISC };
  });
  G.ana.rows = arr.map(function (m, i) {
    return { i: i, badge: m.seq, coord: coordName(m.x, m.y), eval: '', pv: '', tier: -1,
             col: m.color === 'b' ? null : WHITE_DISC };
  });
  
  var rrows = arr.map(function (m, i) {
    var line = (i === 0 && line0) ? line0.slice() : [[m.x, m.y]];
    return {
      coord: [m.x, m.y], depth: BAL.depth || 0,
      wr: vals[i].wrNum, ev: vals[i].sc || '–', line: line,
      side: (m.color === 'b') ? 1 : 2,
    };
  });
  rtSetBal(rrows);
  if (linkSessionOn() && arr.length) {
    var gm2 = null;
    try { var bb = els.board.getBoundingClientRect(); gm2 = { gap: Math.round(bb.width / 14) }; } catch (e) { gm2 = { gap: 40 }; }
    var cellsP = arr.map(function (m) { return m.x + ',' + m.y + ',' + m.seq + ',' + m.color + ',' + (m.ev || ''); });
    tellHost({ type: 'balance', on: true, gap: gm2.gap, cells: cellsP.join(';') });
  }
}

function wireAnalysis() {
  if (els.btn_fwd_clear) els.btn_fwd_clear.onclick = function () { clearAllMarks(); };
  // The card key and the board key are the same switch: both call liveAnaToggle() and both
  // mirror LIVE_AN through anaCalcUI()/liveAnaUI(), so label, .on and disabled never diverge.
  if (els.btn_an_calc) els.btn_an_calc.onclick = function () { liveAnaToggle(); };
  els.btn_an_defend.onclick = function () {
    if (G.ana.busy && G.ana.kind === 'defend') { anaDefendStop(); return; }
    aiStandDown(); anaDefend(true);
  };
  els.btn_an_bal.onclick = function () { balToggle(); };

  balUI();
  balPNLabel();
  
  if (els.btn_an_baln) els.btn_an_baln.onclick = function () {
    if (BAL && BAL.on) return;
    var n = (BAL_POINT_N === 1) ? 2 : 1;
    balPNSet(n);
    toast(T('anBalnSet').replace('{n}', String(n)));
  };
  els.num_nbest.onchange = function () {
    S.nbest = Math.max(1, Math.min(MAX_AN_POINTS, Math.round(+els.num_nbest.value || 3)));
    els.num_nbest.value = String(S.nbest);
    if (els.sel_multiPv) els.sel_multiPv.value = String(S.nbest);
    save();
  };
  els.num_nbest.value = String(anaIp());
  renderAna(T('anIdle'), true);
  rtRender();
  try { anaCalcUI(); } catch (eAC) {}
}

function gbOf(mb) { mb = mb | 0; return mb >= 1024 ? (mb / 1024).toFixed(1) + ' GB' : mb + ' MB'; }

function kbStr(kb) {
  kb = kb | 0;
  if (kb <= 0) return '—';
  return kb >= 1024 ? (kb / 1024).toFixed(0) + 'MB' : kb + 'KB';
}

function sysInfoCards() {
  var s = G.sysInfo;
  if (!s) return null;
  var ca = s.cache || {};
  var isa = s.isa || {};

  var cpuSub = T('abSysCores').replace('{p}', s.physCores | 0).replace('{l}', s.logiCores | 0);
  if (s.mhz) cpuSub += ' · ' + (s.mhz / 1000).toFixed(2) + 'GHz';
  if (ca.l1 || ca.l2 || ca.l3) {
    cpuSub += ' · ' + T('abSysCache')
      .replace('{a}', kbStr(ca.l1)).replace('{b}', kbStr(ca.l2)).replace('{c}', kbStr(ca.l3));
  }

  var isaMain = ['AVX2 ' + (isa.avx2 ? '✓' : '✗'),
                 'AVX-512 ' + (isa.avx512 ? '✓' : '✗'),
                 'VNNI ' + ((isa.avxvnni || isa.avx512vnni) ? '✓' : '✗')].join(' · ');
  var isaSub = T('abSysEngine') + ' ' +
    (s.native ? (s.variant || T('sysNative')) + '（' + T('sysNative') +
                (s.variantBench && s.variantBench === s.variant ? ' · ' + T('sysBench') : '') + '）'
              : T('sysWasm'));

  var memSub = T('abSysUsed').replace('{u}', s.memLoad | 0).replace('{a}', gbOf(s.memAvailMB));

  var osLine = (s.osName || '') + (s.osBuild ? ' (build ' + s.osBuild + ')' : '');
  if (s.diskFreeGB) osLine += ' · ' + T('sysDisk') + ' ' + s.diskFreeGB + 'GB';
  return {
    cpu: s.cpuName || T('sysUnknown'), cpuSub: cpuSub,
    isa: isaMain, isaSub: isaSub,
    mem: gbOf(s.memTotalMB), memSub: memSub,
    os: osLine || T('sysUnknown'),
  };
}

function sysCardsHtml() {
  var c = sysInfoCards();
  if (!c) return '';
  function card(title, main, sub) {
    return '<div class="ab-sys-c"><div class="ab-sys-t">' + escHtml(title) +
           '</div><div class="ab-sys-v">' + escHtml(main) +
           '</div><div class="ab-sys-s">' + escHtml(sub) + '</div></div>';
  }
  return '<div class="ab-sys">' +
           card(T('abSysCpu'), c.cpu, c.cpuSub) +
           card(T('abSysIsa'), c.isa, c.isaSub) +
           card(T('abSysMem'), c.mem, c.memSub) +
         '</div>' +
         '<div class="ab-lic">' + escHtml(c.os) + '</div>';
}

function renderSysInfo() {
  var el = els.sysInfo;
  if (!el) return;
  el.innerHTML = sysCardsHtml();
}

function renderAboutSys() {
  var cards = sysCardsHtml();
  if (!cards) return '<div class="ab-h2">' + escHtml(T('abSys')) + '</div>' +
                 '<div class="ab-lic">' + escHtml(T('abSysNone')) + '</div>';
  return '<div class="ab-h2">' + escHtml(T('abSys')) + '</div>' + cards;
}

var HASH_FLOOR_MB = 64;

function renderHashInfo() {
  var el = els.hashInfo;
  if (!el) return;
  var fullMB = (G.hashEffMB || S.hashMB) | 0;
  var h = '<div class="si-r"><span class="si-k">' + escHtml(T('hmExcl')) +
          '</span><span class="si-v">' + escHtml(T('hmExclVal').replace('{m}', fullMB)) +
          '</span></div>';
  h += '<div class="si-r"><span class="si-k">' + escHtml(T('hmFloor')) +
       '</span><span class="si-v">' + escHtml(T('hmFloorVal').replace('{m}', HASH_FLOOR_MB)) +
       '</span></div>';
  var si = G.sysInfo || {};
  var tot = si.memTotalMB | 0, av = si.memAvailMB | 0;

  var sumMB = fullMB + HASH_FLOOR_MB * 2;
  var line = T('hmSum') + ' ' + sumMB + 'MB';

  if (tot > 0) line += ' · ' + T('sysMem') + ' ' + (tot >= 1024 ? (tot / 1024).toFixed(1) + 'GB' : tot + 'MB') +
                       ' · ' + T('sysAvail') + ' ' + (av >= 1024 ? (av / 1024).toFixed(1) + 'GB' : av + 'MB') +
                       ' · ' + T('hmPct') + ' ' + (sumMB / tot * 100).toFixed(1) + '%';
  h += '<div class="si-r"><span class="si-k">' + escHtml(T('hmUse')) +
       '</span><span class="si-v">' + escHtml(line) + '</span></div>';
  el.innerHTML = h;
}

function buildSelects() {
  var host = G.host || {};
  // Threads/hash: the host-persisted value is the single source of truth. Page localStorage is
  // unreliable - Chromium commits DOMStorage lazily (~5s) while the app terminates the WebView2
  // child on exit, so an uncommitted write is lost (observed: set 5 -> restart read back 3).
  // The host writes it synchronously on engineConfig (host.cpp SaveEnginePrefs) and sends it
  // back with the handshake; prefer it here, and keep the local dedicated key as a fallback.
  var _e = enginePrefGet();
  if (_e.cores >= MIN_THREADS) S.cores = _e.cores;
  if (_e.hashMB >= 1) S.hashMB = _e.hashMB;
  if (host.userThreads >= MIN_THREADS) S.cores = host.userThreads;
  if (host.userHashMB >= 1) S.hashMB = host.userHashMB;
  if (host.userThreads >= MIN_THREADS || host.userHashMB >= 1) enginePrefSet(S.cores, S.hashMB);
  if (!(host.threadsMax >= 1)) return;
  renderSysInfo();
  var maxT = Math.max(1, host.threadsMax || 1);
  //     t=10 2879K nps / d22  ·  t=12 3567K / d29  ·  t=14~16 4.0M+ / d30
    var physC = Math.max(0, host.physCores | 0);
  var lowCores = (physC > 1) ? (S.cores < physC) : (S.cores >= 10 && S.cores <= 12);
  if (lowCores && maxT > S.cores && !migFlag('threadsTopo4')) {
    var _oldCores = S.cores;
    S.cores = maxT;
    try { enginePrefSet(S.cores, S.hashMB); } catch (eTT0) {}
    try { save(); } catch (eTT) {}
    try { console.log('[threads] topo migrate ' + _oldCores + ' -> ' + maxT); } catch (eTT2) {}
  }
  // 4.60+: default is half of the logical processors (the ceiling stays at maxT).
  // 4.59 auto-moved profiles at the old physical-core default up to the full logical
  // ceiling; restore those to the new half default once (threadsTopo6). Fresh profiles
  // have no stored S.cores yet and simply receive factoryT below.
  var factoryT = (host.threadsDefault >= 1 && host.threadsDefault <= maxT) ? host.threadsDefault : maxT;
  if (factoryT < MIN_THREADS) factoryT = Math.min(maxT, MIN_THREADS);
  if (maxT > 1 && S.cores === maxT && maxT !== factoryT && !migFlag('threadsTopo6')) {
    var _oldT5 = S.cores;
    S.cores = factoryT;
    try { enginePrefSet(S.cores, S.hashMB); } catch (eTT50) {}
    try { save(); } catch (eTT51) {}
    try { applyEngineConfig(); } catch (eTT52) {}
    try { console.log('[threads] smt default ' + _oldT5 + ' -> ' + factoryT); } catch (eTT53) {}
  }
  if (!(S.cores >= MIN_THREADS)) { S.cores = factoryT; enginePrefSet(S.cores, S.hashMB); save(); }
  var effT = Math.max(Math.min(MIN_THREADS, maxT), Math.min(S.cores, maxT));
  // Same rule as hash: never keep a stored thread count the host will silently clamp
  // (old profiles could hold 10/12 on an 8-core machine while the picker showed 8).
  if (S.cores !== effT) {
    S.cores = effT;
    try { enginePrefSet(S.cores, S.hashMB); } catch (eT1) {}
    try { save(); } catch (eT2) {}
    try { applyEngineConfig(); } catch (eT3) {}
  }
  var html = '';
  for (var t = Math.min(MIN_THREADS, maxT); t <= maxT; t++) {
    html += '<option value="' + t + '"' + (t === effT ? ' selected' : '') + '>' + t + '</option>';
  }
  els.sel_cores.innerHTML = html;

  if (els.coresHint)
    els.coresHint.textContent = T('coresHint')
      .replace('{n}', String(host.cpu || 0)).replace('{m}', String(maxT));

        var memMB = host.memMB | 0;
  var maxH = 8192;
  var hs = [128, 256, 512, 1024, 1536, 2048, 2560, 3072, 3584, 4096, 4608, 5120, 6144, 7168, 8192];

  // RAM-aware hash cap: grey out any option the machine cannot feed.
  // cap = min(8GB hard limit, 80% of RAM, RAM minus 2GB system reserve).
  var capMB = maxH;
  if (memMB > 0) {
    var byPct = Math.floor(memMB * 0.8);
    var byRes = Math.max(0, memMB - 2048);
    capMB = Math.min(maxH, byPct, byRes);
  }
    if (!migFlag('hashTuned512') && S.hashMB > 512 && S.hashMB <= capMB) {
    S.hashMB = 512;
    enginePrefSet(S.cores, S.hashMB);
    save();
  }
  var effH = (S.hashMB && hs.indexOf(S.hashMB) >= 0 && S.hashMB <= capMB)
    ? S.hashMB
    : (hs.filter(function (h) { return h <= Math.min(capMB, 512); }).pop() || 512);
  if (!S.hashMB) { S.hashMB = Math.min(512, capMB); enginePrefSet(S.cores, S.hashMB); save(); effH = S.hashMB; }
  // Keep the stored value equal to what the dropdown shows and what the host will use:
  // a stale/unsupported/over-cap value used to stay in S.hashMB while the UI showed the
  // fallback, so the picker and the engine disagreed. Clamp visibly and re-apply.
  if (S.hashMB !== effH) {
    S.hashMB = effH;
    try { enginePrefSet(S.cores, S.hashMB); } catch (eH1) {}
    try { save(); } catch (eH2) {}
    try { applyEngineConfig(); } catch (eH3) {}
  }
  els.sel_hash.innerHTML = hs.map(function (h) {
    var off = (h > capMB);
    return '<option value="' + h + '"' + (h === effH ? ' selected' : '') +
           (off ? ' disabled' : '') + '>' + h + ' MB</option>';
  }).join('');
  G.hashEffMB = effH;

  if (S.hashMul !== undefined) { delete S.hashMul; save(); }
  renderHashInfo();

  fillVariantSelect();
  var wOpt = weightsPrefGet() || defaultWeightsMode();
  if (els.sel_weights) {
    els.sel_weights.innerHTML =
      '<option value="nnue"' + (wOpt === 'nnue' ? ' selected' : '') + '>' + T('wNnue') + '</option>' +
      '<option value="classic"' + (wOpt === 'classic' ? ' selected' : '') + '>' + T('wClassic') + '</option>';
  }

  var CR_LABELS = ['cr2', 'cr2l3', 'cr3', 'cr3l4', 'cr4', 'crFull'];
  var crNow = (S.candRange >= 0 && S.candRange <= 5) ? S.candRange : 3;
  S.candRange = crNow;
  if (els.sel_candRange) {
    els.sel_candRange.innerHTML = CR_LABELS.map(function (k, i) {
      return '<option value="' + i + '"' + (i === crNow ? ' selected' : '') + '>' + T(k) + '</option>';
    }).join('');
    els.sel_candRange.title = T('candRangeHint');
  }
  if (els.multiPvHint) els.multiPvHint.textContent = T('multiPvHint');
  if (!migFlag('multiPv3') && (S.nbest === undefined || S.nbest === 4)) { S.nbest = 3; save(); }
  var mpNow = Math.max(1, Math.min(MAX_AN_POINTS, Math.round(+S.nbest || 3)));
  S.nbest = mpNow;
  if (els.sel_multiPv) els.sel_multiPv.value = String(mpNow);
  var MD_OPTS = [0, 24, 32, 40, 48, 56, 64, 72, 88, 100];
  var mdNow = S.maxDepth;
  if (!(mdNow === 0 || (mdNow >= 4 && mdNow <= 128))) mdNow = 100;
  S.maxDepth = mdNow;
  if (els.sel_maxDepth) {
    els.sel_maxDepth.innerHTML = MD_OPTS.map(function (v) {
      return '<option value="' + v + '"' + (v === mdNow ? ' selected' : '') + '>' +
             (v ? String(v) : T('mdNone')) + '</option>';
    }).join('');
    selSyncCustom(els.sel_maxDepth, mdNow, function (x) { return String(x); });
  }
  if (els.inp_maxDepth) els.inp_maxDepth.value = mdNow ? String(mdNow) : '';
      var MN_OPTS = [0, 16000000, 64000000, 128000000, 256000000, 512000000, 768000000, 1024000000];
  var mnNow = S.maxNodes;
  if (!(mnNow === 0 || (mnNow >= 100000 && mnNow <= 4096000000))) mnNow = 0;
  S.maxNodes = mnNow;
  if (els.sel_maxNodes) {
    els.sel_maxNodes.innerHTML = MN_OPTS.map(function (v) {
      return '<option value="' + v + '"' + (v === mnNow ? ' selected' : '') + '>' +
             (v ? (v / 1000000) + 'M' : T('mnNone')) + '</option>';
    }).join('');
    selSyncCustom(els.sel_maxNodes, mnNow, function (x) { return (x / 1000000) + 'M'; });
  }
  if (els.inp_maxNodes) els.inp_maxNodes.value = mnNow ? String(+(mnNow / 1000000).toFixed(1)) : '';

  applyEngineConfig();
}

// ---- 棋风 (Yixin-style threat check) buttons: 检查VCF / 检查VCT ----
// Neither button pressed = pure engine evaluation (the default). One pressed = that recon mode;
// pressing the active one clears it, and the two are mutually exclusive.
// The pick lives in S.style (persisted), goes to the engine through the config channel
// (applyEngineConfig -> LocalAI.config -> host `op:config` -> INFO VCT_RECON) and drives the
// VCF / VCT reconnaissance the live analysis runs before each round (96-live.js).
function styleBtnSync() {
  var v = styleNow();
  var on = { btn_styleVcf: v === 1, btn_styleVct: v === 2 };
  Object.keys(on).forEach(function (id) {
    var b = els[id]; if (!b) return;
    b.classList.toggle('on', !!on[id]);
    b.setAttribute('aria-pressed', on[id] ? 'true' : 'false');
  });
}
function styleSet(v) {
  v = (v === 1 || v === 2) ? v : 0;
  var changed = (styleNow() !== v);
  S.style = v;
  styleBtnSync();
  save();
  applyEngineConfig();
  // A style switch must show up in the numbers: restart the live session so the new
  // VCF / VCT reconnaissance runs on this position and the routes / win rates refresh.
  if (changed) { try { liveAnaTouch(0); } catch (eST) {} }
}

function boot() {
  grab();

  if (els.t_ver) els.t_ver.textContent = 'v' + APP_VERSION;
  LocalAI.boot();

  try {
    try { localStorage.removeItem('gbcalc.settings.link.v1'); } catch (eOld) {}   // legacy link key
    var st = JSON.parse(localStorage.getItem(settingsKey()) || '{}');
    for (var k in st) if (S.hasOwnProperty(k)) S[k] = st[k];
    var rgBoot = loadRuleGlobal();
    if (rgBoot != null) S.rule = rgBoot;

    if (S.mode !== 'pve' && S.mode !== 'place' && S.mode !== 'endgame') S.mode = 'place';

    if (st.aiB === undefined && st.aiW === undefined && st.side !== undefined) {
      setAiSides(st.side !== 'b', st.side !== 'w');
    } else {
      setAiSides(S.aiB, S.aiW);
    }

    if (aiVsAi()) S.paused = false;
  } catch (e) {}

  // Move numbers are the default now, so switch existing profiles on once.
  if (!migFlag('showNumOn')) { S.showNum = true; try { save(); } catch (eSN) {} }
      if (!migFlag('cardsEngineOnly')) {
    try {
      var cv0 = cardVis();
      cv0.engine = 1; cv0.setup = 0; cv0.analysis = 0;
      save();
    } catch (eCV) {}
  }
      S.coach = false;

  if (!G.board) G.board = newBoard();
  enginePrefEnsure();    // seed the engine key from legacy saves (one-time)
  enginePrefApplyToS();  // threads/hash: the engine key is the source of truth
  prefsApplyToS();       // remaining global prefs as fallback
  try { applyFontVars(); } catch (eFontBoot) {}
  syncAppHeaderVar();
  initPanels();
  applyLayout();
      if (!RVA_MODE && rvaEl('rvaBatchP')) {
    try { BATCH.trainerCard = true; rvaBatchInit(); batchRender(); } catch (eHist) {}
  }
  try { applyFontPrefs(); layoutBoard(); } catch (eFontBoot2) {}
  try { syncPinKeys(); } catch (e) {}
  try { applyShowOptions(); } catch (eSO) {}

  wireColors();
  wireCards();
  wireAnalysis();

  wireBoardFileDrop();
  wireSaveShortcut();
  els.board.addEventListener('click', onBoardClick);

  els.board.addEventListener('contextmenu', function (ev) {
    ev.preventDefault();
    if (G.review) { rvGoTo(G.review.k - 1); return; }
    undoOne();
  });
  bindBoardHover();
  rtWheelIsolate();
  onLayout(function () {
    fitFont(); syncResponsiveDock(); layoutBoard(); visLayout();
  });
  bindLayoutLoop();

  if (els.btn_lang) els.btn_lang.onclick = function () { toggleLangNow(); };

  els.btn_pause.onclick = function () {

    if (aiVsAi()) {
      S.paused = !S.paused;
      save();
      refreshUI();
      if (!S.paused) maybeAi();
      return;
    }
    if (G.busy) { S.paused = true; save(); refreshUI(); return; }
    if (S.paused) { S.paused = false; save(); refreshUI(); maybeAi(); return; }
    aiAssistOnce();
  };
  // Close the AI-side popup when navigating the game so it cannot cover the board while stepping.
  function navWithPopClose(fn) {
    return function () { closeAiSidePop(); return fn.apply(this, arguments); };
  }
  els.btn_prev.onclick = navWithPopClose(stepBack);
  els.btn_next.onclick = navWithPopClose(stepForward);
  if (els.btn_first) els.btn_first.onclick = navWithPopClose(stepFirst);
  if (els.btn_last) els.btn_last.onclick = navWithPopClose(stepLast);

  els.btn_reset.onclick = function () {
    if (G.moves.length >= 2) {
      var rec = { ts: Date.now(), src: 'local', rule: S.rule, side: S.side,
                  moves: G.moves.map(function (m) { return [m.x, m.y, m.c]; }) };

      if (S.egLocked && S.egBase && S.egBase.length) {
        rec.eg = true; rec.egLen = S.egBase.length;
      }
      addRecord(rec);
      renderDrawer();
                  if (!RVA_MODE && HOST) {
        try {
          var rsg = sgfOfMoves(G.moves, S.rule, 'Meter Gomoku');
          tellHost({ type: 'saveSgf', map: true, quiet: true, onlyMap: true,
                     name: 'Trainer-' + batchNowName() + '.sgf', data: rsg, rule: (+S.rule || 0) });
          setTimeout(function () { try { batchSyncTrainerHist(); } catch (eTH) {} }, 260);
        } catch (eRSG) {}
      }
    }

    var restartSpam = noteRestartSpam();
    resetGame(false);
    openStart();
    refreshUI();

    if (!restartSpam) maybeAi();
  };
  els.btn_save.onclick = savePos;
  els.btn_save_rv.onclick = savePos;

  els.btn_rot.onclick = function () { layoutApply(ROT_CW); };

  els.btn_shift.onclick = function (e) {
    e.stopPropagation();
    closeAiSidePop();
    els.mirrorPop.hidden = true;
    els.shiftPop.hidden = !els.shiftPop.hidden;
  };
  els.btn_mirror.onclick = function (e) {
    e.stopPropagation();
    closeAiSidePop();
    els.shiftPop.hidden = true;
    els.mirrorPop.hidden = !els.mirrorPop.hidden;
  };
  els.btn_mv_fv.onclick = function () { layoutApply(FLIP_H); };
  els.btn_mv_fh.onclick = function () { layoutApply(FLIP_V); };
  els.btn_mv_d1.onclick = function () { layoutApply(DIAG_1); };
  els.btn_mv_d2.onclick = function () { layoutApply(DIAG_2); };
  els.btn_mv_up.onclick = function () { layoutApply(SHIFT_U); };
  els.btn_mv_down.onclick = function () { layoutApply(SHIFT_D); };
  els.btn_mv_left.onclick = function () { layoutApply(SHIFT_L); };
  els.btn_mv_right.onclick = function () { layoutApply(SHIFT_R); };
  els.btn_mv_close.onclick = function () { els.mirrorPop.hidden = true; };
  els.btn_shift_close.onclick = function () { els.shiftPop.hidden = true; };
  document.addEventListener('click', function (e) {
    if (els.mirrorPop && !els.mirrorPop.hidden &&
        !els.mirrorPop.contains(e.target) && e.target !== els.btn_mirror) {
      els.mirrorPop.hidden = true;
    }
    if (els.shiftPop && !els.shiftPop.hidden &&
        !els.shiftPop.contains(e.target) && e.target !== els.btn_shift) {
      els.shiftPop.hidden = true;
    }
  });
  footPopsWatch();   
    els.btn_review.onclick = function () { tellHost({ type: 'openReviewApp' }); };

  function linkVisMutex() {  }
  if (els.btn_link) els.btn_link.onclick = function () { tellHost({ type: 'openLink' }); };

  if (els.btn_vis) els.btn_vis.onclick = function () { tellHost({ type: 'openVis' }); };
  els.btn_ten.onclick = function () { if (openActive() && OPEN.kind === 'tar') startTenCall(); };

  if (els.btn_balcall) els.btn_balcall.onclick = function () { balCallTen(); };

  if (els.yamaDecl && !els.yamaDecl.childElementCount) {
    for (var dk = 1; dk <= 10; dk++) {
      var db = document.createElement('button');
      db.className = 'btn';
      db.textContent = String(dk);
      (function (k) { db.onclick = function () { declareYamaN(k); }; })(dk);
      els.yamaDecl.appendChild(db);
    }
  }

  if (els.btn_tara_yes) els.btn_tara_yes.onclick = function () { doTaraSwap(false); };
  if (els.btn_tara_no) els.btn_tara_no.onclick = function () {
    if (openActive() && OPEN.phase === 'swapask') {
      OPEN.phase = null; openHint(); refreshUI(); maybeAi();
    }
  };

  els.btn_swap_first.onclick = function () { if (OPEN && OPEN.choice) chooseSwapSide('b'); };
  els.btn_swap_second.onclick = function () { if (OPEN && OPEN.choice) chooseSwapSide('w'); };

  if (els.btn_history) els.btn_history.onclick = function () { openDrawer('hist'); };

  wireDrawer();
  wireAbout();

  els.btn_copy.onclick = function () {
    els.inp_code.value = buildCode();
    els.inp_code.select();
    try { document.execCommand('copy'); } catch (e) {}
    if (navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(els.inp_code.value).catch(function () {});
    }
    tellHost({ type: 'copy', text: els.inp_code.value });
    setStat(null, T('copied'));
  };
  els.btn_paste.onclick = function () {

    if (HOST) tellHost({ type: 'paste' });
    if (navigator.clipboard && navigator.clipboard.readText) {
      navigator.clipboard.readText().then(applyCodeText)
        .catch(function () { if (!HOST) els.inp_code.focus(); });
    } else if (!HOST) {
      els.inp_code.focus();
    }
  };
  if (els.btn_import_code) els.btn_import_code.onclick = function () {
    if (!els.inp_code_file) return;
    els.inp_code_file.value = '';
    els.inp_code_file.click();
  };
  if (els.inp_code_file) els.inp_code_file.onchange = function () {
    var f = this.files && this.files[0];
    this.value = '';
    if (f) applyCodeFile(f);
  };
      function dbGameName() {
    var d = new Date();
    var p = function (n) { return String(n).padStart(2, '0'); };
    return 'Meter ' + d.getFullYear() + p(d.getMonth() + 1) + p(d.getDate()) + '-' +
           p(d.getHours()) + p(d.getMinutes());
  }
  function dbCoord() { return dbCoordNow(); }
  function dbPick(action) {
        if (DB_BOOK.waitTimer) { clearTimeout(DB_BOOK.waitTimer); DB_BOOK.waitTimer = 0; }
    DB_BOOK.waitTimer = setTimeout(function () {
      DB_BOOK.waitTimer = 0;
      setStat(null, T('dbFailed').replace('{msg}', 'timeout'));
    }, 25000);
    tellHost({ type: 'dbPick', action: action, name: dbGameName(), coord: dbCoord(),
               // 新建用棋盘当前规则；打开交给宿主按库内容自动识别；保存沿用库规则。
               rule: (action === 'new' ? dbUiRule() : dbRuleNow()) });
  }
  if (els.btn_dbSave) els.btn_dbSave.onclick = function () { dbPick('save'); };
  if (els.btn_dbNew) els.btn_dbNew.onclick = function () { dbPick('new'); };
  if (els.btn_dbOpen) els.btn_dbOpen.onclick = function () { dbPick('open'); };
  if (els.btn_dbClear) els.btn_dbClear.onclick = function () {
    tellHost({engine:1, op:'db', id:(Date.now() & 0x7fffffff), q:{action:'clear', gen:DB_BOOK.gen}});
    dbBookClearUi();
  };

  
  function dbAnnotBtnSync() {
    var b = els.btn_dbAnnot; if (!b) return;
    b.disabled = !DB_BOOK.writable;
    b.classList.toggle('on', !!DB_BOOK.annotMode);
    b.setAttribute('aria-pressed', DB_BOOK.annotMode ? 'true' : 'false');
    try { document.body.classList.toggle('annot-on', !!DB_BOOK.annotMode); } catch (e) {}
  }
  function dbAnnotExit(quiet) {
    if (!DB_BOOK.annotMode) return;
    dbAnnotCloseInput();
    DB_BOOK.annotMode = false;
    dbAnnotBtnSync();
    if (!quiet && typeof setStat === 'function') setStat(null, T('dbAnnotOff'));
  }
  function dbAnnotToggle() {
    if (!DB_BOOK.writable) { setStat(null, T('dbAnnotNeedNew')); return; }
    DB_BOOK.annotMode = !DB_BOOK.annotMode;
    dbAnnotBtnSync();
    setStat(null, DB_BOOK.annotMode ? T('dbAnnotOn') : T('dbAnnotOff'));
    try { paint(); } catch (eP) {}
  }
  if (els.btn_dbAnnot) els.btn_dbAnnot.onclick = dbAnnotToggle;

  // 棋风: two mutually exclusive buttons under the database row; tapping the active one clears it
  // (back to pure engine evaluation).
  if (els.btn_styleVcf) els.btn_styleVcf.onclick = function () { styleSet(styleNow() === 1 ? 0 : 1); };
  if (els.btn_styleVct) els.btn_styleVct.onclick = function () { styleSet(styleNow() === 2 ? 0 : 2); };
  styleBtnSync();

  // 4.56: Ctrl/Cmd+D toggles database mark (annotation) mode. Only on the main
  // board, never while typing into an input/textarea, to avoid stealing text.
  document.addEventListener('keydown', function (eD) {
    if (!(eD.ctrlKey || eD.metaKey) || eD.altKey) return;
    if (String(eD.key || '').toLowerCase() !== 'd') return;
    if (RVA_MODE || LINK_MODE || VIS_MODE || SET_MODE) return;
    var tg = eD.target;
    if (tg && (tg.tagName === 'INPUT' || tg.tagName === 'TEXTAREA' || tg.isContentEditable)) return;
    eD.preventDefault();
    dbAnnotToggle();
  });

  function dbAnnotCloseInput() {
    var ip = DB_BOOK.annotInp;
    DB_BOOK.annotInp = null;
    if (ip && ip.parentNode) ip.parentNode.removeChild(ip);
  }
  function dbAnnotOpenInput(hit) {
    dbAnnotCloseInput();
    var wrap = els.boardWrap || (els.board && els.board.parentNode);
    if (!wrap || !hit) return;
    var g = geom();
    var inset = {left:(els.board.offsetLeft || 0), top:(els.board.offsetTop || 0)};
    var maxW = g.gap * 0.94;
    var ip = document.createElement('input');
    ip.type = 'text'; ip.id = 'dbAnnotInput'; ip.autocomplete = 'off';
    ip.maxLength = 15;
            var nodeKey = DB_BOOK.key || dbNodeKey();
    var nodeLm = DB_BOOK.localMarks[nodeKey] || {};
    var key0 = hit.x + ',' + hit.y;
    var seed = nodeLm[key0];
    if (seed == null) {
      var h = null;
      for (var hi = 0; hi < (G.heat || []).length; hi++)
        if (G.heat[hi].x === hit.x && G.heat[hi].y === hit.y) { h = G.heat[hi]; break; }
      if (!h) for (var ci = 0; ci < (G.coach || []).length; ci++)
        if (G.coach[ci].x === hit.x && G.coach[ci].y === hit.y) { h = G.coach[ci]; break; }
      if (h && h.ev) seed = String(h.ev);
    }
    ip.value = dbClipText(seed || '');
    ip.style.left = (inset.left + g.pad + hit.x * g.gap - maxW / 2) + 'px';
    ip.style.top = (inset.top + g.pad + hit.y * g.gap - g.gap * 0.32) + 'px';
    ip.style.width = maxW + 'px'; ip.style.height = (g.gap * 0.64) + 'px';
    var fitFont = function () {
      var t = dbClipText(ip.value), len = Math.max(1, Array.from(t).length);
      var fs = Math.max(9, Math.min(g.gap * 0.42, g.gap * 0.62 / len, 18));
      ip.style.fontSize = fs.toFixed(1) + 'px';
    };
    fitFont();
    ip.addEventListener('input', function () {
      if (Array.from(ip.value).length > 5) ip.value = dbClipText(ip.value);
      fitFont();
    });
    var done = function (commit) {
      var val = dbClipText(ip.value), key = hit.x + ',' + hit.y;
      var nk = DB_BOOK.key || dbNodeKey();
      var node = DB_BOOK.localMarks[nk] || (DB_BOOK.localMarks[nk] = {});
      if (!commit) { dbAnnotCloseInput(); return; }
      if (!val) { delete node[key]; dbAnnotCloseInput(); try { paint(); } catch (eP) {} return; }
      node[key] = val;
      dbAnnotCloseInput();
      try { paint(); } catch (eP) {}
      try {
        tellHost({engine:1, op:'db', id:(Date.now() & 0x7fffffff),
          q:{action:'annot', path:DB_BOOK.path, rule:dbRuleNow(), gen:DB_BOOK.gen,
             coord:dbCoordNow(), mark:(hit.x + ',' + (N - 1 - hit.y)), label:val}});
      } catch (eH) {}
      setStat(null, T('dbAnnotSaved').replace('{t}', val));
    };
    ip.addEventListener('keydown', function (ev) {
      ev.stopPropagation();
      if (ev.key === 'Enter') { ev.preventDefault(); done(true); }
      else if (ev.key === 'Escape') { ev.preventDefault(); done(false); }
    });
    ip.addEventListener('blur', function () { done(true); });
    wrap.appendChild(ip);
    DB_BOOK.annotInp = ip;
    setTimeout(function () { try { ip.focus(); ip.select(); } catch (eF) {} }, 0);
  }
    if (els.board && !els.board.__dbAnnotClick) {
    els.board.__dbAnnotClick = 1;
    els.board.addEventListener('click', function (ev) {
      if (!DB_BOOK.annotMode || !DB_BOOK.writable) return;
      var rect = els.board.getBoundingClientRect();
      var hit = cellAt(ev.clientX - rect.left, ev.clientY - rect.top);
      if (!hit || (G.board[hit.y] && G.board[hit.y][hit.x])) return;
      ev.preventDefault(); ev.stopPropagation();
      dbAnnotOpenInput(hit);
    }, true);
  }

  // No separate Load button any more: paste loads straight away, and Enter loads a typed code.
  if (els.inp_code && !els.inp_code.__codeEnter) {
    els.inp_code.__codeEnter = 1;
    els.inp_code.addEventListener('keydown', function (ev) {
      if (ev.key !== 'Enter' || ev.shiftKey) return;
      ev.preventDefault();
      loadFromCode(els.inp_code.value);
    });
                els.inp_code.addEventListener('paste', function (ev) {
      var txt = (ev.clipboardData && ev.clipboardData.getData('text')) || '';
      if (txt && txt.trim()) {
        ev.preventDefault();
        applyCodeText(txt);
      } else {
        setTimeout(function () { applyCodeText(els.inp_code.value); }, 0);
      }
    });
    els.inp_code.addEventListener('contextmenu', function (ev) {
      ev.preventDefault(); ev.stopPropagation();
      var d = I18N[S.lang] || I18N.zh;
      visShowMenu(ev, [
        [d.copy, false, function () {
          var code = buildCode();
          if (!code) { setStat(null, T('codeCopyEmpty')); return; }
          els.inp_code.value = code;
          try { document.execCommand('copy'); } catch (eCp) {}
          if (navigator.clipboard && navigator.clipboard.writeText) navigator.clipboard.writeText(code).catch(function () {});
          if (HOST) tellHost({ type: 'copy', text: code });
          setStat(null, T('copied'));
        }],
        [d.paste, false, function () {
          if (HOST) { tellHost({ type: 'paste' }); return; }
          if (navigator.clipboard && navigator.clipboard.readText)
            navigator.clipboard.readText().then(applyCodeText).catch(function () { els.inp_code.focus(); });
          else els.inp_code.focus();
        }],
        [d.posImport, false, function () { if (els.btn_import_code) els.btn_import_code.click(); }]
      ]);
    });
  }

  els.seg_mode.onclick = function (e) {
    var b = e.target.closest('button'); if (!b) return;
    S.mode = b.getAttribute('data-mode');
    [].forEach.call(els.seg_mode.querySelectorAll('button'), function (x) { x.classList.toggle('on', x === b); });

    if (S.mode === 'endgame') { S.egLocked = false; S.egBase = null; }
    save();

    if (S.mode === 'place' || S.mode === 'endgame') { G.heat = []; G.nums = []; }
    refreshUI();
    paint();

    if (S.mode === 'endgame') setStat(null, S.egLocked ? T('egDashLocked') : T('egDash'));
    if (S.mode === 'pve') { refreshCoach(); maybeAi(); }
  };

  els.btn_eg_ok.onclick = function () {
    if (S.egLocked) {
      S.egLocked = false; S.egBase = null;
      setStat(null, T('egDash'));
    } else {
      S.egBase = G.moves.map(function (m) { return [m.x, m.y, m.c]; });
      S.egLocked = true;
      S.mode = 'place';
      [].forEach.call(els.seg_mode.querySelectorAll('button'), function (x) {
        x.classList.toggle('on', x.getAttribute('data-mode') === 'place');
      });
      setStat(null, T('egDashLocked'));
    }
    save(); refreshUI();
  };
  els.btn_eg_seq.onclick = function () { S.egSeq = true; save(); refreshUI(); };
  els.btn_eg_free.onclick = function () { S.egSeq = false; save(); refreshUI(); };
  els.btn_eg_b.onclick = function () { S.egColor = 1; save(); refreshUI(); };
  els.btn_eg_w.onclick = function () { S.egColor = 2; save(); refreshUI(); };

  function aiSideToggle(key) {

    if (linkSessionOn() && LINK_CFG_LAST) {
      setAiSides(LINK_CFG_LAST.aiB === true, LINK_CFG_LAST.aiW === true);
      syncSideUI(); syncAiSidePop(); refreshUI();
      setStat(null, T('statLinkSideOwn') ||
        '连线会话中：AI 执子由连线窗控制，已同步回连线档');
      return;
    }
    var bOn = (key === 'b') ? !S.aiB : S.aiB;
    var wOn = (key === 'w') ? !S.aiW : S.aiW;
    setAiSides(bOn, wOn);

    if (S.mode !== 'pve') S.mode = 'pve';
    save();
    S.paused = false;
    try { window.chrome && window.chrome.webview &&
      window.chrome.webview.postMessage({ type: 'aiSide', b: bOn, w: wOn, mode: S.mode }); } catch (e) {}

    if (aiVsAi()) S.paused = false;

    coachPauseByAiVsAi();
    syncSideUI();
    syncAiSidePop();
    save();
    refreshUI();
    refreshCoach();

    noteSideSwitch();

    if (!openActive()) maybeAi();
  }
  els.seg_side.onclick = function (e) {
    var b = e.target.closest('button'); if (!b) return;
    var key = b.getAttribute('data-ai');
    if (!key) return;
    aiSideToggle(key);
  };

  function syncAiSidePop() {
    if (els.ai_side_b) els.ai_side_b.classList.toggle('on', !!S.aiB);
    if (els.ai_side_w) els.ai_side_w.classList.toggle('on', !!S.aiW);
    if (els.num_turn2) els.num_turn2.value = turnSecs();
  }
  if (els.ai_side_b) els.ai_side_b.onclick = function () { aiSideToggle('b'); };
  if (els.ai_side_w) els.ai_side_w.onclick = function () { aiSideToggle('w'); };
  if (els.num_turn2) {
    els.num_turn2.onchange = function () { setTurn(els.num_turn2.value); };
  }
  if (els.btn_aiside) {
    els.btn_aiside.onclick = function (e) {
      e.stopPropagation();
      if (els.aiSidePop) {
        // Opening the "AI side" control only expands the panel; it never selects a side automatically.
        var open = els.aiSidePop.hidden;
        if (open) closeMovePops();
        els.aiSidePop.hidden = !open;
        syncAiSidePop();
        els.btn_aiside.classList.toggle('on', open);
      }
    };
  }
  if (els.btn_ai_close) {
    els.btn_ai_close.onclick = function () {
      if (els.aiSidePop) els.aiSidePop.hidden = true;
      if (els.btn_aiside) els.btn_aiside.classList.remove('on');
    };
  }

  function turnSecs() { return +(S.turnMs / 1000).toFixed(3); }
  function setTurn(v) {

    var secs = Math.round((+v || 2) * 1000) / 1000;
    secs = Math.max(0.2, Math.min(300, secs));
    S.turnMs = Math.round(secs * 1000);
    els.num_turn.value = String(secs);
    if (els.num_turn2) els.num_turn2.value = String(secs);
    save();
  }
  els.num_turn.onchange = function () { setTurn(els.num_turn.value); };
  els.sel_rule.onchange = function (ev, autoSync) {
    var prev = +S.rule;
    S.rule = +els.sel_rule.value;
    if (!autoSync) markRuleManual();
    save(); applyRuleHint();
    saveRuleGlobal(S.rule);
    if (linkSessionOn()) tellHost({ type: 'linkCfgSync', rule: +S.rule });
    if (+S.rule === prev) { refreshUI(); return; }

    if (G.moves.length) {
      if (openActive()) OPEN = null;
      G.heat = []; G.nums = []; G.coach = [];
      forbiddenMarksInvalidate();
      recomputeOver();
      refreshUI();
      paint();
      setStat(null, T('ruleKept').replace('{r}', ((I18N[S.lang].ruleName || {})[+S.rule]) || ''));
      refreshCoach();
      if (!G.over) maybeAi();
      return;
    }
    resetGame(false); openStart(); refreshUI();
  };

  if (linkSessionOn()) tellHost({ type: 'linkCfgSync', rule: +S.rule });
  els.sel_cores.onchange = function () {
    S.cores = Math.max(MIN_THREADS, +els.sel_cores.value | 0);
    enginePrefSet(S.cores, S.hashMB);   // explicit user change -> write the engine key
    save(); applyEngineConfig();
  };
  els.sel_hash.onchange = function () {
    S.hashMB = +els.sel_hash.value;
    enginePrefSet(S.cores, S.hashMB);   // explicit user change -> write the engine key
    save(); applyEngineConfig();

    renderHashInfo();
  };
  if (els.sel_variant) els.sel_variant.onchange = function () {
    S.variant = els.sel_variant.value || '';
    variantPrefSet(S.variant);
    try { fillVariantSelect(); } catch (eV) {}
    applyEngineConfig();
  };
  if (els.sel_candRange) els.sel_candRange.onchange = function () {
    S.candRange = +els.sel_candRange.value; save(); applyEngineConfig();
  };
  if (els.sel_multiPv) els.sel_multiPv.onchange = function () {
    S.nbest = Math.max(1, Math.min(MAX_AN_POINTS, Math.round(+els.sel_multiPv.value || 3)));
    els.sel_multiPv.value = String(S.nbest);
    if (els.num_nbest) els.num_nbest.value = String(S.nbest);
    save();
  };
  if (els.inp_maxDepth) {
    els.inp_maxDepth.value = S.maxDepth ? String(S.maxDepth) : '';
    els.inp_maxDepth.onchange = els.inp_maxDepth.onblur = function () {
      var raw = String(els.inp_maxDepth.value || '').trim();
      var v;
      if (raw === '' || raw === '0') v = 0;
      else {
        v = parseInt(raw, 10);
        if (!isFinite(v)) v = 72;
        if (v > 0 && v < 4) v = 4;
        if (v > 128) v = 128;
      }
      els.inp_maxDepth.value = v ? String(v) : '';
      S.maxDepth = v;
      selSyncCustom(els.sel_maxDepth, v, function (x) { return String(x); });
      save(); applyEngineConfig();
    };
  }
  if (els.inp_maxNodes) {
    els.inp_maxNodes.value = S.maxNodes ? String(+(S.maxNodes / 1000000).toFixed(1)) : '';
    els.inp_maxNodes.onchange = els.inp_maxNodes.onblur = function () {
      var raw = String(els.inp_maxNodes.value || '').trim();
      var m;
      if (raw === '' || raw === '0') m = 0;
      else {
        m = parseFloat(raw);
        if (!isFinite(m) || m <= 0) m = 0.1;
        if (m > 4096) m = 4096;
        m = Math.round(m * 10) / 10;
      }
      els.inp_maxNodes.value = m ? String(m) : '';
      S.maxNodes = Math.round(m * 1000000);
      selSyncCustom(els.sel_maxNodes, S.maxNodes, function (x) { return (x / 1000000) + 'M'; });
      save(); applyEngineConfig();
    };
  }
  if (els.sel_maxDepth) els.sel_maxDepth.onchange = function () {
    var v = +els.sel_maxDepth.value;
    S.maxDepth = v;
    if (els.inp_maxDepth) els.inp_maxDepth.value = v ? String(v) : '';
    save(); applyEngineConfig();
  };
  if (els.sel_maxNodes) els.sel_maxNodes.onchange = function () {
    var v = +els.sel_maxNodes.value;
    S.maxNodes = v;
    if (els.inp_maxNodes) els.inp_maxNodes.value = v ? String(+(v / 1000000).toFixed(1)) : '';
    save(); applyEngineConfig();
  };
  if (els.sel_weights) els.sel_weights.onchange = function () {
    var v = els.sel_weights.value;
    if (v !== 'nnue' && v !== 'classic') return;
    S.weights = v;
    weightsPrefSet(v);
    save(); applyEngineConfig();
  };

  if (els.chk_coach) els.chk_coach.onchange = function () {
    S.coach = !!els.chk_coach.checked; save();
    if (S.coach) { evalQuietAi(); refreshCoach().then(paint); }
    else { clearCoach(); paint(); }
  };
  els.chk_num.onchange = function () { S.showNum = !!els.chk_num.checked; save(); paint(); };
  if (els.chk_log) els.chk_log.onchange = function () { S.logOn = !!els.chk_log.checked; save(); applyShowOptions(); };
  if (els.chk_code) els.chk_code.onchange = function () {
    S.codeOn = !!els.chk_code.checked; save(); applyShowOptions();
    if (HOST) { try { tellHost({ type: S.codeOn ? 'codeClipWatchOn' : 'codeClipWatchOff' }); } catch (eW) {} }
  };
  if (els.chk_coord) els.chk_coord.onchange = function () { S.coordOn = !!els.chk_coord.checked; save(); paint(); };

  els.btn_bgThink.onclick = function () {
    S.bgThink = !S.bgThink; save();
    if (els.btn_bgThink) {
      els.btn_bgThink.classList.toggle('on', !!S.bgThink);
      els.btn_bgThink.setAttribute('aria-pressed', S.bgThink ? 'true' : 'false');
    }
    bgThinkHintSync();
    if (S.bgThink) { bgThinkIntroOnce(); }
    else { bgThinkStop(); bgThinkHaltEngine(); }
  };

          if (els.btn_dynTime) els.btn_dynTime.onclick = function () {
    S.dynTime = (S.dynTime === false);
    save();
    syncSetSetup();
  };

  els.chk_preview.onchange = function () { S.previewOn = !!els.chk_preview.checked; save(); paint(); };

  if (els.btn_live) els.btn_live.onclick = liveAnaToggle;

  els.btn_save_rv.onclick = savePos;

  els.num_turn.value = turnSecs();
  els.sel_rule.value = String(S.rule);
  if (els.chk_coach) els.chk_coach.checked = !!S.coach;
  els.chk_num.checked = !!S.showNum;
  if (els.chk_stoneSound) els.chk_stoneSound.checked = S.stoneSound !== 'off';
  if (els.chk_log) els.chk_log.checked = S.logOn !== false;
  if (els.chk_code) els.chk_code.checked = S.codeOn !== false;
  if (HOST && S.codeOn !== false && !RVA_MODE && !RV_MODE) {
    try { tellHost({ type: 'codeClipWatchOn' }); } catch (eW0) {}
  }
  if (els.chk_coord) els.chk_coord.checked = S.coordOn !== false;
  if (els.btn_nums) els.btn_nums.onclick = function () {
    S.showNum = !S.showNum;
    if (els.chk_num) els.chk_num.checked = !!S.showNum;
    try { save(); } catch (eNM) {}
    paint();
    syncTrainerNumBtn();
  };
  syncTrainerNumBtn();
  els.chk_preview.checked = S.previewOn !== false;
  if (els.btn_bgThink) {
    els.btn_bgThink.classList.toggle('on', !!S.bgThink);
    els.btn_bgThink.setAttribute('aria-pressed', S.bgThink ? 'true' : 'false');
  }
  try { bgThinkHintSync(); } catch (eBH) {}
  els.chk_preview.checked = S.previewOn !== false;
  [].forEach.call(els.seg_mode.querySelectorAll('button'), function (b) { b.classList.toggle('on', b.getAttribute('data-mode') === S.mode); });
  syncSideUI();
  restoreGame();

      document.addEventListener('keydown', function (e) {
    if (RVA_MODE || RVC_MODE) return;
    var tg = e.target;
    if (tg && /^(INPUT|TEXTAREA|SELECT)$/.test(tg.tagName)) return;
    var k = String(e.key || '').toLowerCase();
    var mod = e.ctrlKey || e.metaKey;
    if (mod && !e.altKey) {
      if (!HOST) return;
      if (k === 'c') {
        e.preventDefault();
        var code = buildCode();
        var cnt = G.moves.length;
        if (!code || !cnt) { setStat(null, T('codeCopyEmpty')); return; }
        try { tellHost({ type: 'copy', text: code }); } catch (eC) {}
        setStat(null, T('codeCopied').replace('{n}', cnt));
      } else if (k === 'v') {
        e.preventDefault();
        try { tellHost({ type: 'paste' }); } catch (eP) {}
      }
      return;
    }
    if (mod || e.altKey) return;
    if (openActive()) return;
    if (e.code === 'Space' || e.key === ' ') {
      e.preventDefault();
      try { liveAnaToggle(); } catch (eLA) {}
      return;
    }
    if (G.review) return;
    if (e.key === 'ArrowLeft' || k === 'a') {
      e.preventDefault(); undoOne(); refreshUI(); return;
    }
    if (e.key === 'ArrowRight' || k === 'd') {
      e.preventDefault(); redoOne(); return;
    }
    if (e.key === 'ArrowUp' || k === 'w') {
      e.preventDefault();
      for (var w5 = 0; w5 < 5 && G.redo.length; w5++) redoOne();
      return;
    }
    if (e.key === 'ArrowDown' || k === 's') {
      e.preventDefault();
      for (var s5 = 0; s5 < 5 && G.moves.length; s5++) undoOne();
      refreshUI();
      return;
    }
    if (k === 'n') {
      e.preventDefault();
      if (layoutAlive()) { resetGame(false); refreshUI(); }
      return;
    }
    if (k === 'q') { e.preventDefault(); layoutApply(ROT_CCW); return; }
    if (k === 'e') { e.preventDefault(); layoutApply(ROT_CW); return; }
    if (k === 'z') {
      e.preventDefault();
      if (els.btn_nums) els.btn_nums.click();
      else { S.showNum = !S.showNum; save(); paint(); }
      return;
    }
    if (k === 'x') {
      e.preventDefault();
      S.coordOn = S.coordOn === false;
      if (els.chk_coord) els.chk_coord.checked = S.coordOn !== false;
      save(); paint();
      return;
    }
    if (k === 'c') {
      e.preventDefault();
      S.anaData = S.anaData === false;
      save(); paint();
      setStat(null, S.anaData ? T('anaDataOn') : T('anaDataOff'));
      return;
    }
  });

  if (HOST) {
    window.chrome.webview.addEventListener('message', function (ev) {
      tellHostDefer = true;
      try { onHostMsg(ev); } finally { tellHostDefer = false; }
    });
        try { tellHost({ type: 'stateLoad' }); } catch (eSL) {}
  } else {
    buildSelects();
  }

  function onHostMsg(ev) {
    var m = ev.data; if (!m) return;

    // the settings window pushed a patch through the host relay
    if (m.type === 'setSync') { try { setPatchApply(m.patch || null); } catch (eSS) {} return; }
            if (m.type === 'stateLoaded') {
      try { if (window.__gbApplyState) window.__gbApplyState(m.data); } catch (eSt) {}
      return;
    }
    if (m.type === 'openFile') {
            var ofCode = codeFromFileText(m.name || '', m.text || '');
      if (ofCode) applyCodeText(ofCode); else setStat(null, T('posImportBad'));
      return;
    }
        if (m.type === 'dbPicked') {
      if (!m.ok) return;
      // The user confirmed a file: invalidate old library annotations; all subsequent queries/replies carry the new gen.
      dbSessionBegin();
      tellHost({ engine: 1, op: 'db', id: Date.now() & 0x7fffffff,
        q: { action: m.action, path: m.path, name: m.name, coord: m.coord,
             rule: m.rule, gen: DB_BOOK.gen } });
      setStat(null, m.action === 'open' ? T('dbLoading') : T('dbBusy'));
      return;
    }
    if (m.type === 'dbResult') {
      // 迟到的旧会话回执不能改新库状态（开库慢时尤其容易撞上）。
      if (m.gen != null && m.gen !== DB_BOOK.gen) return;
      if (DB_BOOK.waitTimer) { clearTimeout(DB_BOOK.waitTimer); DB_BOOK.waitTimer = 0; }
      var nm = m.name || '';
      if (!m.ok) {
        setStat(null, T('dbFailed').replace('{msg}', m.msg || 'error'));
      } else {
        // 宿主在打开库时会探测库内记录真实使用的规则（0/1/2），回执带回来。
        if (m.rule === 0 || m.rule === 1 || m.rule === 2) DB_BOOK.rule = m.rule;
        if (m.action !== 'annot') {
          // 打开/新建/保存到任何库都先清掉上一库的查询标注与手写标注，再重新查询。
          dbMarksReset(false);
          DB_BOOK.active = true;
          DB_BOOK.path = m.path || '';
          // 打开的库同样可以再次标注（每一手独立写入），不再限于新建库。
          DB_BOOK.writable = (m.action === 'new' || m.action === 'open');
        } else {
          // 已经写进库了，本地临时标注交给查询结果来显示，避免重复。
          DB_BOOK.localMarks = {};
        }
        if (!DB_BOOK.writable && DB_BOOK.annotMode) { DB_BOOK.annotMode = false; }
        try { document.body.classList.toggle('annot-on', DB_BOOK.annotMode); } catch (eA) {}
        var ab = document.getElementById('btn_dbAnnot');
        if (ab) { ab.disabled = !DB_BOOK.writable; ab.classList.toggle('on', DB_BOOK.annotMode);
                  ab.setAttribute('aria-pressed', DB_BOOK.annotMode ? 'true' : 'false'); }
        dbBookTag(m.file || '');
        if (m.action === 'annot') DB_BOOK.key = '';           else if (m.action === 'open') setStat(null, T('dbOpened').replace('{n}', String(m.n || 0)).replace('{name}', nm));
        else if (m.action === 'new') setStat(null, T('dbCreated').replace('{name}', nm));
        else setStat(null, T('dbSaved').replace('{n}', String(m.n || 0)).replace('{name}', nm));
        try { paint(); } catch (eR) {}
        dbQuerySchedule();
      }
      return;
    }
    if (m.type === 'dbMarks') {
      if (!DB_BOOK.active) return;
      // 旧库查询慢回包：gen 不同就丢掉，绝不让上一本棋谱的文字留在新盘上。
      if (m.gen != null && m.gen !== DB_BOOK.gen) return;
      DB_BOOK.marks = Array.isArray(m.marks) ? m.marks : [];
      try { paint(); } catch (eMarks) {}
      return;
    }
        if (m.type === 'engineOut' || m.type === 'engineAck' || m.type === 'engineAsk') {
      try { LocalAI.relay(m); } catch (e) {}
      return;
    }
    if (m.type === 'host') {
      G.host = {
        cpu: m.cpu || 4, threadsDefault: m.threadsDefault || 2, threadsMax: m.threadsMax || 3,
        memMB: m.memMB || 0, native: !!m.native,
        // Host-persisted user engine prefs (0 = never set); buildSelects treats them as truth.
        userThreads: m.userThreads | 0, userHashMB: m.userHashMB | 0,

        physCores: m.physCores || 0, memAvailMB: m.memAvailMB || 0,
        cpuName: m.cpuName || '', variant: m.variant || ''
      };
      if (typeof m.avx2 === 'boolean') {
        G.host.sse = !!m.sse; G.host.avx2 = !!m.avx2; G.host.avx512 = !!m.avx512;
        G.host.avx512vnni = !!m.avx512vnni; G.host.avxvnni = !!m.avxvnni;
      }
      G.host.variantBench = m.variantBench || '';
      buildSelects();
    } else if (m.type === 'sysInfo') {

      G.sysInfo = m;
      renderSysInfo();
      refreshAboutSys();
    } else if (m.type === 'sysMem') {

      if (G.sysInfo) {
        G.sysInfo.memTotalMB = m.memTotalMB | 0;
        G.sysInfo.memAvailMB = m.memAvailMB | 0;
        G.sysInfo.memLoad = m.memLoad | 0;
      }
      renderSysInfo();
      renderHashInfo();
      refreshAboutSys();
    } else if (m.type === 'external') {
      ingestExternal(m.payload || '');
    } else if (m.type === 'linkPos') {

      try { linkIngest(JSON.parse(m.payload || '{}')); } catch (e) {}
    } else if (m.type === 'linkOn') {
      setLinkMode(!!m.on);
    } else if (m.type === 'linkClosed' || m.type === 'visClosed') {

      if (typeof linkVisMutex === 'function') linkVisMutex('none');
    } else if (m.type === 'linkCfg') {

      LINK_CFG_LAST = m;
      var cfgChanged = false;
      if (typeof m.aiB === 'boolean' && typeof m.aiW === 'boolean') {
        var sidesChanged = (S.aiB !== m.aiB || S.aiW !== m.aiW);

        setAiSides(m.aiB, m.aiW);
        if (typeof syncAiSidePop === 'function') syncAiSidePop();
        if (typeof syncSideUI === 'function') syncSideUI();
        if (sidesChanged) {
          cfgChanged = true;

        }
      }

      if (m.turnMs >= 500 && m.turnMs <= 300000 && S.turnMs !== m.turnMs) {
        S.turnMs = m.turnMs; if (els.num_turn) els.num_turn.value = turnSecs(); cfgChanged = true;
      }

      if (m.rule >= 0 && m.rule <= 2 && +S.rule !== +m.rule && els.sel_rule) {
        els.sel_rule.value = String(+m.rule);
        els.sel_rule.onchange(null, true);
      }
      S.linkAuto = !!m.auto; if (m.clicks) S.linkClicks = m.clicks;
      save(); if (cfgChanged) refreshUI();
    } else if (m.type === 'linkTip') {

      var lkst = document.getElementById('lkStatus');
      if (lkst) lkst.textContent = m.txt || '';
    } else if (m.type === 'linkBalance') {

      if (m.kind === 'bal' || m.kind === 'bal1' || m.kind === 'bal2') { if (els.btn_an_bal) els.btn_an_bal.click(); }
      setStat(null, T('statLinkBal') || '连线：平衡计算已在主窗进行');
    } else if (m.type === 'historyInbox') {
      var t = m.text || '';
      if (t.charAt(0) === '"') { try { t = JSON.parse(t); } catch (e) {} }
      ingestExternal(t);
    } else if (m.type === 'clip') {
      var clipTxt = (m.text == null) ? '' : String(m.text);
      var clipMoves = null;
      try { clipMoves = parseCodeStrict(clipTxt); } catch (eCV) { clipMoves = null; }
      if (!clipTxt.trim()) {
        if (!m.auto) setStat(null, T('clipEmpty'));
      } else if (!clipMoves || !clipMoves.length) {
                if (!m.auto) setStat(null, T('codePasteBad'));
      } else {
        applyCodeText(clipTxt);
        setStat(null, T('codePasted').replace('{n}', clipMoves.length));
      }
    } else if (m.type === 'histTxt') {

      importHist(m.text == null ? '' : String(m.text));
    } else if (m.type === 'histExported') {

      setStat(null, T('expDone').replace('{n}', String(m.n || 0)));
    } else if (m.type === 'sgfSaved') {
      if (m.ok === false) setStat(null, T('posSaveFail'));
      else setStat(null, T('posSaved') + (m.mapped ? ' · ' + T('posMapped').replace('{name}', m.mapped) : ''));
    } else if (m.type === 'testHistRoundtrip') {

      try { testHistExport(); }
      catch (e) { tellHost({ type: 'dbg', where: 'hook-threw', err: String((e && e.stack) || e) }); }
    } else if (m.type === 'testHistNowImport') {

      pickImport();
    } else if (m.type === 'testOpenReview') {

      openReviewWindow(TEST_RV_RECORD, true);
    } else if (m.type === 'testSavePos') {

      savePos();
    } else if (m.type === 'testAiBoth') {

      testAiBoth();
    }
  }
    try { window.__gbDbMsg = function (m) { onHostMsg({ data: m }); }; } catch (eDBH) {}

  function testAiBoth() {
    var rep = function (tag) {
      tellHost({
        type: 'testSelfPlay', tag: tag, moves: G.moves.length,
        paused: !!S.paused, mode: S.mode, busy: !!G.busy,
        icon: els.btn_pause ? els.btn_pause.textContent : '',
        disabled: !!(els.btn_pause && els.btn_pause.disabled),
        ai: (S.aiB ? 'B' : '-') + (S.aiW ? 'W' : '-'),
      });
    };
    var bs = els.seg_side.querySelectorAll('button');
    var mb = els.seg_mode.querySelector('button[data-mode="pve"]');
    if (mb && S.mode !== 'pve') mb.click();

    els.num_turn.value = '1';
    els.num_turn.onchange();
    els.btn_reset.click();

    if (S.aiB && S.aiW) bs[0].click();
    if (!S.aiW) bs[1].click();
    if (!S.aiB) bs[0].click();
    rep('start');
    var iv = setInterval(function () { rep('tick'); }, 1000);
    setTimeout(function () { els.btn_pause.click(); rep('click-stop'); }, 9000);
    setTimeout(function () { els.btn_pause.click(); rep('click-resume'); }, 16000);
    setTimeout(function () { clearInterval(iv); rep('end'); }, 24000);
  }

  applyColors();
  applyTheme();
  applyLang();
  layoutBoard();
  refreshUI();

  // state pushed from the settings window while this page was closed
  try {
    var spt = JSON.parse(localStorage.getItem(SETKEY) || 'null');
    if (spt) setPatchApply(spt, false, true, true); // boot replay: never an opt-in for the ghost card
  } catch (eSP) {}


          bootDone();
  if (HOST) {
    window.__gbReadySent = true;
    window.chrome.webview.postMessage({ type: 'ready', theme: themeKey(), bg: pageBgHex(), lang: S.lang });
    var _gbPainted = function () {
      try { window.chrome.webview.postMessage({ type: 'painted' }); } catch (eP2) {}
    };
        if (window.requestAnimationFrame)
      requestAnimationFrame(function () { requestAnimationFrame(function () { setTimeout(_gbPainted, 0); }); });
    else setTimeout(_gbPainted, 120);
  }
  setTimeout(function () { renderDrawer(); }, 0);

  if ([5, 6, 7].indexOf(+S.rule) >= 0 && !G.moves.length) openStart();
  else openHint();

  maybeAi();
}

function bootDone() {
  var b = document.getElementById('boot');
  if (!b) return;
      if (HOST) { if (b.parentNode) b.parentNode.removeChild(b); return; }
  b.classList.add('off');
  setTimeout(function () { if (b.parentNode) b.parentNode.removeChild(b); }, 260);
}

function maybeAi() {

  if (linkSessionOn()) return;

  if (G.sideSettle) return;
  if (RV_MODE || S.mode !== 'pve' || S.paused || G.review || G.over) return;

  if (isAiColor(curColor())) aiMove();
}


function linkBoardFp(bd) {
  var s = '';
  for (var y = 0; y < N; y++) for (var x = 0; x < N; x++) s += bd[y][x];
  return s;
}


function linkSay(stZh, stEn, bestCoord) {
  try { tellHost({ type: 'linkStats', st: lkL(stZh, stEn), best: bestCoord || '' }); } catch (e) {}
}

var LINK_LAST_DROP = null;
function linkDropCell(bd, x, y, force) {
  var fp = linkBoardFp(bd);
  if (!force && LINK_LAST_DROP && LINK_LAST_DROP.fp === fp && LINK_LAST_DROP.x === x &&
      LINK_LAST_DROP.y === y && (Date.now() - LINK_LAST_DROP.t) < 10000) return false;
  LINK_LAST_DROP = { fp: fp, x: x, y: y, t: Date.now() };
  adFireAt(x, y, fp, !!force, false);
  return true;
}

var AD_WAITING = false, AD_RETRY_USED = false, AD_REAL_USED = false, AD_FAIL = 0, AD_TIMER = null;
function adFireAt(x, y, fp, force, real) {
  AD_WAITING = true;
  AD_RETRY_USED = !!force;
  AD_REAL_USED = !!real;
  if (AD_TIMER) clearTimeout(AD_TIMER);
  AD_TIMER = setTimeout(function () {
    AD_TIMER = null;
    if (!AD_WAITING) return;
    AD_WAITING = false;
    if (!S.linkAuto) return;
    if (!AD_RETRY_USED) {
      AD_RETRY_USED = true;
      linkSay('落子未确认，升级真实输入重试…', 'Drop not confirmed - escalating to real input...', '');
      tellHost({ type: 'linkDrop', x: x, y: y, force: true, real: false });
    } else if (!AD_REAL_USED) {

      AD_REAL_USED = true;
      linkSay('仍未落上，用与真人相同的点击路径重试…', 'Still not dropped - retrying via human-path click...', '');
      tellHost({ type: 'linkDrop', x: x, y: y, force: true, real: true });
    } else {
      AD_FAIL++;
      if (AD_FAIL >= 3) {
        S.linkAuto = false; save();
        linkSay('自动落子连续 3 次未落上 —— 已停机，请检查目标窗口后再打开',
                'Auto-drop failed 3 times - stopped, check the target window', '');

        try { tellHost({ type: 'linkStats', st: '', best: '', auto: false }); } catch (e) {}
      }
    }
  }, 4000);
  tellHost({ type: 'linkDrop', x: x, y: y, force: !!force, real: !!real });
}

var LINK_EVAL_LAST = '';

var LINK_EVAL_BUSY = false, LINK_EVAL_PENDING = '', LINK_EVAL_LASTFP = '', LINK_HAS_FRAME = false;

async function linkEvalSide(bd, side, canDrop) {

  var aiSideHard = (S.aiB || S.aiW) ? (S.aiB ? 1 : 2) : 0;
  if (aiSideHard && side !== aiSideHard) return;
  var rule = engineRule();
  var budget = engineTurnMs(Math.max(300, S.turnMs || 2000));

  if (canDrop && S.linkAuto && /^[+-]M/.test(LINK_EVAL_LAST)) budget = Math.min(budget, 200);

  if (winPoints(bd, 3 - side, rule).length) budget = Math.round(budget * 1.5);
  else if (openFourPoints(bd, 3 - side, rule).length) budget = Math.round(budget * 1.25);
  linkSay('正在评估我方（' + (side === 1 ? '黑' : '白') + '）…',
          'Evaluating our side (' + (side === 1 ? 'B' : 'W') + ')...', '');
  var r = null;
  try { r = await analyze(budget, 1, null, side, 'tagLinkEval', { board: bd, noPonder: !canDrop }); }
  catch (e) {

    linkSay('评估出错：引擎未连接，正在重试…', 'Eval error: engine offline, retrying...', '');
    return;
  }
  var cs = (r && r.candidates) || [];
  if (!cs.length) {
    linkSay('评估出错：引擎未返回结果，正在重试…', 'Eval error: no result from engine...', '');
    return;
  }

  if (linkBoardFp(bd) !== linkBoardFp(G.board)) {
    LINK_EVAL_PENDING = linkBoardFp(G.board);
    return;
  }
  var c0 = cs[0];
  var best = r.best || [c0.x, c0.y];
  if (!(best && best.length === 2 && best[0] >= 0 && best[1] >= 0 &&
        best[0] < N && best[1] < N && !bd[best[1]][best[0]])) {
    best = null;
    for (var i = 0; i < cs.length; i++) {
      if (cs[i] && cs[i].x >= 0 && cs[i].y >= 0 && cs[i].x < N && cs[i].y < N &&
          !bd[cs[i].y][cs[i].x]) { best = [cs[i].x, cs[i].y]; break; }
    }
    if (!best) return;
  }
  var ev = evalNum(c0.eval);
  LINK_EVAL_LAST = c0.eval || '';

  pushCurve(G.moves.length, isNaN(ev) ? 0 : ev, side === 1);
  var bc = coordName(best[0], best[1]);
  if (canDrop && isAiColor(side) && S.linkAuto && !G.over) {
    linkDropCell(bd, best[0], best[1], false);
    linkSay('评估完成，自动落子（' + (side === 1 ? '黑' : '白') + '）→ ' + bc.toUpperCase(),
            'Evaluated - auto dropping (' + (side === 1 ? 'B' : 'W') + ') at ' + bc.toUpperCase(), bc);
  } else {
    linkSay('评估完成，等待对方落子…（推荐 ' + bc.toUpperCase() + '）',
            'Evaluated - waiting for opponent (best ' + bc.toUpperCase() + ')', bc);
  }
}

function noteEngineDown() {
  G.engineOffline = true;
  LocalAI.boot();
  scheduleEngineRetry();
  refreshUI();
}

function scheduleEngineRetry() {
  if (G.retryTimer || !G.engineOffline) return;
  if ((G.retryLeft = (G.retryLeft == null ? 60 : G.retryLeft - 1)) <= 0) return;
  G.retryTimer = setTimeout(function () {
    G.retryTimer = 0;
    if (!G.engineOffline || RV_MODE || G.review) return;
    if (G.sideSettle) return;
    if (S.mode !== 'pve' || S.paused || G.over) { G.retryLeft = null; return; }
    if (isAiColor(curColor())) aiMove();
    else if (S.coach) refreshCoach();
    else scheduleEngineRetry();
  }, 2500);
}

