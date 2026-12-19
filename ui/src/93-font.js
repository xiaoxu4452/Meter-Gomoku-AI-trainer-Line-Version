// ---- settings: font page ---------------------------------------------------------------
function setFontView(on) {
  if (!on) return;
  spShowPage('font');
  try { syncFontPane(); } catch (eSF0) {}
  try { spfLoadLocalFonts(); } catch (eSF1) {}
}

var SPF_LOCAL_FONTS = null;
var SPF_FALLBACK_FONTS = [
  'Microsoft YaHei', 'Microsoft JhengHei', 'SimSun', 'SimHei', 'KaiTi', 'FangSong', 'DengXian',
  'Source Han Sans SC', 'Source Han Serif SC', 'Noto Sans SC', 'Noto Serif SC',
  'Consolas', 'Cascadia Mono', 'Segoe UI', 'Arial', 'Times New Roman', 'Georgia',
  'Verdana', 'Tahoma', 'Trebuchet MS', 'Cambria', 'Calibri'
];
function spfFontNames() {
  var out = [], seen = {};
  function add(n) {
    n = String(n || '').trim();
    if (!n || seen[n]) return;
    seen[n] = 1; out.push(n);
  }
  (SPF_FALLBACK_FONTS || []).forEach(add);
  (SPF_LOCAL_FONTS || []).forEach(add);
  return out.sort(function (a, b) { return a.localeCompare(b); });
}
function spfLoadLocalFonts() {
  spfRenderList();
  if (SPF_LOCAL_FONTS || !window.queryLocalFonts) return;
  try {
    window.queryLocalFonts().then(function (list) {
      var names = [];
      (list || []).forEach(function (f) { if (f && f.family) names.push(f.family); });
      SPF_LOCAL_FONTS = names;
      spfRenderList(true);
    }).catch(function () { SPF_LOCAL_FONTS = []; });
  } catch (e) { SPF_LOCAL_FONTS = []; }
}
function spfSetSeg(id, attr, val) {
  var box = document.getElementById(id);
  if (!box) return;
  [].forEach.call(box.querySelectorAll('button'), function (b) {
    b.classList.toggle('on', b.getAttribute(attr) === val);
  });
}

var SPF_TAB = 'ui';
var SPF_PICK = { ui: '', log: '', num: '' };
var SPF_PICK_SIZE = 'normal';
var SPF_PICK_W = { ui: 400, log: 400, num: 700 };
var SPF_PICK_I = { ui: false, log: false, num: false };
var STONE_KINDS = ['real', 'jade', 'flat'];
var SPF_PICK_STONE = 'flat';
var SPF_COMMIT = null;          // last committed config seen by the pane
var SPF_LIST_SIG = '';          // avoids rebuilding the list on every patch
var SPF_OK_TIMER = 0;

