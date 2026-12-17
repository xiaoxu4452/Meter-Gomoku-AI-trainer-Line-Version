// ---- analysis features: multi-point / balance / defend scan share one live lane ----
function anaLiveRun(kind, topN, tagKey) {
  var gen = G.ana.gen, mvN = G.moves.length;
  var side = curColor(), t0 = Date.now(), lastUi = 0, lastPaint = 0;
  var ended = false;
  var lastSeen = Date.now(), wdRetries = 0, wd = null;
  // Multi-point lane: the engine deepens the leading 8 PVs and only enumerates
  // the tail up to a shallow depth. Remember that tail snapshot for this position
  // so each later top-8 update is displayed as top-8 deep followed by shallow tail.
  var tail = { key: '', list: [] };
  var tailKey = function () { return mvN + ':' + topN + ':' + boardFp() + ':' + side; };
  function mergeTail(cs) {
    if (topN <= 8) return cs;
    var k = tailKey();
    if (cs.length > 8) {
      tail.key = k;
      tail.list = cs.slice(8);
      return cs;
    }
    if (tail.key !== k || !tail.list.length) return cs;
    var out = [], seen = {};
    cs.slice(0, 8).forEach(function (c) { seen[c.x + ',' + c.y] = 1; out.push(c); });
    for (var i = 0; i < tail.list.length && out.length < topN; i++) {
      var c = tail.list[i], kk = c.x + ',' + c.y;
      if (seen[kk]) continue;
      seen[kk] = 1;
      out.push(c);
    }
    return out;
  }
  var h = LocalAI.live({
    board: G.board, moveList: [], matchMs: 600000, turnMs: 3600000, timeUsedMs: 0,
    topN: topN, rule: engineRule(), cid: 'calc-' + kind + '-' + mvN, lane: 'main', side: side,
    liveId: LocalAI.nextLiveId(), tag: T(tagKey),
  }, function (res) {
    lastSeen = Date.now();
    if (gen !== G.ana.gen || G.moves.length !== mvN) return;
    var cs = ((res && res.candidates) || []).filter(function (c) {
      return c && c.x >= 0 && c.y >= 0 && !(G.board[c.y] && G.board[c.y][c.x]);
    });
    if (!cs.length) return;
    cs = mergeTail(cs);
    var depth = (res && res.depth) || cs[0].depth || 0;
    if (kind === 'calc') {
      var c0 = cs[0];
      G.lastStat = { x: c0.x, y: c0.y, depth: depth, eval: c0.eval, speed: res.speed || 0,
                     nodes: res.nodes || 0, timeMs: null, line: c0.line || [], side: side };
      G.ana.marks = [{ live: true, x: c0.x, y: c0.y, wr: c0.winrate, ev: fmtEval(c0.eval),
                       rank: 0, depth: depth }];
      G.ana.rows = [{ i: 0, badge: '1', coord: coordName(c0.x, c0.y),
                      eval: fmtEval(c0.eval), pv: pvText(c0.line) }];
      setPvLine(c0.line || [], side);
      rtSet([c0], side);
    } else {
      G.ana.marks = []; G.ana.rows = [];
      cs.slice(0, topN).forEach(function (c, i) {
        G.ana.marks.push({ x: c.x, y: c.y, badge: String(i + 1), label: fmtEval(c.eval),
                           tier: anaTierOf(i), inline: true });
        G.ana.rows.push({ i: i, badge: String(i + 1), coord: coordName(c.x, c.y),
                          eval: fmtEval(c.eval), pv: pvText(c.line) });
      });
      setPvLine((cs[0] && cs[0].line) || [], side);
      rtSet(cs.slice(0, topN), side);
    }
    var now = Date.now();
    if (now - lastUi >= 600) {
      lastUi = now;
      if (depth) els.st_depth.textContent = String(depth);
      if (cs[0].eval != null && String(cs[0].eval) !== '') dashEvalSet(cs[0].eval, side);
      els.st_speed.textContent = fmtSpeed(res.speed || 0);
      els.st_nodes.textContent = fmtNodes(res.nodes || 0);
      els.st_time.textContent = ((now - t0) / 1000).toFixed(1) + ' s';
      renderAna(T(kind === 'calc' ? 'anCalcRun' : 'anNbestRun').replace('{d}', String(depth || 0)));
    }
    if (now - lastPaint >= 260) { lastPaint = now; paint(); }
  }, function (ev) {
    ended = true;
    clearInterval(wd);
    if (gen !== G.ana.gen) return;
    ANA_LIVE.handle = null;
    if (ev && ev.busy) {
      setTimeout(function () {
        if (gen === G.ana.gen && G.ana.busy) anaLiveRun(kind, topN, tagKey);
      }, 420);
      return;
    }
    G.ana.busy = false;
    anaMark(null);
    if (ev && ev.error) renderAna(T('offline'));
    paint();
  });
  if (!ended && gen === G.ana.gen) ANA_LIVE.handle = h;

        wd = setInterval(function () {
    if (ended || gen !== G.ana.gen || G.moves.length !== mvN) { clearInterval(wd); return; }
    if (Date.now() - lastSeen <= 6000) return;
    lastSeen = Date.now();
    if (wdRetries >= 2) {
      clearInterval(wd);
      try { h.stop(); } catch (e) {}
      ended = true;
      if (gen === G.ana.gen) { G.ana.busy = false; anaMark(null); renderAna(T('offline')); paint(); }
      return;
    }
    wdRetries++;
    try { h.stop(); } catch (e) {}
    if (gen === G.ana.gen && G.moves.length === mvN) {
      G.ana.busy = true;                setTimeout(function () {
        if (gen === G.ana.gen && G.moves.length === mvN && G.ana.busy) anaLiveRun(kind, topN, tagKey);
      }, 600);
    }
  }, 1000);
}

