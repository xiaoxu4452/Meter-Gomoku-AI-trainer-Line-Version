// ---- review window (?rv=1): board only, recite / replay ----
function bootReview() {

  try {
    var rvst = JSON.parse(localStorage.getItem('gbcalc.settings.v1') || '{}');
    if (rvst && (rvst.theme === 'light' || rvst.theme === 'dark' || rvst.theme === 'custom')) S.theme = rvst.theme;
    if (rvst && (rvst.customBase === 'light' || rvst.customBase === 'dark')) S.customBase = rvst.customBase;

    if (rvst && rvst.boardColor) S.boardColor = rvst.boardColor;
    if (rvst && rvst.pageBgColor) S.pageBgColor = rvst.pageBgColor;
    if (rvst && rvst.customColors) S.customColors = rvst.customColors;
    if (rvst && rvst.cssVars) { S.cssVars = rvst.cssVars; applyColorVars(rvst.cssVars); }

    if (rvst && typeof rvst.previewOn === 'boolean') S.previewOn = rvst.previewOn;
    if (rvst && typeof rvst.undoMark === 'boolean') S.undoMark = rvst.undoMark;

    if (rvst && typeof rvst.rvNum === 'boolean') S.rvNum = rvst.rvNum;
    if (rvst && rvst.uiFont) S.uiFont = rvst.uiFont;

    if (rvst && (rvst.lang === 'zh' || rvst.lang === 'en')) S.lang = rvst.lang;
  } catch (e) {}
  applyFontVars();

  window.addEventListener('storage', function (ev) {
    if (ev.key !== 'gbcalc.settings.v1' || !ev.newValue) return;
    try {
      var st = JSON.parse(ev.newValue);
      if (typeof st.previewOn === 'boolean' && st.previewOn !== S.previewOn) {
        S.previewOn = st.previewOn;
        paint();
      }
    } catch (e) {}
  });
  try { applyColors(); } catch (eRC) {}
  document.body.setAttribute('data-theme', themeKey());
  document.body.classList.add('rv');
  document.title = T('rvWindow');
  grab();
  if (!G.board) G.board = newBoard();

  els.rvBar.hidden = false;
  els.board.addEventListener('click', onRvBoardClick);

  els.board.addEventListener('contextmenu', function (ev) {
    ev.preventDefault();
    if (G.review) { rvGoTo(G.review.k - 1); return; }
    undoOne();
  });
  bindBoardHover();
  onLayout(function () { fitFont(); layoutBoard(); visLayout(); });
  bindLayoutLoop();

  els.btn_recite.onclick = startRecite;
  els.btn_replay.onclick = startReplay;
  els.btn_rv_prev.onclick = function () { rvGoTo(G.review ? G.review.k - 1 : 0); };
  els.btn_rv_next.onclick = function () {
    rvGoTo(G.review ? G.review.k + 1 : 0);
  };

  els.btn_rv_num.onclick = function () { S.rvNum = !S.rvNum; save(); syncRvNumBtn(); paint(); };

  els.btn_rv_play.onclick = function () { rvSetPlaying(!G.rvPlaying); };
  els.rvSpeed.onchange = function () {
    S.rvSpeedSec = +els.rvSpeed.value || 1;
    save();
    if (G.rvPlaying) rvSetPlaying(true);
  };
  els.btn_rv_exit.onclick = exitReview;

  window.addEventListener('keydown', function (e) {
    if (!RV_MODE) return;
    var t = e.target;
    if (t && t.tagName && /^(INPUT|SELECT|TEXTAREA)$/.test(t.tagName)) return;
    var kc = String(e.key || '').toLowerCase();
    var mod = e.ctrlKey || e.metaKey;

    if (!G.review) {
      if (e.key === 'ArrowLeft' || (mod && kc === 'z')) { undoOne(); e.preventDefault(); }
      else if (e.key === 'ArrowRight') { stepForward(); e.preventDefault(); }
      return;
    }
    var handled = true;

    if (mod && kc === 'z') {
      rvGoTo(G.review.k - 1);
    } else if (mod && kc === 'r') {
      rvSetPlaying(false);
      rvGoTo(0);
    } else if (e.key === 'ArrowLeft') {
      rvGoTo(G.review.k - 1);
    } else if (e.key === 'ArrowRight') {
      rvGoTo(G.review.k + 1);
    } else if (e.key === ' ' || e.code === 'Space') {
      if (G.review.kind === 'replay') rvSetPlaying(!G.rvPlaying);
    } else {
      handled = false;
    }
    if (handled) e.preventDefault();
  });
  els.btn_redo_rv.onclick = redoReview;
  els.btn_save_rv.onclick = savePos;

  els.btn_rv_hist.onclick = function () {
    if (els.drawer.hidden) openDrawer('hist'); else closeDrawer();
  };

  wireDrawer();
  wireAbout();

  hideReviewNav();
  setMissBox();
  els.rvMiss.title = T('reciteHint');
  layoutBoard();
  applyLang();
  refreshUI();

  function onRvHostMsg(ev) {
    var m = ev.data; if (!m) return;
    if (m.type === 'setSync') { try { setPatchApply(m.patch || null); } catch (eSR) {} return; }
    if (m.type === 'reviewData') reviewLoad(m.record || null);

    else if (m.type === 'histTxt') importHist(m.text == null ? '' : String(m.text));
    else if (m.type === 'histExported') toast(T('expDone').replace('{n}', String(m.n || 0)));

    else if (m.type === 'uiTheme') {
      S.theme = (m.theme === 'light') ? 'light' : 'dark';
      document.body.setAttribute('data-theme', S.theme);

      if (m.cssVars !== undefined) { S.cssVars = m.cssVars || null; applyColorVars(S.cssVars); }

      if (m.lang === 'zh' || m.lang === 'en') { S.lang = m.lang; applyLang(); refreshRvUI(); }
      paint();
    }
  }

  if (HOST) {
    window.chrome.webview.addEventListener('message', function (ev) {
      tellHostDefer = true;
      try { onRvHostMsg(ev); } finally { tellHostDefer = false; }
    });

    window.chrome.webview.postMessage({ type: 'ready', theme: themeKey(), bg: pageBgHex(), lang: S.lang });
  } else {

    var txt = null;
    try { txt = localStorage.getItem('gbcalc.review.pending'); } catch (e) {}
    try { localStorage.removeItem('gbcalc.review.pending'); } catch (e) {}
    if (txt) { try { reviewLoad(JSON.parse(txt)); } catch (e) {} }
  }
  bootDone();
}