function spfEnts(tab) {
  var out = [{ v: '', n: T('fontDefault') }];
  var names = spfFontNames();
  var cur = String(SPF_PICK[tab] || '').trim();
  if (cur && names.indexOf(cur) < 0) names.push(cur);
  names.sort(function (a, b) { return a.localeCompare(b); });
  names.forEach(function (n) { out.push({ v: n, n: n }); });
  return out;
}
function spfFam(tab, v) {
  var dflt = (tab === 'num') ? FONT_NUM_DEFAULT : FONT_UI_DEFAULT;
  return v ? fontFamilyCss(v, dflt) : dflt;
}
function spfSample(tab) {
  if (tab === 'log') return T('fontSampleLog');
  if (tab === 'num') return T('fontSampleNum');
  return T('fontSampleUi');
}
function spfRenderList(force) {
  var box = document.getElementById('spf_list');
  if (!box) return;
  var ents = spfEnts(SPF_TAB);
  var w = SPF_PICK_W[SPF_TAB] || FONT_WEIGHT_DEFAULT;
  var ital = !!SPF_PICK_I[SPF_TAB];
  var sig = SPF_TAB + '|' + ents.length + '|' + (SPF_PICK[SPF_TAB] || '') + '|' + S.lang +
            '|' + w + '|' + (ital ? 1 : 0);
  if (!force && SPF_LIST_SIG === sig) return;
  SPF_LIST_SIG = sig;
  var sample = spfSample(SPF_TAB);
  var frag = document.createDocumentFragment();
  ents.forEach(function (e) {
    var b = document.createElement('button');
    b.type = 'button';
    b.className = 'spf-row';
    if (!e.v) b.classList.add('spf-def');       b.setAttribute('data-v', e.v);
    b.style.fontFamily = spfFam(SPF_TAB, e.v);
    b.style.fontWeight = String(w);
    b.style.fontStyle = ital ? 'italic' : 'normal';
    if (e.v === (SPF_PICK[SPF_TAB] || '')) b.classList.add('on');
    var n = document.createElement('span');
    n.className = 'spf-row-n';
    n.textContent = e.n;
    var s = document.createElement('span');
    s.className = 'spf-row-s';
    s.textContent = sample;
    b.appendChild(n); b.appendChild(s);
    if (SPF_TAB === 'num') {
      try { s.style.fontSize = '1.02rem'; } catch (eNS) {}
    }
    frag.appendChild(b);
  });
  box.innerHTML = '';
  box.appendChild(frag);
  // keep the selected row in view after a pick / tab switch
  var on = box.querySelector('.spf-row.on');
  if (on && on.scrollIntoView) { try { on.scrollIntoView({ block: 'nearest' }); } catch (eSV) {} }
}
function spfStonePaint() {
  var scale = FONT_NUM_SCALE[SPF_PICK_SIZE] || FONT_NUM_SCALE.normal;
  var fam = spfFam('num', SPF_PICK.num);
  var w = SPF_PICK_W.num || FONT_NUM_WEIGHT_DEFAULT;
  var ital = !!SPF_PICK_I.num;
  var box = document.getElementById('spf_stones');
  if (box) {
    box.classList.toggle('real', SPF_PICK_STONE === 'real');
    box.classList.toggle('jade', SPF_PICK_STONE === 'jade');
    box.classList.toggle('flat', SPF_PICK_STONE === 'flat');
  }
  ['spf_stone_b', 'spf_stone_w'].forEach(function (id) {
    var e = document.getElementById(id);
    if (!e) return;
    e.style.fontFamily = fam;
    e.style.fontWeight = String(w);
    e.style.fontStyle = ital ? 'italic' : 'normal';
    e.style.fontSize = (2.7 * scale) + 'rem';
  });
}
function spfWeightName(w) {
  var n = Math.round(+w);
  if (n >= 900) return T('fontWBlack');
  if (n >= 700) return T('fontWBold');
  if (n >= 500) return T('fontWMedium');
  if (n >= 400) return T('fontWNormal');
  return T('fontWLight');
}
function spfFootSync() {
  var isNum = (SPF_TAB === 'num');
  function show(id, on) {
    var e = document.getElementById(id);
    if (!e) return;
    e.hidden = !on;
    e.style.display = on ? 'flex' : 'none';
  }
  var srow = document.getElementById('spf_stoneRow');
  if (srow) { srow.hidden = !isNum; srow.style.display = isNum ? 'flex' : 'none'; }
  show('spf_stones', isNum);
  show('spf_numsize', isNum);
  show('spf_stonestyle', isNum);
    var ok = document.getElementById('spf_ok');
  var okRow = isNum ? srow : document.getElementById('spf_fbar1');
  if (ok && okRow && ok.parentNode !== okRow) okRow.appendChild(ok);
  spfSetSeg('spf_numsize', 'data-numsize', SPF_PICK_SIZE);
  spfSetSeg('spf_stonestyle', 'data-stone', SPF_PICK_STONE);
  spfSetSeg('spf_weight', 'data-weight', String(SPF_PICK_W[SPF_TAB]));
  var wi = FONT_WEIGHTS.indexOf(SPF_PICK_W[SPF_TAB]);
  var wsl = document.getElementById('spf_weight');
  if (wsl) wsl.setAttribute('aria-valuenow', String((wi >= 0 ? wi : 1) + 1));
  var wn = document.getElementById('spf_wNow');
  if (wn) wn.textContent = spfWeightName(SPF_PICK_W[SPF_TAB]);
  var it = document.getElementById('spf_italic');
  if (it) {
    var onI = !!SPF_PICK_I[SPF_TAB];
    it.classList.toggle('on', onI);
    it.setAttribute('aria-pressed', onI ? 'true' : 'false');
  }
  spfStonePaint();
    spfOkFixWidth();
}
function spfTabSet(tab) {
  if (tab !== 'ui' && tab !== 'log' && tab !== 'num') return;
  SPF_TAB = tab;
  [].forEach.call(document.querySelectorAll('#spf_tabs button'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-tab') === SPF_TAB);
  });
  spfRenderList(true);
  spfFootSync();
}
function spfPick(v) {
  SPF_PICK[SPF_TAB] = String(v || '');
  spfRenderList(true);
  spfFootSync();
}
var SPF_OK_MEAS = null;
function spfOkFixWidth() {
  var ok = document.getElementById('spf_ok');
  if (!ok) return;
  try {
    var st = window.getComputedStyle(ok);
    var fs = parseFloat(st.fontSize) || 13;
    var fam = st.fontFamily || 'sans-serif';
    var wt = st.fontWeight || '600';
    var padL = parseFloat(st.paddingLeft) || 0;
    var padR = parseFloat(st.paddingRight) || 0;
    if (!SPF_OK_MEAS) SPF_OK_MEAS = document.createElement('canvas').getContext('2d');
    SPF_OK_MEAS.font = wt + ' ' + fs + 'px ' + fam;
    var w = Math.max(SPF_OK_MEAS.measureText(String(T('fontOk'))).width,
                     SPF_OK_MEAS.measureText(String(T('fontApplied'))).width);
            var px = Math.ceil(w + padL + padR + 8);
    ok.style.minWidth = px + 'px';
    ok.style.width = '';
  } catch (eOW) {}
}
function spfOkFlash() {
  var ok = document.getElementById('spf_ok');
  if (!ok) return;
  spfOkFixWidth();
  ok.textContent = T('fontApplied');
  ok.classList.add('spf-ok-done');
  if (SPF_OK_TIMER) clearTimeout(SPF_OK_TIMER);
  SPF_OK_TIMER = setTimeout(function () {
    SPF_OK_TIMER = 0;
    var b = document.getElementById('spf_ok');
    if (b) { b.textContent = T('fontOk'); b.classList.remove('spf-ok-done'); }
  }, 1300);
}
function spfApply() {
  if (SPF_TAB === 'ui') {
    fontPrefSet({ ui: SPF_PICK.ui, uiWeight: SPF_PICK_W.ui, uiItalic: !!SPF_PICK_I.ui });
  } else if (SPF_TAB === 'log') {
    fontPrefSet({ log: SPF_PICK.log, logWeight: SPF_PICK_W.log, logItalic: !!SPF_PICK_I.log });
  } else {
    fontPrefSet({ num: SPF_PICK.num, numSize: SPF_PICK_SIZE,
                  numWeight: SPF_PICK_W.num, numItalic: !!SPF_PICK_I.num,
                  stone: SPF_PICK_STONE });
  }
  spfOkFlash();
}
function syncFontPane() {
  if (!SET_MODE) return;
  var f = fontCfg();
  spfSetSeg('spf_size', 'data-size', f.size);
  var c = SPF_COMMIT || {};
  // only fields whose committed value really changed reset the pending pick, so an
  // unsaved choice is not wiped by an unrelated patch / language refresh
  if (c.ui !== f.ui) SPF_PICK.ui = f.ui;
  if (c.uiWeight !== f.uiWeight) SPF_PICK_W.ui = f.uiWeight;
  if (c.uiItalic !== f.uiItalic) SPF_PICK_I.ui = !!f.uiItalic;
  if (c.log !== f.log) SPF_PICK.log = f.log;
  if (c.logWeight !== f.logWeight) SPF_PICK_W.log = f.logWeight;
  if (c.logItalic !== f.logItalic) SPF_PICK_I.log = !!f.logItalic;
  if (c.num !== f.num) SPF_PICK.num = f.num;
  if (c.numWeight !== f.numWeight) SPF_PICK_W.num = f.numWeight;
  if (c.numItalic !== f.numItalic) SPF_PICK_I.num = !!f.numItalic;
  if (c.numSize !== f.numSize) SPF_PICK_SIZE = f.numSize;
  if (c.stone !== f.stone) SPF_PICK_STONE = f.stone;
  SPF_COMMIT = { ui: f.ui, uiWeight: f.uiWeight, uiItalic: !!f.uiItalic,
                 log: f.log, logWeight: f.logWeight, logItalic: !!f.logItalic,
                 num: f.num, numWeight: f.numWeight, numItalic: !!f.numItalic,
                 numSize: f.numSize, stone: f.stone, size: f.size };
  [].forEach.call(document.querySelectorAll('#spf_tabs button'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-tab') === SPF_TAB);
  });
  spfRenderList();
  spfFootSync();
}

