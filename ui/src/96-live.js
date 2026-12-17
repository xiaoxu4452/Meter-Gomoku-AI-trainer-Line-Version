// ---- live analysis: continuous deepening on the main lane, lowest priority ----
function liveAnaWanted() {
  if (linkSessionOn()) return false;
  if (S.mode === 'pve' && isAiColor(curColor())) return false;
  return LIVE_AN.on && !RV_MODE && !G.review && !G.over && aiDecorOn() && !aiVsAi();
}

function liveAnaSide() {
  if (S.aiB !== S.aiW) return S.aiB ? 2 : 1;
  return sideByCount();
}
function liveAnaKeyNow() { return G.moves.length + ':' + liveAnaSide() + ':' + boardFp(); }
function liveAnaCidNow() { return 'calc-live-' + G.moves.length; }

function liveAnaStopJob() {
  if (LIVE_AN.handle) { try { LIVE_AN.handle.stop(); } catch (e) {} LIVE_AN.handle = null; }
  if (LIVE_AN.timer) { clearTimeout(LIVE_AN.timer); LIVE_AN.timer = 0; }
  G.ana.busy = false;
}
function liveAnaWipeMarks() {
  G.ana.gen++;
  G.ana.kind = ''; G.ana.busy = false;
  G.ana.marks = []; G.ana.rows = [];
  renderAna(T('anIdle'), true);
  paint();
}
function liveAnaClear() {
  LIVE_AN.gen++;
  liveAnaStopJob();
  LIVE_AN.items = []; LIVE_AN.picked = [];
  LIVE_AN.key = ''; LIVE_AN.cid = ''; LIVE_AN.t0 = 0; LIVE_AN.depth = 0; LIVE_AN.frozen = false; LIVE_AN.lastUi = 0;
  liveAnaResetVer(''); LIVE_AN_VER.drop = {};
  liveAnaCandRangeWiden(false);
  liveDashClockStop();
  liveDashReset();
  paint();
}
function liveAnaUI() {
  if (aiVsAi() && LIVE_AN.on) { LIVE_AN.on = false; liveAnaClear(); }
  if (els.btn_live) {
    els.btn_live.disabled = aiVsAi();
    els.btn_live.title = aiVsAi() ? T('liveAnaBan') : '';
    els.btn_live.classList.toggle('on', LIVE_AN.on);
    els.btn_live.textContent = LIVE_AN.on ? T('liveAnaStop') : T('liveAna');
  }
  anaCalcUI();
}

function anaSolo(keep) {
  if (keep !== 'live' && LIVE_AN.on) {
    LIVE_AN.on = false;
    liveAnaClear();
    liveAnaUI();
  }
  if (keep !== 'scan' && G.ana.kind === 'defend') {
    try { defLiveStop(); } catch (eAS1) {}
    G.ana.autoDefend = false;
    G.ana.defCells = null;
  }
  if (keep !== 'bal' && typeof BAL !== 'undefined' && BAL && BAL.on) {
    try { balAbort(); } catch (eAS2) {}
  }
  if (keep !== 'fwd' && G.fwd && G.fwd.on) {
    try { fwdOff(); } catch (eAS3) {}
  }
  G.ana.gen++;
  G.ana.busy = false;
  if (G.ana.kind !== 'defend' || keep !== 'scan') G.ana.kind = '';
  G.ana.marks = []; G.ana.rows = [];
  if (keep !== 'scan') G.ana.defCells = null;
  PV_HOVER = null; PV_PREVIEW = null; PV_RENDER = null;
  rtClear();
  anaMark(null);
  renderAna(T('anIdle'), true);
  paint();
}

function liveAnaToggle() {
  if (aiVsAi()) { liveAnaUI(); return; }
  if (linkSessionOn()) {
    setStat(null, '连线会话中不使用「分析计算」—— 评估只针对 AI 执色方进行');
    return;
  }
  LIVE_AN.on = !LIVE_AN.on;
  liveAnaUI();
  if (LIVE_AN.on) {
    anaSolo('live');        
    LIVE_AN.on = true;      
    liveAnaUI();
    aiStandDown();
    bgThinkStop();
    anaLiveStop();
    liveAnaWipeMarks();
    liveDashReset();
    LIVE_AN.frozen = false;
    LIVE_AN.t0 = 0; LIVE_AN.depth = 0;
    liveAnaStart();
    liveDashClockStart();
  } else {
    liveAnaFreeze();
  }
}


