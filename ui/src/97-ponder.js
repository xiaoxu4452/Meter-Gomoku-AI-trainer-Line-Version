// ---- background thinking: engine-native pondering between our moves ----
function bgThinkSchedule(ms) {
  if (BG_AN.timer || !bgThinkWanted()) return;
  BG_AN.timer = setTimeout(function () { BG_AN.timer = 0; bgThinkStart(); }, ms == null ? 400 : ms);
}
function bgThinkKick(ms) {
  if (!bgThinkWanted()) {
    if (BG_AN.handle || BG_AN.timer) bgThinkStop();
    return;
  }
  var key = bgThinkKeyNow();
  if ((BG_AN.handle && BG_AN.key === key) || (BG_AN.timer && BG_AN.key === key)) return;
  bgThinkStop();
  BG_AN.key = key;
  bgThinkSchedule(ms == null ? 200 : ms);
}
var BG_PONDER_MIN_MS = 800;
function bgPredictedReply() {
  var st = G.lastStat;
  var ln = st && st.line;
  if (!ln || ln.length < 2) return null;
  var p = ln[1];
  if (!p || p.length < 2) return null;
  var x = p[0] | 0, y = p[1] | 0;
  if (x < 0 || y < 0 || x >= N || y >= N) return null;
  if (G.board[y][x]) return null;
  return { x: x, y: y };
}
function bgThinkStart() {
  if (!bgThinkWanted()) return;
  var key = bgThinkKeyNow();
  if (BG_AN.done === key) return;          var rep = bgPredictedReply();
  if (!rep) return;
  var budget = aiTurnBudget();
  if (budget < BG_PONDER_MIN_MS) return;
  // rep is the opponent's predicted reply and must be placed with the opponent's
  // colour. The old code used 3-curColor(), which is the AI's own colour: the
  // engine then saw an extra stone for its own side and drove the dashboard
  // evaluation to the +/-6000 clamp for the whole waiting period. Placing the
  // opponent's stone makes it the AI's turn, so the request side is the AI.
  var human = curColor();
  var me = 3 - human;
  var b2 = G.board.map(function (row) { return row.slice(); });
  b2[rep.y][rep.x] = human;
  BG_AN.done = key;
  var id = ++BG_AN.ponder;
  BG_AN.ponder = id;
  var mine = key;
  analyze(budget, 1, null, me, T('tagBgPonder'),
          { board: b2, exclusive: true, noPonder: true })
    .catch(function () {})
    .then(function () {
            if (BG_AN.ponder === id && BG_AN.key === mine) BG_AN.handle = null;
    });
}

function bgThinkHaltEngine() {
  if (G.busy) return;
  if (G.ana && G.ana.busy) return;
  try { LocalAI.stopLane('main'); } catch (e) {}
}

function boardDecided() {
  // Rule-aware "the position is over or an unstoppable four exists": a run of 6 is NOT a
  // win in standard overline-loses and is a forbidden point (not a win) for Renju black,
  // so use winAt() with the current rule's exact-five convention instead of n >= 5.
  var b = G.board, N2 = b.length, r = ruleForRender();
  var DIR = [[1, 0], [0, 1], [1, 1], [1, -1]];
  for (var y = 0; y < N2; y++) for (var x = 0; x < N2; x++) {
    var c = b[y][x];
    if (!c) continue;
    for (var d = 0; d < 4; d++) {
      var dx = DIR[d][0], dy = DIR[d][1];
      if (y - dy >= 0 && y - dy < N2 && x - dx >= 0 && x - dx < N2 && b[y - dy][x - dx] === c) continue;
      var n = 0, px = x, py = y;
      while (px >= 0 && py >= 0 && px < N2 && py < N2 && b[py][px] === c) { n++; px += dx; py += dy; }
      if (n >= 5) { if (winAt(b, x, y, c, exactFiveFor(r, c))) return true; }
      else if (n === 4) {
        // Empty endpoints of the run: left = (x-dx, y-dy), right = (px, py) (px/py is the
        // first non-matching cell after the loop). An open four is decided when at least
        // one endpoint is a legal five for that side (a forbidden black block does not count).
        var lx = x - dx, ly = y - dy;
        if (lx >= 0 && ly >= 0 && lx < N2 && ly < N2 && !b[ly][lx] &&
            px >= 0 && py >= 0 && px < N2 && py < N2 && !b[py][px]) {
          var one = false;
          for (var e = 0; e < 2; e++) {
            var qx = e ? px : lx, qy = e ? py : ly;
            if (c === 1 && renjuRule() && renjuForbidKind(b, qx, qy)) continue;
            b[qy][qx] = c;
            var w = winAt(b, qx, qy, c, exactFiveFor(r, c));
            b[qy][qx] = 0;
            if (w) { one = true; break; }
          }
          if (one) return true;
        }
      }
    }
  }
  return false;
}

