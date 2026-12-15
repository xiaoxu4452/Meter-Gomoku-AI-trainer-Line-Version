// ---- history drawer: autosave + saved pages, multi-select, import / export ----
function renderDrawer() {
  if (els.t_drTip) els.t_drTip.textContent = T('drTip');
  var list = listOfTab();
  els.drCount.textContent = list.length + (DR.tab === 'hist' ? ' / ' + HIST_MAX : '');
  els.drList.innerHTML = '';

  if (els.dr_all) els.dr_all.textContent = drAllSelected() ? T('selNone') : T('selAll');
  if (!list.length) {
    els.drList.innerHTML = '<div class="empty">—</div>';
    return;
  }
  list.slice().reverse().forEach(function (h, ri) {
    var idx = list.length - 1 - ri;
    var d = document.createElement('div');
    d.className = 'item' + (DR.sel[idx] ? ' sel' : '');
    d.setAttribute('data-idx', String(idx));
    var cb = document.createElement('input');
    cb.type = 'checkbox';
    cb.checked = !!DR.sel[idx];
    cb.onclick = function (e) {
      e.stopPropagation();
      DR.sel[idx] = cb.checked;
      d.classList.toggle('sel', cb.checked);
    };
    var srcTxt = h.src === 'desktop' ? T('srcDesktop')
               : (h.src === 'bookmark' ? T('srcBookmark')
               : (h.src === 'vis' ? T('visSrc') : T('srcLocal')));
    var no = document.createElement('span');
    no.className = 'no'; no.textContent = '#' + (idx + 1);

    var nm = document.createElement('span');
    nm.className = 'nm'; nm.textContent = h.name || '';
    var src = document.createElement('span');
    src.className = 'src'; src.textContent = srcTxt;

    var egTag = null;
    if (h.eg) {
      egTag = document.createElement('span');
      egTag.className = 'tag'; egTag.textContent = 'Endgame';
    }
    var ts = document.createElement('span');

    ts.textContent = (h.ts ? new Date(h.ts).toLocaleString(S.lang === 'en' ? 'en-US' : 'zh-CN') : '');
    var m = document.createElement('span');
    var mn = (h.moves && h.moves.length) || 0;
    m.className = 'm'; m.textContent = T('nMoves').replace('{n}', String(mn));
    d.appendChild(cb); d.appendChild(no); d.appendChild(nm); d.appendChild(src);
    if (egTag) d.appendChild(egTag);
    d.appendChild(ts); d.appendChild(m);

    d.onclick = function () { openFromHistoryIndex(idx); };

    d.oncontextmenu = function (e) {
      e.preventDefault();

      DR.sel = {};
      DR.sel[idx] = true;
      [].forEach.call(els.drList.querySelectorAll('.item'), function (n) {
        var on = (n === d);
        n.classList.toggle('sel', on);
        var c = n.querySelector('input[type=checkbox]');
        if (c) c.checked = on;
      });
      showCtx(e, idx);
    };
    els.drList.appendChild(d);
  });
}
function selectedIdx() {
  return Object.keys(DR.sel).filter(function (k) { return DR.sel[k]; })
    .map(function (k) { return +k; }).sort(function (a, b) { return a - b; });
}

function drKbPaint() {
  [].forEach.call(els.drList.querySelectorAll('.item'), function (n) {
    var idx = +(n.getAttribute('data-idx') || -1);
    var on = idx === DR.kb;
    n.classList.toggle('kb', on);
    if (on && n.scrollIntoView) { try { n.scrollIntoView({ block: 'nearest' }); } catch (e) {} }
  });
}
function drKeyNav(d) {
  var list = listOfTab();
  if (!els.drList || !list.length) return;
  if (DR.kb < 0 || DR.kb >= list.length) DR.kb = list.length - 1;
  DR.kb = Math.max(0, Math.min(list.length - 1, DR.kb + d));
  drKbPaint();
}
function drKbEnter() {
  if (DR.kb >= 0 && DR.kb < listOfTab().length) openFromHistoryIndex(DR.kb);
}
function visKbPaint() {
  if (!els.vdList) return;
  [].forEach.call(els.vdList.querySelectorAll('.vd-item'), function (n) {
    var idx = +(n.getAttribute('data-idx') || -1);
    var on = idx === VIS.kb;
    n.classList.toggle('kb', on);
    if (on && n.scrollIntoView) { try { n.scrollIntoView({ block: 'nearest' }); } catch (e) {} }
  });
}
function visKeyNav(d) {
  if (!els.vdList || !VIS.list.length) return;
  if (VIS.kb < 0 || VIS.kb >= VIS.list.length) VIS.kb = VIS.idx;
  VIS.kb = Math.max(0, Math.min(VIS.list.length - 1, VIS.kb + d));
  visKbPaint();
}
function visKbEnter() {
  if (VIS.kb >= 0 && VIS.kb < VIS.list.length) { VIS.idx = VIS.kb; VIS.kb = -1; visRefreshView(); }
}
document.addEventListener('keydown', function (e) {
  var t = e.target;
  if (t && (t.tagName === 'INPUT' || t.tagName === 'TEXTAREA')) return;
  if (G.fwd && G.fwd.on && G.fwd.line.length) return;
  var visOpen = !!(els.visDrawer && !els.visDrawer.hidden);
  var drOpen = !!(els.drawer && !els.drawer.hidden);
  if (visOpen && !drOpen) {
    if (e.key === 'ArrowRight' || e.key === 'ArrowDown') { visKeyNav(1); e.preventDefault(); }
    else if (e.key === 'ArrowLeft' || e.key === 'ArrowUp') { visKeyNav(-1); e.preventDefault(); }
    else if (e.key === 'Enter') { visKbEnter(); e.preventDefault(); }
    return;
  }
  if (drOpen) {
    if (e.key === 'ArrowUp' || e.key === 'ArrowRight') { drKeyNav(1); e.preventDefault(); }
    else if (e.key === 'ArrowDown' || e.key === 'ArrowLeft') { drKeyNav(-1); e.preventDefault(); }
    else if (e.key === 'Enter') { drKbEnter(); e.preventDefault(); }
    return;
  }

  if (G.review && !RV_MODE) {
    if (e.key === 'ArrowLeft') { rvGoTo(G.review.k - 1); e.preventDefault(); }
    else if (e.key === 'ArrowRight') { rvGoTo(G.review.k + 1); e.preventDefault(); }
    else if ((e.key === ' ' || e.code === 'Space') && G.review.kind === 'replay') {
      rvSetPlaying(!G.rvPlaying); e.preventDefault();
    }
    return;
  }

  if (!RV_MODE && !e.ctrlKey && !e.altKey && !e.metaKey) {
    if (e.key === 'ArrowLeft') { stepBack(); e.preventDefault(); }
    else if (e.key === 'ArrowRight') { stepForward(); e.preventDefault(); }
  }
});