function anaGuard(minStones) {
  if (RV_MODE || G.review) return false;
  bgThinkYield();
  if (LIVE_AN.on) liveAnaToggle();
  if (G.ana.deferTmr) { clearTimeout(G.ana.deferTmr); G.ana.deferTmr = null; }
  if (G.ana.busy) { toast(T('anRunning')); return false; }
  if (G.moves.length < (minStones || 0)) { renderAna(T('anEmpty')); return false; }
  return true;
}
function anaIp() { return Math.max(1, Math.min(81, Math.round(+S.nbest || 3))); }

async function anaCalc() {
  if (!anaGuard(0)) return;
  aiStandDown();
  ++G.ana.gen;
  G.ana.busy = true; G.ana.kind = 'calc';
  G.ana.marks = []; G.ana.rows = [];
  setPvLine([]);
  anaMark(els.btn_an_calc);
  renderAna(T('anCalcRun').replace('{d}', '0'));
  anaLiveRun('calc', 1, 'tagCalc');
}

var DEF_LIVE = { handle: null, gen: 0 };
function defLiveStop() {
  DEF_LIVE.gen++;
  if (DEF_LIVE.handle) { try { DEF_LIVE.handle.stop(); } catch (e) {} DEF_LIVE.handle = null; }
}

var DEF_RAMP = [
  { at: 0.92, h: 214, s: 72, l: 52, a: 1.00, fill: 0.34, txt: '#ffffff' },  
  { at: 0.78, h: 202, s: 84, l: 45, a: 0.92, fill: 0.25, txt: '#ffffff' },  
  { at: 0.58, h: 199, s: 82, l: 60, a: 0.84, fill: 0.15, txt: '#17476f' },  
  { at: 0.00, h: 205, s: 88, l: 78, a: 0.75, fill: 0.09, txt: '#1f5b8f' }   
];
function defendStyle(pct, maxPct) {
  var m = (typeof maxPct === 'number' && maxPct > 0) ? maxPct : 100;
  var r = Math.max(0, Math.min(1, (pct || 0) / m));
  for (var i = 0; i < DEF_RAMP.length; i++) if (r >= DEF_RAMP[i].at) return DEF_RAMP[i];
  return DEF_RAMP[DEF_RAMP.length - 1];
}
function anaDefendStop() {
  if (G.ana.kind !== 'defend') return;
  defLiveStop();
  G.ana.busy = false; G.ana.kind = '';
  G.ana.autoDefend = false;
  anaMark(null);
  var n = (G.ana.defCells || []).length;
  renderAna(n ? T('anScanFrozen').replace('{c}', String(n)) : T('anIdle'));
  paint();
}
// Scan keeps following the position: after any new stone (own click, AI reply, redo,
// undo, compose mode) it re-scans the new board by itself, like the live analysis lane.
// The previous tile overlay stays visible (keepOld) until the new scan's first tick lands,
// so a move never blanks the board for a few hundred milliseconds.
function scanFollowSoon(delay) {
  if (!G.ana.autoDefend || G.over || boardDecided() || aiVsAi()) return false;
  if (S.mode !== 'place' && S.mode !== 'endgame' && isAiColor(curColor())) return false;
  if (G.ana.defTimer) { clearTimeout(G.ana.defTimer); G.ana.defTimer = null; }
  G.ana.defTimer = setTimeout(function () {
    G.ana.defTimer = null;
    if (!G.ana.autoDefend || G.over || boardDecided() || aiVsAi()) return;
    if (S.mode !== 'place' && S.mode !== 'endgame' && isAiColor(curColor())) return;
    if (G.ana.busy) { scanFollowSoon(120); return; }
    try { anaDefend(true, true); } catch (e) {}
  }, delay == null ? 16 : delay);
  return true;
}