function reviewLoad(rec) {
  var mv = ((rec && rec.moves) || []).map(function (a) {
    return { x: a[0], y: a[1], c: a[2] || 0 };
  }).filter(function (m) { return m.x != null && m.y != null; });
  var fromHist = !!(rec && rec.hist) && mv.length > 0;

  var egFirst = !!(rec && rec.vc) && mv.length > 0;

  var egLen = (rec && rec.eg && rec.egLen > 0) ? Math.min(rec.egLen, mv.length) : 0;
  G.rvRecord = rec || null;

  G.loaded = fromHist ? { moves: mv, src: (rec && rec.src) || 'local', egLen: egLen } : null;
  G.board = newBoard(); G.moves = []; G.heat = []; G.nums = []; G.curve = [];
  G.missRings = []; G.review = null; G.redo = []; G.over = false;
  if (egFirst || egLen > 0) {
    mv.slice(0, egFirst ? mv.length : egLen).forEach(function (m) {
      var c = m.c || 1;
      G.board[m.y][m.x] = c;
      G.moves.push({ x: m.x, y: m.y, c: c });
    });
  }
  hideReviewNav();
  setMissBox();
  if (els.rvGroup) els.rvGroup.hidden = !(fromHist || egFirst || egLen > 0);
  if (els.btn_recite) els.btn_recite.hidden = egFirst;

  if (HOST) tellHost({ type: 'reviewAck', moves: mv.length });
  paint();
  refreshUI();
}

function refreshRvUI() {
  var rvKind = G.review ? G.review.kind : '';
  if (els.btn_recite) els.btn_recite.classList.toggle('on', rvKind === 'recite');
  if (els.btn_replay) els.btn_replay.classList.toggle('on', rvKind === 'replay');
  if (els.rvBar) els.rvBar.classList.toggle('stepping', rvKind === 'replay');
  els.btn_redo_rv.textContent = T('redo');
  els.btn_save_rv.textContent = T('savePos');
  els.btn_rv_hist.textContent = T('history');
  syncRvNumBtn();

  els.t_history.textContent = T('history');
  els.t_saved.textContent = T('saved');
  els.dr_save.textContent = T('saveSel');
  els.dr_open.textContent = T('openSel');
  els.dr_exp.textContent = T('drExp');
  els.dr_imp.textContent = T('drImp');
  els.dr_del.textContent = T('delSel');
  els.dr_close.textContent = T('closeDr');
  if (els.dr_all) els.dr_all.textContent = drAllSelected() ? T('selNone') : T('selAll');

  if (els.btn_rv_play && !els.btn_rv_play.hidden)
    els.btn_rv_play.textContent = G.rvPlaying ? T('pause') : T('play');
  setMissBox();
}

function onRvBoardClick(ev) {
  var rect = els.board.getBoundingClientRect();
  var g = geom();
  var hit = cellAt(ev.clientX - rect.left, ev.clientY - rect.top);
  if (!hit) return;
  var x = hit.x, y = hit.y;
  if (G.review && G.review.kind === 'recite') { reciteStep(x, y); return; }
  if (G.review) return;
  if (G.board[y][x]) return;
  place(x, y);
  refreshUI();
}