function renameRecord(idx, val) {
  var list = listOfTab();
  if (!list[idx]) return false;
  var nm = String(val == null ? '' : val).replace(/[\r\n\t]+/g, ' ').trim().slice(0, 40);
  if (nm) list[idx].name = nm; else delete list[idx].name;
  if (DR.tab === 'hist') saveHist(list); else saveSaved(list);
  renderDrawer();
  toast(T('renamed'));
  return true;
}

function beginRename(idx) {
  var item = els.drList.querySelector('.item[data-idx="' + idx + '"]');
  var span = item ? item.querySelector('.nm') : null;
  if (!span) return false;
  var rec = listOfTab()[idx] || {};
  var inp = document.createElement('input');
  inp.type = 'text'; inp.className = 'rn'; inp.maxLength = 40;
  inp.value = rec.name || '';
  inp.placeholder = T('namePh');
  var settled = false;
  function settle(keep) {
    if (settled) return;
    settled = true;
    if (keep) renameRecord(idx, inp.value); else renderDrawer();
  }
  inp.onkeydown = function (e) {
    e.stopPropagation();
    if (e.key === 'Enter') { e.preventDefault(); settle(true); }
    else if (e.key === 'Escape') { e.preventDefault(); settle(false); }
  };
  inp.onblur = function () { settle(true); };
  inp.onclick = function (e) { e.stopPropagation(); };
  span.textContent = '';
  span.appendChild(inp);
  inp.focus();
  try { inp.select(); } catch (e) {}
  return true;
}

var CTX = { idx: -1 };
function closeCtx() { if (els.ctxMenu) els.ctxMenu.hidden = true; CTX.idx = -1; }

function showCtx(ev, idx) {
  var m = els.ctxMenu;
  if (!m) return;
  CTX.idx = idx;
  m.innerHTML = '';
  var items = [
    [T('ctxOpen'), false, function () { openFromHistoryIndex(idx); }],
    [T('ctxRename'), false, function () { beginRename(idx); }],
    [T('ctxExport'), false, function () { exportRecords([listOfTab()[idx]], exportNameOf(idx)); }],
  ];
  if (DR.tab === 'hist') items.push([T('ctxToSaved'), false, function () { moveToSaved([idx]); }]);
  items.push([T('ctxDel'), true, function () { deleteIndexes([idx]); }]);
  items.forEach(function (it) {
    var b = document.createElement('button');
    b.type = 'button';
    b.textContent = it[0];
    if (it[1]) b.className = 'danger';
    b.onclick = function (e) { e.stopPropagation(); closeCtx(); it[2](); };
    m.appendChild(b);
  });
  m.hidden = false;
  var w = m.offsetWidth, h = m.offsetHeight;
  m.style.left = Math.max(6, Math.min(ev.clientX, window.innerWidth - w - 6)) + 'px';
  m.style.top = Math.max(6, Math.min(ev.clientY, window.innerHeight - h - 6)) + 'px';
  return true;
}
function exportNameOf(idx) {
  var h = listOfTab()[idx] || {};
  return (h.name ? h.name : 'gomoku-game-' + (idx + 1)) + '.txt';
}

function deleteIndexes(idxs) {
  idxs = (idxs || []).slice().sort(function (a, b) { return a - b; });
  if (!idxs.length) return 0;
  var list = listOfTab().filter(function (_, i) { return idxs.indexOf(i) < 0; });
  if (DR.tab === 'hist') saveHist(list); else saveSaved(list);
  DR.sel = {};
  renderDrawer();
  return idxs.length;
}

function moveToSaved(idxs) {
  var hist = loadHist(), picked = [];
  (idxs || []).forEach(function (i) { if (hist[i]) picked.push(hist[i]); });
  if (!picked.length) return 0;
  saveSaved(loadSaved().concat(picked));
  saveHist(hist.filter(function (_, i) { return idxs.indexOf(i) < 0; }));
  DR.sel = {};
  openDrawer('saved');
  return picked.length;
}