function anaDefend(renew, keepOld) {
  if (!anaGuard(1)) return;
  var oldCells = keepOld ? G.ana.defCells : null;
  var oldMarks = keepOld ? G.ana.marks : null;
  var oldRows = keepOld ? G.ana.rows : null;
  anaSolo('scan');
  aiStandDown();
  defLiveStop();
  var gen = ++G.ana.gen;
  var mvN = G.moves.length, t0 = Date.now(), lastUi = 0, lastPaint = 0, lastAna = 0;

  G.ana.busy = true; G.ana.kind = 'defend';
  G.ana.autoDefend = true;
  if (oldCells && oldCells.length) {
    G.ana.defCells = oldCells; G.ana.marks = oldMarks || []; G.ana.rows = oldRows || [];
    try { rtSetScan(oldCells, curColor()); } catch (eOld) {}
  } else {
    G.ana.marks = []; G.ana.rows = []; G.ana.defCells = null;
    setPvLine([]);
  }
  anaMark(els.btn_an_defend);
  if (!(oldCells && oldCells.length)) renderAna(T('anScanRun').replace('{d}', '0').replace('{c}', '0'));
  paint();

  var ended = false;
  var h = LocalAI.live({
    board: G.board, moveList: [], matchMs: 600000, turnMs: 3600000, timeUsedMs: 0,
    topN: 1, rule: engineRule(), cid: 'scan-' + mvN, lane: 'main', side: curColor(),
    liveId: LocalAI.nextLiveId(), tag: T('tagDefend'), scan: true
  }, function (res) {
    if (gen !== G.ana.gen || G.moves.length !== mvN) return;
    var cs = ((res && res.candidates) || []).filter(function (c) {
      return c && c.x >= 0 && c.y >= 0 && !(G.board[c.y] && G.board[c.y][c.x]);
    });
    if (!cs.length) return;
    var seen = {}, cells = [];
    cs.forEach(function (c) {
      var pct = Math.round((typeof c.winrate === 'number' ? c.winrate : 0.5) * 100);
      pct = Math.max(0, Math.min(100, pct));
      var k = c.x + ',' + c.y;
      if (seen[k] != null) {
        var old = cells[seen[k]];
        if (pct > old.pct) { old.pct = pct; old.wr = c.winrate; old.evalTxt = c.eval || old.evalTxt; }
        return;
      }
      seen[k] = cells.length;
      cells.push({ x: c.x, y: c.y, pct: pct,
                   wr: (typeof c.winrate === 'number') ? c.winrate : null,
                   evalTxt: c.eval || '', depth: c.depth || 0,
                   line: (c.line && c.line.length) ? c.line : [[c.x, c.y]] });
    });
    cells.sort(function (a, b) {
      var d = (b.wr == null ? b.pct / 100 : b.wr) - (a.wr == null ? a.pct / 100 : a.wr);
      if (Math.abs(d) > 1e-9) return d;
      return evalNum(b.evalTxt) - evalNum(a.evalTxt);
    });
    
    cells.forEach(function (c, i) { c.rank = i + 1; });
    renderDefendMarks(cells);

    var depth = (res && res.depth) || (cells[0] && cells[0].depth) || 0;
    var now = Date.now();
    if (now - lastUi >= 280) {
      lastUi = now;
      if (depth) els.st_depth.textContent = String(depth);
      els.st_speed.textContent = fmtSpeed(res.speed || 0);
      els.st_nodes.textContent = fmtNodes(res.nodes || 0);
      els.st_time.textContent = ((now - t0) / 1000).toFixed(1) + ' s';
      
      if (cells[0] && cells[0].evalTxt) dashEvalSet(cells[0].evalTxt, curColor());
      els.st_best.textContent = cells[0] ? coordName(cells[0].x, cells[0].y) : '-';
    }
    if (now - lastAna >= 1000) {
      lastAna = now;
      renderAna(T('anScanRun').replace('{d}', String(depth || 0)).replace('{c}', String(cells.length)), true);
    }
    if (now - lastPaint >= 320) { lastPaint = now; paint(); }
  }, function (ev) {
    ended = true;
    if (gen !== G.ana.gen) return;
    DEF_LIVE.handle = null;
    if (ev && ev.busy) {
      setTimeout(function () {
        if (gen === G.ana.gen && G.ana.busy && G.ana.kind === 'defend') {
          G.ana.busy = false; G.ana.kind = '';
          anaDefend(true, true);
        }
      }, 260);
      return;
    }
    if (!G.ana.busy || G.ana.kind !== 'defend') return;
    G.ana.busy = false; G.ana.kind = ''; G.ana.autoDefend = false;
    anaMark(null);
    renderAna(ev && ev.error ? T('offline')
      : T('anScanFrozen').replace('{c}', String((G.ana.defCells || []).length)));
    paint();
  });
  if (!ended && gen === G.ana.gen) DEF_LIVE.handle = h;
}