function sideByCount() {
  var bn = 0, wn = 0;
  for (var y = 0; y < G.board.length; y++) for (var x = 0; x < G.board.length; x++) {
    if (G.board[y][x] === 1) bn++; else if (G.board[y][x] === 2) wn++;
  }
  return bn > wn ? 2 : 1;
}




function vcxNearStone(b, x, y) {
  for (var dy = -2; dy <= 2; dy++) for (var dx = -2; dx <= 2; dx++) {
    var nx = x + dx, ny = y + dy;
    if (nx >= 0 && ny >= 0 && nx < N && ny < N && b[ny][nx]) return true;
  }
  return false;
}


var VCX_PAT_DEAD = 0, VCX_PAT_OL = 1, VCX_PAT_B1 = 2, VCX_PAT_F1 = 3, VCX_PAT_B2 = 4,
    VCX_PAT_F2 = 5, VCX_PAT_F2A = 6, VCX_PAT_F2B = 7, VCX_PAT_B3 = 8, VCX_PAT_B3S = 9,
    VCX_PAT_F3 = 10, VCX_PAT_F3S = 11, VCX_PAT_B4 = 12, VCX_PAT_B4S = 13, VCX_PAT_F4 = 14,
    VCX_PAT_F5 = 15;

var VCX_P4_NONE = 0, VCX_P4_FORBID = 4, VCX_P4_FIVE = 5, VCX_P4_BFLEX4 = 13;
var VCX_PAT_MEMO = new Map();

function vcxLineOf(b, x, y, d) {
  var a = [], k;
  if (d === 0) { for (k = 0; k < N; k++) a.push(b[y][k]); return { a: a, m: x }; }
  if (d === 1) { for (k = 0; k < N; k++) a.push(b[k][x]); return { a: a, m: y }; }
  if (d === 2) {
    var sx = x, sy = y;
    while (sx > 0 && sy > 0) { sx--; sy--; }
    while (sx < N && sy < N) { a.push(b[sy][sx]); sx++; sy++; }
    return { a: a, m: x - (sx - a.length) };
  }
  var tx = x, ty = y;
  while (tx > 0 && ty < N - 1) { tx--; ty++; }
  while (tx < N && ty >= 0) { a.push(b[ty][tx]); tx++; ty--; }
  return { a: a, m: x - (tx - a.length) };
}

var VCX_LINE_HALF = 5;

function vcxLinePat(line, m) {
  var win = [];
  for (var j = -VCX_LINE_HALF; j <= VCX_LINE_HALF; j++) {
    var idx = m + j;
    win.push(idx >= 0 && idx < line.length ? line[idx] : 2);
  }
  return vcxLinePatWin(win);
}