function syncSetKeys() {
  if (!document.getElementById('setPane')) return;
  var cv = cardVis();
  [].forEach.call(document.querySelectorAll('#setPane .sp-tgl'), function (b) {
    b.classList.toggle('on', !!cv[b.getAttribute('data-card')]);
  });
  var lv = document.getElementById('spLangVal');
  if (lv) lv.textContent = (S.lang === 'en') ? '中' : 'EN';
  [].forEach.call(document.querySelectorAll('#setPane .sp-lang-opt'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-lang') === (S.lang === 'en' ? 'en' : 'zh'));
  });
}

function syncSetLabels() {
  var d = I18N[S.lang] || I18N.zh;
  function tx(id, v) { var e = document.getElementById(id); if (e && v != null) e.textContent = v; }
  tx('t_spColor', d.color);
  tx('t_spLang', d.lang);
  tx('t_spLangPage', d.setLang);
  tx('t_spEnginePage', d.engineNav || d.engine);
  tx('t_spDisplay', d.display);
  tx('t_spOther', d.other);
  tx('t_spEngine', d.engine);
  tx('t_spAnalysis', d.analysis);
  tx('t_spSetup', d.setup);
  tx('t_spHist', d.spHist);
    tx('t_spColorTtl', document.body.classList.contains('sp-custing') ? d.cpCustom : d.color);
  tx('t_spFont', d.font);
  tx('t_spFontTtl', d.fontTtl);
  tx('t_spAbout', d.spAbout);
  tx('t_spAboutTtl', d.spAboutTtl);
  if (document.body.classList.contains('sp-abouting')) { try { renderReviewAbout(); } catch (eRA) {} }
  tx('t_fontSize', d.fontSize);
  tx('t_fontSmall', d.fontSmall);
  tx('t_fontNormal', d.fontNormal);
  tx('t_fontLarge', d.fontLarge);
  tx('t_fontTabUi', d.fontTabUi);
  tx('t_fontTabLog', d.fontTabLog);
  tx('t_fontTabNum', d.fontTabNum);
  tx('t_fontNumSmall', d.fontNumS);
  tx('t_fontNumNormal', d.fontNumM);
  tx('t_fontNumLarge', d.fontNumL);
  tx('t_fontWeight', d.fontWeight);
    var wNames = {
    300: d.fontWLight, 400: d.fontWNormal, 500: d.fontWMedium,
    700: d.fontWBold, 900: d.fontWBlack
  };
  [].forEach.call(document.querySelectorAll('#spf_weight button'), function (b) {
    var nm = wNames[parseInt(b.getAttribute('data-weight'), 10)];
    if (nm) { b.title = nm; b.setAttribute('aria-label', nm); }
  });
  tx('spf_italic', d.fontItalic);
  tx('t_fontStoneReal', d.fontStoneReal);
  tx('t_fontStoneJade', d.fontStoneJade);
  tx('t_fontStoneFlat', d.fontStoneFlat);
  tx('spf_ok', d.fontOk);
  try { syncFontPane(); } catch (eFL) {}
  // the native window title follows the UI language too
  if (SET_MODE && HOST) { try { tellHost({ type: 'setTitle', txt: d.setWin }); } catch (eTT) {} }
  // 2026-10-31: the new "dynamic time" row (game section) - label + one-line explanation
  tx('t_spCards', d.spCards);
  // keep the sky-blue label colour in sync when the window opens / theme changes
  try { syncLabelAccent(); } catch (eLA2) {}
  tx('t_dynTime', d.dynTime);
  tx('t_dynTimeHint', d.dynTimeHint);
}

function buildCardMenu() {
  syncSetLabels();
  syncSetKeys();
  // NOTE: the main pages must never write the SETKEY patch - it is the settings window's
  // outbound channel, and a main-side write would clobber it before the boot-time apply.
}