function renderDefendMarks(cells) {
  G.ana.defCells = cells;
  G.ana.marks = [];
  var maxPct = cells.length ? cells[0].pct : 0;   
  G.ana.rows = cells.map(function (c, i) {
    return { i: i, badge: String(i + 1),
             coord: coordName(c.x, c.y), eval: (c.evalTxt || '–'),
             pct: c.pct, wr: c.wr,
             line: c.line, side: curColor() };
  });
  
  rtSetScan(cells, curColor());
}


var SCAN_TILE_SIDE = 0.92 * 0.8;   
function scanTileP(c) {
  if (c && typeof c.wr === 'number') return Math.max(0, Math.min(1, c.wr));
  if (c && typeof c.pct === 'number') return Math.max(0, Math.min(1, c.pct / 100));
  return 0.5;
}
function scanTileColor(p, dark) {
  if (p <= 0.5) {
    var t = Math.max(0, Math.min(1, p / 0.5));   
    return {
      h: (345 + 95 * t) % 360,                   
      s: 46 + 42 * t,                            
      l: (dark ? 58 : 72) - 14 * t,              
      a: 0.40 + 0.46 * t                         
    };
  }
  var dev = Math.min(1, Math.abs(p - 0.5) * 2);
  return {
    h: p <= 0.68 ? 80 + ((p - 0.5) / 0.18) * 60 : 140,   
    s: 36 + 52 * dev,
    l: dark ? 44 : 58,
    a: 0.86
  };
}
function tileFontFit(ctx, txt, maxW, want, min) {
  var fs = want;
  ctx.font = '700 ' + fs + 'px "Segoe UI",system-ui,sans-serif';
  while (fs > min && ctx.measureText(txt).width > maxW) {
    fs -= 0.5;
    ctx.font = '700 ' + fs + 'px "Segoe UI",system-ui,sans-serif';
  }
  return fs;
}