// Continuation of a candidate without its own first move: two candidates that share it describe
// the same route (the engine only re-orders its rank slots), so the later one is an extension.
function liveAnaRouteKey(c) {
  var ln = (c && c.line) ? c.line : null;
  if (!ln || ln.length < 2) return '';
  var out = [];
  for (var i = 1; i < ln.length; i++) out.push(ln[i][0] + ',' + ln[i][1]);
  return out.join(' ');
}
function liveAnaDropped(c) {
  if (!LIVE_AN_VER || !LIVE_AN_VER.drop) return false;
  return !!LIVE_AN_VER.drop[LIVE_AN_VER.key + '|' + c.x + ',' + c.y];
}
function liveAnaPick(cs, n, prev) {
  var cap = Math.max(1, Math.min(81, Math.round(n || anaIp())));
  var seen = {}, seenRoute = {}, out = [];
  function add(c) {
    if (!c || out.length >= cap) return;
    var k = c.x + ',' + c.y;
    if (seen[k]) return;
    if (G.board[c.y] && G.board[c.y][c.x]) return;
    if (liveAnaDropped(c)) return;              // the verification pass proved this one dead
    var rk = liveAnaRouteKey(c);
    if (rk) {
      if (seenRoute[rk]) { c.ext = true; return; }
      seenRoute[rk] = 1;
    }
    seen[k] = 1;
    out.push(c);
  }
  (cs || []).forEach(add);
  (prev || []).forEach(add);
  return out;
}
// Rank order: the verification pass owns it once it has run for this position, the engine's own
// PV order holds before that, and extension points always sink to the bottom.
function liveAnaOrderApply() {
  var picked = LIVE_AN.picked;
  if (!picked || picked.length < 2) return;
  var ord = LIVE_AN_VER.order;
  picked.sort(function (a, b) {
    if (!!a.ext !== !!b.ext) return a.ext ? 1 : -1;
    var ka = ord ? ord[a.x + ',' + a.y] : null;
    var kb = ord ? ord[b.x + ',' + b.y] : null;
    if (ka == null && kb == null) return 0;
    if (ka == null) return 1;
    if (kb == null) return -1;
    return ka - kb;
  });
}
function liveAnaStrength(c) {
  
  var v = evalNum(c && c.raw);
  if (!isNaN(v)) return v;
  if (c && typeof c.wr === 'number') return c.wr * 1000;
  return -1e9;
}
function liveAnaApply(res) {
  
  if (!LIVE_AN.on || G.ana.kind === 'defend') return;
  var cs = ((res && res.candidates) || []).filter(function (c) {
    return c && c.x >= 0 && c.y >= 0 && !(G.board[c.y] && G.board[c.y][c.x]);
  }).map(function (c, i) {
    return { x: c.x, y: c.y, ev: fmtEval(c.eval), raw: c.eval,
             wr: (typeof c.winrate === 'number') ? c.winrate : 0.5,
             wrKnown: !!c.wrKnown,
             depth: c.depth || 0, rank: i, line: c.line || [] };
  });
  
  cs.sort(function (a, b) { return liveAnaStrength(b) - liveAnaStrength(a); });
  LIVE_AN.items = cs;
  LIVE_AN.picked = liveAnaPick(cs, anaIp(), LIVE_AN.picked);
  liveAnaOrderApply();
  setPvLine((LIVE_AN.picked[0] && LIVE_AN.picked[0].line) || [], liveAnaSide());
  
  rtSet(LIVE_AN.picked, liveAnaSide());
      if (cs[0] && els.st_best) els.st_best.textContent = coordName(cs[0].x, cs[0].y);
  if (cs[0]) dashEvalSet(cs[0].raw, liveAnaSide());
  if (LIVE_AN.picked.some(function (c) { return /^[+-]?M\d+$/i.test(String(c.ev)); }))
    LIVE_AN.mate = true;
  var d = (res && res.depth) || 0;
  if (d > LIVE_AN.depth) LIVE_AN.depth = d;
  G.ana.marks = LIVE_AN.picked.map(function (c, i) {
    return { live: true, x: c.x, y: c.y, wr: c.wr, ev: c.ev, rank: i, depth: LIVE_AN.depth };
  });
  // keep the point-count field equal to what is actually on the board (dedupe/limits can
  // return fewer points than requested), unless the user is typing in it right now
  try {
    if (els.num_nbest && document.activeElement !== els.num_nbest)
      els.num_nbest.value = String(G.ana.marks.length);
  } catch (eNB) {}
  var now = Date.now();
  if (now - LIVE_AN.lastUi >= 620) {
    LIVE_AN.lastUi = now;
    liveAnaRows();
    renderAna(T('liveAnaRun').replace('{d}', String(LIVE_AN.depth || 0)), true);
  }
  if (now - (LIVE_AN.lastPaint || 0) >= 260) { LIVE_AN.lastPaint = now; paint(); }
  liveAnaMaybeVerify(cs);
}
function liveAnaRows() {
  G.ana.rows = (LIVE_AN.picked || []).map(function (c, i) {
    return { i: i, badge: String(i + 1), coord: coordName(c.x, c.y),
             eval: Math.round((c.wr || 0) * 100) + '%  ' + c.ev, pv: '' };
  });
  renderAna(T('liveAnaRun').replace('{d}', String(LIVE_AN.depth || 0)), true);
}