function ensureLoadedForReview() {
  return !!(G.loaded && G.loaded.moves && G.loaded.moves.length);
}

function startReplay() {
  if (!ensureLoadedForReview()) return;
  var k0 = (G.loaded.egLen > 0) ? G.loaded.egLen : 0;
  G.review = { kind: 'replay', k: k0, miss: 0, missAt: {} };
  G.board = newBoard(); G.moves = []; G.missRings = [];
  els.btn_rv_prev.hidden = els.btn_rv_next.hidden = els.rvPos.hidden = els.btn_rv_exit.hidden = false;

  rvStopPlay();
  if (els.rvSpeed) els.rvSpeed.value = String(rvStepSec());
  if (els.btn_rv_play) els.btn_rv_play.hidden = false;
  if (els.rvSpeed) els.rvSpeed.hidden = false;
  applyReviewStep();
}

function startRecite() {
  if (!ensureLoadedForReview()) return;
  var k0 = (G.loaded.egLen > 0) ? G.loaded.egLen : 0;
  G.review = { kind: 'recite', k: k0, miss: 0, missAt: {} };
  G.board = newBoard(); G.moves = []; G.missRings = [];
  els.btn_rv_prev.hidden = els.btn_rv_next.hidden = els.rvPos.hidden = false;

  rvStopPlay();
  if (els.btn_rv_play) els.btn_rv_play.hidden = true;
  if (els.rvSpeed) els.rvSpeed.hidden = true;
  els.btn_rv_exit.hidden = false;
  setMissBox();
  applyReviewStep();
}

function rvStepSec() {
  var v = +S.rvSpeedSec;
  if (!(v >= 0.5) || !(v <= 5)) v = 1;
  return v;
}
function rvStepMs() { return Math.round(rvStepSec() * 1000); }

function rvGoTo(k) {
  if (!G.review) return;
  var total = (G.loaded && G.loaded.moves) ? G.loaded.moves.length : 0;
  var nk = Math.max(0, Math.min(total, k | 0));
  if (nk === G.review.k) return;
  G.review.k = nk;
  applyReviewStep();
  if (G.rvPlaying) rvSetPlaying(true);
}

function syncRvNumBtn() {
  if (!els.btn_rv_num) return;
  els.btn_rv_num.textContent = T('rvNum');
  els.btn_rv_num.classList.toggle('on', !!S.rvNum);
  els.btn_rv_num.title = T('rvNumHint') + ' · ' + T('rvKeyHint');
}
function syncTrainerNumBtn() {
  if (!els.btn_nums) return;
  var on = !!S.showNum;
  els.btn_nums.textContent = on ? T('numOn') : T('numOff');
  els.btn_nums.classList.toggle('numOn', on);
  els.btn_nums.classList.toggle('numOff', !on);
  els.btn_nums.setAttribute('aria-pressed', on ? 'true' : 'false');
}
function rvSetPlaying(on) {
  if (!G.review || G.review.kind !== 'replay') { rvStopPlay(); return; }
  G.rvPlaying = !!on;
  if (els.btn_rv_play) {
    els.btn_rv_play.textContent = G.rvPlaying ? T('pause') : T('play');
    els.btn_rv_play.classList.toggle('on', G.rvPlaying);
  }
  clearTimeout(G.rvTimer);
  if (!G.rvPlaying) { G.rvTimer = 0; return; }
  var step = function () {
    if (!G.review || G.review.kind !== 'replay' || !G.rvPlaying) return;
    if (G.review.k >= G.loaded.moves.length) { rvStopPlay(); return; }
    G.review.k++;
    applyReviewStep();
    G.rvTimer = setTimeout(step, rvStepMs());
  };
  G.rvTimer = setTimeout(step, rvStepMs());
}

function rvStopPlay() {
  G.rvPlaying = false;
  clearTimeout(G.rvTimer);
  G.rvTimer = 0;
  if (els.btn_rv_play) {
    els.btn_rv_play.textContent = T('play');
    els.btn_rv_play.classList.remove('on');
  }
}

function applyReviewStep() {
  if (!G.review) return;
  var mv = G.loaded.moves, k = G.review.k;
  G.board = newBoard(); G.moves = []; G.missRings = [];
  for (var i = 0; i < k && i < mv.length; i++) {
    var m = mv[i];
    G.board[m.y][m.x] = m.c;
    G.moves.push({ x: m.x, y: m.y, c: m.c });
  }
  var n = 0;
  for (var key in G.review.missAt) {
    var idx = +key;
    if (idx < k) { n++; G.missRings.push(G.review.missAt[key]); }
  }
  G.review.miss = n;
  els.rvPos.textContent = k + ' / ' + mv.length;
  setMissBox();
  paint();
  refreshUI();
}
function reciteStep(x, y) {
  var mv = G.loaded.moves, k = G.review.k;
  if (k >= mv.length) return;
  var want = mv[k];
  if (want.x === x && want.y === y) {
    G.review.k++;
    applyReviewStep();
    return;
  }

  G.review.missAt[k] = { x: x, y: y };
  G.review.k++;
  applyReviewStep();
}