function vcxLinePatWin(win) {
  var key = win.join('');
  var hit = VCX_PAT_MEMO.get(key);
  if (hit !== undefined) return hit;
  var L = win.length, realLen = 1, fullLen = 1, inc = 1, start = 5, end = 5, i, j, p;
  for (i = 4; i >= 0; i--) {
    if (win[i] === 1) { if (inc) realLen++; }
    else if (win[i] === 2) break;
    else inc = 0;
    fullLen++; start = i;
  }
  inc = 1;
  for (i = 6; i < L; i++) {
    if (win[i] === 1) { if (inc) realLen++; }
    else if (win[i] === 2) break;
    else inc = 0;
    fullLen++; end = i;
  }
  if (realLen >= 6) p = VCX_PAT_OL;
  else if (realLen >= 5) p = VCX_PAT_F5;
  else if (fullLen < 5) p = VCX_PAT_DEAD;
  else {
    var cnt = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
    var f5a = -1, f5b = -1;
    for (i = start; i <= end; i++) {
      if (win[i] !== 0) continue;
      win[i] = 1;
      var w2 = [];
      for (j = -VCX_LINE_HALF; j <= VCX_LINE_HALF; j++) {
        var t = i + j;
        w2.push(t >= 0 && t < L ? win[t] : 2);
      }
      var sp = vcxLinePatWin(w2);
      win[i] = 0;
      if (sp === VCX_PAT_F5) { if (f5a < 0) f5a = i; else if (f5b < 0) f5b = i; }
      cnt[sp]++;
    }
    if (cnt[VCX_PAT_F5] >= 2) {
      p = VCX_PAT_F4;
      if (f5b >= 0 && f5b - f5a < 5) p = VCX_PAT_OL;
    } else if (cnt[VCX_PAT_F5] === 1) {
      win[f5a] = 2;
      p = vcxLinePatWin(win) >= VCX_PAT_B3 ? VCX_PAT_B4S : VCX_PAT_B4;
      win[f5a] = 0;
    }
    else if (cnt[VCX_PAT_F4] >= 2) p = VCX_PAT_F3S;
    else if (cnt[VCX_PAT_F4]) p = VCX_PAT_F3;
    else if (cnt[VCX_PAT_B4S]) p = VCX_PAT_B3S;
    else if (cnt[VCX_PAT_B4]) p = VCX_PAT_B3;
    else if (cnt[VCX_PAT_F3S] + cnt[VCX_PAT_F3] >= 4) p = VCX_PAT_F2B;
    else if (cnt[VCX_PAT_F3S] + cnt[VCX_PAT_F3] >= 3) p = VCX_PAT_F2A;
    else if (cnt[VCX_PAT_F3S] + cnt[VCX_PAT_F3]) p = VCX_PAT_F2;
    else if (cnt[VCX_PAT_B3S] + cnt[VCX_PAT_B3]) p = VCX_PAT_B2;
    else if (cnt[VCX_PAT_F2B] + cnt[VCX_PAT_F2A] + cnt[VCX_PAT_F2]) p = VCX_PAT_F1;
    else if (cnt[VCX_PAT_B2]) p = VCX_PAT_B1;
    else p = VCX_PAT_DEAD;
  }
  VCX_PAT_MEMO.set(key, p);
  return p;
}

function vcxFused4(pats) {
  var nF5 = 0, nOL = 0, nB4 = 0, nF4 = 0, nF3 = 0;
  for (var d = 0; d < 4; d++) {
    var p = pats[d];
    if (p === VCX_PAT_F5) nF5++;
    else if (p === VCX_PAT_OL) nOL++;
    else if (p === VCX_PAT_B4 || p === VCX_PAT_B4S) nB4++;
    else if (p === VCX_PAT_F4) nF4++;
    else if (p === VCX_PAT_F3 || p === VCX_PAT_F3S) nF3++;
  }
  if (nF5) return VCX_P4_FIVE;
  if (nOL) return VCX_P4_FORBID;
  if (nB4 + nF4 >= 2) return VCX_P4_FORBID;
  if (nF3 >= 2) return VCX_P4_FORBID;
  if (nF4) return VCX_P4_BFLEX4;
  return VCX_P4_NONE;
}

function renjuForbidKind(b, x, y) {
  var VCXDIR = [[1, 0], [0, 1], [1, 1], [1, -1]];
  b[y][x] = 1;
  var pats = [];
  for (var d = 0; d < 4; d++) {
    var ln = vcxLineOf(b, x, y, d);
    pats.push(vcxLinePat(ln.a, ln.m));
  }
  b[y][x] = 0;
  var nF5 = 0, nOL = 0, fours = 0, threes = [];
  for (d = 0; d < 4; d++) {
    var p = pats[d];
    if (p === VCX_PAT_F5) nF5++;
    else if (p === VCX_PAT_OL) nOL++;
    else if (p >= VCX_PAT_B4) fours++;
    else if (p === VCX_PAT_F3 || p === VCX_PAT_F3S) threes.push(d);
  }
  if (nF5) return '';
  if (nOL) return 'overline';
  if (fours >= 2) return '44';
  if (threes.length < 2) return '';

  var win3 = 0;
  b[y][x] = 1;
  for (var t = 0; t < threes.length && win3 < 2; t++) {
    var dd = threes[t], dx = VCXDIR[dd][0], dy = VCXDIR[dd][1];
    for (var sg = -1; sg <= 1; sg += 2) {
      var hit = false;
      for (var k = 1; k <= 4; k++) {
        var px = x + dx * k * sg, py = y + dy * k * sg;
        if (px < 0 || py < 0 || px >= N || py >= N) break;
        var v = b[py][px];
        if (v === 2) break;
        if (v === 0) {
          b[py][px] = 1;
          var ln2 = vcxLineOf(b, px, py, dd);
          var pd = vcxLinePat(ln2.a, ln2.m);
          var patsE = [];
          for (var q = 0; q < 4; q++) {
            var le = vcxLineOf(b, px, py, q);
            patsE.push(vcxLinePat(le.a, le.m));
          }
          var f4 = vcxFused4(patsE);
          var ok = f4 === VCX_P4_BFLEX4 || pd === VCX_PAT_F5;
          if (!ok && f4 === VCX_P4_FORBID && pd === VCX_PAT_F4) {
            b[py][px] = 0;
            ok = !vcxForbidden(b, px, py);
            b[py][px] = 1;
          }
          b[py][px] = 0;
          hit = ok;
          break;
        }

      }
      if (hit) { win3++; break; }
    }
  }
  b[y][x] = 0;
  return win3 >= 2 ? '33' : '';
}