var RT_DATA = { rows: [], pin: null, key: "" };
function rtKeyOf(rows) {
  return rows.map(function (r) {
    
    return r.coord[0] + "," + r.coord[1] + "/" +
      r.line.map(function (q) { return q[0] + "," + q[1]; }).join(" ");
  }).join("|");
}
function rtClear() {
  RT_DATA.rows = []; RT_DATA.pin = null; RT_DATA.key = ""; RT_DATA.mode = "";
  if (typeof PV_PREVIEW !== "undefined" && PV_PREVIEW) PV_PREVIEW = null;
  rtRender();
}
function rtSet(cands, side) {
  var cap = Math.max(1, Math.min(81, anaIp()));
  var rows = (cands || []).slice(0, cap).map(function (c) {
    var line = (c.line && c.line.length) ? c.line : [[c.x, c.y]];
    return {
      coord: [c.x, c.y], depth: c.depth || 0,
      wr: (typeof c.winrate === "number") ? c.winrate : (typeof c.wr === "number" ? c.wr : null),
      ev: (c.eval != null) ? c.eval : (c.ev || ""),
      line: line.map(function (q) { return [q[0] | 0, q[1] | 0]; }),
      side: side || curColor(),
    };
  });
  
  var key = rtKeyOf(rows);
  var same = (key === RT_DATA.key) && els.rtList && els.rtList.querySelector('.rt-row');
  RT_DATA.rows = rows; RT_DATA.key = key; RT_DATA.mode = 'live';
  if (RT_DATA.pin && RT_DATA.pin.r >= rows.length) RT_DATA.pin = null;
  if (same) { rtPatchText(); rtSelPaint(); }
  else rtRender();
}