function openFromHistoryIndex(idx) {
  var h = listOfTab()[idx];
  if (!h) return false;
  closeCtx();
  if (RV_MODE) { reviewLoad(recordForReview(h, true)); closeDrawer(); return true; }
  openReviewWindow(h, true);
  closeDrawer();
  return true;
}

var HIST_TXT_HEAD = {
  zh: '# Meter Gomoku · 历史导出 v1\n' +
      '# 每行一局：<名字>\\t<局面代码>（名字可空；代码 = 小写列字母 + 行号，逐手拼接，与 gomocalc.com 同格式）\n' +
      '# 「#」开头的行是注释，导入时跳过。\n',
  en: '# Gomoku Trainer · history export v1\n' +
      '# One game per line: <name>\\t<position code> (name optional; code = lowercase column letter + row, moves concatenated, same format as gomocalc.com)\n' +
      '# Lines starting with "#" are comments and are skipped on import.\n',
};
function histTxtOf(list) {
  var head = HIST_TXT_HEAD[S.lang] || HIST_TXT_HEAD.zh;
  return head + (list || []).map(function (h) {
    var nm = String((h && h.name) || '').replace(/[\r\n\t]+/g, ' ');
    return nm + '\t' + movesToCode(h && h.moves);
  }).join('\n') + '\n';
}

function exportRecords(list, fname) {
  list = (list || []).filter(Boolean);
  if (!list.length) { toast(T('expNone')); return 0; }
  var txt = histTxtOf(list);
  var name = fname || ('gomoku-history-' + list.length + '.txt');
  if (HOST) {
    tellHost({ type: 'saveTxt', name: name, data: txt, n: list.length });
    return list.length;
  }
  try {
    var a = document.createElement('a');
    a.href = URL.createObjectURL(new Blob([txt], { type: 'text/plain;charset=utf-8' }));
    a.download = name;
    document.body.appendChild(a); a.click();
    setTimeout(function () { a.remove(); }, 4000);
  } catch (e) { return 0; }
  toast(T('expDone').replace('{n}', String(list.length)));
  return list.length;
}

function exportSelected() {
  var list = listOfTab(), idx = selectedIdx();
  var picked = idx.length ? idx.map(function (i) { return list[i]; }) : list;
  var nm = (picked.length === 1 && picked[0] && picked[0].name) ? picked[0].name : '';
  return exportRecords(picked, nm ? nm + '.txt' : '');
}