function vcxForbidden(b, x, y) { return !!renjuForbidKind(b, x, y); }

function evalQuietAi() {

  if (!linkSessionOn() && (S.aiB || S.aiW)) {
    setAiSides(false, false);
    if (els.ai_side_b) els.ai_side_b.classList.toggle('on', false);
    if (els.ai_side_w) els.ai_side_w.classList.toggle('on', false);
    save(); refreshUI();
    toast(T('aiQuietToast'));
  }
  if (G.busy) gAiGen++;
}

function aiStandDown() {
  evalQuietAi();
  try { LocalAI.stopLane('main'); } catch (e) {}
  try { LocalAI.stopLane('sub'); } catch (e) {}
  if (G.busy) { gAiGen++; G.busy = false; G.think = []; }
  try { refreshUI(); } catch (e) {}
}

function coachPauseByAiVsAi() {
  if (!aiVsAi()) return false;
  clearCoach();
  return true;
}

var SIDE_FLIP_N = 3, SIDE_FLIP_WIN_MS = 1600, SIDE_SETTLE_MS = 550;
var sideFlips = [];
function noteDisrupt() {
  var now = Date.now();
  sideFlips.push(now);
  while (sideFlips.length && now - sideFlips[0] > SIDE_FLIP_WIN_MS) sideFlips.shift();
  if (G.sideSettle) { sideSettleArm(); return true; }
  if (sideFlips.length < SIDE_FLIP_N) return false;
  sideFlips.length = 0;
  engineHardReconnect();
  return true;
}
function noteSideSwitch() { return noteDisrupt(); }

function noteRestartSpam() { return noteDisrupt(); }

function engineHardReconnect() {
  G.sideSettleWasBusy = !!G.busy;
  G.sideSettle = true;
  gAiGen++;
  G.think = [];
  clearHeat(); clearCoach();
  LocalAI.restart();
  setStat(null, T('offline'));
  refreshUI();
  sideSettleArm();
}
function sideSettleArm() {
  if (G.sideSettleT) clearTimeout(G.sideSettleT);
  G.sideSettleT = setTimeout(function () {
    G.sideSettleT = 0;
    G.sideSettle = false;
    if (G.sideSettleWasBusy) G.busy = false;
    LocalAI.boot();
    refreshUI();
    if (RV_MODE || G.review || G.over || openActive()) return;

    if (linkSessionOn()) return;
    if (S.mode === 'pve' && !S.paused && isAiColor(curColor())) {
      G.reconBoost = true;
      aiMove();
    } else if (S.coach && S.mode !== 'place' && S.mode !== 'endgame') {
      refreshCoach().then(paint);
    }
  }, SIDE_SETTLE_MS);
}


async function anaNbest() {
  if (!anaGuard(0)) return;
  aiStandDown();
  var N = anaIp();
  ++G.ana.gen;
  G.ana.busy = true; G.ana.kind = 'nbest';
  G.ana.marks = []; G.ana.rows = [];
  setPvLine([]);
  anaMark(null);
  renderAna(T('anNbestRun').replace('{d}', '0'));
  anaLiveRun('nbest', N, 'tagNbest');
}

var BAL_OPEN_TJ = [
  [[7, 7], [8, 8], [9, 9]],
  [[7, 7], [8, 8], [9, 8]],
  [[7, 7], [8, 8], [9, 7]],
  [[7, 7], [8, 8], [9, 6]],
  [[7, 7], [8, 8], [9, 5]],
  [[7, 7], [8, 8], [8, 7]],
  [[7, 7], [8, 8], [8, 6]],
  [[7, 7], [8, 8], [8, 5]],
  [[7, 7], [8, 8], [7, 6]],
  [[7, 7], [8, 8], [7, 5]],
  [[7, 7], [8, 8], [6, 6]],
  [[7, 7], [8, 8], [6, 5]],
  [[7, 7], [8, 8], [5, 5]],
  [[7, 7], [7, 8], [7, 9]],
  [[7, 7], [7, 8], [9, 9]],
  [[7, 7], [7, 8], [8, 8]],
  [[7, 7], [7, 8], [9, 8]],
  [[7, 7], [7, 8], [9, 7]],
  [[7, 7], [7, 8], [7, 6]],
  [[7, 7], [7, 8], [9, 6]],
  [[7, 7], [7, 8], [7, 5]],
  [[7, 7], [7, 8], [8, 5]],
  [[7, 7], [7, 8], [8, 9]],
  [[7, 7], [7, 8], [8, 7]],
  [[7, 7], [7, 8], [8, 6]],
  [[7, 7], [7, 8], [9, 5]],
];