function wireSetPane() {
  var lk = document.getElementById('sp_lang');
  if (lk) lk.onclick = function () { toggleLangNow(); };
  // ---- left navigation: theme / font / language / engine / display / other / about ----
  [].forEach.call(document.querySelectorAll('#setPane .sp-nav-item[data-page]'), function (b) {
    b.onclick = function () {
      var pg = b.getAttribute('data-page');
      if (pg === 'theme') setColorView(true);
      else if (pg === 'font') setFontView(true);
      else if (pg === 'about') setAboutView(true);
      else spShowPage(pg);
    };
  });

  var szBox = document.getElementById('spf_size');
  if (szBox) szBox.onclick = function (e) {
    var b = e.target.closest('button'); if (!b) return;
    fontPrefSet({ size: b.getAttribute('data-size') });
  };
  var tabs = document.getElementById('spf_tabs');
  if (tabs) tabs.onclick = function (e) {
    var b = e.target.closest('button'); if (!b) return;
    spfTabSet(b.getAttribute('data-tab'));
  };
  var list = document.getElementById('spf_list');
  if (list) list.onclick = function (e) {
    var b = e.target.closest('.spf-row'); if (!b) return;
    spfPick(b.getAttribute('data-v'));
  };
    var nsBox = document.getElementById('spf_numsize');
  if (nsBox) nsBox.onclick = function (e) {
    var b = e.target.closest('button'); if (!b) return;
    SPF_PICK_SIZE = b.getAttribute('data-numsize');
    spfSetSeg('spf_numsize', 'data-numsize', SPF_PICK_SIZE);
    spfStonePaint();
  };
    var wBox = document.getElementById('spf_weight');
  if (wBox) {
    var wApply = function (b) {
      if (!b) return;
      var w = parseInt(b.getAttribute('data-weight'), 10) || FONT_WEIGHT_DEFAULT;
      if (SPF_PICK_W[SPF_TAB] === w) return;
      SPF_PICK_W[SPF_TAB] = w;
      spfRenderList(true);
      spfFootSync();
    };
    var wNearest = function (clientX) {
      var dots = [].slice.call(wBox.querySelectorAll('button'));
      var best = null, bestD = Infinity;
      var rect = wBox.getBoundingClientRect();
      var x = isFinite(clientX) ? clientX : rect.left + rect.width / 2;
      dots.forEach(function (b) {
        var br = b.getBoundingClientRect();
        var d = Math.abs((br.left + br.width / 2) - x);
        if (d < bestD) { bestD = d; best = b; }
      });
      return best;
    };
    wBox.onpointerdown = function (e) {
      if (e.pointerType === 'mouse' && e.button !== 0) return;
      try { wBox.setPointerCapture(e.pointerId); } catch (er) {}
      wBox._drag = true;
      wApply(wNearest(e.clientX));
      e.preventDefault();
    };
    wBox.onpointermove = function (e) { if (wBox._drag) wApply(wNearest(e.clientX)); };
    var wEnd = function (e) {
      wBox._drag = false;
      try { wBox.releasePointerCapture(e.pointerId); } catch (er) {}
    };
    wBox.onpointerup = wEnd;
    wBox.onpointercancel = wEnd;
    wBox.onclick = function (e) {
      var b = e.target.closest('button');
      if (b) wApply(b);
    };
  }
  var itBtn = document.getElementById('spf_italic');
  if (itBtn) itBtn.onclick = function () {
    SPF_PICK_I[SPF_TAB] = !SPF_PICK_I[SPF_TAB];
    spfRenderList(true);
    spfFootSync();
  };
    var stBox = document.getElementById('spf_stonestyle');
  if (stBox) stBox.onclick = function (e) {
    var b = e.target.closest('button'); if (!b) return;
    SPF_PICK_STONE = b.getAttribute('data-stone') || 'flat';
    if (STONE_KINDS.indexOf(SPF_PICK_STONE) < 0) SPF_PICK_STONE = 'flat';
    spfSetSeg('spf_stonestyle', 'data-stone', SPF_PICK_STONE);
    spfStonePaint();
  };
  var okBtn = document.getElementById('spf_ok');
  if (okBtn) okBtn.onclick = function () { spfApply(); };
  // no footer close key: the native title bar closes the window
  [].forEach.call(document.querySelectorAll('#setPane .sp-tgl'), function (b) {
    b.onclick = function () {
      var id = b.getAttribute('data-card');
      var cv = cardVis();
      cv[id] = cv[id] ? 0 : 1;
      save();            // rewired to setPatchWrite() in SET_MODE
      syncSetKeys();
    };
  });
  wireSetSetup();
}

// ---- self-drawn select ------------------------------------------------------------------------
// The setup card's <select>s keep their native element (hidden, 1px) so value / options /
// disabled greying / onchange all stay authoritative; the visible button + popup only mirror it
// and drive it through selectedIndex + a real 'change' event. Look and feel is the batch panel's
// date picker (bp-datebtn / bp-datepop / bp-dopt), not a second visual language.
var DD = { cur: null };

function ddLabel(sel) {
  var d = sel && sel._dd;
  if (!d) return;
  var o = (sel.selectedIndex >= 0) ? sel.options[sel.selectedIndex] : null;
  d.txt.textContent = o ? String(o.textContent || '') : '';
  d.btn.title = d.txt.textContent;
  d.btn.disabled = !!sel.disabled;
}

function ddClose() {
  var d = DD.cur;
  if (!d) return;
  DD.cur = null;
  d.btn.classList.remove('open');
  d.pop.hidden = true;
  if (d.pop.parentNode) d.pop.parentNode.removeChild(d.pop);
}

function ddPlace(sel) {
  var d = sel && sel._dd;
  if (!d || DD.cur !== d) return;
  var r = d.btn.getBoundingClientRect();
  var vw = window.innerWidth || 800, vh = window.innerHeight || 600;
  var maxW = Math.max(120, Math.min(vw - 16, 360));
  // width comes from the stylesheet (max-content, min 6.6rem like the batch date picker) so the
  // list is never narrower than its longest option; only the viewport clamp is set here.
  d.pop.style.width = '';
  d.pop.style.maxWidth = Math.round(maxW) + 'px';
  d.pop.style.left = '-9999px';
  d.pop.style.top = '0px';
  var w = Math.max(d.pop.getBoundingClientRect().width || 0, Math.round(Math.min(r.width, maxW)));
  var h = d.pop.offsetHeight || 0;
  // offsetWidth / getBoundingClientRect round sub-pixel text widths; without a pixel of slack the
  // widest row ends up ~1px narrower than its own nowrap label and gets an ellipsis on the last word.
  d.pop.style.width = Math.ceil(w + 1) + 'px';
  var left = Math.max(8, Math.min(r.left, vw - 8 - w));
  var top = (r.bottom + 4 + h <= vh - 8) ? (r.bottom + 4) : (r.top - 4 - h);
  top = Math.max(8, Math.min(top, vh - 8 - h));   // never leave the window, however tall the list
  d.pop.style.left = Math.round(left) + 'px';
  d.pop.style.top = Math.round(top) + 'px';
}

function ddRenderPop(sel) {
  var d = sel && sel._dd;
  if (!d) return;
  var h = '';
  [].forEach.call(sel.options, function (o, i) {
    h += '<button type="button" class="bp-dopt' + (i === sel.selectedIndex ? ' on' : '') + '"' +
      (o.disabled ? ' disabled' : '') + ' data-i="' + i + '">' +
      escHtml(String(o.textContent || '')) + '</button>';
  });
  d.pop.innerHTML = h;
  var cur = d.pop.querySelector('.bp-dopt.on');
  if (cur && cur.scrollIntoView) {
    try { cur.scrollIntoView({ block: 'nearest' }); } catch (eSC) { try { cur.scrollIntoView(false); } catch (eSC2) {} }
  }
}