function parseHistTxt(text) {
  var out = [];
  var lines = String(text == null ? '' : text).replace(/^\uFEFF/, '').split(/\r?\n/);
  for (var i = 0; i < lines.length; i++) {
    var line = lines[i].replace(/\s+$/, '');
    if (!line || /^\s*#/.test(line)) continue;
    var name = '', code = line;
    var tab = line.indexOf('\t');
    if (tab >= 0) { name = line.slice(0, tab).trim(); code = line.slice(tab + 1); }
    var mv = parseCode(code);
    if (!mv.length) continue;
    var rec = { ts: Date.now() + i, src: 'local', rule: S.rule,
                moves: mv.map(function (m) { return [m[0], m[1], m[2]]; }) };
    name = name.replace(/[\r\n\t]+/g, ' ').trim().slice(0, 40);
    if (name) rec.name = name;
    out.push(rec);
  }
  return out;
}

function importHist(text) {
  if (text == null) { toast(T('impFail')); return 0; }
  var recs = parseHistTxt(text);
  if (!recs.length) { toast(T('impNone')); return 0; }
  var list = loadHist().concat(recs);
  while (list.length > HIST_MAX) list.shift();
  saveHist(list);
  if (DR.tab === 'hist') renderDrawer();
  toast(T('impDone').replace('{n}', String(recs.length)));

  tellHost({ type: 'histImported', n: recs.length,
             fp: recs.map(function (r) {
               return (r.name || '') + '=' + movesToCode(r.moves);
             }).join(' | ') });
  return recs.length;
}

function testHistExport() {
  var seed = [
    { ts: 1700000000000, src: 'local', name: '导出样本A', rule: 0,
      moves: [[7, 7, 1], [8, 7, 2], [7, 8, 1], [8, 8, 2], [7, 9, 1],
              [8, 9, 2], [7, 10, 1], [8, 10, 2], [7, 11, 1]] },
    { ts: 1700000001000, src: 'local', rule: 0, moves: [[0, 0, 1], [1, 0, 2], [0, 1, 1]] },
  ];
  saveHist(seed);
  renderDrawer();
  return exportRecords(seed, 'gb-hist-roundtrip.txt');
}

function pickImport() {
  if (HOST) { tellHost({ type: 'openTxt' }); return true; }
  if (els.file_imp) { els.file_imp.value = ''; els.file_imp.click(); return true; }
  return false;
}

function toast(msg) {
  if (!msg) return;
  if (RV_MODE) { if (els.t_drTip) els.t_drTip.textContent = msg; return; }
  setStat(null, msg);
}

var APP_VERSION = '4.58';

var UPDATE_URL = 'https://wwbbj.lanzout.com/b016l49aqj';
var UPDATE_PWD = '15';

function checkUpdate() {
  if (HOST) { tellHost({ type: 'checkUpdate' }); return; }
  openUpdatePage();
}


function openUpdatePage() {
  try { if (navigator.clipboard && navigator.clipboard.writeText) navigator.clipboard.writeText(UPDATE_PWD); }
  catch (e) {  }
  if (HOST) { tellHost({ type: 'copy', text: UPDATE_PWD }); tellHost({ type: 'openUrl', url: UPDATE_URL }); return; }
  window.open(UPDATE_URL, '_blank');
  toast(T('updateOpened').replace('{p}', UPDATE_PWD));
}

/* the About dialog links back to the project home page (GitHub Pages) */
var HOME_URL = 'https://xiaoxu4452.github.io/Meter-Gomoku/';
function openHome() {
  if (HOST) { tellHost({ type: 'openUrl', url: HOME_URL }); return; }
  window.open(HOME_URL, '_blank');
}
try { window.gbOpenHome = openHome; } catch (e) {}

function escHtml(s) {
  return String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
}
function abEsc(t) { return escHtml(String(t == null ? '' : t).replace(/\*\*/g, '')); }
var AB_BUILT = false;
function renderAbout() {
  if (!els.about || !els.ab_body) return;
  var h = '';
  h += '<div class="ab-app">' + escHtml(T('aboutApp')) + '</div>';
  h += '<div class="ab-ver">' + escHtml(T('aboutVer')) + ' <b>v' + escHtml(APP_VERSION) + '</b></div>';
  h += '<div id="abSys">' + renderAboutSys() + '</div>';

  h += '<div class="ab-h2">' + escHtml(T('aboutGuide')) + '</div>';
  (T('aboutGuideList') || []).forEach(function (sec) {
    h += '<div class="ab-g-sec"><div class="ab-g-t">' + escHtml(sec.t) + '</div>';
    (sec.ps || []).forEach(function (p) { h += '<p class="ab-g-p">' + abEsc(p) + '</p>'; });
    h += '</div>';
  });

  h += '<div class="ab-h2">' + escHtml(T('aboutFeat')) + '</div><ul class="ab-ul">';
  (T('aboutFeatList') || []).forEach(function (x) { h += '<li>' + abEsc(x) + '</li>'; });
  h += '</ul>';

  h += '<div class="ab-h2">' + escHtml(T('aboutKeys')) + '</div>';
  h += '<table class="ab-tb ab-keys"><tbody>';
  (T('aboutKeysList') || []).forEach(function (r) {
    h += '<tr><td class="ab-k">' + abEsc(r[0]) + '</td><td class="ab-d">' + abEsc(r[1]) + '</td></tr>';
  });
  h += '</tbody></table>';

  h += '<div class="ab-h2">' + escHtml(T('aboutOss')) + '</div>';
  h += '<table class="ab-tb"><tbody>';
  (T('aboutOssList') || []).forEach(function (r) {
    h += '<tr><td class="ab-n">' + abEsc(r[0]) + '</td><td class="ab-d">' + abEsc(r[1]) +
         '</td><td class="ab-l">' + abEsc(r[2]) + '</td></tr>';
  });
  h += '</tbody></table>';
  h += '<div class="ab-lic">' + escHtml(T('aboutOssNote')) + '</div>';

  h += '<div class="ab-h2">' + escHtml(T('aboutLic')) + '</div>';
  h += '<div class="ab-lic">' + abEsc(T('aboutLicText')) + '</div>';

  h += '<div class="ab-h2">' + escHtml(T('aboutUpdates')) + '</div>';
  (T('aboutUpdateList') || []).forEach(function (sec) {
    var items = (sec && sec.items) || [];
    if (!items.length) return;
    if (sec.v) h += '<div class="ab-vtag">v' + escHtml(sec.v) + '</div>';
    h += '<ul class="ab-ul ab-news">';
    items.forEach(function (x) { h += '<li>' + abEsc(x) + '</li>'; });
    h += '</ul>';
  });
  var keep = AB_BUILT ? els.ab_body.scrollTop : 0;
  els.ab_body.innerHTML = h;
  
  if (els.ab_home) {
    els.ab_home.textContent = (S.lang === 'en' ? 'Homepage' : '主页');
    els.ab_home.onclick = openHome;
  }
  AB_BUILT = true;
  if (keep) els.ab_body.scrollTop = keep;
}

function refreshAboutSys() {
  if (!AB_BUILT || !els.about || els.about.hidden || !els.ab_body) return;
  var host = els.ab_body.querySelector('#abSys');
  if (!host) { renderAbout(); return; }
  var html = renderAboutSys();
  if (host.__last === html) return;
  host.__last = html;
  var st = els.ab_body.scrollTop;
  host.innerHTML = html;
  els.ab_body.scrollTop = st;
}

function openAbout() {
  renderAbout();
  if (els.about) { els.about.hidden = false; els.ab_body.scrollTop = 0; }
}
function closeAbout() { if (els.about) els.about.hidden = true; }
function wireAbout() {
  if (els.btn_about) els.btn_about.onclick = openAbout;
  if (els.ab_close) els.ab_close.onclick = closeAbout;
  if (els.about) els.about.addEventListener('click', function (e) {
    if (e.target === els.about) closeAbout();
  });
}

function drAllSelected() {
  var list = listOfTab();
  if (!list.length) return false;
  for (var i = 0; i < list.length; i++) if (!DR.sel[i]) return false;
  return true;
}
function wireDrawer() {
  [].forEach.call(els.drawer.querySelectorAll('.tab'), function (b) {
    b.onclick = function () { openDrawer(b.getAttribute('data-tab')); };
  });

  if (els.dr_all) els.dr_all.onclick = function () {
    var list = listOfTab();
    if (!list.length) return;
    if (drAllSelected()) { DR.sel = {}; }
    else { DR.sel = {}; for (var j = 0; j < list.length; j++) DR.sel[j] = true; }
    els.dr_all.textContent = drAllSelected() ? T('selNone') : T('selAll');
    renderDrawer();
  };
  els.dr_close.onclick = closeDrawer;

  document.addEventListener('mousedown', function (e) {
    if (e.button !== 0 || els.drawer.hidden) return;
    if (els.drawer.contains(e.target)) return;
    if (e.target && e.target.closest && e.target.closest('#btn_history')) return;
    if (e.target && e.target.closest && e.target.closest('#ctxMenu')) return;
    closeDrawer();
  });
  els.dr_exp.onclick = exportSelected;
  els.dr_imp.onclick = pickImport;
  els.dr_save.onclick = function () { moveToSaved(selectedIdx()); };
  els.dr_del.onclick = function () { deleteIndexes(selectedIdx()); };
  els.dr_open.onclick = function () {
    var idx = selectedIdx();
    if (!idx.length) return;
    openFromHistoryIndex(idx[0]);
  };
  if (els.file_imp) {
    els.file_imp.onchange = function () {
      var f = els.file_imp.files && els.file_imp.files[0];
      if (!f) return;
      var fr = new FileReader();
      fr.onload = function () { importHist(String(fr.result || '')); };
      fr.onerror = function () { toast(T('impFail')); };
      fr.readAsText(f, 'utf-8');
    };
  }

  document.addEventListener('click', function (e) {
    if (els.ctxMenu && !els.ctxMenu.hidden && !els.ctxMenu.contains(e.target)) closeCtx();
  }, true);
  document.addEventListener('contextmenu', function (e) {

    var t = e.target;
    var onItem = !!(t && t.closest && t.closest('.item, #ctxMenu'));
    if (els.ctxMenu && !els.ctxMenu.hidden && !onItem) closeCtx();
  }, true);

  els.drList.addEventListener('contextmenu', function (e) {
    var it = e.target && e.target.closest ? e.target.closest('.item') : null;
    if (!it) return;
    var idx = +it.getAttribute('data-idx');
    if (isNaN(idx)) return;
    e.preventDefault();
    e.stopPropagation();
    DR.sel = {};
    DR.sel[idx] = true;
    [].forEach.call(els.drList.querySelectorAll('.item'), function (n) {
      var on = (n === it);
      n.classList.toggle('sel', on);
      var c = n.querySelector('input[type=checkbox]');
      if (c) c.checked = on;
    });
    showCtx(e, idx);
  });
  window.addEventListener('keydown', function (e) { if (e.key === 'Escape') closeCtx(); });
  els.drList.addEventListener('scroll', closeCtx);
}

function recordForReview(h, hist) {

  var fromHist = (hist === undefined) ? !!(h && h.hist) : !!hist;
  return {
    ts: (h && h.ts) || Date.now(),
    src: (h && h.src) || 'local',
    hist: fromHist,

    eg: !!(h && h.eg), egLen: (h && h.egLen) || 0, vc: !!(h && h.vc),
    moves: ((h && h.moves) || []).map(function (a) { return [a[0], a[1], a[2] || 0]; })
      .filter(function (a) { return a[0] != null && a[1] != null; }),
  };
}

function openReviewWindow(rec, hist) {
  var payload = rec ? recordForReview(rec, hist)
                    : { ts: Date.now(), src: 'local', hist: !!hist, moves: [] };
  if (HOST) {
    tellHost({ type: 'openReview', record: payload });
    return true;
  }

  try { localStorage.setItem('gbcalc.review.pending', JSON.stringify(payload)); } catch (e) {}
  var w = window.open('calc.html?rv=1', 'gb_review');
  return !!w;
}


function openRecord(h) {
  var mv = (h.moves || []).map(function (a) {
    return { x: a[0], y: a[1], c: a[2] || 0 };
  }).filter(function (m) { return m.x != null && m.y != null; });
  G.loaded = { moves: mv, src: h.src || 'local' };
  G.board = newBoard();
  G.moves = [];
  mv.forEach(function (m) {
    var c = m.c || ((G.moves.length % 2 === 0) ? 1 : 2);
    m.c = c;
    G.board[m.y][m.x] = c; G.moves.push({ x: m.x, y: m.y, c: c });
  });
  G.curve = []; G.heat = []; G.nums = []; G.missRings = []; G.redo = []; G.review = null;
  recomputeOver();

  if (h.vc && !RV_MODE && S.mode !== 'endgame') {

    S.egLocked = false; S.egBase = null;
    S.mode = 'endgame';
    [].forEach.call(els.seg_mode.querySelectorAll('button'), function (x) {
      x.classList.toggle('on', x.getAttribute('data-mode') === 'endgame');
    });
    save();
  }

  if (h.eg && !RV_MODE) {
    var baseN = Math.max(0, Math.min(h.egLen || mv.length, mv.length));
    S.egBase = mv.slice(0, baseN).map(function (m) { return [m.x, m.y, m.c]; });
    S.egLocked = S.egBase.length > 0;
    if (S.mode !== 'place') {
      S.mode = 'place';
      [].forEach.call(els.seg_mode.querySelectorAll('button'), function (x) {
        x.classList.toggle('on', x.getAttribute('data-mode') === 'place');
      });
    }
    save();
  }
  hideReviewNav();
  setMissBox();
  closeDrawer();
  paint();
  refreshUI();
  refreshCoach();
}

var VIS_LIST_MAX = 150;

var VIS = { list: [], idx: 0, busy: false, result: null, seq: 0, queued: false, tmr: 0,
            sel: null, anchor: -1, edit: false, pick: null, delPts: [], swapSel: null,
            ghosts: [], saveTmr: 0, addOpen: false, undoStack: [], kb: -1,
            vc: false, gateBad: false,
            wd: 0, retry: 0 };

function visSelSet() { if (!VIS.sel) VIS.sel = new Set(); return VIS.sel; }

function visMsg(t) {
  if (els.visMsg) els.visMsg.textContent = t || '';
  visLayout();
}

function visSynthMoves(bl, wh) {
  var bs = [], ws = [];
  (bl || []).forEach(function (p) { bs.push({ x: p.x, y: p.y, c: 1 }); });
  (wh || []).forEach(function (p) { ws.push({ x: p.x, y: p.y, c: 2 }); });
  var mv = [], bi = 0, wi = 0;
  for (var i = 0; i < bs.length + ws.length; i++) {
    var takeB = (i % 2 === 0);
    var p = takeB ? bs[bi++] : ws[wi++];
    if (!p) p = takeB ? ws[wi++] : bs[bi++];
    if (!p) break;
    mv.push([p.x, p.y, p.c]);
  }
  return mv;
}

function visShowMoves(mv) {
  var b = newBoard();
  (mv || []).forEach(function (m) { b[m[1]][m[0]] = m[2]; });
  G.board = b;
  G.moves = (mv || []).map(function (a) { return { x: a[0], y: a[1], c: a[2] }; });
  G.over = false; G.loaded = null; G.review = null;
  G.heat = []; G.coach = []; G.curve = []; G.missRings = []; G.redo = [];
  VIS.ghosts = []; VIS.swapSel = null; VIS.delPts = [];
  paint();
  visUpdateCode();
}

function visUpdateCode() {
  if (!els.visCodeBar || !els.visCode) return;
  var has = !!(G.moves && G.moves.length);
  els.visCodeBar.hidden = !has || visRc.on;
  if (has) els.visCode.value = movesToCode(G.moves);
  visLayout();
}

// The vision engine now outputs per-stone move numbers: r.moves = [{x,y,c,n,conf}...].
// With complete numbering, replay by n; otherwise fall back to alternating black/white synthesis.
function visMovesFromResult(r) {
  var raw = (r && r.moves) || [];
  if (!raw.length) return null;
  var ms = [], seen = {};
  for (var i = 0; i < raw.length; i++) {
    var m = raw[i] || {};
    var x = Number(m.x), y = Number(m.y), c = Number(m.c), n = Number(m.n);
    if (!isFinite(x) || !isFinite(y) || !isFinite(c) || !isFinite(n)) return null;
    x = Math.round(x); y = Math.round(y); c = Math.round(c); n = Math.round(n);
    if (x < 0 || x > 14 || y < 0 || y > 14 || (c !== 1 && c !== 2)) return null;
    if (n >= 1) {
      if (seen[n]) return null;
      seen[n] = 1;
    }
    ms.push({ x: x, y: y, c: c, n: n });
  }
  if (ms.length !== (r.black || []).length + (r.white || []).length) return null;
  var allN = true;
  for (var k = 0; k < ms.length; k++) if (ms[k].n < 1) { allN = false; break; }
  if (allN) ms.sort(function (a, b) { return a.n - b.n; });
  return ms.map(function (m) { return [m.x, m.y, m.c]; });
}

function visShowResult(r) {
  var mv = visMovesFromResult(r);
  if (mv && mv.length) { visShowMoves(mv); return; }
  visShowMoves(visSynthMoves((r && r.black) || [], (r && r.white) || []));
}

function visRefreshView() {
  var has = VIS.list.length > 0;
  VIS.retry = 0;
  var it = VIS.list[VIS.idx];
  var isImg = !!it && it.t === 'img';
  els.visImg.hidden = !isImg;
  els.visInput.hidden = isImg;
  els.btn_vis_del.hidden = !has;
  els.btn_vis_prev.disabled = !has || VIS.idx <= 0;
  els.btn_vis_next.disabled = !has || VIS.idx >= VIS.list.length - 1;
  if (isImg) {
    els.visImg.src = it.d;

    if (!it.w) {
      var probe = new Image();
      probe.onload = function () { it.w = probe.naturalWidth; it.h = probe.naturalHeight; };
      probe.src = it.d;
    }
  } else {
    els.visImg.removeAttribute('src');
    els.visInput.value = it ? it.code : '';
    els.visInput.placeholder = has ? T('visBoxHintCode') : T('visBoxHint');
    if (has && document.activeElement !== els.visInput) els.visInput.focus();
  }
  els.visPos.textContent = has ? (VIS.idx + 1) + ' / ' + VIS.list.length : '0 / 0';
  els.visPos.title = T('visPillTip');
  if (els.vdCount) els.vdCount.textContent = String(VIS.list.length);
  if (els.t_vdTip) els.t_vdTip.textContent = T('visVdTip');
  visRenderDrawer();
  visUpdateCode();
  visAutoRecognize();
}

function visAutoRecognize() {
  var it = VIS.list[VIS.idx];
  if (!it) return;
  if (it.t === 'code') { visShowMoves(it.moves); return; }
  if (VIS.tmr) clearTimeout(VIS.tmr);
  VIS.tmr = setTimeout(function () {
    VIS.tmr = 0;
    if (VIS.busy) { VIS.queued = true; return; }
    visRecognize();
  }, 200);
}

var VIS_RC_DEF = { gray_offset: 50, black_offset: 96, white_offset: 96,
                   black_percent: 33, white_percent: 33 };
var VIS_RC_FIELDS = [
  { k: 'gray_offset',  lo: 0, hi: 255, zh: '灰度偏差', en: 'Gray offset',
    dh: '识别时灰度容差，越大越容易判成棋子',              de: 'Gray tolerance; larger catches more stones' },
  { k: 'black_offset', lo: 0, hi: 255, zh: '黑色偏差', en: 'Black offset',
    dh: '黑子判定的颜色容差，偏大偏小都可能误判',           de: 'Colour tolerance for black stones' },
  { k: 'black_percent', lo: 0, hi: 100, zh: '黑色占比', en: 'Black ratio',
    dh: '黑子判定阈值（0-100），偏严可去噪、偏松可救暗子',   de: 'Black-stone threshold (0-100)' },
  { k: 'white_offset', lo: 0, hi: 255, zh: '白色偏差', en: 'White offset',
    dh: '白子判定的颜色容差，偏大偏小都可能误判',           de: 'Colour tolerance for white stones' },
  { k: 'white_percent', lo: 0, hi: 100, zh: '白色占比', en: 'White ratio',
    dh: '白子判定阈值（0-100），偏严可去噪、偏松可救暗子',   de: 'White-stone threshold (0-100)' }];
var visRc = { on: false, val: {}, base: {}, tmr: 0 };

function visRcLabel(f) { return (S.lang === 'en') ? f.en : f.zh; }
function visRcDesc(f) { return (S.lang === 'en') ? f.de : f.dh; }
function visRcMax(k) {
  for (var i = 0; i < VIS_RC_FIELDS.length; i++) if (VIS_RC_FIELDS[i].k === k) return VIS_RC_FIELDS[i].hi;
  return 255;
}

function visRcNum(k) {
  var v = parseInt(visRc.val[k], 10);
  if (isNaN(v)) v = VIS_RC_DEF[k];
  return v;
}

function visRcBuild() {
  if (!els.visRcBox || els.visRcBox.childElementCount) return;
  for (var k in VIS_RC_DEF) if (visRc.val[k] === undefined) visRc.val[k] = VIS_RC_DEF[k];
  var html = '';
  for (var i = 0; i < VIS_RC_FIELDS.length; i++) {
    var f = VIS_RC_FIELDS[i];
    html += '<div class="vis-rcitem" data-k="' + f.k + '">' +
      '<div class="vis-rcnameline">' +
        '<span class="vis-rclab" title="' + visRcDesc(f) + '">' + visRcLabel(f) + '</span>' +
        '<input class="vis-rcinp" type="text" inputmode="numeric" maxlength="3" value="' +
          visRcNum(f.k) + '">' +
      '</div>' +
      '<input class="vis-rcsld" type="range" min="' + f.lo + '" max="' + f.hi + '" step="1" value="' +
        visRcNum(f.k) + '">' +
    '</div>';
  }
  html += '<div class="vis-rcbtns">' +
            '<button class="btn vis-rcbtn-gen"></button>' +
            '<button class="btn vis-rcbtn-cancel"></button>' +
            '<button class="btn vis-rcbtn-ok"></button>' +
          '</div>';
  els.visRcBox.innerHTML = html;
  var gen = els.visRcBox.querySelector('.vis-rcbtn-gen');
  if (gen) { gen.textContent = T('visRcGeneral'); gen.onclick = visRcGeneral; }
  var cnl = els.visRcBox.querySelector('.vis-rcbtn-cancel');
  if (cnl) { cnl.textContent = T('visRcCancel'); cnl.onclick = visRcCancel; }
  var okb = els.visRcBox.querySelector('.vis-rcbtn-ok');
  if (okb) { okb.textContent = T('visRcOk'); okb.onclick = visRcOk; }
  var items = els.visRcBox.querySelectorAll('.vis-rcitem');
  for (var j = 0; j < items.length; j++) {
    (function (item) {
      var k = item.getAttribute('data-k');
      var sld = item.querySelector('.vis-rcsld'), inp = item.querySelector('.vis-rcinp');
      sld.addEventListener('input', function () {
        var v = parseInt(sld.value, 10);
        if (isNaN(v)) return;
        visRc.val[k] = v;
        if (inp) inp.value = String(v);
        visRcLive();
      });
      inp.addEventListener('input', function () {
        var raw = String(inp.value).replace(/[^0-9]/g, '');
        var v = parseInt(raw, 10);
        if (raw !== '' && !isNaN(v) && v >= 0 && v <= visRcMax(k)) {
          visRc.val[k] = v;
          if (sld) sld.value = String(v);
          visRcLive();
        }
        inp.value = raw;
      });
      inp.addEventListener('blur', function () {
        var v = visRcNum(k);
        visRc.val[k] = v;
        inp.value = String(v);
        if (sld) sld.value = String(v);
        visRcLive();
      });
    })(items[j]);
  }
}

function visRcFill(o) {
  if (!o) return;
  for (var i = 0; i < VIS_RC_FIELDS.length; i++) {
    var k = VIS_RC_FIELDS[i].k;
    var v = parseInt(o[k], 10);
    if (!isNaN(v)) visRc.val[k] = v;
  }
  visRcPaint();
}

function visRcPaint() {
  if (!els.visRcBox) return;
  var items = els.visRcBox.querySelectorAll('.vis-rcitem');
  for (var j = 0; j < items.length; j++) {
    var k = items[j].getAttribute('data-k');
    var v = visRcNum(k);
    var sld = items[j].querySelector('.vis-rcsld'), inp = items[j].querySelector('.vis-rcinp');
    if (sld) sld.value = String(v);
    if (inp && document.activeElement !== inp) inp.value = String(v);
  }
}

function visRcSnapshot() {
  var o = {};
  for (var i = 0; i < VIS_RC_FIELDS.length; i++) { var k = VIS_RC_FIELDS[i].k; o[k] = visRcNum(k); }
  return o;
}

function visRcLive() {
  if (visRc.tmr) clearTimeout(visRc.tmr);
  visRc.tmr = setTimeout(function () {
    visRc.tmr = 0;
    visRcPersist();
    if (visRc.on) visAutoRecognize();
  }, 180);
}

function visRcPersist() {
  if (!HOST) return;
  tellHost({ type: 'visRecogPreview', recog: visRcSnapshot() });
}

function visRcGeneral() {
  for (var i = 0; i < VIS_RC_FIELDS.length; i++) {
    var k = VIS_RC_FIELDS[i].k;
    visRc.val[k] = VIS_RC_DEF[k];
  }
  visRcPaint();
  visRcLive();
  visMsg(T('visRcGeneralMsg'));
}

function visRcOk() {
  visRcPersist();
  visRcClose(false);
  visMsg(T('visRcOkMsg'));
}

function visRcCancel() {
  for (var i = 0; i < VIS_RC_FIELDS.length; i++) {
    var k = VIS_RC_FIELDS[i].k;
    visRc.val[k] = (visRc.base[k] === undefined) ? VIS_RC_DEF[k] : visRc.base[k];
  }
  visRcPaint();
  visRcClose(true);
  visMsg(T('visRcCancelMsg'));
}

function visRcClose(revert) {
  visRc.on = false;
  if (visRc.tmr) { clearTimeout(visRc.tmr); visRc.tmr = 0; }
  visRcPersist();
  if (els.visRcBox) els.visRcBox.hidden = true;
  visUpdateCode();
  visLayout();
  if (revert) visAutoRecognize();
}

function visRcToggle() {
  if (!els.visRcBox) return;
  if (visRc.on) { visRcClose(false); visMsg(T('visRcOff')); return; }
  visRc.on = true;
  visRcBuild();
  for (var i = 0; i < VIS_RC_FIELDS.length; i++) {
    var k = VIS_RC_FIELDS[i].k;
    visRc.base[k] = visRcNum(k);
  }
  els.visRcBox.hidden = false;
  visRcPaint();
  visUpdateCode();
  visLayout();
  visMsg(T('visRcOn'));
}

function visLayout() {
  if (!els.visBox || !els.visView) return;
  var gapPx = 8;                                  // .vis-view gap:.5rem ≈ 8px
  var used = 0, n = 0, kids = els.visView.children;
  for (var i = 0; i < kids.length; i++) {
    var c = kids[i];
    if (c === els.visBox) continue;
    if (c.hidden || c.offsetParent === null || !c.offsetHeight) continue;
    used += c.offsetHeight; n++;
  }
  var avail = els.visView.clientHeight || 0;
  var h;
  if (avail) h = avail - used - gapPx * (n + 1);
  else h = Math.round(((els.board ? els.board.clientHeight : 480) || 480) * 0.56);
  if (visRc.on) { if (h < 88) h = 88; }
  else { if (h < 170) h = 170; }
  if (h > 460) h = 460;
  // Writing the same height back still invalidates layout and the canvas inside it.
  if (els.visBox.__h === h) return;
  els.visBox.__h = h;
  els.visBox.style.height = h + 'px';
}

function visMakeRoom() {
  var dropped = false;
  while (VIS.list.length >= VIS_LIST_MAX) {
    VIS.list.shift();
    if (VIS.idx > 0) VIS.idx--;
    VIS.anchor = -1;
    if (VIS.sel) VIS.sel.clear();
    dropped = true;
  }
  return dropped;
}

var VIS_DB = null;
function visDb() {
  if (VIS_DB) return VIS_DB;
  VIS_DB = new Promise(function (res) {
    try {
      var rq = indexedDB.open('gbcalc-vis', 1);
      rq.onupgradeneeded = function () { rq.result.createObjectStore('kv'); };
      rq.onsuccess = function () { res(rq.result); };
      rq.onerror = function () { res(null); };
    } catch (e) { res(null); }
  });
  return VIS_DB;
}
function visPersist() {
  if (VIS.saveTmr) clearTimeout(VIS.saveTmr);
  VIS.saveTmr = setTimeout(function () {
    VIS.saveTmr = 0;
    visDb().then(function (db) {
      if (!db) return;
      try { db.transaction('kv', 'readwrite').objectStore('kv').put(VIS.list.slice(), 'items'); }
      catch (e) {}
    });
  }, 400);
}
function visRestore(cb) {
  visDb().then(function (db) {
    if (!db) { cb(); return; }
    try {
      var rq = db.transaction('kv').objectStore('kv').get('items');
      rq.onsuccess = function () {
        var items = rq.result;
        if (Array.isArray(items)) {
          VIS.list = items.filter(function (it) {
            return it && (it.t === 'img' || it.t === 'code');
          }).slice(-VIS_LIST_MAX);
        }
        cb();
      };
      rq.onerror = function () { cb(); };
    } catch (e) { cb(); }
  });
}