function exitReview() {
  if (!G.review) return;
  G.review = null;
  G.missRings = [];
  hideReviewNav();
  setMissBox();
  G.board = newBoard(); G.moves = [];
  paint();
  refreshUI();
}

function redoReview() {
  G.review = null; G.missRings = [];
  G.board = newBoard(); G.moves = [];
  G.curve = []; G.heat = []; G.nums = [];
  G.over = false;
  hideReviewNav();
  setMissBox();
  paint();
  refreshUI();
}

function buildCode() {
  return movesToCode(G.moves);
}

// The code mirrors what is on screen, so rotating / mirroring the layout rewrites it too.
function syncCodeUI() {
  if (!els.inp_code || document.activeElement === els.inp_code) return;
  var txt = buildCode();
  if (els.inp_code.value !== txt) els.inp_code.value = txt;
}

function movesToCode(mv) {
  return (mv || []).map(function (m) {
    if (m == null) return '';
    var x = (m.x != null) ? m.x : m[0];
    var y = (m.y != null) ? m.y : m[1];
    if (x == null || y == null) return '';
    return coordName(x, y);
  }).join('');
}

function parseCode(txt) {
  var low = String(txt || '').trim().toLowerCase();
  var toks = low.match(/([a-z])(\d+)/g);
  if (!toks) return [];
  var mv = [], board = newBoard();
  for (var i = 0; i < toks.length; i++) {
    var tm = /([a-z])(\d+)/.exec(toks[i]);
    if (!tm) continue;
    var x = tm[1].charCodeAt(0) - 97;
    var y = N - parseInt(tm[2], 10);
    if (x < 0 || x >= N || y < 0 || y >= N) continue;
    if (board[y][x]) continue;
    var c = (mv.length % 2 === 0) ? 1 : 2;
    board[y][x] = c;
    mv.push([x, y, c]);
    if (winAt(board, x, y, c, exactFiveRule(c))) break;
  }
  return mv;
}

function parseCodeStrict(txt) {
  var s = String(txt || '').toLowerCase().replace(/[\s,;|]+/g, '');
  if (!s) return [];
  if (!/^([a-o](?:1[0-5]|[1-9]))+$/.test(s)) return null;
  var mv = [], board = newBoard(), seen = {};
  var re = /([a-o])(1[0-5]|[1-9])/g, m;
  while ((m = re.exec(s))) {
    var x = m[1].charCodeAt(0) - 97;
    var y = N - parseInt(m[2], 10);
    var key = x + ',' + y;
    if (seen[key]) return null;
    seen[key] = 1;
    var c = (mv.length % 2 === 0) ? 1 : 2;
    board[y][x] = c;
    mv.push([x, y, c]);
    if (winAt(board, x, y, c, exactFiveRule(c))) break;
  }
  return mv;
}

function sgfEsc(v) {
  return String(v == null ? '' : v).replace(/\\/g, '\\\\').replace(/\]/g, '\\]');
}
function sgfOfMoves(mv, rule, name) {
  var r = batchRuleVal(rule); if (r == null) r = 0;
  var s = '(;GM[1]FF[4]CA[UTF-8]AP[MeterGomoku]SZ[15]RU[' +
    (r === 2 ? 'Renju' : (r === 1 ? 'Overline' : 'Freestyle')) + ']';
  if (name) s += 'GN[' + sgfEsc(name) + ']';
  (mv || []).forEach(function (m) {
    if (!m) return;
    var x = (m.x != null) ? m.x : m[0];
    var y = (m.y != null) ? m.y : m[1];
    var c = (m.c != null) ? m.c : m[2];
    if (!(x >= 0 && x < N && y >= 0 && y < N)) return;
    s += ';' + (c === 2 ? 'W' : 'B') + '[' +
      String.fromCharCode(97 + x) + String.fromCharCode(97 + y) + ']';
  });
  return s + ')';
}
function sgfParse(txt) {
  var s = String(txt || '').replace(/^\uFEFF/, '');
  var sz = /SZ\s*\[\s*(\d+)\s*\]/i.exec(s);
  if (!sz || +sz[1] !== N) return null;             var r = 0, ru = /RU\s*\[\s*([^\]]*)\s*\]/i.exec(s);
  var ruleDef = false;
  if (ru) {
    var rt = ru[1].toLowerCase();
    ruleDef = !!rt.trim();
    if (/renju/.test(rt)) r = 2;
    else if (/overline|long/.test(rt)) r = 1;
  }
  var st = s.indexOf('(');
  if (st < 0) return null;
    var depth = 0, end = s.length;
  for (var i = st; i < s.length; i++) {
    if (s[i] === '(') { depth++; if (depth > 1) { end = i; break; } }
  }
  var body = s.slice(st, end);
  var re = /;\s*([BW])\s*\[\s*([a-z]{0,2})\s*\]/gi, m;
  var mv = [], board = newBoard(), lastC = 0;
  while ((m = re.exec(body))) {
    var c = (m[1].toUpperCase() === 'B') ? 1 : 2;
    var v = m[2].toLowerCase();
    if (v.length !== 2) continue;                     var x = v.charCodeAt(0) - 97, y = v.charCodeAt(1) - 97;
    if (x < 0 || x >= N || y < 0 || y >= N) return null;
    if (board[y][x]) return null;
    if (!mv.length && c !== 1) return null;           if (lastC && c === lastC) return null;            board[y][x] = c; mv.push([x, y, c]); lastC = c;
    if (winAt(board, x, y, c, r === 2)) break;
  }
  if (!mv.length) return null;
  return { moves: mv, rule: r, ruleDef: ruleDef };
}