function balLegalAt(board, x, y, side) {
  if (!board[y] || board[y][x]) return false;
  if (side === 1 && renjuRule() && vcxForbidden(board, x, y)) return false;
  return true;
}

var _balCidSeq = 0;
async function balBalancedPick(board, side, rule, turnMs, gen, lane) {
  var qMs = Math.max(600, Math.min(1500, Math.round((turnMs || 2000) * 0.6)));
  var cid = 'calc-openbal-' + side + '-' + (++_balCidSeq);
  var scanNative = async function (n) {
    var j = await apiBalance({
      board: board, moveList: [], n: n, mode: 'two', rule: rule,
      turnMs: qMs, lane: lane || 'sub', cid: cid, side: side,
    }, n * qMs + 25000);
    if (gen !== G.ana.gen) return null;
    if (!j || j.swap) return null;
    return j.moves || [];
  };
  var rounds = [1, 2];
  for (var ri = 0; ri < rounds.length; ri++) {
    var mv = null;
    try { mv = await scanNative(rounds[ri]); } catch (e) { mv = null; }
    if (gen !== G.ana.gen) return null;
    if (mv && mv.length) {
      for (var k = 0; k < mv.length; k++) {
        if (balLegalAt(board, mv[k][0], mv[k][1], side)) return { x: mv[k][0], y: mv[k][1] };
      }
    }
  }
  if (gen !== G.ana.gen) return null;
  return null;
}

async function openBalChain(rule, turnMs, gen) {
  var c = (N - 1) >> 1;
  var board = G.board.map(function (r) { return r.slice(); });
  var out = [], stones = 0;
  for (var y = 0; y < N; y++) for (var x = 0; x < N; x++) if (board[y][x]) stones++;
  if (!stones) { board[c][c] = 1; stones = 1; out.push({ x: c, y: c, color: 'b', seq: '1' }); }
  if (out.length !== 1) return out;
  var qMs = Math.max(600, Math.min(2000, Math.round((turnMs || 2000) * 0.8)));
  G.ana.balEval = null; G.ana.balMode = null;
  var j2 = null;
  try {
    j2 = await apiBalance({
      board: board, moveList: [], n: 1, mode: 'two', rule: rule,
      turnMs: qMs, lane: 'main', cid: 'calc-openbal2-' + (++_balCidSeq),
      side: 2,
    }, qMs + 25000);
  } catch (e2) { j2 = null; }
  if (gen !== G.ana.gen) return out;
  var pair = (j2 && !j2.swap && j2.moves) ? j2.moves.slice(0, 2) : [];
  if (pair.length === 2 && balLegalAt(board, pair[0][0], pair[0][1], 2)) {
    board[pair[0][1]][pair[0][0]] = 2;
    if (balLegalAt(board, pair[1][0], pair[1][1], 1)) {
      out.push({ x: pair[0][0], y: pair[0][1], color: 'w', seq: '2' });
      out.push({ x: pair[1][0], y: pair[1][1], color: 'b', seq: '3' });
      G.ana.balEval = (j2 && j2.eval != null) ? j2.eval : null;
      G.ana.balMode = 'two';
      return out;
    }
    board[pair[0][1]][pair[0][0]] = 0;
  }
  var sides = [2, 1], lanes = ['sub', 'sub'];
  for (var i = 0; i < sides.length && out.length < 3; i++) {
    var p = null;
    try { p = await balBalancedPick(board, sides[i], rule, turnMs, gen, lanes[i]); }
    catch (e) { p = null; }
    if (gen !== G.ana.gen) return out;
    if (!p) break;
    board[p.y][p.x] = sides[i];
    out.push({ x: p.x, y: p.y, color: (sides[i] === 1) ? 'b' : 'w', seq: String(out.length + 1) });
  }
  G.ana.balMode = 'one';
  return out;
}

function balDoneMsg(n, names, ev) {
  var base = T('anBalDone').replace('{n}', String(n)).replace('{list}', names.join(', '));
  if (ev == null || isNaN(+ev)) return base;
  return base + T('anBalEval').replace('{v}', String(Math.abs(Math.round(+ev))));
}


