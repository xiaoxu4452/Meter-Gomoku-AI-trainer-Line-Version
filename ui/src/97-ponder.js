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
  if (G.fwd && G.fwd.busy) return;
  try { LocalAI.stopLane('main'); } catch (e) {}
}

function boardDecided() {
  var b = G.board, N2 = b.length;
  var DIR = [[1, 0], [0, 1], [1, 1], [1, -1]];
  for (var y = 0; y < N2; y++) for (var x = 0; x < N2; x++) {
    var c = b[y][x];
    if (!c) continue;
    for (var d = 0; d < 4; d++) {
      var dx = DIR[d][0], dy = DIR[d][1];
      if (y - dy >= 0 && y - dy < N2 && x - dx >= 0 && x - dx < N2 && b[y - dy][x - dx] === c) continue;
      var n = 0, px = x, py = y;
      while (px >= 0 && py >= 0 && px < N2 && py < N2 && b[py][px] === c) { n++; px += dx; py += dy; }
      if (n >= 5) return true;
      if (n === 4) {
        var ex = x - dx, ey = y - dy;
        if (ex >= 0 && ey >= 0 && ex < N2 && ey < N2 && !b[ey][ex] &&
            px >= 0 && py >= 0 && px < N2 && py < N2 && !b[py][px]) return true;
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


var VCX_BUDGET = 600000;

var VCX_VCF_DEPTH = 64;
var VCX_VCT_DEPTH = 32;
var VCX_VCT_ATK_MAX = 16;
var VCX_WORKER_TIMEOUT = 8000;
var VCX_WORKER_DEEP = 30000;
var VCX_STEP_TIMEOUT = 2500;

var VCX_FORBID = false;

var VCX_EXACT_1 = false;
var VCX_EXACT_2 = false;
var vcxUsed = 0;

function vcxAnalyze(b, x, y, c) {
  vcxUsed++;
  var threats = [], seen = {}, win = false;
  var DIR = [[1, 0], [0, 1], [1, 1], [1, -1]];
  for (var d = 0; d < 4; d++) {
    var dx = DIR[d][0], dy = DIR[d][1];
    for (var k = -4; k <= 0; k++) {
      var x0 = x + dx * k, y0 = y + dy * k;
      var xe = x0 + dx * 4, ye = y0 + dy * 4;
      if (x0 < 0 || y0 < 0 || xe < 0 || ye < 0 || x0 >= N || y0 >= N || xe >= N || ye >= N) continue;
      var nC = 1, dead = false;
      var qs = [];
      for (var m = 0; m < 5; m++) {
        if (m === -k) continue;
        var cx = x0 + dx * m, cy = y0 + dy * m;
        var v = b[cy][cx];
        if (v === c) nC++;
        else if (v === 0) qs.push(cy * N + cx);
        else { dead = true; break; }
      }
      if (dead) continue;
      if (nC === 5) {

        if (c === 1 ? VCX_EXACT_1 : VCX_EXACT_2) {
          var rl = 1, s1, cxx, cyy;
          for (s1 = 1; s1 <= 5; s1++) { cxx = x + dx * s1; cyy = y + dy * s1; if (cxx < 0 || cyy < 0 || cxx >= N || cyy >= N || b[cyy][cxx] !== c) break; rl++; }
          for (s1 = 1; s1 <= 5; s1++) { cxx = x - dx * s1; cyy = y - dy * s1; if (cxx < 0 || cyy < 0 || cxx >= N || cyy >= N || b[cyy][cxx] !== c) break; rl++; }
          if (rl !== 5) continue;
        }
        win = true; return { win: true, threats: threats };
      }
      if (nC === 4 && qs.length === 1 && !seen[qs[0]]) { seen[qs[0]] = 1; threats.push(qs[0]); }
    }
  }
  return { win: win, threats: threats };
}

function vcxDefCanFive(b, def) {
  var DIR = [[1, 0], [0, 1], [1, 1], [1, -1]];
  for (var y = 0; y < N; y++) for (var x = 0; x < N; x++) {
    if (b[y][x]) continue;
    vcxUsed++;
    for (var d = 0; d < 4; d++) {
      var dx = DIR[d][0], dy = DIR[d][1];
      for (var k = -4; k <= 0; k++) {
        var x0 = x + dx * k, y0 = y + dy * k;
        var xe2 = x0 + dx * 4, ye2 = y0 + dy * 4;
        if (x0 < 0 || y0 < 0 || xe2 < 0 || ye2 < 0 || x0 >= N || y0 >= N || xe2 >= N || ye2 >= N) continue;
        var nC = 1, dead = false;
        for (var m = 0; m < 5; m++) {
          if (m === -k) continue;
          var v = b[y0 + dy * m][x0 + dx * m];
          if (v === def) nC++;
          else if (v !== 0) { dead = true; break; }
        }
        if (!dead && nC === 5) {

          if (def === 1 ? VCX_EXACT_1 : VCX_EXACT_2) {
            var rl2 = 1, s2, cx2b, cy2b;
            for (s2 = 1; s2 <= 5; s2++) { cx2b = x + dx * s2; cy2b = y + dy * s2; if (cx2b < 0 || cy2b < 0 || cx2b >= N || cy2b >= N || b[cy2b][cx2b] !== def) break; rl2++; }
            for (s2 = 1; s2 <= 5; s2++) { cx2b = x - dx * s2; cy2b = y - dy * s2; if (cx2b < 0 || cy2b < 0 || cx2b >= N || cy2b >= N || b[cy2b][cx2b] !== def) break; rl2++; }
            if (rl2 !== 5) continue;
          }
          return true;
        }
      }
    }
  }
  return false;
}

function vcxNearStone(b, x, y) {
  for (var dy = -2; dy <= 2; dy++) for (var dx = -2; dx <= 2; dx++) {
    var nx = x + dx, ny = y + dy;
    if (nx >= 0 && ny >= 0 && nx < N && ny < N && b[ny][nx]) return true;
  }
  return false;
}

function vcxRunLenAt(b, q, c) {
  c = c || 1;
  var x = q % N, y = (q / N) | 0, DIR = [[1, 0], [0, 1], [1, 1], [1, -1]];
  b[y][x] = c;
  var best = 1;
  for (var d = 0; d < 4; d++) {
    var dx = DIR[d][0], dy = DIR[d][1], run = 1, s;
    for (s = 1; s <= 5; s++) { var cx = x + dx * s, cy = y + dy * s; if (cx < 0 || cy < 0 || cx >= N || cy >= N || b[cy][cx] !== c) break; run++; }
    for (s = 1; s <= 5; s++) { var cx2 = x - dx * s, cy2 = y - dy * s; if (cx2 < 0 || cy2 < 0 || cx2 >= N || cy2 >= N || b[cy2][cx2] !== c) break; run++; }
    if (run > best) best = run;
  }
  b[y][x] = 0;
  return best;
}

function vcxOverlineAt(b, q) { return vcxRunLenAt(b, q, 1) >= 6; }

function vcxFiveReal(b, q, c) {
  var x = q % N, y = (q / N) | 0;
  if (x < 0 || y < 0 || x >= N || y >= N || b[y][x]) return false;
  var need = (c === 1) ? VCX_EXACT_1 : VCX_EXACT_2;
  var DIR = [[1, 0], [0, 1], [1, 1], [1, -1]];
  b[y][x] = c;
  var hit = false;
  for (var d = 0; d < 4 && !hit; d++) {
    var dx = DIR[d][0], dy = DIR[d][1];
    for (var k = -4; k <= 0; k++) {
      var x0 = x + dx * k, y0 = y + dy * k, xe = x0 + dx * 4, ye = y0 + dy * 4;
      if (x0 < 0 || y0 < 0 || xe < 0 || ye < 0 || x0 >= N || y0 >= N || xe >= N || ye >= N) continue;
      var full = true;
      for (var m = 0; m < 5; m++) if (b[y0 + dy * m][x0 + dx * m] !== c) { full = false; break; }
      if (full) { hit = true; break; }
    }
  }
  b[y][x] = 0;
  if (!hit) return false;
  if (!need) return true;
  return vcxRunLenAt(b, q, c) === 5;
}

function vcxRealThreats(b, arr, c, ax, ay) {
  c = c || 1;
  var need = (c === 1) ? VCX_EXACT_1 : VCX_EXACT_2;
  var forbid = VCX_FORBID && c === 1;
  if (!need && !forbid) return arr;
  var anchored = (ax != null && ax >= 0);
  if (anchored) b[ay][ax] = c;
  var out = [];
  for (var i = 0; i < arr.length; i++) {
    var q = arr[i];
    if (forbid && vcxForbidden(b, q % N, (q / N) | 0)) continue;
    if (vcxFiveReal(b, q, c)) out.push(q);
  }
  if (anchored) b[ay][ax] = 0;
  return out;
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

function vcxVcfTry(b, mv, atk, dLeft) {
  var def = 3 - atk, line = null;
  b[mv.y][mv.x] = atk;
  if (!vcxDefCanFive(b, def)) {
    if (mv.live) {
      var q0 = mv.threats[0], q1 = mv.threats[1];

      if (VCX_FORBID && def === 1) {
        var f0 = vcxForbidden(b, q0 % N, (q0 / N) | 0), f1 = vcxForbidden(b, q1 % N, (q1 / N) | 0);
        if (f0 && f1) { b[mv.y][mv.x] = 0; return null; }
        if (f0) { var tq = q0; q0 = q1; q1 = tq; }
      }
      line = [{ x: mv.x, y: mv.y, c: atk },
              { x: q0 % N, y: (q0 / N) | 0, c: def },
              { x: q1 % N, y: (q1 / N) | 0, c: atk }];
    } else {

      var qx = mv.q % N, qy = (mv.q / N) | 0;

      if (VCX_FORBID && def === 1 && vcxForbidden(b, qx, qy)) { b[mv.y][mv.x] = 0; return null; }
      b[qy][qx] = def;
      var sub = vcxVcfLoop(b, atk, dLeft - 1, 0, 1);
      b[qy][qx] = 0;
      if (sub) line = [{ x: mv.x, y: mv.y, c: atk },
                       { x: qx, y: qy, c: def }].concat(sub);
    }
  }
  b[mv.y][mv.x] = 0;
  return line;
}

function vcxVcfLoop(b, atk, dLeft, skip, mod) {
  if (dLeft <= 0 || vcxUsed > VCX_BUDGET) return null;
  var cands = [], liveFour = null;
  for (var y = 0; y < N; y++) for (var x = 0; x < N; x++) {
    if (b[y][x] || !vcxNearStone(b, x, y)) continue;
    if (VCX_FORBID && atk === 1 && vcxForbidden(b, x, y)) continue;
    var a = vcxAnalyze(b, x, y, atk);
    if (a.win) return [{ x: x, y: y, c: atk }];
    var th = vcxRealThreats(b, a.threats, atk, x, y);
    if (th.length >= 2) { if (!liveFour) liveFour = { live: true, x: x, y: y, threats: th }; }
    else if (th.length === 1) cands.push({ live: false, x: x, y: y, q: th[0] });
  }
  var tries = [];
  if (liveFour) tries.push(liveFour);
  for (var i = 0; i < cands.length; i++) tries.push(cands[i]);
  for (var t = (skip || 0); t < tries.length; t += (mod || 1)) {
    var line = vcxVcfTry(b, tries[t], atk, dLeft);
    if (line) return line;
    if (vcxUsed > VCX_BUDGET) return null;
  }
  return null;
}

function vcxVctCands(b, atk, atkMax) {
  var fours = [], threes = [];
  var DIR = [[1, 0], [0, 1], [1, 1], [1, -1]];
  for (var y = 0; y < N; y++) for (var x = 0; x < N; x++) {
    if (b[y][x] || !vcxNearStone(b, x, y)) continue;
    if (VCX_FORBID && atk === 1 && vcxForbidden(b, x, y)) continue;
    var a = vcxAnalyze(b, x, y, atk);
    if (a.win) return [{ x: x, y: y, w: 3, threats: [] }];
    var th = vcxRealThreats(b, a.threats, atk, x, y);
    if (th.length >= 2) fours.unshift({ x: x, y: y, w: 2, threats: th });
    else if (th.length === 1) fours.push({ x: x, y: y, w: 1, threats: th });
    else {
      var live = false;
      b[y][x] = atk;
      for (var d = 0; d < 4 && !live; d++)
        for (var k = -4; k <= 4 && !live; k++) {
          if (k === 0) continue;
          var qx = x + DIR[d][0] * k, qy = y + DIR[d][1] * k;
          if (qx < 0 || qy < 0 || qx >= N || qy >= N || b[qy][qx]) continue;
          var a3 = vcxAnalyze(b, qx, qy, atk);
          if (vcxRealThreats(b, a3.threats, atk, qx, qy).length >= 2) live = true;
        }
      b[y][x] = 0;
      if (live) threes.push({ x: x, y: y, w: 0, threats: [] });
    }
  }

  return fours.concat(threes.slice(0, atkMax));
}

function vcxVctTry(b, mv, atk, dLeft) {
  var def = 3 - atk, line = null;
  if (mv.w === 3) return [{ x: mv.x, y: mv.y, c: atk }];
  b[mv.y][mv.x] = atk;
  if (mv.w === 2) {
    if (!vcxDefCanFive(b, def)) {
      var q0 = mv.threats[0], q1 = mv.threats[1];

      if (VCX_FORBID && def === 1) {
        var g0 = vcxForbidden(b, q0 % N, (q0 / N) | 0), g1 = vcxForbidden(b, q1 % N, (q1 / N) | 0);
        if (g0 && g1) { b[mv.y][mv.x] = 0; return null; }
        if (g0) { var tq2 = q0; q0 = q1; q1 = tq2; }
      }
      line = [{ x: mv.x, y: mv.y, c: atk },
              { x: q0 % N, y: (q0 / N) | 0, c: def },
              { x: q1 % N, y: (q1 / N) | 0, c: atk }];
    }
  } else if (mv.w === 1) {
    if (!vcxDefCanFive(b, def)) {
      var qx = mv.threats[0] % N, qy = (mv.threats[0] / N) | 0;

      if (VCX_FORBID && def === 1 && vcxForbidden(b, qx, qy)) { b[mv.y][mv.x] = 0; return null; }
      b[qy][qx] = def;
      var sub = vcxVctLoop(b, atk, dLeft - 1, 0, 1);
      b[qy][qx] = 0;
      if (sub) line = [{ x: mv.x, y: mv.y, c: atk }, { x: qx, y: qy, c: def }].concat(sub);
    }
  } else {
    if (!vcxDefCanFive(b, def)) {
      var replies = vcxDefReplies(b, mv.x, mv.y, atk);
      var allLose = replies.length > 0, best = null;
      for (var r = 0; r < replies.length; r++) {
        var rp = replies[r];
        b[rp.y][rp.x] = def;
        var sub2 = vcxVctLoop(b, atk, dLeft - 1, 0, 1);
        b[rp.y][rp.x] = 0;
        if (!sub2) { allLose = false; break; }
        if (!best) best = { rp: rp, sub: sub2 };
        if (vcxUsed > VCX_BUDGET) break;
      }
      if (allLose && best)
        line = [{ x: mv.x, y: mv.y, c: atk },
                { x: best.rp.x, y: best.rp.y, c: def }].concat(best.sub);
    }
  }
  b[mv.y][mv.x] = 0;
  return line;
}

function vcxVctLoop(b, atk, dLeft, skip, mod) {
  if (dLeft <= 0 || vcxUsed > VCX_BUDGET) return null;
  var cands = vcxVctCands(b, atk, VCX_VCT_ATK_MAX);
  for (var i = (skip || 0); i < cands.length; i += (mod || 1)) {
    if (vcxUsed > VCX_BUDGET) return null;
    var line = vcxVctTry(b, cands[i], atk, dLeft);
    if (line) return line;
  }
  return null;
}

function vcxDefReplies(b, px, py, atk) {
  var def = 3 - atk, set = {}, list = [];
  var DIR = [[1, 0], [0, 1], [1, 1], [1, -1]];
  for (var d = 0; d < 4; d++)
    for (var k = -4; k <= 4; k++) {
      if (k === 0) continue;
      var nx = px + DIR[d][0] * k, ny = py + DIR[d][1] * k;
      if (nx < 0 || ny < 0 || nx >= N || ny >= N || b[ny][nx]) continue;
      var key = ny * N + nx;
      if (set[key]) continue;
      set[key] = 1;
      var aA = vcxAnalyze(b, nx, ny, atk);
      var mustBlock = aA.win || vcxRealThreats(b, aA.threats, atk, nx, ny).length >= 2;
      var counter = false;
      if (!mustBlock) {
        var aD = vcxAnalyze(b, nx, ny, def);
        counter = aD.win || vcxRealThreats(b, aD.threats, def, nx, ny).length >= 1;
      }
      if (!mustBlock && !counter) continue;

      if (VCX_FORBID && def === 1 && vcxForbidden(b, nx, ny)) continue;
      list.push({ x: nx, y: ny, w: counter ? 0 : 1, d: Math.max(Math.abs(nx - px), Math.abs(ny - py)) });
    }
  list.sort(function (a, c) { return (a.w - c.w) || (a.d - c.d); });
  return list;
}

function vcxId(loopFn, b, atk, d0, dMax) {
  for (var d = d0; d <= dMax; d++) {
    var line = loopFn(b, atk, d, 0, 1);
    if (line) return line;
    if (vcxUsed > VCX_BUDGET) return null;
  }
  return null;
}

function vcxAudit(b0, line, renju, ex1, ex2, atk) {
  if (!line || !line.length) return false;
  var tb = b0.map(function (row) { return row.slice(); });
  var expect = atk;
  for (var i = 0; i < line.length; i++) {
    var m = line[i];
    if (!m || m.x < 0 || m.y < 0 || m.x >= N || m.y >= N) return false;
    if (m.c !== expect) return false;
    if (tb[m.y][m.x] !== 0) return false;
    if (renju && m.c === 1 && vcxForbidden(tb, m.x, m.y)) return false;
    tb[m.y][m.x] = m.c;
    expect = 3 - expect;
  }
  var last = line[line.length - 1];
  if (last.c !== atk) return false;

  var need = (last.c === 1) ? ex1 : ex2;
  var DIR = [[1, 0], [0, 1], [1, 1], [1, -1]], hit = false;
  for (var d = 0; d < 4 && !hit; d++) {
    var dx = DIR[d][0], dy = DIR[d][1];
    for (var k = -4; k <= 0; k++) {
      var x0 = last.x + dx * k, y0 = last.y + dy * k, xe = x0 + dx * 4, ye = y0 + dy * 4;
      if (x0 < 0 || y0 < 0 || xe < 0 || ye < 0 || x0 >= N || y0 >= N || xe >= N || ye >= N) continue;
      var full = true;
      for (var m2 = 0; m2 < 5; m2++) if (tb[y0 + dy * m2][x0 + dx * m2] !== last.c) { full = false; break; }
      if (full) { hit = true; break; }
    }
  }
  if (!hit) return false;
  if (need) {
    var best = 1;
    for (var d2 = 0; d2 < 4; d2++) {
      var rx = DIR[d2][0], ry = DIR[d2][1], r0 = 1, s2;
      for (s2 = 1; s2 < N; s2++) { var ax = last.x + rx * s2, ay = last.y + ry * s2; if (ax < 0 || ay < 0 || ax >= N || ay >= N || tb[ay][ax] !== last.c) break; r0++; }
      for (s2 = 1; s2 < N; s2++) { var bx = last.x - rx * s2, by = last.y - ry * s2; if (bx < 0 || by < 0 || bx >= N || by >= N || tb[by][bx] !== last.c) break; r0++; }
      if (r0 > best) best = r0;
    }
    if (best !== 5) return false;
  }
  return true;
}

function vcxSolve(b, rule, mode, atkSel) {
  mode = mode || 'auto';
  var total = 0;
  for (var i = 0; i < N; i++) for (var j = 0; j < N; j++) if (b[i][j]) total++;
  if (total === 0) return null;
  var toMove = (total % 2 === 0) ? 1 : 2;
  if (atkSel && atkSel !== toMove) return null;
  var side = atkSel || toMove;
  var renju = (rule === 2);
  VCX_FORBID = (renju && side === 1);
  VCX_EXACT_1 = exactFiveFor(rule, 1);
  VCX_EXACT_2 = exactFiveFor(rule, 2);
  vcxUsed = 0;
  if (mode !== 'vct') {
    var tmp = b.map(function (row) { return row.slice(); });
    var line = vcxId(vcxVcfLoop, tmp, side, 2, VCX_VCF_DEPTH);

    if (line && line.length && vcxAudit(b, line, renju, VCX_EXACT_1, VCX_EXACT_2, side))
      return { kind: 'VCF', line: line };
  }
  if (mode !== 'vcf' && vcxUsed <= VCX_BUDGET) {
    var tmp2 = b.map(function (row) { return row.slice(); });
    var line2 = vcxId(vcxVctLoop, tmp2, side, 2, VCX_VCT_DEPTH);
    if (line2 && line2.length && vcxAudit(b, line2, renju, VCX_EXACT_1, VCX_EXACT_2, side))
      return { kind: 'VCT', line: line2 };
  }
  return null;
}

function vcxSolveAsync(b, rule, mode) {
  var atkSel = arguments.length > 3 ? arguments[3] : 0;
  var tOutArg = arguments.length > 4 ? arguments[4] : 0;
  mode = mode || 'auto';
  return new Promise(function (resolve) {
    var total = 0;
    for (var i = 0; i < N; i++) for (var j = 0; j < N; j++) if (b[i][j]) total++;
    if (total === 0) { resolve(null); return; }
    var toMove = (total % 2 === 0) ? 1 : 2;

    if (atkSel && atkSel !== toMove) { resolve(null); return; }
    var side = atkSel || toMove;
    var rj = (rule === 2 && side === 1);
    VCX_FORBID = rj;
    var ex1 = exactFiveFor(rule, 1), ex2 = exactFiveFor(rule, 2);
    VCX_EXACT_1 = ex1; VCX_EXACT_2 = ex2;
    var tOut = tOutArg || ((mode === 'auto') ? VCX_WORKER_TIMEOUT : VCX_WORKER_DEEP);
    // VCF/VCT saturates every worker it starts, and the renderer lives on the same cores: four
    // workers on a four-core laptop is what made the window freeze solid while a kill-search ran.
    // Keep one core for the UI, never fewer than two workers.
    var hw = (typeof navigator !== 'undefined' && navigator.hardwareConcurrency) || 4;
    var nCore = Math.max(2, Math.min(4, hw - 1));
    var src = 'var N=' + N + ',VCX_BUDGET=' + VCX_BUDGET + ',VCX_VCF_DEPTH=' + VCX_VCF_DEPTH +
              ',VCX_VCT_DEPTH=' + VCX_VCT_DEPTH + ',VCX_VCT_ATK_MAX=' + VCX_VCT_ATK_MAX +
              ',VCX_FORBID=' + (rj ? 'true' : 'false') +
              ',VCX_EXACT_1=' + (ex1 ? 'true' : 'false') +
              ',VCX_EXACT_2=' + (ex2 ? 'true' : 'false') +
              ',vcxUsed=0;\n' +

              'var VCX_PAT_DEAD=0,VCX_PAT_OL=1,VCX_PAT_B1=2,VCX_PAT_F1=3,VCX_PAT_B2=4,' +
              'VCX_PAT_F2=5,VCX_PAT_F2A=6,VCX_PAT_F2B=7,VCX_PAT_B3=8,VCX_PAT_B3S=9,' +
              'VCX_PAT_F3=10,VCX_PAT_F3S=11,VCX_PAT_B4=12,VCX_PAT_B4S=13,VCX_PAT_F4=14,' +
              'VCX_PAT_F5=15,VCX_P4_NONE=0,VCX_P4_FORBID=4,VCX_P4_FIVE=5,VCX_P4_BFLEX4=13,' +
              'VCX_PAT_MEMO=new Map();\n' +

              [vcxAnalyze, vcxDefCanFive, vcxNearStone, vcxOverlineAt, vcxRealThreats,
               vcxRunLenAt, vcxFiveReal, vcxAudit,
               vcxLineOf, vcxLinePat, vcxFused4, vcxForbidden, vcxVcfTry, vcxVcfLoop,
               vcxVctCands, vcxVctTry, vcxVctLoop, vcxDefReplies,
               exactFiveFor].map(function (f) { return f.toString(); }).join('\n') +
              '\n;onmessage=function(e){var d=e.data,atk=d.atk,vcxUsed=0;' +

              'var b0=d.board.map(function(r){return r.slice();});' +
              'var b=b0.map(function(r){return r.slice();});' +
              'VCX_FORBID=!!d.forbid;VCX_EXACT_1=!!d.ex1;VCX_EXACT_2=!!d.ex2;' +
              'var line=null;try{' +
              'if(d.task==="vcf"){for(var dd=2;dd<=' + VCX_VCF_DEPTH + ';dd++){line=vcxVcfLoop(b,atk,dd,d.skip,d.mod);if(line)break;}}' +
              'else{for(var dd2=2;dd2<=' + VCX_VCT_DEPTH + ';dd2++){line=vcxVctLoop(b,atk,dd2,d.skip,d.mod);if(line)break;}}' +
              '}catch(err){line=null;}' +

              'if(line&&line.length&&!vcxAudit(b0,line,!!d.forbid,!!d.ex1,!!d.ex2,atk))line=null;' +
              'postMessage({task:d.task,line:line||null,used:vcxUsed});};';
    var workers = [], done = false, got = 0, expect = 0, fallenBack = false;
    function finish(res) {
      if (done) return;
      done = true;
      workers.forEach(function (w) { try { w.terminate(); } catch (e) {} });
      resolve(res);
    }
    var timer = setTimeout(function () { finish(null); }, tOut);
    function settleOne() {
      got++;
      if (got >= expect && !done) { clearTimeout(timer); finish(null); }
    }
    try {
      var blob = new Blob([src], { type: 'application/javascript' });
      var url = URL.createObjectURL(blob);
      var tasks = [];
      if (mode !== 'vct') {
        if (mode === 'vcf') {
          for (var v = 0; v < nCore; v++) tasks.push({ task: 'vcf', skip: v, mod: nCore });
        } else {
          tasks.push({ task: 'vcf', skip: 0, mod: 1 });
        }
      }
      if (mode !== 'vcf') {
        var nw = (mode === 'vct') ? nCore : nCore - 1;
        for (var w = 0; w < Math.max(1, nw); w++) tasks.push({ task: 'vct', skip: w, mod: Math.max(1, nw) });
      }
      expect = tasks.length;
      tasks.forEach(function (t) {
        var wk = new Worker(url);
        wk.onmessage = function (ev) {
          if (done) return;
          var r = ev.data;
          if (r && r.line && r.line.length) {
            clearTimeout(timer);
            finish({ kind: r.task.toUpperCase(), line: r.line });
            return;
          }
          settleOne();
        };
        wk.onerror = function () { settleOne(); };
        wk.postMessage({ task: t.task, skip: t.skip, mod: t.mod, atk: side,
                         forbid: rj,
                         ex1: ex1, ex2: ex2,
                         board: b.map(function (row) { return row.slice(); }) });
        workers.push(wk);
      });
    } catch (e) {
      if (fallenBack) return;
      fallenBack = true;
      clearTimeout(timer);
      finish(vcxSolve(b, rule, mode, atkSel));
    }
  });
}

function fwdFindUi() {
  var k = G.fwd.kind || '';
  if (els.btn_fwd_vcf) els.btn_fwd_vcf.classList.toggle('find-on', k === 'VCF');
  if (els.btn_fwd_vct) els.btn_fwd_vct.classList.toggle('find-on', k === 'VCT');
}

async function fwdTryVcx(b, kind, budgetMs) {
  var bb = b.map(function (row) { return row.slice(); });
  var k = (kind === 'auto') ? 'auto' : String(kind).toLowerCase();

  // 1) Engine threat-space reconnaissance (one process, no worker spawn): VCT/VCF lines are
  //    proven by the same rules the engine plays, and the cost is a bounded threat-node cap.
  //    A miss falls through to the local worker solver (which also covers the no-host case).
  if (HOST) {
    var total = 0;
    for (var sy = 0; sy < bb.length; sy++) for (var sx = 0; sx < bb.length; sx++) if (bb[sy][sx]) total++;
    var atk = G.fwd.atk || ((total % 2 === 0) ? 1 : 2);
    try {
      // Step probes run on a tight 2.5 s clock; the full 前瞻 solve gets the deeper cap.
      var tight = (budgetMs || 0) < 4000;
      var er = await LocalAI.vct({
        board: bb, side: atk, rule: engineRule(), turnMs: 4000,
        key: 0, mode: (k === 'vcf') ? 5 : 4,
        depth: (k === 'vcf') ? (tight ? 14 : 20) : (tight ? 8 : 12),
        nodes: tight ? 400000 : 1600000, noPonder: true, noTick: true
      }, Math.max(9000, budgetMs || 12000));
      if (er) {
        var pv = (er.candidates && er.candidates.length) ? (er.candidates[0].line || []) : [];
        if (pv.length >= 2) {
          var side = (er.side === 1 || er.side === 2) ? er.side : atk;
          var line = pv.map(function (p, i) {
            return { x: p[0], y: p[1], c: (i % 2) ? (3 - side) : side };
          });
          return { kind: (k === 'vcf' ? 'VCF' : 'VCT'), line: line };
        }
        // The engine answered and proved no forced line. Trust it instead of spending the
        // local worker's smaller budget on the same question.
        return null;
      }
    } catch (e) { /* engine unavailable or timed out: local solver below */ }
  }

  var r = await vcxSolveAsync(bb, engineRule(), k, G.fwd.atk, budgetMs);
  return (r && r.line && r.line.length) ? r : null;
}

function fwdVcxMarks(b, line, startIdx) {
  var marks = [];
  if (!line || !line.length) return marks;
  var t = b.map(function (row) { return row.slice(); });
  var DIRS = [[1, 0], [0, 1], [1, 1], [1, -1]];

  var atk = (line[0] && line[0].c) || G.fwd.atk || 0;
  for (var i = 0; i < line.length; i++) {
    var m = line[i];
    if (m.y < 0 || m.y >= N || m.x < 0 || m.x >= N) continue;
    t[m.y][m.x] = m.c;
    if (atk && m.c !== atk) { marks.push({ i: startIdx + i, x: m.x, y: m.y, c: m.c, t: 0 }); continue; }
    var best = 0;
    for (var d = 0; d < 4; d++) {
      var dx = DIRS[d][0], dy = DIRS[d][1], run = 1;
      for (var s = 1; s < 6; s++) { var y1 = m.y + dy * s, x1 = m.x + dx * s; if (y1 < 0 || y1 >= N || x1 < 0 || x1 >= N || t[y1][x1] !== m.c) break; run++; }
      for (var s2 = 1; s2 < 6; s2++) { var y2 = m.y - dy * s2, x2 = m.x - dx * s2; if (y2 < 0 || y2 >= N || x2 < 0 || x2 >= N || t[y2][x2] !== m.c) break; run++; }
      if (run > best) best = run;
    }
    if (best < 3) continue;
    marks.push({ i: startIdx + i, x: m.x, y: m.y, c: m.c, t: Math.min(5, best) });
  }
  return marks;
}

function fwdAdoptVcx(b, vcx, from) {
  G.fwd.kind = vcx.kind;
  G.fwd.vcxAt = from;
  var bb = b.map(function (row) { return row.slice(); });
  var cut = vcx.line.length;
  for (var i = 0; i < vcx.line.length; i++) {
    var m = vcx.line[i];
    if (bb[m.y] && !bb[m.y][m.x]) bb[m.y][m.x] = m.c;
    if (winCheck(bb, m.x, m.y, m.c)) { cut = i + 1; break; }
  }
  var line = vcx.line.slice(0, cut);
  G.fwd.vcxMarks = fwdVcxMarks(b, line, from);
  for (var j = 0; j < line.length; j++) G.fwd.line.push(line[j]);
}

async function fwdFind(kind) {
  if (RV_MODE || G.review || G.over) return false;
  if (!G.fwd.on) {
    G.fwd.on = true;
    if (els.btn_fwd) els.btn_fwd.classList.add('on');
    fwdQuietAi();
  }
  G.fwd.wantVcx = true;
  G.fwd.want = kind;
  G.fwd.want2 = (kind === 'VCF') ? 'VCT' : 'VCF';
  G.fwd.kind = kind;
  fwdFindUi();
  await fwdRun();
  return !!(G.fwd.line && G.fwd.line.length);
}

function visVcArm() {
  if (RV_MODE || G.review || G.over || G.fwd.busy) return;
  var nb = 0, nw = 0;
  for (var ai = 0; ai < N; ai++) for (var aj = 0; aj < N; aj++) {
    if (G.board[ai][aj] === 1) nb++; else if (G.board[ai][aj] === 2) nw++;
  }
  G.fwd.atk = (nb > nw) ? 1 : (nw > nb ? 2 : 0);
  fwdAtkUi();
  if (els.fwdMsg) els.fwdMsg.textContent = T('visVcArm');
}

function vcxPopShow(text) {
  if (!els.vcxPop) return;
  if (els.vcxPopBody) els.vcxPopBody.textContent = text || '';
  els.vcxPop.hidden = false;
}

function fwdClearMarks() {
  G.fwd.gen++;
  if (G.fwd.timer) { clearTimeout(G.fwd.timer); G.fwd.timer = 0; }
  fwdHoverCancel();
  G.fwd.busy = false; G.fwd.line = []; G.fwd.idx = -1; G.fwd.hover = -1;
  G.fwd.committed = -1; G.fwd.hold = false; G.fwd.sel = -1; G.fwd.kind = '';
  G.fwd.vcxAt = -1; G.fwd.vcxMarks = [];
  fwdFindUi(); fwdOkUI();
  renderFwdSeq(); paint();
}

function clearAllMarks() {
  fwdClearMarks();
  anaReset();
  G.ana.defCells = null;
  G.ana.autoDefend = false;
  try { tellHost({ type: 'balance', on: false }); } catch (e) {}
  paint();
  toast(T('markCleared'));
}

function fwdAtkUi() {
  if (els.fwdLgB) els.fwdLgB.classList.toggle('sel', G.fwd.atk === 1);
  if (els.fwdLgW) els.fwdLgW.classList.toggle('sel', G.fwd.atk === 2);
}

function fwdToggle() {
  if (G.fwd.on) {
    if (G.fwd.hold) { G.fwd.hold = false; G.fwd.committed = -1; G.fwd.sel = -1; fwdRun(); return; }
    fwdOff(); return;
  }
  if (G.over) { toast(T('over')); return; }
  if (RV_MODE || G.review) return;

  anaSolo('fwd');
  G.fwd.wantVcx = false; G.fwd.want = ''; G.fwd.want2 = '';
  G.fwd.on = true;
  if (els.btn_fwd) els.btn_fwd.classList.add('on');
  fwdQuietAi();
  fwdRun();
}

function fwdQuietAi() {

  if (linkSessionOn()) return;
  if (!S.aiB && !S.aiW) { if (G.busy) { G.fwd.hadBusy = true; S.paused = true; save(); refreshUI(); } return; }
  G.fwd.prevAi = { b: !!S.aiB, w: !!S.aiW };
  setAiSides(false, false);
  if (els.ai_side_b) els.ai_side_b.classList.toggle('on', false);
  if (els.ai_side_w) els.ai_side_w.classList.toggle('on', false);
  if (G.busy) { G.fwd.hadBusy = true; S.paused = true; }
  save(); refreshUI();
  toast(T('fwdAiOff'));
}

function evalQuietAi() {

  if (!linkSessionOn() && (S.aiB || S.aiW)) {
    setAiSides(false, false);
    if (els.ai_side_b) els.ai_side_b.classList.toggle('on', false);
    if (els.ai_side_w) els.ai_side_w.classList.toggle('on', false);
    save(); refreshUI();
    toast(T('fwdAiOff'));
  }
  if (G.busy) gAiGen++;
}

function aiStandDown() {
  evalQuietAi();
  try { LocalAI.stopLane('main'); } catch (e) {}
  try { LocalAI.stopLane('sub'); } catch (e) {}
  try { LocalAI.stopLane('fwd'); } catch (e) {}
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

function fwdRestoreAi() {
  if (G.fwd.hadBusy) { G.fwd.hadBusy = false; S.paused = false; }
  var p = G.fwd.prevAi; G.fwd.prevAi = null;
  if ((p && (p.b || p.w)) && !S.aiB && !S.aiW) {
    setAiSides(p.b, p.w);
    if (els.ai_side_b) els.ai_side_b.classList.toggle('on', !!p.b);
    if (els.ai_side_w) els.ai_side_w.classList.toggle('on', !!p.w);
    refreshUI();
  }
}
function fwdOff() {
  G.fwd.gen++;
  if (G.fwd.timer) { clearTimeout(G.fwd.timer); G.fwd.timer = 0; }
  fwdHoverCancel();
  G.fwd.on = false; G.fwd.line = []; G.fwd.idx = -1; G.fwd.hover = -1; G.fwd.busy = false;
  G.fwd.committed = -1; G.fwd.hold = false; G.fwd.sel = -1; G.fwd.kind = '';

  G.fwd.wantVcx = false; G.fwd.want = ''; G.fwd.want2 = '';
  G.fwd.vcxAt = -1; G.fwd.vcxMarks = [];
  fwdFindUi();
  if (els.btn_fwd) els.btn_fwd.classList.remove('on');
  fwdRestoreAi();
  fwdOkUI();
  renderFwdSeq(); paint();
}

function fwdQueue() {
  if (!G.fwd.on || G.fwd.hold) return;
  if (G.fwd.timer) clearTimeout(G.fwd.timer);
  G.fwd.timer = setTimeout(function () {
    G.fwd.timer = 0;
    if (G.fwd.on && !G.fwd.hold && !G.over) fwdRun();
  }, 300);
}

async function fwdRun() {
  if (RV_MODE || G.review || G.over) return;
  var gen = ++G.fwd.gen;
  if (G.fwd.timer) { clearTimeout(G.fwd.timer); G.fwd.timer = 0; }
  fwdHoverCancel();

  var wantVcx = !!G.fwd.wantVcx;
  var wantA = wantVcx ? (G.fwd.want || 'VCF') : '';
  var wantB = wantVcx ? (G.fwd.want2 || (wantA === 'VCF' ? 'VCT' : 'VCF')) : '';
  G.fwd.line = []; G.fwd.idx = -1; G.fwd.hover = -1; G.fwd.busy = true;
  G.fwd.committed = -1; G.fwd.hold = false; G.fwd.sel = -1;
  G.fwd.vcxAt = -1; G.fwd.vcxMarks = [];
  G.fwd.kind = wantVcx ? wantA : '';
  fwdFindUi();
  fwdOkUI();
  var baseMoves = G.moves.length;
  G.fwd.base = baseMoves;
  var b = G.board.map(function (row) { return row.slice(); });
  function fwdCount() {
    var t = 0;
    for (var ti = 0; ti < N; ti++) for (var tj = 0; tj < N; tj++) if (b[ti][tj]) t++;
    return t;
  }
  function fwdSide() { return (fwdCount() % 2 === 0) ? 1 : 2; }

  var baseStones = fwdCount();
  var maxSteps = N * N - baseStones;
  var atkFix = G.fwd.atk || fwdSide();

  var thinkMs = engineTurnMs(Math.max(300, S.turnMs || 2000));
  var msg = els.fwdMsg;
  function vcxHitText(kind, n, atkC) {
    return T(kind === 'VCF' ? 'fwdVcfHit' : 'fwdVctHit')
      .replace('{n}', String(n)).replace('{c}', T(atkC === 1 ? 'fwdBlack' : 'fwdWhite'));
  }

  if (!wantVcx || fwdSide() === atkFix) {
    if (msg) msg.textContent = wantVcx
      ? T('fwdProbing').replace('{r}', wantA)
      : T('fwdFindRun').replace('{k}', 'VCF/VCT');
    var r1 = await fwdTryVcx(b, wantVcx ? wantA : 'auto', wantVcx ? VCX_WORKER_DEEP : VCX_WORKER_TIMEOUT);
    if (gen !== G.fwd.gen) return;
    if (!r1 && wantVcx) { r1 = await fwdTryVcx(b, wantB, VCX_WORKER_DEEP); if (gen !== G.fwd.gen) return; }
    if (r1) {
      fwdAdoptVcx(b, r1, 0);
      G.fwd.busy = false;
      if (msg) msg.textContent = vcxHitText(r1.kind, r1.line.length, G.fwd.atk || atkFix);
      fwdFindUi(); renderFwdSeq(); paint();
      return;
    }
  }
  G.fwd.kind = wantVcx ? wantA : '';
  fwdFindUi();

  function fwdReportFive() {
    G.fwd.busy = false;

    if (msg) msg.textContent = wantVcx
      ? T('fwdFiveNoVcx').replace('{n}', String(G.fwd.line.length))
        .replace('{c}', T(atkFix === 1 ? 'fwdBlack' : 'fwdWhite'))
      : T('fwdDone').replace('{n}', String(G.fwd.line.length));
    renderFwdSeq(); paint();
  }
  for (var step = 0; step < maxSteps; step++) {
    if (gen !== G.fwd.gen) return;
    if (G.moves.length !== baseMoves) {

      if (!G.fwd.hold) {
        G.fwd.line = []; G.fwd.idx = -1; G.fwd.hover = -1;
        renderFwdSeq();
      }
      G.fwd.busy = false;
      return;
    }

    if (findWinLine(b, engineRule())) { fwdReportFive(); return; }

    var total = 0;
    for (var i = 0; i < N; i++) for (var j = 0; j < N; j++) if (b[i][j]) total++;
    var cc = (total % 2 === 0) ? 1 : 2;

    var op = [], of = [], myFour = 0, quick = null;
    quick = winPoints(b, cc, engineRule());
    if (!quick.length) {
      op = winPoints(b, 3 - cc, engineRule());
      if (!op.length) {
        of = openFourPoints(b, 3 - cc, engineRule());
        if (of.length) myFour = fourPoints(b, cc, engineRule()).length;
      }

    }

    if (wantVcx && step > 0 && cc === atkFix) {
      var rp = await fwdTryVcx(b, wantA, VCX_STEP_TIMEOUT);
      if (gen !== G.fwd.gen) return;
      if (!rp) { rp = await fwdTryVcx(b, wantB, VCX_STEP_TIMEOUT); if (gen !== G.fwd.gen) return; }
      if (rp) {
        var from = G.fwd.line.length;
        fwdAdoptVcx(b, rp, from);
        G.fwd.busy = false;
        if (msg) msg.textContent = T('fwdVcxLater')
          .replace('{k}', String(from)).replace('{r}', rp.kind).replace('{n}', String(rp.line.length));
        fwdFindUi(); renderFwdSeq(); paint();
        return;
      }
    }
    if (step === 0 && msg) {

      var deepMs = Math.max(4000, Math.min(60000, (S.turnMs || 400) * 4));
      var loS = Math.round((deepMs + thinkMs * 8) / 1000);
      var hiS = Math.round((deepMs + thinkMs * 40) / 1000);
      msg.textContent = T('fwdEta').replace('{d}', String(Math.ceil(deepMs / 1000)))
                                  .replace('{a}', String(loS)).replace('{b}', String(hiS));
    } else if (msg) {
      msg.textContent = T('fwdRunning').replace('{k}', String(step + 1));
    }
    var r = null, c = null;
        if (!quick.length && cc === 1 && renjuForcedLoss(b, 1)) break;
    if (!quick.length) {

      var firstDeep = (step === 0);

      var tms = firstDeep ? Math.max(4000, Math.min(60000, (S.turnMs || 400) * 4)) : thinkMs;
      try {
        r = await LocalAI.analyze({ board: b, moveList: [], matchMs: 600000,
          turnMs: tms, timeUsedMs: 0,
          topN: firstDeep ? Math.max(2, S.nbest || 3) : (of.length ? 4 : 1),
          rule: engineRule(), cid: 'fwd-' + gen + '-' + step, lane: 'fwd', side: cc,

          exclusive: true,
          liveId: LocalAI.nextLiveId(), tag: T('tagFwd') }, tms + 9000);
      } catch (e) { r = null; }
      if (gen !== G.fwd.gen) return;
      var c0 = r && r.candidates && r.candidates[0];
      if (c0 && !(c0.y < 0 || c0.y >= N || c0.x < 0 || c0.x >= N || b[c0.y][c0.x])) c = c0;
    }

    var cands = (r && r.candidates) ? r.candidates.filter(function (q) {
      return q && !(q.y < 0 || q.y >= N || q.x < 0 || q.x >= N || b[q.y][q.x]);
    }) : [];
    var pick = quick.length ? { x: quick[0].x, y: quick[0].y, why: 'win' }
              : mustAnswer(b, cc, cands, op, of, myFour);
    if (!pick && !c) break;
    if (!pick) pick = { x: c.x, y: c.y, why: 'engine' };
    b[pick.y][pick.x] = cc;
    G.fwd.line.push({ x: pick.x, y: pick.y, c: cc });
    renderFwdSeq(); paint();

    if (findWinLine(b, engineRule())) { fwdReportFive(); return; }

  }
  G.fwd.busy = false;

  var boardFull = (G.fwd.line.length >= maxSteps);
  if (msg) msg.textContent = T(boardFull ? 'fwdFull' : 'fwdCap').replace('{n}', String(G.fwd.line.length));

  if (wantVcx) {
    if (!RV_MODE && !G.review && !G.ana.busy && G.moves.length > 0) anaCalc();
    vcxPopShow(T(wantA === 'VCF' ? 'fwdVcfNone' : 'fwdVctNone')
      .replace('{c}', T(atkFix === 1 ? 'fwdBlack' : 'fwdWhite')));
  }
  renderFwdSeq(); paint();
}

function fwdShowIdx() {
  if (G.fwd.hover >= 0) return G.fwd.hover;
  if (G.fwd.idx >= 0) return G.fwd.idx;
  if (G.fwd.committed >= 0) return G.fwd.committed;
  return G.fwd.line.length - 1;
}

var FWD_HOLD_MS = 140;
var fwdPaintPend = false;
function fwdPaintSoon() {
  if (fwdPaintPend) return;
  fwdPaintPend = true;
  (window.requestAnimationFrame || function (f) { setTimeout(f, 16); })(function () {
    fwdPaintPend = false; paint();
  });
}
function fwdHover(i) {
  if (G.fwd.hoverTimer) { clearTimeout(G.fwd.hoverTimer); G.fwd.hoverTimer = 0; }
  if (G.fwd.hover === i) return;
  G.fwd.hover = i;
  fwdPaintSoon();
}
function fwdHoverRelease() {
  if (G.fwd.hoverTimer) clearTimeout(G.fwd.hoverTimer);
  G.fwd.hoverTimer = setTimeout(function () {
    G.fwd.hoverTimer = 0;
    if (G.fwd.hover >= 0) { G.fwd.hover = -1; fwdPaintSoon(); }
  }, FWD_HOLD_MS);
}
function fwdHoverCancel() {
  if (G.fwd.hoverTimer) { clearTimeout(G.fwd.hoverTimer); G.fwd.hoverTimer = 0; }
  G.fwd.hover = -1;
}

function fwdOkUI() {
  if (!els.btn_fwd_ok) return;
  els.btn_fwd_ok.classList.toggle('on', G.fwd.sel >= 0 && G.fwd.sel < (G.fwd.line || []).length);
}

function renderFwdSeq() {
  var seq = els.fwdSeq;
  if (!seq) return;
  var line = G.fwd.line || [];
  seq.innerHTML = '';
  var show = fwdShowIdx();
  line.forEach(function (m, i) {
    var s = document.createElement('button');
    s.type = 'button';
    s.className = 'fwc ' + (m.c === 1 ? 'b' : 'w')
      + (i === show ? ' cur' : '')
      + (i === G.fwd.sel ? ' sel' : '')
      + (G.fwd.committed >= 0 && i > G.fwd.committed ? ' dim' : '');
    s.textContent = coordName(m.x, m.y);
    s.title = (m.c === 1 ? T('fwdBlack') : T('fwdWhite')) + ' · ' + (i + 1);
    s.onmouseenter = function () { fwdHover(i); };
    s.onmouseleave = function () { fwdHoverRelease(); };
    s.onclick = function () { fwdSelect(i); };
    seq.appendChild(s);
  });
  if (!line.length && !G.fwd.busy && els.fwdMsg) els.fwdMsg.textContent = T('fwdIdle');
}

function fwdDeselect() {
  if (!G.fwd.on) return;
  G.fwd.sel = -1;
  G.fwd.idx = G.fwd.committed >= 0 ? G.fwd.committed : -1;
  fwdHoverCancel();
  fwdOkUI(); renderFwdSeq(); paint();
}
function fwdSelect(i) {
  if (!G.fwd.on || !G.fwd.line.length) return;
  if (i < 0 || i >= G.fwd.line.length) return;

  if (G.fwd.sel === i || (G.fwd.sel < 0 && G.fwd.idx === i)) { fwdDeselect(); return; }
  if (G.fwd.committed >= 0 && i <= G.fwd.committed) {

    G.fwd.sel = -1; G.fwd.idx = i; fwdOkUI(); renderFwdSeq(); paint(); return;
  }
  G.fwd.sel = i; G.fwd.idx = i;
  fwdOkUI(); renderFwdSeq(); paint();
}
function fwdStep(d) {
  if (!G.fwd.on || !G.fwd.line.length) return;
  var len = G.fwd.line.length;
  var cur = (G.fwd.idx >= 0) ? G.fwd.idx : len - 1;
  G.fwd.idx = Math.max(-1, Math.min(len - 1, cur + d));

  G.fwd.sel = -1;
  fwdHoverCancel(); fwdOkUI();
  renderFwdSeq(); paint();
}

function fwdCommit() {
  var i = G.fwd.sel;
  if (i < 0 || i >= (G.fwd.line || []).length) return;
  var line = G.fwd.line.slice(0, i + 1);
  var from = G.fwd.committed + 1;
  G.fwd.committed = i; G.fwd.sel = -1; G.fwd.idx = i;
  G.fwd.hold = true;
  fwdHoverCancel();
  fwdOkUI(); renderFwdSeq();
  for (var k = from; k < line.length; k++) {
    if (!place(line[k].x, line[k].y)) break;
  }
  if (!G.fwd.on) { paint(); return; }
  afterMove();
  paint();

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