function ddOpen(sel) {
  var d = sel && sel._dd;
  if (!d || sel.disabled) return;
  if (DD.cur === d) { ddClose(); return; }
  ddClose();
  document.body.appendChild(d.pop);
  DD.cur = d;
  d.pop.hidden = false;
  d.btn.classList.add('open');
  ddRenderPop(sel);
  ddPlace(sel);
}

function ddWrap(sel) {
  if (!sel || sel._dd || sel.tagName !== 'SELECT' || !sel.parentNode) return;
  var wrap = document.createElement('span');
  wrap.className = 'ddw';
  if (sel.id) wrap.id = 'ddw_' + sel.id;
  sel.parentNode.insertBefore(wrap, sel);
  wrap.appendChild(sel);
  var btn = document.createElement('button');
  btn.type = 'button';
  btn.className = 'bp-datebtn dd-btn';
  var txt = document.createElement('span');
  txt.className = 'dd-txt';
  var caret = document.createElement('span');
  caret.className = 'bp-caret';
  caret.textContent = '▾';
  btn.appendChild(txt);
  btn.appendChild(caret);
  var pop = document.createElement('div');
  pop.className = 'bp-datepop dd-pop';
  if (sel.id) pop.setAttribute('data-for', sel.id);   // theme hook for one picker's list
  pop.hidden = true;
  wrap.appendChild(btn);
  sel.classList.add('dd-native');
  sel._dd = { sel: sel, wrap: wrap, btn: btn, txt: txt, pop: pop };

  btn.onclick = function (e) { e.preventDefault(); e.stopPropagation(); ddOpen(sel); };
  pop.onclick = function (e) {
    var b = (e.target && e.target.closest) ? e.target.closest('.bp-dopt') : null;
    if (!b || b.disabled) return;
    e.stopPropagation();
    var i = +b.getAttribute('data-i');
    ddClose();
    if (!(i >= 0) || i === sel.selectedIndex) return;
    sel.selectedIndex = i;
    ddLabel(sel);
    try { sel.dispatchEvent(new Event('change', { bubbles: true })); }
    catch (eC) { try { if (sel.onchange) sel.onchange(); } catch (eC2) {} }
  };
  // every "sel.value = x" from another module has to repaint the mirror label
  var nat = Object.getOwnPropertyDescriptor(HTMLSelectElement.prototype, 'value');
  if (nat && nat.get && nat.set) {
    Object.defineProperty(sel, 'value', {
      configurable: true, enumerable: true,
      get: function () { return nat.get.call(sel); },
      set: function (v) { nat.set.call(sel, v); ddLabel(sel); }
    });
  }
  // option lists are rebuilt (innerHTML) by the engine code after this point
  if (window.MutationObserver) {
    new MutationObserver(function () { ddLabel(sel); }).observe(sel, {
      childList: true, subtree: true, attributes: true,
      attributeFilter: ['disabled', 'selected', 'label', 'value']
    });
  }
  ddLabel(sel);
}

function ddInitAll() {
  var scope = document.querySelector('.card[data-id="setup"]') || document.getElementById('setPane');
  if (!scope || !scope.querySelectorAll) return;
  [].forEach.call(scope.querySelectorAll('select[id]'), function (s) {
    if (s.id === 'rvSpeed') return;
    ddWrap(s);
  });
  if (DD.cur) ddPlace(DD.cur.sel);
}

function ddBindOnce() {
  if (ddBindOnce._done) return;
  ddBindOnce._done = true;
  document.addEventListener('click', function (e) {
    var d = DD.cur;
    if (!d) return;
    if (d.wrap.contains(e.target) || d.pop.contains(e.target)) return;
    ddClose();
  });
  document.addEventListener('keydown', function (e) {
    if (DD.cur && e.key === 'Escape') { e.stopPropagation(); ddClose(); }
  }, true);
  window.addEventListener('resize', function () { ddClose(); });
  // Keep the popup glued to its button while the card/page scrolls; only drop it once the
  // button itself has left the window. (Closing on every scroll event would also kill a popup
  // opened right after a programmatic scrollIntoView.)
  window.addEventListener('scroll', function (e) {
    var d = DD.cur;
    if (!d) return;
    if (e.target && e.target.nodeType === 1 && d.pop.contains(e.target)) return;
    var r = d.btn.getBoundingClientRect();
    if (r.bottom < 0 || r.top > (window.innerHeight || 0)) { ddClose(); return; }
    ddPlace(d.sel);
  }, true);
}

try { ddBindOnce(); ddInitAll(); } catch (eDD) {}
if (document.readyState === 'loading') {
  document.addEventListener('DOMContentLoaded', function () {
    try { ddBindOnce(); ddInitAll(); } catch (eDD2) {}
  });
}