function rtWinTxt(r) {
  if (r.wr == null || isNaN(+r.wr)) return '';
  var pct = Math.round((+r.wr) * 1000) / 10;
  return T('rtWin') + ' ' + pct.toFixed(1) + '%';
}
function escA(s) {
  return escHtml(s == null ? '' : s).replace(/"/g, '&quot;');
}

function rtEvTxt(ev) {
  var s = (ev == null) ? '' : String(ev).trim();
  if (!s) return '–';
  if (/^[+\-]/.test(s) || /^M/i.test(s) || /^dM/i.test(s)) return s;
  if (/^\d/.test(s)) return '+' + s;
  return s;
}
function rtHdrHtml(ri, r) {
  var ev = String(r.ev == null ? '' : r.ev);
  var wt = rtWinTxt(r);
  return '<div class="rt-h">' +
    '<b class="rt-i">#' + (ri + 1) + '</b>' +
    '<span class="rt-s' + (/^-/.test(ev) ? ' neg' : '') + '" title="' + escA(T('rtScoreTip')) + '">' +
      escHtml(ev) + '</span>' +
    '<span class="rt-d" title="' + escA(T('rtDepthTip')) + '">d' + (r.depth || 0) + '</span>' +
    (wt ? '<span class="rt-w" title="' + escA(T('rtWinTip')) + '">' + escHtml(wt) + '</span>' : '') +
    '</div>';
}
function rtPatchText() {
  var box = els.rtList;
  if (!box) return;
  var rowsEls = box.querySelectorAll('.rt-row');
  for (var i = 0; i < rowsEls.length && i < RT_DATA.rows.length; i++) {
    var r = RT_DATA.rows[i], el = rowsEls[i];
    var d = el.querySelector('.rt-d'), w = el.querySelector('.rt-w'), e = el.querySelector('.rt-s');
    if (d) d.textContent = 'd' + (r.depth || 0);
    if (w) w.textContent = rtWinTxt(r);
    if (e) {
      var ev = String(r.ev == null ? '' : r.ev);
      e.textContent = ev;
      e.classList.toggle('neg', /^-/.test(ev));
    }
  }
}

function rtEmptyHtml() {
  return '<div class="rt-empty"><div class="rt-empty-msg">' + escHtml(T('rtEmpty')) +
    '</div><div class="rt-empty-lg">' + escHtml(T('rtLegend')) + '</div></div>';
}

function rtScanLineKey(r) {
  return r.line.map(function (q) { return q[0] + ',' + q[1]; }).join(' ');
}
function rtMakeScanRow(r, ri) {
  var el = document.createElement('div');
  el.className = 'rt-row';
  el.setAttribute('data-k', r.coord[0] + ',' + r.coord[1]);
  el.innerHTML = '<div class="rt-h">' +
    '<b class="rt-i"></b><span class="rt-s" title="' + escA(T('rtScoreTip')) + '"></span>' +
    '<span class="rt-d" title="' + escA(T('rtDepthTip')) + '"></span>' +
    '<span class="rt-w" title="' + escA(T('rtWinTip')) + '"></span>' +
    '</div><div class="rt-line pv-box"></div>';
  rtFillScanRow(el, r, ri, true);
  return el;
}
function rtFillScanRow(el, r, ri, forceLine) {
  el.setAttribute('data-r', String(ri));
  var iEl = el.querySelector('.rt-i');
  if (iEl) iEl.textContent = '#' + (ri + 1);
  var sEl = el.querySelector('.rt-s');
  if (sEl) {
    var ev = String(r.ev == null ? '–' : r.ev);
    sEl.textContent = ev;
    sEl.classList.toggle('neg', /^-/.test(ev));
  }
  var dEl = el.querySelector('.rt-d');
  if (dEl) dEl.textContent = 'd' + (r.depth || 0);
  var wEl = el.querySelector('.rt-w');
  if (wEl) wEl.textContent = rtWinTxt(r);
  var lineEl = el.querySelector('.rt-line');
  if (lineEl) {
    var lk = rtScanLineKey(r);
    if (forceLine || lineEl.getAttribute('data-lk') !== lk) {
      lineEl.setAttribute('data-lk', lk);
      lineEl.innerHTML = r.line.map(function (q, i) {
        return '<b class="pv-mv rt-mv' + (i === 0 ? ' best' : '') + '" data-r="' + ri +
               '" data-i="' + i + '">' + escHtml(coordName(q[0], q[1])) + '</b>';
      }).join('');
    } else {
      [].forEach.call(lineEl.querySelectorAll('.rt-mv'), function (ch) {
        ch.setAttribute('data-r', String(ri));
      });
    }
  }
}
function rtSetScan(cells, side) {
  var pinKey = null, pinI = 0;
  if (RT_DATA.pin && RT_DATA.rows[RT_DATA.pin.r]) {
    var pr = RT_DATA.rows[RT_DATA.pin.r];
    pinKey = pr.coord[0] + ',' + pr.coord[1];
    pinI = RT_DATA.pin.i || 0;
  }
  var rows = (cells || []).map(function (c) {
    var line = (c.line && c.line.length) ? c.line : [[c.x, c.y]];
    return {
      coord: [c.x, c.y], depth: c.depth || 0,
      wr: (typeof c.wr === 'number') ? c.wr : ((typeof c.pct === 'number') ? c.pct / 100 : 0.5),
      ev: rtEvTxt((c.evalTxt && c.evalTxt !== '') ? c.evalTxt : null),
      line: line.map(function (q) { return [q[0] | 0, q[1] | 0]; }),
      side: side || curColor(),
    };
  });
  RT_DATA.rows = rows; RT_DATA.key = 'scan'; RT_DATA.mode = 'scan';
  RT_DATA.pin = null;
  if (pinKey) {
    for (var ri = 0; ri < rows.length; ri++) {
      if (rows[ri].coord[0] + ',' + rows[ri].coord[1] === pinKey) {
        RT_DATA.pin = { r: ri, i: Math.min(pinI, Math.max(0, rows[ri].line.length - 1)) };
        break;
      }
    }
  }
  var box = els.rtList;
  if (!box) return;
  if (!rows.length) {
    box.innerHTML = rtEmptyHtml();
    return;
  }
  rtBind(box);
  var oldTop = box.scrollTop;
  var ph = box.querySelector('.rt-empty');
  if (ph) box.removeChild(ph);
  var existing = {};
  [].forEach.call(box.querySelectorAll('.rt-row'), function (el) {
    var k = el.getAttribute('data-k');
    if (k) existing[k] = el;
  });
  var live = {};
  var want = [];
  rows.forEach(function (r, ri) {
    var k = r.coord[0] + ',' + r.coord[1];
    var el = existing[k] || rtMakeScanRow(r, ri);
    var sig = ri + '|' + r.ev + '|' + r.depth + '|' + r.line.map(function (q) { return q[0] + ',' + q[1]; }).join(' ');
    if (el.__rtSig !== sig) {
      el.__rtSig = sig;
      rtFillScanRow(el, r, ri, !existing[k]);
    }
    want.push(el);
    live[k] = 1;
  });
  [].forEach.call(box.querySelectorAll('.rt-row'), function (el) {
    var k = el.getAttribute('data-k');
    if (k && !live[k]) box.removeChild(el);
  });
  // Scan ticks arrive 3/s with 100+ rows: touching only rows whose text changed and
  // inserting in order (no appendChild for everything) keeps a tick off the layout path.
  var cur = box.firstElementChild;
  for (var wi = 0; wi < want.length; wi++) {
    var wel = want[wi];
    if (wel === cur) { cur = cur.nextElementSibling; continue; }
    box.insertBefore(wel, cur || null);
  }
  box.scrollTop = oldTop;
  if (RT_DATA.pin) rtApplyPin();
  rtSelPaint();
}


function rtSetBal(rows) {
  rows = rows || [];
  if (!rows.length) { if (RT_DATA.mode === 'bal') rtClear(); return; }
  var key = 'bal|' + rows.map(function (r) {
    return r.coord[0] + ',' + r.coord[1] + '/' +
      r.line.map(function (q) { return q[0] + ',' + q[1]; }).join(' ');
  }).join('|');
  var same = (key === RT_DATA.key) && els.rtList && els.rtList.querySelector('.rt-row');
  RT_DATA.rows = rows; RT_DATA.key = key; RT_DATA.mode = 'bal';
  if (RT_DATA.pin && RT_DATA.pin.r >= rows.length) RT_DATA.pin = null;
  if (same) { rtPatchText(); rtSelPaint(); } else rtRender();
}
function rtRender() {
  var box = els.rtList;
  if (!box) return;
  if (!RT_DATA.rows.length) {
    box.innerHTML = rtEmptyHtml();
    return;
  }
  var html = "";
  RT_DATA.rows.forEach(function (r, ri) {
    
    html += '<div class="rt-row" data-r="' + ri + '">' +
      rtHdrHtml(ri, r) +
      '<div class="rt-line pv-box">' + r.line.map(function (q, i) {
        return '<b class="pv-mv rt-mv' + (i === 0 ? " best" : "") + '" data-r="' + ri +
               '" data-i="' + i + '">' + escHtml(coordName(q[0], q[1])) + "</b>";
      }).join("") + "</div></div>";
  });
  box.innerHTML = html;
  rtBind(box);
  rtSelPaint();
}
function rtSelPaint() {
  var box = els.rtList;
  if (!box) return;
  var pin = RT_DATA.pin;
  var kids = box.querySelectorAll(".rt-mv");
  for (var i = 0; i < kids.length; i++) {
    var on = !!pin && +kids[i].getAttribute("data-r") === pin.r && +kids[i].getAttribute("data-i") === pin.i;
    kids[i].classList.toggle("sel", on);
  }
}
function rtHover(ri, i) {
  var r = RT_DATA.rows[ri];
  if (!r || i < 0 || i >= r.line.length) return;
  PV_RENDER = r.line.map(function (q) { return [q[0], q[1]]; });
  PV_SIDE = r.side;
  // carry the route's own line, so the preview survives the analysis ticks that rewrite PV_RENDER
  PV_HOVER = { i: i, x: r.line[i][0], y: r.line[i][1], seq: i + 1, side: r.side, line: r.line.slice() };
  PV_PREVIEW = null;
  paint();
}
function rtApplyPin() {
  var pin = RT_DATA.pin;
  if (!pin) return;
  var r = RT_DATA.rows[pin.r];
  if (!r) { RT_DATA.pin = null; return; }
  PV_HOVER = null;
  PV_PREVIEW = {
    moves: r.line.slice(0, pin.i + 1).map(function (q) { return [q[0], q[1]]; }),
    side: r.side,
  };
}

function rtCommit(ri, i) {
  var r = RT_DATA.rows[ri];
  if (!r || !r.line || i < 0 || i >= r.line.length) return;
  if (G.ana.busy) {
    try { if (G.ana.kind === 'defend') anaDefendStop(); else if (LIVE_AN.on) liveAnaToggle(); } catch (eRC) {}
  }
  RT_DATA.pin = null; PV_HOVER = null; PV_PREVIEW = null;
  var n = 0;
  for (var k = 0; k <= i; k++) {
    var q = r.line[k];
    if (!q || !place(q[0], q[1])) break;
    n++;
  }
  if (!n) { paint(); return; }
  afterMove();
  paint();
}

function rtBind(box) {
  if (box.__rtBound) return;
  box.__rtBound = 1;
  box.addEventListener("mouseover", function (e) {
    var t = e.target && e.target.closest ? e.target.closest(".rt-mv") : null;
    if (!t) return;
    rtHover(+t.getAttribute("data-r"), +t.getAttribute("data-i"));
  });
  box.addEventListener("mouseout", function (e) {
    var t = e.target && e.target.closest ? e.target.closest(".rt-mv") : null;
    if (!t) return;
    if (typeof pvStillOver === 'function' && pvStillOver(box, '.rt-mv')) return;
    if (RT_DATA.pin) { rtApplyPin(); paint(); return; }
    if (!PV_HOVER && !PV_PREVIEW) return;
    PV_HOVER = null; PV_PREVIEW = null;
    paint();
  });
  box.addEventListener("click", function (e) {
    var t = e.target && e.target.closest ? e.target.closest(".rt-mv") : null;
    if (!t) return;
    var ri = +t.getAttribute("data-r"), i = +t.getAttribute("data-i");
    var same = RT_DATA.pin && RT_DATA.pin.r === ri && RT_DATA.pin.i === i;
    RT_DATA.pin = same ? null : { r: ri, i: i };
    if (RT_DATA.pin) rtApplyPin();
    else { PV_HOVER = null; PV_PREVIEW = null; }
    rtSelPaint();
    paint();
  });
  
  box.addEventListener("dblclick", function (e) {
    var t = e.target && e.target.closest ? e.target.closest(".rt-mv") : null;
    if (!t) return;
    e.preventDefault();
    rtCommit(+t.getAttribute("data-r"), +t.getAttribute("data-i"));
  });
}

function rtWheelUnits(e) {
  var dy = e.deltaY || 0;
  if (e.deltaMode === 1) return dy / 3;      
  if (e.deltaMode === 2) return dy;          
  return dy / 100;                           
}
function rtWheelDeltaPx(e, units) {
  if (e.deltaMode === 0) return e.deltaY || 0;
  return units * 100;
}
function rtOuterScroller(el) {
  var p = el && el.parentElement;
  while (p && p !== document.body && p !== document.documentElement) {
    var cs = getComputedStyle(p);
    var oy = cs.overflowY;
    if ((oy === 'auto' || oy === 'scroll') && p.scrollHeight > p.clientHeight + 1) return p;
    p = p.parentElement;
  }
  return null;
}
function rtWheelIsolate() {
  var box = els.routesBox;
  if (!box || box.__rtWheel) return;
  box.__rtWheel = 1;
  var ctx = { dir: 0, acc: 0, hand: false, t: 0 };
  box.addEventListener('wheel', function (e) {
    var list = els.rtList;
    if (!list) return;
    var units = rtWheelUnits(e);
    if (!units) return;
    var dir = units > 0 ? 1 : -1;
    var maxTop = list.scrollHeight - list.clientHeight;
    
    if (maxTop <= 1) { ctx.dir = 0; ctx.acc = 0; ctx.hand = false; return; }
    var now = Date.now();
    var atBottom = list.scrollTop >= maxTop - 1;
    var atTop = list.scrollTop <= 1;
    var boundary = (dir > 0 && atBottom) || (dir < 0 && atTop);
    var px = rtWheelDeltaPx(e, units);
    if (!boundary) {
      
      e.preventDefault();
      list.scrollTop += px;
      ctx.dir = 0; ctx.acc = 0; ctx.hand = false; ctx.t = now;
      return;
    }
    
    if (dir !== ctx.dir) { ctx.dir = dir; ctx.acc = 0; ctx.hand = false; }
    if (ctx.hand && now - ctx.t < 320) {
      e.preventDefault();
      var outer = rtOuterScroller(box);
      if (outer) outer.scrollTop += px;
      ctx.t = now;
      return;
    }
    if (ctx.hand && now - ctx.t >= 320) { ctx.hand = false; ctx.acc = 0; }
    ctx.t = now;
    var add = Math.abs(units);
    if (ctx.acc + add < 5) {
      
      ctx.acc += add;
      e.preventDefault();
      return;
    }
    
    ctx.acc = 0;
    ctx.hand = true;
    e.preventDefault();
    var outer2 = rtOuterScroller(box);
    if (outer2) outer2.scrollTop += px;
  }, { passive: false });
}
function liveAnaStart() {
  if (!LIVE_AN.on) return;
      if (G.busy) { liveAnaScheduleRetry(220); return; }
  if (!liveAnaWanted()) return;
  liveAnaCandRangeWiden(true);
  var gen = ++LIVE_AN.gen;
  liveAnaStopJob();
  var mvN = G.moves.length;
  var side = liveAnaSide();
  var cid = liveAnaCidNow();
  LIVE_AN.cid = cid;
  LIVE_AN.key = liveAnaKeyNow();
  LIVE_AN.mate = false;
  LIVE_AN.startAt = Date.now();
  if (!LIVE_AN.t0) LIVE_AN.t0 = Date.now();
  G.ana.busy = true; G.ana.kind = 'live';
  renderAna(T('liveAnaRun').replace('{d}', String(LIVE_AN.depth || 0)), true);
  var ended = false;
  var h = LocalAI.live({
    board: G.board, moveList: [], matchMs: 600000, turnMs: nbestMs(3600000, anaIp()), timeUsedMs: 0,
    topN: anaIp(), rule: engineRule(), cid: cid, lane: 'main', side: side,
    liveId: LocalAI.nextLiveId(), tag: T('tagLiveAna'),
  }, function (res) {
    if (gen !== LIVE_AN.gen) return;
    if (G.moves.length !== mvN || LIVE_AN.key !== liveAnaKeyNow()) { liveAnaBoardChanged(); return; }
    liveAnaApply(res);
  }, function (res) {
    ended = true;
    if (gen !== LIVE_AN.gen) return;
                try {
      if (res && res.candidates && res.candidates.length &&
          G.moves.length === mvN && LIVE_AN.key === liveAnaKeyNow()) liveAnaApply(res);
    } catch (eLE0) {}
    G.ana.busy = false;
    LIVE_AN.handle = null;
    if (LIVE_AN.on && !LIVE_AN.mate && liveAnaWanted()) liveAnaScheduleRetry(350);
  });
  if (!ended && gen === LIVE_AN.gen) LIVE_AN.handle = h;
  if (LIVE_AN.on) liveDashClockStart();
}
// Rapfi's candidate range caps the root move list: SQUARE3_LINE4 tops out around 40 points, so a
// 81-point board only exists with FULL_BOARD. The wide multi-point lane widens the range for its
// own run; every other lane gets the user's setting back through applyEngineConfig().
var LIVE_AN_WIDE = false;
function liveAnaCandRangeWiden(on) {
  var want = !!on && anaIp() > 40;
  if (!want && !LIVE_AN_WIDE) return;
  LIVE_AN_WIDE = want;
  if (!want) { try { applyEngineConfig(); } catch (e0) {} return; }
  try {
    var wMode = (S.weights === 'classic' || S.weights === 'nnue') ? S.weights : defaultWeightsMode();
    LocalAI.config(S.cores, S.hashMB, wMode,
                   { caution: 5, maxDepth: S.maxDepth || 0, maxNodes: S.maxNodes || 0,
                     variant: S.variant || '' });
  } catch (e1) {}
}
function liveAnaScheduleRetry(ms) {
  if (!LIVE_AN.on || !liveAnaWanted()) return;
  if (LIVE_AN_VER.on) return;            // the verification pass has the engine right now
  if (LIVE_AN.timer) clearTimeout(LIVE_AN.timer);
  LIVE_AN.timer = setTimeout(function () { LIVE_AN.timer = 0; liveAnaStart(); }, ms || 350);
}

// ---- verification pass (二次校验) ----
// Rapfi answers every root move from one multiPV search, and with N points each line is only
// N-times shallower. A root slot can therefore keep a healthy number while its continuation is
// already lost ("first move fine, line worse"). So the page plays the top K points on a copy of
// the board and searches the reply for a few hundred ms: that second opinion sets the ranking,
// and a point the check proves dead leaves the board instead of squatting in the top ranks.
// K = min(N, 16) and a wall-clock cap keep the cost bounded (one engine lane, ~5 s worst case).
var LIVE_AN_VER = { on: false, key: '', done: false, order: null, vals: null, drop: null, startAt: 0 };
var LIVE_AN_VER_K = 16;
var LIVE_AN_VER_CAP_MS = 6000;
function liveAnaVerKey(side) { return boardFp() + ':' + side + ':' + anaIp(); }
function liveAnaVerMs(N) { return N <= 8 ? 400 : (N <= 24 ? 300 : 220); }
function liveAnaResetVer(key) {
  LIVE_AN_VER.on = false;
  LIVE_AN_VER.key = key;
  LIVE_AN_VER.done = false;
  LIVE_AN_VER.order = null;
  LIVE_AN_VER.vals = null;
}
function liveAnaMaybeVerify(cs) {
  if (LIVE_AN_VER.on || !LIVE_AN.on || G.busy) return;
  var N = anaIp();
  if (N < 2 || !cs || cs.length < 2) return;
  var key = liveAnaVerKey(liveAnaSide());
  if (LIVE_AN_VER.key === key && LIVE_AN_VER.done) return;
  // let the first round of PVs settle: a check on half-filled slots would only re-rank noise
  if (LIVE_AN.depth < 6 && Date.now() - (LIVE_AN.startAt || Date.now()) < 4000) return;
  liveAnaVerify(cs, key);
}
async function liveAnaVerify(cs, key) {
  var N = anaIp(), side = liveAnaSide();
  var gen = LIVE_AN.gen, mvN = G.moves.length;
  var list = cs.slice(0, Math.min(cs.length, N, LIVE_AN_VER_K));
  if (list.length < 2) return;
  if (!LIVE_AN_VER.drop) LIVE_AN_VER.drop = {};
  liveAnaResetVer(key);
  LIVE_AN_VER.on = true;
  LIVE_AN_VER.startAt = Date.now();
  var board0 = G.board.map(function (r) { return r.slice(); });
  var ms = liveAnaVerMs(N), vals = {};
  liveAnaStopJob();                        // one engine lane: the stream yields to the check
  G.ana.busy = true; G.ana.kind = 'verify';
  try {
    for (var i = 0; i < list.length; i++) {
      if (gen !== LIVE_AN.gen || !LIVE_AN.on || G.moves.length !== mvN) return;
      if (Date.now() - LIVE_AN_VER.startAt > LIVE_AN_VER_CAP_MS) break;
      var c = list[i];
      var b = board0.map(function (r) { return r.slice(); });
      b[c.y][c.x] = side;
      var res = null;
      try {
        res = await LocalAI.analyze({
          board: b, moveList: [], matchMs: 600000, turnMs: ms, timeUsedMs: 0, dyn: 0,
          topN: 1, rule: engineRule(), cid: 'calc-ver-' + mvN + '-' + i,
          lane: 'main', side: 3 - side, liveId: LocalAI.nextLiveId(),
          tag: T('tagLiveAna'), exclusive: true, noPonder: true, noTick: true,
        }, ms + 9000);
      } catch (e) { res = null; }
      var c0 = (res && res.candidates && res.candidates.length) ? res.candidates[0] : null;
      var wr = (c0 && c0.wrKnown && typeof c0.winrate === 'number') ? (1 - c0.winrate) : null;
      vals[c.x + ',' + c.y] = { wr: wr, ev: c0 ? fmtEval(c0.eval) : '',
                                claimed: c.wr, depth: c0 ? (c0.depth || 0) : 0 };
    }
  } finally {
    LIVE_AN_VER.on = false;
    LIVE_AN_VER.vals = vals;
    G.ana.busy = false; G.ana.kind = '';
    if (LIVE_AN.on) LIVE_AN_VER.done = true;
  }
  if (gen !== LIVE_AN.gen || !LIVE_AN.on || G.moves.length !== mvN) { liveAnaScheduleRetry(150); return; }
  liveAnaApplyVer(key, list, vals);
  liveAnaScheduleRetry(150);
}
// Re-rank by the second opinion; a point the check proves dead is dropped from the set.
function liveAnaApplyVer(key, list, vals) {
  var side = liveAnaSide();
  if (LIVE_AN.key !== liveAnaKeyNow()) return;
  var order = {}, rest = [], i = 0;
  list.forEach(function (c) {
    var v = vals[c.x + ',' + c.y], k = c.x + ',' + c.y;
    if (!v) return;
    var claim = (typeof v.claimed === 'number') ? v.claimed : 0.5;
    if (typeof v.wr === 'number') {
      // "first move fine, continuation lost": the short search says this point is clearly
      // worse than the engine claimed -> keep it off every top rank.
      if (v.wr < claim - 0.35 || (v.wr < 0.05 && claim >= 0.35)) {
        LIVE_AN_VER.drop[key + '|' + k] = 1;
        c.ext = true;
        return;
      }
      order[k] = (v.wr * 1000) | 0;
    } else {
      rest.push(k);
    }
  });
  // dense 0..n ordering: verified first (best win rate), unverified engine order after them
  var ks = Object.keys(order).sort(function (a, b) { return order[b] - order[a]; });
  ks.forEach(function (k) { order[k] = i++; });
  rest.forEach(function (k) { order[k] = i++; });
  LIVE_AN_VER.order = order;
  LIVE_AN.picked = liveAnaPick(LIVE_AN.items, anaIp(), LIVE_AN.picked);
  liveAnaOrderApply();
  setPvLine((LIVE_AN.picked[0] && LIVE_AN.picked[0].line) || [], side);
  G.ana.marks = LIVE_AN.picked.map(function (c, idx) {
    return { live: true, x: c.x, y: c.y, wr: c.wr, ev: c.ev, rank: idx, depth: LIVE_AN.depth };
  });
  liveAnaRows();
  rtSet(LIVE_AN.picked, side);
  paint();
}

function liveAnaFreeze() {
  LIVE_AN.on = false;
  liveAnaCandRangeWiden(false);
  LIVE_AN.gen++;
  liveAnaStopJob();
  LIVE_AN.frozen = true;
  liveDashClockStop();
  liveAnaUI();
  G.ana.busy = false; G.ana.kind = '';
  G.ana.marks = (LIVE_AN.picked || []).map(function (c, i) {
    return { live: true, x: c.x, y: c.y, wr: c.wr, ev: c.ev, rank: i, depth: LIVE_AN.depth };
  });
  G.ana.rows = (LIVE_AN.picked || []).map(function (c, i) {
    return { i: i, badge: String(i + 1), coord: coordName(c.x, c.y),
             eval: Math.round((c.wr || 0) * 100) + '%  ' + c.ev, pv: '' };
  });
  renderAna(T('liveAnaStopped').replace('{d}', String(LIVE_AN.depth || 0)));
  paint();
  bgThinkSchedule(300);
}

function liveAnaTouch(restartMs) {
  if (!LIVE_AN.on && !LIVE_AN.frozen) return false;
  LIVE_AN.gen++;
  liveAnaStopJob();
  LIVE_AN.items = []; LIVE_AN.picked = []; LIVE_AN.depth = 0;
  LIVE_AN.lastUi = 0; LIVE_AN.frozen = false; LIVE_AN.mate = false;
  liveAnaResetVer('');              // ranks and drops belong to the position that was checked
  LIVE_AN_VER.drop = {};
  PV_HOVER = null; PV_PREVIEW = null; setPvLine([]);
  liveAnaWipeMarks();
  if (LIVE_AN.on) {
    LIVE_AN.timer = setTimeout(function () { LIVE_AN.timer = 0; liveAnaStart(); },
                               restartMs == null ? 160 : restartMs);
  }
  return true;
}

function liveAnaBoardChanged() {
      if (LIVE_AN.on || LIVE_AN.frozen) {
    LIVE_AN.t0 = 0; LIVE_AN.key = '';
    LIVE_AN.cid = liveAnaCidNow();
    liveDashReset();
  }
  liveAnaTouch(64);
}

var BG_AN = { gen: 0, handle: null, key: '', timer: 0, ponder: 0, done: '' };

function bgThinkBusyBy() {
  if (aiVsAi()) return 'ai';
  if (LIVE_AN.on) return 'an';
  if (G.ana && G.ana.busy) return 'an';
  if (G.fwd && G.fwd.busy) return 'fwd';
  return '';
}
function bgThinkYield() {
  if (bgThinkBusyBy() || !bgThinkWanted()) {
    if (BG_AN.handle || BG_AN.timer) bgThinkStop();
  }
  bgThinkHintSync();
}
function bgThinkHintSync() {
  var h = els.t_bgThinkHint;
  if (!h) return;
          var base = T('bgThinkHint') || '';
  if (h.getAttribute('data-base') !== base) h.setAttribute('data-base', base);
  var why = bgThinkBusyBy();
  var tag = '';
  if (why === 'ai') tag = T('bgThinkOffAi');
  else if (why) tag = T('bgThinkOffBusy');
  var want = tag ? (base ? (base + ' · ' + tag) : tag) : base;
  if (h.textContent !== want) h.textContent = want;
  h.classList.toggle('bg-off', !!tag);
}

function bgThinkIntroOnce() {
  try {
    if (sessionStorage.getItem('gb.bgThinkIntro')) return;
    sessionStorage.setItem('gb.bgThinkIntro', '1');
  } catch (e) { return; }
}

function bgThinkWanted() {
  if (!S.bgThink || G.engineOffline || bgThinkBusyBy()) return false;
  if (!S.aiB && !S.aiW) return false;
  if (S.mode !== 'pve' || S.paused) return false;
  if (linkSessionOn() || LINK_MODE || VIS_MODE || RV_MODE || G.review || G.over || G.busy) return false;
  if (openActive()) return false;
  if (isAiColor(curColor())) return false;
  return true;
}
function bgThinkKeyNow() { return G.moves.length + ':' + curColor() + ':' + boardFp(); }
function bgThinkStop() {
  BG_AN.gen++;
  BG_AN.key = '';
  if (BG_AN.timer) { clearTimeout(BG_AN.timer); BG_AN.timer = 0; }
  if (BG_AN.handle) { try { BG_AN.handle.stop(); } catch (e) {} BG_AN.handle = null; }
}