function drawDefendMarks(ctx, cells, pad, gap) {
  var side = Math.max(10, gap * SCAN_TILE_SIDE);
  var half = side / 2;
  var dark = document.body.getAttribute('data-theme') === 'dark';
  ctx.save();
  ctx.textAlign = 'center'; ctx.textBaseline = 'middle'; ctx.lineJoin = 'round';
  cells.forEach(function (c, idx) {
    if (!G || !G.board || !G.board[c.y] || G.board[c.y][c.x]) return;
    var px = pad + c.x * gap, py = pad + c.y * gap;
    var p = scanTileP(c);
    var best = (idx === 0);
    var col = scanTileColor(p, dark);
    var hue = best ? 168 : col.h;
    var sat = best ? 74 : col.s;
    var l = best ? (dark ? 44 : 58) : col.l;
    
    var alpha = best ? 0.96 : col.a;
    var fill = 'hsla(' + hue.toFixed(1) + ',' + sat.toFixed(1) + '%,' + l.toFixed(1) + '%,' + alpha.toFixed(2) + ')';
    var stroke = 'hsl(' + hue.toFixed(1) + ',' + Math.max(sat, 45).toFixed(1) + '%,' + (dark ? 30 : 36) + '%)';
    ctx.beginPath(); ctx.rect(px - half, py - half, side, side);
    ctx.fillStyle = fill; ctx.fill();
    ctx.lineWidth = Math.max(1, gap * 0.028);
    ctx.strokeStyle = stroke; ctx.stroke();

    
    var inkWhite = dark || l < 52;
    var ink = inkWhite ? '#f5fbff' : '#0b1a14';
    var halo = inkWhite ? 'rgba(10,20,32,.62)' : 'rgba(255,255,255,.82)';
    
    var top = (Math.round(p * 1000) / 10).toFixed(1) + '%';
    var bot = (c.evalTxt && c.evalTxt !== '') ? String(c.evalTxt) : '–';
    var topY = py - side * 0.2;
    var botY = py + side * 0.3;
    var topFs = tileFontFit(ctx, top, side * 0.94, side * 0.374, Math.max(5, side * 0.15));
    ctx.font = '700 ' + topFs + 'px "Segoe UI",system-ui,sans-serif';
    ctx.lineWidth = Math.max(1, topFs * 0.12);
    ctx.strokeStyle = halo;
    ctx.strokeText(top, px, topY);
    ctx.fillStyle = ink;
    ctx.fillText(top, px, topY);

    var botFs = tileFontFit(ctx, bot, side * 0.94, side * 0.286, Math.max(5, side * 0.13));
    ctx.font = '700 ' + botFs + 'px "Segoe UI",system-ui,sans-serif';
    ctx.lineWidth = Math.max(1, botFs * 0.12);
    ctx.strokeStyle = halo;
    ctx.strokeText(bot, px, botY);
    ctx.fillStyle = ink;
    ctx.fillText(bot, px, botY);
  });
  ctx.restore();
}

var LIVE_AN = {
  on: false, gen: 0, handle: null, items: [], picked: [], depth: 0,
  timer: 0, key: '', cid: '', t0: 0, frozen: false, lastUi: 0, startAt: 0,
};