// push the current S into the setup controls (settings window: embedded copy; main: dock card)
function setupCardEl() {
    if (SET_MODE) return document.getElementById('setPane');
  return document.querySelector('.card[data-id="setup"]');
}
function syncSetSetup() {
  var sc = setupCardEl();
  if (!sc) return;
  function q(sel) { return sc.querySelector(sel); }
  [].forEach.call(sc.querySelectorAll('#seg_mode button'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-mode') === S.mode);
  });
  [].forEach.call(sc.querySelectorAll('#seg_side button'), function (b) {
    var k = b.getAttribute('data-ai');
    var on = (k === 'b') ? !!S.aiB : !!S.aiW;
    b.classList.toggle('on', on);
    b.setAttribute('aria-pressed', on ? 'true' : 'false');
  });
  var nt = q('#num_turn'); if (nt) nt.value = String(+(S.turnMs / 1000).toFixed(3));
  var sr = q('#sel_rule'); if (sr) sr.value = String(+S.rule);
  var bt = q('#btn_bgThink');
  if (bt) { bt.classList.toggle('on', !!S.bgThink); bt.setAttribute('aria-pressed', S.bgThink ? 'true' : 'false'); }
  var dt = q('#btn_dynTime');
  if (dt) { var dOn = S.dynTime !== false; dt.classList.toggle('on', dOn); dt.setAttribute('aria-pressed', dOn ? 'true' : 'false'); }
  var cn = q('#chk_num'); if (cn) cn.checked = !!S.showNum;
  var cl = q('#chk_log'); if (cl) cl.checked = S.logOn !== false;
  var cc = q('#chk_code'); if (cc) cc.checked = S.codeOn !== false;
  var cco = q('#chk_coord'); if (cco) cco.checked = S.coordOn !== false;
  var cpv = q('#chk_preview'); if (cpv) cpv.checked = S.previewOn !== false;
  var cum = q('#chk_undoMark'); if (cum) cum.checked = S.undoMark !== false;
  try { sfxApplySelect(); } catch (eSS) {}
  function sel(id, v) { var e = q(id); if (e) e.value = String(v); }
  sel('#sel_cores', S.cores); sel('#sel_hash', S.hashMB);
  if (S.variant) sel('#sel_variant', S.variant);
  if (S.weights) sel('#sel_weights', S.weights);
  if (S.candRange !== undefined && S.candRange !== null) sel('#sel_candRange', S.candRange);
  sel('#sel_multiPv', S.nbest || 3);
  var md = +S.maxDepth || 0;
  try { selSyncCustom(q('#sel_maxDepth'), md, function (x) { return String(x); }); } catch (e1) {}
  var imd = q('#inp_maxDepth'); if (imd) imd.value = md ? String(md) : '';
  var mn = +S.maxNodes || 0;
  try { selSyncCustom(q('#sel_maxNodes'), mn, function (x) { return (x / 1000000) + 'M'; }); } catch (e2) {}
  var imn = q('#inp_maxNodes'); if (imn) imn.value = mn ? String(+(mn / 1000000).toFixed(1)) : '';
}

// self-contained wiring for the embedded setup card: mutate S -> save (patch + merge)
function wireSetSetup() {
  var sc = setupCardEl();
  if (!sc) return;
  function q(sel) { return sc.querySelector(sel); }
  var segM = q('#seg_mode');
  if (segM) segM.onclick = function (e) {
    var b = e.target.closest('button'); if (!b) return;
    S.mode = b.getAttribute('data-mode');
    if (S.mode === 'endgame') { S.egLocked = false; S.egBase = null; }
    save(); syncSetSetup();
  };
  var segS = q('#seg_side');
  if (segS) segS.onclick = function (e) {
    var b = e.target.closest('button'); if (!b) return;
    var k = b.getAttribute('data-ai'); if (!k) return;
    var bOn = (k === 'b') ? !S.aiB : S.aiB;
    var wOn = (k === 'w') ? !S.aiW : S.aiW;
    setAiSides(bOn, wOn);
    if (S.mode !== 'pve') S.mode = 'pve';
    save(); syncSetSetup();
  };
  var nt = q('#num_turn');
  if (nt) nt.onchange = function () {
    var secs = Math.round((+nt.value || 2) * 1000) / 1000;
    secs = Math.max(0.2, Math.min(300, secs));
    S.turnMs = Math.round(secs * 1000);
    nt.value = String(secs);
    save();
  };
  var sr = q('#sel_rule');
  if (sr) sr.onchange = function () {
    S.rule = +sr.value;
    try { saveRuleGlobal(S.rule); } catch (eR) {}
    save();
  };
  var bt = q('#btn_bgThink');
  if (bt) bt.onclick = function () { S.bgThink = !S.bgThink; save(); syncSetSetup(); };
  var dtb = q('#btn_dynTime');
  if (dtb) dtb.onclick = function () { S.dynTime = (S.dynTime === false); save(); setPatchWrite(); syncSetSetup(); };
  var cr = q('#sel_cores');
  if (cr) cr.onchange = function () {
    S.cores = Math.max(MIN_THREADS, +cr.value | 0);
    try { enginePrefSet(S.cores, S.hashMB); } catch (e1) {}
    save();
  };
  var sh = q('#sel_hash');
  if (sh) sh.onchange = function () {
    S.hashMB = +sh.value;
    try { enginePrefSet(S.cores, S.hashMB); } catch (e2) {}
    save();
  };
  var sv = q('#sel_variant');
  if (sv) sv.onchange = function () { S.variant = sv.value || ''; try { variantPrefSet(S.variant); } catch (e3) {} save(); };
  var sw = q('#sel_weights');
  if (sw) sw.onchange = function () {
    if (sw.value !== 'nnue' && sw.value !== 'classic') return;
    S.weights = sw.value;
    try { weightsPrefSet(S.weights); } catch (e4) {}
    save();
  };
  var scr = q('#sel_candRange');
  if (scr) scr.onchange = function () { S.candRange = +scr.value; save(); };
  var mp = q('#sel_multiPv');
  if (mp) mp.onchange = function () { S.nbest = Math.max(1, Math.min(MAX_AN_POINTS, Math.round(+mp.value || 3))); save(); syncSetSetup(); };
  var sMd = q('#sel_maxDepth'), iMd = q('#inp_maxDepth');
  if (sMd) sMd.onchange = function () {
    S.maxDepth = +sMd.value | 0;
    if (iMd) iMd.value = S.maxDepth ? String(S.maxDepth) : '';
    save();
  };
  if (iMd) iMd.onchange = iMd.onblur = function () {
    var raw = String(iMd.value || '').trim(), v;
    if (raw === '' || raw === '0') v = 0;
    else {
      v = parseInt(raw, 10);
      if (!isFinite(v)) v = 72;
      if (v > 0 && v < 4) v = 4;
      if (v > 128) v = 128;
    }
    iMd.value = v ? String(v) : '';
    S.maxDepth = v;
    try { selSyncCustom(sMd, v, function (x) { return String(x); }); } catch (e5) {}
    save();
  };
  var sMn = q('#sel_maxNodes'), iMn = q('#inp_maxNodes');
  if (sMn) sMn.onchange = function () {
    S.maxNodes = +sMn.value | 0;
    if (iMn) iMn.value = S.maxNodes ? String(+(S.maxNodes / 1000000).toFixed(1)) : '';
    save();
  };
  if (iMn) iMn.onchange = iMn.onblur = function () {
    var raw = String(iMn.value || '').trim(), m;
    if (raw === '' || raw === '0') m = 0;
    else {
      m = parseFloat(raw);
      if (!isFinite(m) || m <= 0) m = 0.1;
      if (m > 4096) m = 4096;
      m = Math.round(m * 10) / 10;
    }
    iMn.value = m ? String(m) : '';
    S.maxNodes = Math.round(m * 1000000);
    try { selSyncCustom(sMn, S.maxNodes, function (x) { return (x / 1000000) + 'M'; }); } catch (e6) {}
    save();
  };
  var cn = q('#chk_num');
  if (cn) cn.onchange = function () { S.showNum = !!cn.checked; save(); };
  var cl = q('#chk_log');
  if (cl) cl.onchange = function () { S.logOn = !!cl.checked; save(); };
  var cc = q('#chk_code');
  if (cc) cc.onchange = function () { S.codeOn = !!cc.checked; save(); };
  var cco = q('#chk_coord');
  if (cco) cco.onchange = function () { S.coordOn = !!cco.checked; save(); };
  var cpv = q('#chk_preview');
  if (cpv) cpv.onchange = function () { S.previewOn = !!cpv.checked; save(); };
  var cum = q('#chk_undoMark');
  if (cum) cum.onchange = function () { S.undoMark = !!cum.checked; save(); };
    var css2 = q('#chk_stoneSound');
  if (css2) css2.onchange = function () { S.stoneSound = css2.checked ? 'place' : 'off'; save(); sfxApplySelect(); };
  try { sfxApplySelect(); } catch (eSS) {}
}