function loadFromCode(txt) {
  var mv = parseCode(txt);
  if (!mv.length) { setStat(null, T('codeBad')); return false; }
  openRecord({ ts: Date.now(), src: 'local', rule: S.rule, first: 'b', moves: mv });
  setStat(null, T('codeLoaded'));
  return true;
}

function applyCodeText(t) {
  var txt = String(t == null ? '' : t).trim();
  if (!txt) { setStat(null, T('clipEmpty')); return; }
  els.inp_code.value = txt;
  loadFromCode(txt);
}
function codeFromFileText(name, txt) {
  var s = String(txt == null ? '' : txt).replace(/^\uFEFF/, '').trim();
  if (!s) return '';
  if (/\.sgf$/i.test(String(name || '')) || /^\(\s*;/.test(s)) {
    var sg = sgfParse(s);
    return (sg && sg.moves.length) ? movesToCode(sg.moves) : '';
  }
  var arr = batchCodesFromTxt(s);
  return arr.length ? arr[0] : '';
}
function applyCodeFile(file) {
  if (!file) return;
  if (file.size > 50 * 1024) { importFileBad(); return; }
  file.text().then(function (txt) {
    var code = codeFromFileText(file.name, txt);
    if (!code) { importFileBad(); return; }
    if (RVA_MODE) { try { rvaApplyCodeText(code); } catch (e) { importFileBad(); } }
    else applyCodeText(code);
  }).catch(importFileBad);
}
function importFileBad() {
  if (RVA_MODE) { try { batchMsg(rvaT('importBad')); } catch (e) {} }
  else setStat(null, T('posImportBad'));
}

function wireBoardFileDrop() {
  if (!els.boardWrap || els.boardWrap.__codeDrop) return;
  els.boardWrap.__codeDrop = 1;
  els.boardWrap.addEventListener('dragover', function (e) {
    if (!e.dataTransfer || !e.dataTransfer.types || e.dataTransfer.types.indexOf('Files') < 0) return;
    e.preventDefault(); e.dataTransfer.dropEffect = 'copy';
    els.boardWrap.classList.add('fileDrop');
  });
  els.boardWrap.addEventListener('dragleave', function (e) {
    if (!els.boardWrap.contains(e.relatedTarget)) els.boardWrap.classList.remove('fileDrop');
  });
  els.boardWrap.addEventListener('drop', function (e) {
    e.preventDefault(); els.boardWrap.classList.remove('fileDrop');
    var f = e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files[0];
    if (f) applyCodeFile(f);
  });
}
function wireSaveShortcut() {
  if (document.__gbSaveKey) return;
  document.__gbSaveKey = 1;
  document.addEventListener('keydown', function (e) {
    if (SET_MODE || VIS_MODE || LINK_MODE || RVC_MODE) return;
    if (!(e.ctrlKey || e.metaKey) || e.altKey || e.shiftKey) return;
    if (e.key !== 's' && e.key !== 'S') return;
    e.preventDefault();
    savePos(RVA_MODE ? false : true);
  });
}

function savePos(map) {
  try {
    var code = buildCode();
    if (els.inp_code) els.inp_code.value = code;
  } catch (e) {
    setStat(null, T('posSaveFail') + (e && e.message ? '：' + e.message : ''));
    return;
  }
  if (!G.moves.length) { setStat(null, T('posEmpty')); return; }
  var sgf = sgfOfMoves(G.moves, S.rule, 'Meter Gomoku');
  var d = new Date();
  function p2(n) { return ('0' + n).slice(-2); }
  var stamp = d.getFullYear() + '-' + p2(d.getMonth() + 1) + '-' + p2(d.getDate()) + '-' + p2(d.getHours()) + p2(d.getMinutes());
  var name = 'gomoku-' + stamp + '.sgf';
  if (HOST) {
    tellHost({ type: 'saveSgf', map: map !== false, name: name, data: sgf, rule: (+S.rule || 0) });
    return;
  }
  try {
    var blob = new Blob([sgf], { type: 'application/x-go-sgf' });
    var url = URL.createObjectURL(blob);
    var a = document.createElement('a');
    a.href = url; a.download = name;
    document.body.appendChild(a); a.click();
    setTimeout(function () { a.remove(); URL.revokeObjectURL(url); }, 4000);
    setStat(null, T('posSaved'));
  } catch (e2) {
    setStat(null, T('posSaveFail') + (e2 && e2.message ? '：' + e2.message : ''));
  }
}

// Undo / step-back must not throw away static balance marks: keep their data and let paint()
// re-derive visibility, so the mark of an undone stone reappears (and the other one is untouched).
// Undoing PAST the position where the picks were generated drops the whole layer instead.
function anaResetKeepBal() {
  var keep = (G.ana.kind === 'bal' && G.ana.marks.length)
    ? { marks: G.ana.marks, rows: G.ana.rows, base: G.ana.balBase } : null;
  anaReset();
  if (keep && G.moves.length >= (keep.base != null ? keep.base : 0)) {
    G.ana.kind = 'bal';
    G.ana.marks = keep.marks;
    G.ana.rows = keep.rows;
    G.ana.balBase = keep.base;
  }
}

function undoOne() {
  if (G.review || openActive() || !G.moves.length) return;

  if (G.busy) {
    gAiGen++; G.busy = false; G.think = [];
  }
  var m = G.moves.pop();
  if (!m) return;
  G.navMark = null;
  G.board[m.y][m.x] = 0;
  G.redo.push([m]);
  G.over = false;
  G.curve = G.curve.filter(function (p) { return p.i < G.moves.length; });
  G.heat = []; G.nums = [];
  recomputeOver(); persistGame();
  var wasDefU = !!G.ana.autoDefend;
  anaResetKeepBal();
  if (wasDefU) { G.ana.autoDefend = true; try { scanFollowSoon(0); } catch (eSD) {} }
  liveAnaBoardChanged();
    G.navMark = { x: m.x, y: m.y, c: m.c };
  paint(); refreshUI();
  refreshCoach();
  try { sfxStone('undo'); } catch (eSFX) {}   }
function stepBack() {
  if (G.review || openActive() || !G.moves.length) return;

  var aiThinking = (S.mode === 'pve' && G.busy && isAiColor(curColor()));
  if (G.busy) {
    gAiGen++;
    G.busy = false;
    G.think = [];
  }
  var n = (S.mode === 'pve' && G.moves.length >= 2) ? 2 : 1;
  if (aiThinking) n = 1;
  var chunk = [];
  var gone = null;
  for (var i = 0; i < n && G.moves.length; i++) {
    var m = G.moves.pop();
    if (!gone) gone = m;       G.board[m.y][m.x] = 0;
    chunk.unshift(m);
  }
  G.redo.push(chunk);
  G.over = false;
  G.curve = G.curve.filter(function (p) { return p.i < G.moves.length; });
  G.heat = []; G.nums = [];
  recomputeOver(); persistGame();
  var wasDefS = !!G.ana.autoDefend;
  anaResetKeepBal();
  if (wasDefS) { G.ana.autoDefend = true; try { scanFollowSoon(0); } catch (eSD2) {} }
  liveAnaBoardChanged();
  G.navMark = gone ? { x: gone.x, y: gone.y, c: gone.c } : null;
  paint(); refreshUI();
  refreshCoach();
}
function stepForward() {
  if (G.review || openActive() || !G.redo.length) return;
  var chunk = G.redo.pop();
  chunk.forEach(function (m) { place(m.x, m.y, true); });
  recomputeOver(); persistGame();
  var lm = G.moves.length ? G.moves[G.moves.length - 1] : null;
  G.navMark = lm ? { x: lm.x, y: lm.y, c: lm.c } : null;
  paint(); refreshUI();
  refreshCoach();
}

function bulkUndoAll(pairMode) {
  if (G.busy) { gAiGen++; G.busy = false; G.think = []; }
  var earliest = null;
  while (G.moves.length) {
    var n = (pairMode && S.mode === 'pve' && G.moves.length >= 2) ? 2 : 1;
    var chunk = [];
    for (var i = 0; i < n && G.moves.length; i++) {
      var m = G.moves.pop();
      G.board[m.y][m.x] = 0;
      chunk.unshift(m);
    }
    if (!chunk.length) break;
    earliest = chunk[0];
    G.redo.push(chunk);
  }
  return earliest;
}

function bulkRedoAll() {
  var last = null;
  while (G.redo.length) {
    var chunk = G.redo.pop();
    for (var i = 0; i < chunk.length; i++) {
      var m = chunk[i];
      if (G.board[m.y][m.x]) continue;
      G.board[m.y][m.x] = m.c;
      G.moves.push(m);
      last = m;
    }
  }
  return last;
}

function stepFirst() {
  if (G.review || openActive() || !G.moves.length) return;
  var earliest = bulkUndoAll(true);
  G.over = false;
  G.curve = []; G.heat = []; G.nums = [];
  recomputeOver(); persistGame();
  anaResetKeepBal();
  liveAnaBoardChanged();
  G.navMark = earliest ? { x: earliest.x, y: earliest.y, c: earliest.c } : null;
  paint(); refreshUI();
  refreshCoach();
}

function stepLast() {
  if (G.review || openActive() || !G.redo.length) return;
  var last = bulkRedoAll();
  G.heat = []; G.nums = [];
  G.curve = G.curve.filter(function (p) { return p.i < G.moves.length; });
  recomputeOver(); persistGame();
  anaResetKeepBal();
  liveAnaBoardChanged();
  G.navMark = last ? { x: last.x, y: last.y, c: last.c } : null;
  paint(); refreshUI();
  refreshCoach();
  bgThinkKick(140);
}

function redoOne() {
  if (G.review || openActive() || !G.redo.length) return;
  var chunk = G.redo.pop();
  if (!chunk || !chunk.length) return;
  var first = chunk[0];
  if (chunk.length > 1) G.redo.push(chunk.slice(1));
  place(first.x, first.y, true);
  recomputeOver(); persistGame();
  var lm = G.moves.length ? G.moves[G.moves.length - 1] : null;
  G.navMark = lm ? { x: lm.x, y: lm.y, c: lm.c } : null;
  paint(); refreshUI();
  refreshCoach();
}

function ingestExternal(text) {
  var o;
  try { o = JSON.parse(text); } catch (e) { return false; }
  if (o && Array.isArray(o.records)) { o.records.forEach(function (r) { r.src = r.src || 'desktop'; addRecord(r); }); renderDrawer(); return true; }
  var mv = null;
  if (o && Array.isArray(o.moves)) {
    mv = o.moves.map(function (a) { return [a[0], a[1], a[2] || 0]; });
  } else if (o && (o.black || o.white)) {
    mv = [];
    var tmp = [];
    (o.black || []).forEach(function (p) { tmp.push({ x: p.x, y: p.y, c: 1 }); });
    (o.white || []).forEach(function (p) { tmp.push({ x: p.x, y: p.y, c: 2 }); });
    var bi = 0, wi = 0;
    var blacks = tmp.filter(function (p) { return p.c === 1; });
    var whites = tmp.filter(function (p) { return p.c === 2; });
    for (var i = 0; i < tmp.length; i++) {
      var takeBlack = (i % 2 === 0);
      var p = takeBlack ? blacks[bi++] : whites[wi++];
      if (!p) p = takeBlack ? whites[wi++] : blacks[bi++];
      if (!p) break;
      mv.push([p.x, p.y, p.c]);
    }
  }
  if (!mv || !mv.length) return false;

  if (o.vc) {

    S.egLocked = false; S.egBase = null;
    if (S.mode !== 'endgame') {
      S.mode = 'endgame';
      [].forEach.call(els.seg_mode.querySelectorAll('button'), function (x) {
        x.classList.toggle('on', x.getAttribute('data-mode') === 'endgame');
      });
      G.heat = []; G.nums = [];
      save();
    }
  } else if (S.mode !== 'place') {
    S.mode = 'place';
    [].forEach.call(els.seg_mode.querySelectorAll('button'), function (x) {
      x.classList.toggle('on', x.getAttribute('data-mode') === 'place');
    });
    G.heat = []; G.nums = [];
    save();
    refreshUI();
  }
  var rec = { ts: Date.now(), src: o.src || 'desktop', rule: (o.rule != null ? o.rule : S.rule),
              first: 'b', moves: mv, vc: !!o.vc };
  addRecord(rec);
  openRecord(rec);
  renderDrawer();

  if (o.vc) setTimeout(visVcArm, 450);
  return true;
}

var LAY_KEY = 'gbcalc.layout.v7';
function layKey() { return 'gbcalc.layout.v8'; }

// Dock layout has three stages, decided by the same measurement the window floor uses:
//   wide   - two docks at full width (room for 2 x dock + the full key row)
//   tight  - two docks at 80% (the keys still fit; the panels give way first)
//   single - one dock (even 80% + 80% would squeeze the board below its key row)
// A fixed threshold merged while the window was still comfortably wide; deriving it
// from the measured row means the panels only collapse when they really squeeze.
var LAY_SIDE = 'L';
var _dockMode = 'wide';
var _dockMemoW = -1;
function stageChromeX() {
  var st = document.getElementById('stage');
  if (!st) return 16;
  var cs = getComputedStyle(st);
  return (parseFloat(cs.paddingLeft) || 0) + (parseFloat(cs.paddingRight) || 0) +
         (parseFloat(cs.columnGap) || 0) * 2;
}
function dockBaseWidth() {
  var d = els.dockL || document.getElementById('dockL');
  var v = d ? parseFloat(getComputedStyle(d).getPropertyValue('--dock-w')) : NaN;
  return (isFinite(v) && v > 0) ? v : 324;
}
function dockMode() {
  var w = window.innerWidth || document.documentElement.clientWidth || 0;
  // isCompactLayout()/isTightDocks() are called per mousemove while a card is dragged; the
  // answer cannot change without a width, font or card-visibility change, all of which bump
  // _dockMemoW (see minWinInvalidate).
  if (w === _dockMemoW) return _dockMode;
  var f = document.getElementById('boardFoot');
  var need = f ? Math.ceil(f.getBoundingClientRect().width) : 0;
  if (!need) return _dockMode;
  var base = dockBaseWidth(), chrome = stageChromeX();
  var wide = need + base * 2 + chrome;
  var tight = need + base * 1.6 + chrome;
  _dockMemoW = w;
  // 12 px dead band so dragging along a boundary cannot flap between layouts
  if (w < tight - 12) _dockMode = 'single';
  else if (w > tight + 12 && w < wide - 12) _dockMode = 'tight';
  else if (w > wide + 12) _dockMode = 'wide';
  return _dockMode;
}
function isCompactLayout() {
  if (SET_MODE || LINK_MODE || RV_MODE || VIS_MODE) return false;
  return dockMode() === 'single';
}
function isTightDocks() {
  if (SET_MODE || LINK_MODE || RV_MODE || VIS_MODE) return false;
  return dockMode() === 'tight';
}
function dockBySide(side) { return (side === 'R') ? els.dockR : els.dockL; }
function otherSide(side) { return (side === 'R') ? 'L' : 'R'; }
function mergeCardsToSide(side) {
  var tgt = dockBySide(side), other = dockBySide(otherSide(side));
  if (!tgt || !other) return;
  var cards = [];
  [els.dockL, els.dockR].forEach(function (d) {
    if (!d) return;
    [].forEach.call(d.children, function (c) {
      if (c.classList && c.classList.contains('card')) cards.push(c);
    });
  });
  cards.forEach(function (c) { tgt.appendChild(c); });
  LAY_SIDE = (side === 'R') ? 'R' : 'L';
}
function restoreWideOrder(l) {
  var order = (l && l.order) || {};
  ['dockL', 'dockR'].forEach(function (dn) {
    var list = order[dn === 'dockL' ? 'L' : 'R'];
    if (!list || !els[dn]) return;
    list.forEach(function (id) {
      var card = document.querySelector('.card[data-id="' + id + '"]');
      if (card) els[dn].appendChild(card);
    });
  });
}

function loadLayout() {
  try {
    var raw = localStorage.getItem(layKey());
    if (!raw) {
      var cands = ['gbcalc.layout.v7', 'gbcalc.layout.link.v1'];
      for (var i = 0; i < cands.length; i++) {
        var sv = localStorage.getItem(cands[i]);
        if (sv && sv.length > 2) { localStorage.setItem(layKey(), sv); raw = sv; break; }
      }
    }
    return raw ? JSON.parse(raw) : {};
  } catch (e) { return {}; }
}
function saveLayout(l) { try { localStorage.setItem(layKey(), JSON.stringify(l)); } catch (e) {} }

function syncDocks() {
      if (RVA_MODE) {
    [els.dockL, els.dockR].forEach(function (dock) {
      if (!dock) return;
      var has = !!dock.querySelector('#rvaPane, #rvaHistPane');
      dock.classList.toggle('has', has);
      if (has) dock.style.setProperty('--dock-w', '324px');
    });
    return;
  }
  [els.dockL, els.dockR].forEach(function (dock) {
    if (!dock) return;

    var live = [].filter.call(dock.querySelectorAll('.card'), function (c) { return !c.hidden; });
    dock.classList.toggle('has', live.length > 0 || !!dock.querySelector('.cardbar'));
  });
}

function defaultLayout() {
  if (!els.dockR) return;

  ['engine'].forEach(function (id) {
    var c = document.querySelector('.card[data-id="' + id + '"]');
    if (c) els.dockL.appendChild(c);
  });
  CARD_IDS.forEach(function (id) {
    var c = document.querySelector('.card[data-id="' + id + '"]');
    if (c && c.parentNode !== els.dockR && c.parentNode !== els.dockL) els.dockR.appendChild(c);
  });
}

function defaultLayoutLink() {
  if (!els.dockL) return;
  ['engine', 'setup', 'analysis'].forEach(function (id) {
    var c = document.querySelector('.card[data-id="' + id + '"]');
    if (c) els.dockL.appendChild(c);
  });
}