function applyRvaSetMode() {
  var setup = document.getElementById('setPane') || document.querySelector('.card[data-id="setup"]');
  if (setup) {
    var gs = setup.querySelector('.sec[data-sec="game"]');
    if (gs) gs.style.display = 'none';
  }
  try { document.title = 'Meter Gomoku Review - Settings'; } catch (e) {}
}

function bootSet() {
  document.body.classList.add('setwin');
  document.title = 'Meter Gomoku - Settings';
  grab();                       // els table - the setup card wiring goes through it too
  if (!G.board) G.board = newBoard();   // applyTheme() -> paint() needs a board even here
  try {
    var st = JSON.parse(localStorage.getItem(settingsKey()) || 'null');
    if (st && typeof st === 'object') {
      for (var k in st) if (st[k] !== undefined) S[k] = st[k];
    }
  } catch (e0) {}
  document.body.setAttribute('data-theme', themeKey());
  try { applyColorVars(S.cssVars); } catch (e1) {}

  applyFontVars();
  buildSetPane();
  wireSetPane();
  try { applyFontPrefs(); } catch (eFontSet) {}
  try { spfLoadLocalFonts(); } catch (eFontList) {}
  try { buildSelects(); } catch (eS0) {}   // fill the engine selects (no host relay here)
  try { wireColors(); } catch (e3) {}
  // from now on every "save" in this page is the narrow patch + owned-field merge
  save = function () { setPatchWrite(); };
  try {
    var pt = JSON.parse(localStorage.getItem(SETKEY) || 'null');
    if (pt) setPatchApply(pt, true);
  } catch (e2) {}
  // the palette migration must run AFTER the boot patch is applied, otherwise the stale patch
  // would write the old (harsher) colours straight back over it
  try { cpMigrateThemes(); } catch (eMig2) {}
  // 2026-10-31 (user): background pondering is OFF by default - it keeps the engine busy while
  // the human thinks, and a real ask that arrives meanwhile gets queued behind it. The flag is
  // applied once so a user who explicitly turns it on in Settings keeps that choice.
  if (!migFlag('bgThinkOffDefault')) { S.bgThink = false; try { setPatchWrite(); } catch (eBT0) {} }
  // 2026-10-31 (user): realistic stones are the default look. Applied once, so a user who picks
  // flat or jade afterwards keeps that choice. (The jade set stays available in the same row.)
  if (!migFlag('stoneRealDefault')) {
    try {
      var uf = fontCfg(); uf.stone = 'real'; S.uiFont = uf;
      applyFontVars();
      setPatchWrite();
    } catch (eJS) {}
  }
  try { applyLang(); } catch (e4) {}
  syncSetLabels();
  syncSetKeys();
  syncSetSetup();
  if (RVA_MODE) { try { applyRvaSetMode(); } catch (eRvaSet) {} }
    // before the main window finished booting (mode / AI sides / card visibility can be one
  // step stale). Broadcasting it made the main window jump back to pve a second after launch
  // (and could re-show cards the first-run migration had just hidden). The main window is
  // the master for play state: it pushes mainSync whenever it saves, so only real user edits
  // in this window should ever be broadcast - never the boot snapshot.
  if (HOST) {
    try {
      window.chrome.webview.addEventListener('message', function (ev) {
        var m = ev.data; if (!m || !m.type) return;
        if (m.type === 'setSync') { try { setPatchApply(m.patch || null, true); } catch (eS1) {} return; }
        if (m.type === 'mainSync') {    // the main window changed something: follow it
          try { setPatchApply(m.patch || null, true); } catch (eS2) {} return;
        }
        if (m.type === 'host') {          // engine handshake: fills the threads/hash option lists
          G.host = { cpu: m.cpu || 4, threadsDefault: m.threadsDefault || 2, threadsMax: m.threadsMax || 3,
                     memMB: m.memMB || 0, native: !!m.native,
                     userThreads: m.userThreads | 0, userHashMB: m.userHashMB | 0,
                     physCores: m.physCores || 0, memAvailMB: m.memAvailMB || 0,
                     cpuName: m.cpuName || '', variant: m.variant || '' };
          if (typeof m.avx2 === 'boolean') {
            G.host.sse = !!m.sse; G.host.avx2 = !!m.avx2; G.host.avx512 = !!m.avx512;
            G.host.avx512vnni = !!m.avx512vnni; G.host.avxvnni = !!m.avxvnni;
          }
          G.host.variantBench = m.variantBench || '';
          try { buildSelects(); } catch (eH1) {}
          try { syncSetSetup(); } catch (eH2) {}
          return;
        }
        if (m.type === 'sysInfo') { G.sysInfo = m; try { renderSysInfo(); } catch (eH3) {} return; }
        if (m.type === 'sysMem') {
          if (G.sysInfo) {
            G.sysInfo.memTotalMB = m.memTotalMB | 0;
            G.sysInfo.memAvailMB = m.memAvailMB | 0;
            G.sysInfo.memLoad = m.memLoad | 0;
          }
          try { renderSysInfo(); renderHashInfo(); } catch (eH4) {}
          return;
        }
      });
                  try { var b = document.querySelector('#boot'); if (b && b.parentNode) b.parentNode.removeChild(b); } catch (e5) {}
      window.chrome.webview.postMessage({ type: 'ready', theme: themeKey(), bg: pageBgHex(), lang: S.lang });
    } catch (eH) {}
  }
}

function toggleLangNow() {
  S.lang = (S.lang === 'zh') ? 'en' : 'zh';
  save();
  applyLang();
  if (SET_MODE) { syncSetLabels(); syncSetKeys(); try { syncSetSetup(); } catch (eL1) {} return; }
  // Button labels change width with the language, so the key row (and the floor) moved.
  try { minWinInvalidate(); } catch (eL2) {}
  refreshUI();
}

function cardOrderBySelect(id) {
  var card = document.querySelector('.card[data-id="' + id + '"]');
  if (!card || card.hidden || !card.parentNode) return;
  // In link mode cards opened from Settings land in the left dock as well; in a narrow window
  // they join the single (remembered) side so the board stays usable.
  var target = card.parentNode;
  if (linkSessionOn() && els.dockL) target = els.dockL;
  else if (isCompactLayout() && els.dockL) target = dockBySide(LAY_SIDE);
  target.appendChild(card);
}

function syncPinKeys() {
  [].forEach.call(document.querySelectorAll('.card'), function (c) {
    var pk = c.querySelector('.card-h .pinkey');
    if (pk) pinKeySync(pk, c.getAttribute('data-id'));
  });
}


function pinKeySync(pk, id) {
  if (!pk) return;
  if (CARD_PIN[id]) {
    pk.textContent = '\u2715';
    pk.title = T('pinCloseTtl');
  } else {
    pk.textContent = T('pinFix');
    pk.title = T('pinFixTtl');
  }
}
function wireCards() {

  if (els.btn_set) {
    els.btn_set.onclick = function (e) { e.stopPropagation(); openSettingsWindow(); };
  }
  if (els.btn_settings) {
    els.btn_settings.onclick = function (e) { e.stopPropagation(); openSettingsWindow(); };
  }
}

function anaTierOf(i) { return Math.min(ANA_PAL.length - 1, i); }
function pvText(line) {
  if (!line || !line.length) return '';
  return line.slice(1, 9).map(function (p) { return coordName(p[0], p[1]); }).join(' ');
}

function anaMark(btn) {
  [els.btn_an_bal, els.btn_an_defend].forEach(function (b) {
    if (b) b.classList.toggle('on', !!btn && b === btn);
  });
  anaCalcUI();
}

// The card key mirrors the board key: it is a toggle for the continuous live analysis, so its
// label and on-state follow LIVE_AN only (never the old one-shot calc state).
function anaCalcUI() {
  if (!els.btn_an_calc) return;
  var liveOn = !!(typeof LIVE_AN !== 'undefined' && LIVE_AN && LIVE_AN.on);
  var ban = aiVsAi();
  els.btn_an_calc.disabled = ban;
  els.btn_an_calc.title = ban ? T('liveAnaBan') : '';
  els.btn_an_calc.classList.toggle('on', liveOn);
  els.btn_an_calc.textContent = liveOn ? T('liveAnaStop') : T('anCalc');
  if (els.btn_an_defend) {
    var busy = !!G.ana.busy;
    els.btn_an_defend.textContent = (busy && G.ana.kind === 'defend') ? T('anStopScan') : T('anDefend');
  }
}

var ANA_DIRS = [[1, 0], [0, 1], [1, 1], [1, -1]];
function anaLineScore(cnt, open) {
  if (cnt >= 5) return 100000;
  if (cnt === 4) return open >= 2 ? 10000 : (open === 1 ? 1200 : 0);
  if (cnt === 3) return open >= 2 ? 1500 : (open === 1 ? 150 : 0);
  if (cnt === 2) return open >= 2 ? 120 : (open === 1 ? 20 : 0);
  return open >= 2 ? 15 : (open === 1 ? 3 : 0);
}

function cellLines(board, x, y, c) {
  var SZ = board.length, out = [];
  for (var d = 0; d < 4; d++) {
    var dx = ANA_DIRS[d][0], dy = ANA_DIRS[d][1], cnt = 1, open = 0;
    for (var s = -1; s <= 1; s += 2) {
      var i = 1;
      for (;;) {
        var px = x + dx * i * s, py = y + dy * i * s;
        if (px < 0 || py < 0 || px >= SZ || py >= SZ) break;
        var v = board[py][px];
        if (v === c) { cnt++; i++; continue; }
        if (v === 0) open++;
        break;
      }
    }
    out.push({ cnt: cnt, open: open });
  }
  return out;
}
// Analysis messages go to the engine dashboard log: the card's own text box is gone, so this is
// the only sink. Progress lines that tick faster than a couple of seconds (live analysis, the
// defence scan) pass quietLog so they never flood the 60-line log.
function renderAna(msg, quietLog) {
  if (!msg || quietLog) return;
  engMsgAdd(msg);
}

function anaReset() {
  G.ana.gen++;
  balAbort();
  anaLiveStop();
  defLiveStop();
  G.ana.defCells = null;
  PV_HOVER = null;
  PV_PREVIEW = null;
  setPvLine([]);
  if (G.ana.defTimer) { clearTimeout(G.ana.defTimer); G.ana.defTimer = null; }
  G.ana.defWinUntil = 0; G.ana.defRefining = false;
  if (G.ana.deferTmr) { clearTimeout(G.ana.deferTmr); G.ana.deferTmr = null; }
  G.ana.busy = false; G.ana.kind = '';
  G.ana.marks = []; G.ana.rows = [];
  G.ana.autoDefend = false;
  rtClear();
  anaMark(null);
  renderAna(T('anIdle'), true);
}

var ANA_LIVE = { handle: null };
function anaLiveStop() {
  if (ANA_LIVE.handle) { try { ANA_LIVE.handle.stop(); } catch (e) {} ANA_LIVE.handle = null; }
}
