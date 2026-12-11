// ---- global font preferences ----------------------------------------------------------------
var FONT_LEVEL_PX = { small: 12.5, normal: 13.5, large: 14.8 };
var FONT_NUM_SCALE = { small: 0.38, normal: 0.43, large: 0.50 };
var FONT_UI_DEFAULT = '"Source Han Sans SC","Source Han Sans CN","Noto Sans SC","思源黑体","PingFang SC","Hiragino Sans GB","Microsoft YaHei",system-ui,-apple-system,"Segoe UI",sans-serif';
var FONT_NUM_DEFAULT = '"Source Han Serif SC","Noto Serif SC","Noto Serif CJK SC","思源宋体","SimSun",serif';
var FONT_WEIGHTS = [300, 400, 500, 700, 900];
var FONT_WEIGHT_DEFAULT = 400;
var FONT_NUM_WEIGHT_DEFAULT = 700;   var STONE_STYLE_DEFAULT = 'real';
function stoneStyleOf(v) {
  return (v === 'flat' || v === 'jade' || v === 'real') ? v : STONE_STYLE_DEFAULT;
}

function fontWeightNum(v, dflt) {
  var n = Math.round(+v);
    if (n === 600) return 700;
  return (FONT_WEIGHTS.indexOf(n) >= 0) ? n : dflt;
}
function cleanFontName(v) {
  return String(v || '').replace(/[\\"']/g, '').trim();
}
function normalizeFontCfg(o) {
  var f = (o && typeof o === 'object') ? o : {};
  var size = (f.size === 'small' || f.size === 'large') ? f.size : 'normal';
  var numSize = (f.numSize === 'small' || f.numSize === 'large') ? f.numSize : 'normal';
  return {
    size: size,
    ui: cleanFontName(f.ui),
    uiWeight: fontWeightNum(f.uiWeight, FONT_WEIGHT_DEFAULT),
    uiItalic: !!f.uiItalic,
    log: cleanFontName(f.log),
    logWeight: fontWeightNum(f.logWeight, FONT_WEIGHT_DEFAULT),
    logItalic: !!f.logItalic,
    num: cleanFontName(f.num),
    numSize: numSize,
    numWeight: fontWeightNum(f.numWeight, FONT_NUM_WEIGHT_DEFAULT),
    numItalic: !!f.numItalic,
    stone: stoneStyleOf(f.stone)
  };
}
function fontCfg() {
  return normalizeFontCfg(S && S.uiFont);
}
function fontFamilyCss(name, fallback) {
  var n = cleanFontName(name);
  if (!n) return fallback;
  return '"' + n + '", ' + fallback;
}
function fontRootPx() {
  var f = fontCfg();
  return FONT_LEVEL_PX[f.size] || FONT_LEVEL_PX.normal;
}
function applyFontVars() {
  var f = fontCfg();
  document.documentElement.style.fontSize = (FONT_LEVEL_PX[f.size] || FONT_LEVEL_PX.normal) + 'px';
  var uiFam = fontFamilyCss(f.ui, FONT_UI_DEFAULT);
          var logFam = f.log ? fontFamilyCss(f.log, FONT_UI_DEFAULT) : uiFam;
  var bs = document.body.style;
  bs.setProperty('--font', uiFam);
  bs.setProperty('--fontweight', String(f.uiWeight));
  bs.setProperty('--fontstyle', f.uiItalic ? 'italic' : 'normal');
  bs.setProperty('--logfont', logFam);
  bs.setProperty('--logweight', String(f.logWeight));
  bs.setProperty('--logstyle', f.logItalic ? 'italic' : 'normal');
  NUM_FONT = fontFamilyCss(f.num, FONT_NUM_DEFAULT);
  NUM_SCALE = FONT_NUM_SCALE[f.numSize] || FONT_NUM_SCALE.normal;
  NUM_WEIGHT = f.numWeight;
  NUM_ITALIC = !!f.numItalic;
  STONE_STYLE = stoneStyleOf(f.stone);
  // Font metrics move the key row, so the cached window floor has to be measured again.
  try { minWinInvalidate(); } catch (eFI) {}
}
var __hdrH = -1;
function syncAppHeaderVar() {
  try {
    var h = document.getElementById('hdr');
    if (!h) return;
    var v = Math.round(h.getBoundingClientRect().height);
    if (!(v > 0) || v === __hdrH) return;
    __hdrH = v;
    document.documentElement.style.setProperty('--appHdrH', v + 'px');
  } catch (eH) {}
}
var __fitKey = '';
function fitFont() {
  // Nothing here depends on the window size. The key makes the call a no-op unless the font
  // preference really changed - it used to restyle the whole document on every resize tick.
  var px = fontRootPx();
  var cfg = fontCfg();
  var key = px + '|' + (cfg ? [cfg.ui, cfg.uiWeight, cfg.uiItalic, cfg.log, cfg.logWeight,
                               cfg.logItalic, cfg.num, cfg.numSize, cfg.numWeight].join(',') : '');
  if (key === __fitKey) { syncAppHeaderVar(); return; }
  __fitKey = key;
  document.documentElement.style.fontSize = px + 'px';
  syncAppHeaderVar();
  try { applyFontVars(); } catch (eFF) {}
}
function applyFontPrefs() {
  applyFontVars();
  try { if (!SET_MODE && G.board && els.board) paint(); } catch (eF1) {}
  try { if (!SET_MODE) drawCurve(); } catch (eF2) {}
  try { if (!SET_MODE && typeof lkPaintBoard === 'function' && LK && LK.canvas) lkPaintBoard(); } catch (eF4) {}
  try { syncFontPane(); } catch (eF3) {}
}
function fontPrefSet(patch) {
  var f = fontCfg();
  for (var k in patch) if (patch.hasOwnProperty(k)) f[k] = patch[k];
  S.uiFont = f;
  try { save(); } catch (eFS) {}
  applyFontPrefs();
}

function linkSessionOn() { return !!(G && G.linkOn); }
function settingsKey() { return 'gbcalc.settings.v1'; }

function saveRuleGlobal(r) {
  try { localStorage.setItem('gbcalc.rule.v1', String(+r)); } catch (e) {}
}
function loadRuleGlobal() {
  try {
    var v = parseInt(localStorage.getItem('gbcalc.rule.v1'), 10);
    return (v === 0 || v === 1 || v === 2) ? v : null;
  } catch (e) { return null; }
}

// cores/hashMB no longer take part in the two-save cross copy: they are owned by the dedicated
// engine key, and copying them between the two S objects was the propagation path.

var MIG_KEY = 'gbcalc.mig.v1';
function migFlag(name) {
  var o = null;
  try { o = JSON.parse(localStorage.getItem(MIG_KEY) || '{}'); } catch (e) { o = null; }
  if (!o || typeof o !== 'object') o = {};
  if (o[name]) return true;
  o[name] = 1;
  try { localStorage.setItem(MIG_KEY, JSON.stringify(o)); } catch (e) {}
  return false;
}

function save() {
  if (LINK_MODE) {
    try {
      var _bs = window.GB_S;
      if (_bs) {
        if (typeof _bs.bgThink === 'boolean') S.bgThink = _bs.bgThink;
        if (_bs.turnMs >= 200 && _bs.turnMs <= 300000) S.turnMs = _bs.turnMs;
      }
    } catch (eS) {}
  }
  // Align the engine fields with the dedicated key before any window writes a save, so a stale
  // window can never write an old cores/hashMB again.
  enginePrefApplyToS();
  prefsSyncFromS();
  // The link window NEVER writes the big snapshot itself: it posts its patch, the host
  // relays it as setSync and the MAIN window applies + persists it (single authority).
  // This keeps the main window's stored state untouched by a link session.
  if (LINK_MODE && HOST) {
    try {
      var pLK = setPatchNow();
      // the link window only follows the main window's look; it never owns it. Sending the
      // resolved light/dark key back would overwrite a custom / preset theme in the main window.
      ['theme', 'customBase', 'cssVars', 'boardColor', 'pageBgColor', 'customColors'].forEach(function (f) {
        delete pLK[f];
      });
      var jLK = JSON.stringify(pLK);
      if (jLK !== __linkPatchLast) { __linkPatchLast = jLK; tellHost({ type: 'settingsPatch', patch: jLK }); }
    } catch (eLK) {}
    return;
  }
  try {
    var k = settingsKey();
    localStorage.setItem(k, JSON.stringify(S));
    // the main window is the master for play state: let the settings window follow it
    if (HOST && !SET_MODE && !LINK_MODE && !RV_MODE && !VIS_MODE) {
      var pMS = setPatchNow();
      var jMS = JSON.stringify(pMS);
      if (jMS !== __mainPatchLast) {
        __mainPatchLast = jMS;
        try { tellHost({ type: 'mainSync', patch: jMS }); } catch (eMS) {}
      }
    }
    // (the old settings.v1 <-> link.v1 look-key mirror is gone: the patch channel owns sync)
  } catch (e) {}
}

var LINK_CFG_LAST = null;
function setLinkMode(on) {
  if (!!G.linkOn === !!on) return;

  G.linkOn = !!on;
  document.body.classList.toggle('linkOn', !!on);
  try { localStorage.setItem('gbcalc.link.active', on ? '1' : '0'); } catch (e) {}

  LINK_EVAL_BUSY = false; LINK_EVAL_PENDING = ''; LINK_EVAL_LASTFP = ''; LINK_HAS_FRAME = false;

  if (on) {
    try { tellHost({ type: 'linkCfgSync', rule: +S.rule }); } catch (eLC) {}
  }
}

function linkIngest(o) {
  var tmp = [];
  (o.black || []).forEach(function (p) { if (p) tmp.push({ x: p.x, y: p.y, c: 1 }); });
  (o.white || []).forEach(function (p) { if (p) tmp.push({ x: p.x, y: p.y, c: 2 }); });
  if (!tmp.length) return false;
  var blacks = tmp.filter(function (p) { return p.c === 1; });
  var whites = tmp.filter(function (p) { return p.c === 2; });
  var mv = [], bi = 0, wi = 0;
  for (var i = 0; i < tmp.length; i++) {
    var takeB = (i % 2 === 0);
    var p = takeB ? blacks[bi++] : whites[wi++];
    if (!p) p = takeB ? whites[wi++] : blacks[bi++];
    if (!p) break;
    mv.push([p.x, p.y, p.c]);
  }

  if (S.mode !== 'pve') {
    S.mode = 'pve';
    [].forEach.call(els.seg_mode.querySelectorAll('button'), function (x) {
      x.classList.toggle('on', x.getAttribute('data-mode') === 'pve');
    });
    G.heat = []; G.nums = [];
    ++gAiGen;
    save();
  }
  openRecord({ moves: mv, src: 'link', rule: S.rule, first: 'b' });
  refreshUI(); paint();
  return true;
}

window.addEventListener('wheel', function (e) { if (e.ctrlKey) e.preventDefault(); }, { passive: false });

// Wheel over a card: an inner scroller (engine log, code textarea, PV list) eats the wheel and,
// once it reaches its end, the card dock behind it would not move - the page looked frozen while
// the pointer happened to be over the card. Pass the leftover delta up to the dock instead.
(function wheelChain() {
  function innerScroller(el) {
    for (var n = el; n && n !== document.body; n = n.parentElement) {
      if (n.nodeType !== 1) break;
      var st = getComputedStyle(n);
      if (!/(auto|scroll)/.test(st.overflowY)) continue;
      if (n.scrollHeight - n.clientHeight > 1) return n;
    }
    return null;
  }
  document.addEventListener('wheel', function (e) {
    if (e.defaultPrevented || e.ctrlKey || e.altKey || e.shiftKey) return;
    var t = e.target;
    if (!t || t.nodeType !== 1) return;
    var sc = innerScroller(t);
    if (!sc) return;
    var d = e.deltaY;
    if (!d) return;
    var atTop = sc.scrollTop <= 0;
    var atBot = sc.scrollTop + sc.clientHeight >= sc.scrollHeight - 1;
    if (d < 0 ? !atTop : !atBot) return;          // the inner scroller can still move
    var dock = sc.parentElement;
    while (dock && dock !== document.body && !(dock.classList && dock.classList.contains('dock')))
      dock = dock.parentElement;
    if (!dock || dock === sc || dock === document.body) return;
    if (dock.scrollHeight - dock.clientHeight <= 1) return;
    e.preventDefault();
    dock.scrollTop += d;
  }, { passive: false });
})();
window.addEventListener('keydown', function (e) {
  if (e.ctrlKey && (e.key === '+' || e.key === '-' || e.key === '=' || e.key === '0')) e.preventDefault();
}, false);

var GB_UNDO = { stack: [], arm: null, timer: 0, slow: 0, mute: false, limit: 80 };
function gbUndoEditable(t) {
  return !!(t && (/^(INPUT|TEXTAREA|SELECT)$/.test(String(t.tagName || '').toUpperCase()) || t.isContentEditable));
}
function gbUndoSnap() {
  var st = {
    moves: (G.moves || []).map(function (m) { return [m.x, m.y, m.c]; }),
    redo: (G.redo || []).map(function (ch) {
      return (ch || []).map(function (m) { return [m.x, m.y, m.c]; });
    }),
    rule: S.rule,
    review: G.review ? { kind: G.review.kind, k: G.review.k } : null,
    batch: {
      hist: !!BATCH.hist, trainerOnly: !!BATCH.trainerOnly,
      items: BATCH.items.map(function (it) {
        var o = {};
        Object.keys(it).forEach(function (k) { if (k !== '_mv') o[k] = it[k]; });
        return o;
      }),
      groups: (BATCH.groups || []).slice(),
      fileOpen: Object.assign({}, BATCH.fileOpen),
      penOn: !!BATCH.penOn, penGrp: BATCH.penGrp || '', curGrp: BATCH.curGrp || '',
      sel: Object.assign({}, BATCH.sel),
      histItems: (BATCH.histItems || []).map(function (h) { return Object.assign({}, h); }),
      histSel: Object.assign({}, BATCH.histSel)
    },
    disp: {
      showNum: S.showNum, coordOn: S.coordOn, anaData: S.anaData, rvNum: S.rvNum,
      stoneSound: S.stoneSound, theme: S.theme, lang: S.lang
    }
  };
    var key = JSON.stringify({
    mv: st.moves, rd: st.redo, rule: st.rule, rv: st.review,
    hist: st.batch.hist, tr: st.batch.trainerOnly,
    items: st.batch.items.map(function (x) {
      return [x.id, x.name, x.code, x.rule, x._grp, x._group, x._file, x._histFile, x.created];
    }),
    groups: st.batch.groups, fileOpen: st.batch.fileOpen,
    penOn: st.batch.penOn, penGrp: st.batch.penGrp, curGrp: st.batch.curGrp, sel: st.batch.sel,
    histItems: st.batch.histItems.map(function (h) { return [h.date, h.name]; }),
    histSel: st.batch.histSel, disp: st.disp
  });
  return { state: st, key: key };
}
function gbUndoFlush() {
  if (GB_UNDO.mute || !GB_UNDO.arm) return;
  clearTimeout(GB_UNDO.timer); clearTimeout(GB_UNDO.slow);
  var a = GB_UNDO.arm; GB_UNDO.arm = null;
  var now = gbUndoSnap();
  if (now.key === a.key) return;
  var top = GB_UNDO.stack[GB_UNDO.stack.length - 1];
  if (top && top.key === a.key) return;
  GB_UNDO.stack.push({ key: a.key, state: a.state, at: Date.now() });
  if (GB_UNDO.stack.length > GB_UNDO.limit) GB_UNDO.stack.shift();
}
function gbUndoArm(e) {
  if (GB_UNDO.mute || LINK_MODE) return;
  var t = e.target;
  if (gbUndoEditable(t) && e.type !== 'change') return;    if (e.type === 'keydown') {
    var k = String(e.key || '').toLowerCase();
    if ((e.ctrlKey || e.metaKey) && k === 'z') return;
    if (k === 'shift' || k === 'control' || k === 'alt' || k === 'meta') return;
  }
  gbUndoFlush();
  GB_UNDO.arm = gbUndoSnap();
  GB_UNDO.timer = setTimeout(gbUndoFlush, 180);
  GB_UNDO.slow = setTimeout(gbUndoFlush, 1100);
}
function gbUndoBoard(st) {
  G.moves = st.moves.map(function (m) { return { x: +m[0], y: +m[1], c: +m[2] }; });
  G.redo = st.redo.map(function (ch) {
    return ch.map(function (m) { return { x: +m[0], y: +m[1], c: +m[2] }; });
  });
  G.board = newBoard();
  G.moves.forEach(function (m) { if (!G.board[m.y] || !G.board[m.y][m.x]) G.board[m.y][m.x] = m.c; });
  G.over = false; G.curve = []; G.heat = []; G.nums = []; G.navMark = null;
  recomputeOver(); anaReset(); liveAnaBoardChanged(); persistGame(); paint(); refreshUI();
}
function gbUndoBatchMode(on) {
  var q = function (id) { return rvaEl(id); };
  var src = q('rvaBatchP') && q('rvaBatchP').querySelector('.bp-src');
  if (src) src.classList.toggle('hist', !!on);
  var ttl = q('bpTtl'), acts = q('bpActs'), norm = q('bpNormActs'), histB = q('bpHistBtn');
  var foot = q('bpFoot'), dateBar = q('bpDateBar');
  if (ttl) ttl.textContent = on ? rvaT('bpHistory') : rvaT('bpImport');
  if (acts) acts.hidden = !on;
  if (norm) norm.hidden = !!on;
  if (histB) histB.textContent = on ? rvaT('bpBack') : rvaT('bpHistory');
  if (dateBar) dateBar.hidden = !on;
  if (foot) foot.hidden = !!on;
  var nb = q('bpNewGrp'), pb = q('bpPenBtn');
  if (nb) nb.hidden = !!on;
  if (pb) pb.hidden = !!on;
}
function gbUndoBatch(b) {
  BATCH.items = b.items.map(function (o) {
    var it = {};
    Object.keys(o).forEach(function (k) { it[k] = o[k]; });
    it._mv = [];
    try { it._mv = parseCode(it.code) || []; } catch (eP) {}
    return it;
  });
  BATCH.groups = b.groups.slice();
  BATCH.fileOpen = Object.assign({}, b.fileOpen);
  BATCH.penOn = !!b.penOn; BATCH.penGrp = b.penGrp || ''; BATCH.curGrp = b.curGrp || '';
  BATCH.sel = Object.assign({}, b.sel);
  BATCH.histItems = b.histItems.map(function (x) { return Object.assign({}, x); });
  BATCH.histSel = Object.assign({}, b.histSel);
  BATCH.trainerOnly = !!b.trainerOnly;
  BATCH.hist = !!b.hist;
  gbUndoBatchMode(BATCH.hist);
  batchSave();
  if (BATCH.hist) batchRenderHist(); else batchRender();
  batchStartBtn();
}
function gbUndoDisp(d) {
  S.showNum = !!d.showNum;
  S.coordOn = d.coordOn !== false;
  S.anaData = d.anaData !== false;
  S.rvNum = !!d.rvNum;
  S.stoneSound = d.stoneSound === 'off' ? 'off' : 'place';
  if (d.theme) S.theme = d.theme;
  if (d.lang && I18N[d.lang]) S.lang = d.lang;
  if (els.chk_coord) els.chk_coord.checked = S.coordOn !== false;
  var cs = rvaEl('chk_stoneSound'); if (cs) cs.checked = S.stoneSound !== 'off';
  try { save(); } catch (eS) {}
  try { sfxApplySelect(); applyTheme(); applyLang(); syncRvNumBtn(); paint(); } catch (eA) {}
}
function gbUndoNow() {
  gbUndoFlush();
  var e = GB_UNDO.stack.pop();
  if (!e) { try { toast(T('undoNone')); } catch (eN) {} return; }
  GB_UNDO.mute = true;
  try {
    var st = e.state;
    if (!VIS_MODE && !LINK_MODE) gbUndoBoard(st);
    gbUndoBatch(st.batch);
    gbUndoDisp(st.disp);
    if (st.review && G.review && st.review.k != null && typeof rvGoTo === 'function') rvGoTo(st.review.k);
  } finally { GB_UNDO.mute = false; }
  try { toast(T('undoDone')); } catch (eD) {}
}
function gbUndoInit() {
  window.addEventListener('keydown', function (e) {
    if (!(e.ctrlKey || e.metaKey) || e.altKey || e.shiftKey) return;
    if (String(e.key || '').toLowerCase() !== 'z') return;
    if (gbUndoEditable(e.target)) return;
    if (VIS_MODE && VIS.edit) return;       if (!GB_UNDO.stack.length) gbUndoFlush();
        if (!GB_UNDO.stack.length) return;
    e.preventDefault(); e.stopImmediatePropagation();
    gbUndoNow();
  }, true);
  ['pointerdown', 'keydown', 'change', 'drop', 'contextmenu'].forEach(function (type) {
    window.addEventListener(type, gbUndoArm, true);
  });
}
try { gbUndoInit(); } catch (eU) {}

fitFont();

try {
  window.__gbProbe = {
    ver: function () { try { return APP_VERSION; } catch (e) { return "?"; } },
    snap: function () {
      return { cores: S.cores, hashMB: S.hashMB, turnMs: S.turnMs,
               aiB: !!S.aiB, aiW: !!S.aiW, mode: S.mode, paused: !!S.paused,
               busy: !!G.busy, moves: (G.moves || []).length, over: !!G.over };
    },
    setAi: function (b, w) {
      setAiSides(!!b, !!w); S.mode = "pve"; S.paused = false;
      save(); try { refreshUI(); } catch (e) {} return this.snap();
    },
    drop: function (x, y) { return place(x, y, false); },
    think: function () { try { aiMove(); } catch (e) {} return true; }
  };
} catch (e) {}

var GB_BOOT = SET_MODE ? bootSet
  : (LINK_MODE ? bootLink : (VIS_MODE ? bootVis
    : (RVA_MODE ? bootReviewAnalyze : (RVC_MODE ? bootRvc : (RV_MODE ? bootReview : boot)))));
if (document.readyState === 'loading') {
  document.addEventListener('DOMContentLoaded', function () { GB_BOOT(); if (!SET_MODE) sfxWarmSoon(); });
} else {
  GB_BOOT();
  if (!SET_MODE) sfxWarmSoon();
}

// Cross-window state: the settings WebView writes gbcalc.setwin.v1, this page applies it. The
// storage event only fires in the *other* document, so there is no echo loop.
if (!SET_MODE) {
  window.addEventListener('storage', function (e) {
    if (!e || e.key !== SETKEY) return;
    try { setPatchApply(JSON.parse(e.newValue || 'null')); } catch (err) {}
  });
}

var LK = { frame: 'none', b: 0, w: 0, board: null, curve: [], canvas: null, curveCv: null,
            balMarks: null, balKind: 'bal1', best: null,
            detected: false };
var lkStOverride = 0;

function lkCfg() {
  try { return JSON.parse(localStorage.getItem('gbcalc.link.cfg') || '{}'); } catch (e) { return {}; }
}
function lkSaveCfg(c) { try { localStorage.setItem('gbcalc.link.cfg', JSON.stringify(c)); } catch (e) {} }
function lkSendCfg() {
  var c = lkCfg();
  tellHost({
    type: 'linkCfg',
    auto: !!c.auto, clicks: 1,
    aiB: c.aiB === true, aiW: c.aiW === true,
    rule: (c.rule >= 0 && c.rule <= 2) ? c.rule : 0,
    turnMs: (c.turnMs >= 200 && c.turnMs <= 300000) ? c.turnMs : 2000,
  });
}
function lkL(zh, en) { return (S.lang !== 'en') ? zh : en; }

function lkStatus() {
  var el = document.getElementById('lkStatus');
  if (!el) return;

  if (Date.now() - (lkStOverride || 0) < 3500) return;
  var t;
  if (LK.frame === 'locked')
    t = lkL('（黑：' + LK.b + '　白：' + LK.w + '）等待对方落子中……',
            '(Black: ' + LK.b + '  White: ' + LK.w + ') Waiting for opponent...');
  else if (LK.frame === 'pending')
    t = lkL('已框选 —— 点框上「识别」确认（或保持「自动 开」自动识别），成功后框变浅蓝绿',
            'Framed - click "Scan" (or keep "Auto" on); it turns teal on success');
  else

    t = lkL('请先点「框选棋盘」手动圈定对方棋盘 —— 框住后点框上的「识别」（或开「自动」自动找盘），成功框变浅蓝绿',
            'Click "Frame Board" first to select the opponent board manually - then click Scan on the frame (or turn Auto on); it turns teal once detected');
  el.textContent = t;
}

function lkFramedNow() { return LK.frame === 'locked'; }

function lkRemindFrame() {
  var el = document.getElementById('lkStatus');
  if (!el) return;
  el.innerHTML = '<b style="color:#e67e22">' + lkL(
    '还没锁定对方棋盘哦 —— 请先点「框选棋盘」手动圈定，再点框上的「识别」（或开「自动」自动找盘）；框变浅蓝绿后这些功能键才生效。',
    'Board not locked yet - click "Frame Board" to select it, then click "Scan" on the frame (or turn Auto on). These keys work once the frame turns teal.') + '</b>';
}

function linkBalanceSwap() {
  var st = document.getElementById('lkStatus');

  // Balance points work at any move number (also with auto-drop), so there is no move-count gate.
  try { if (window.GB_LINK_SWAPBAL) { window.GB_LINK_SWAPBAL(); return; } } catch (e) {}
  if (st) st.textContent = lkL(LK_BAL_TXT.none[0], LK_BAL_TXT.none[1]);
}

function linkBalanceEval() {
  var st = document.getElementById('lkStatus');

  try { if (window.GB_LINK_SWAPEVAL) { window.GB_LINK_SWAPEVAL(); return; } } catch (e) {}
  if (st) st.textContent = lkL(LK_BAL_TXT.none[0], LK_BAL_TXT.none[1]);
}

var LK_BAL_TXT = {
  swap:  ['引擎判定：此际应当换手（SWAP）——当前没有比换手更优的平衡点',
          'Engine says SWAP - no better balanced move than passing'],
  none:  ['引擎未返回平衡点（盘面可能已无可选点）', 'No balanced point returned by engine'],
  won:   ['盘面已有成五点 —— 必胜局面没有平衡可言', 'Board already has a five - no balance in a won position'],
  done1: ['平衡一手（最接近 0 分）：', 'Balanced move (closest to 0): '],
  done2: ['平衡两手：', 'Balanced pair: '],
  riffy: ['RIF 开局库评估完成 —— 以下为最平衡的 3 个点（黑≈0 / 白≈0）',
          'RIF openings evaluated - 3 most balanced points (B~0 / W~0)'],
  run:   ['平衡计算中（引擎官方平衡迭代）…', 'Balancing (engine official)...']
};

function lkSyncCount() {
  var el = document.getElementById('lkCount');
  if (!el) return;
  var n = LK.b + LK.w;
  el.textContent = lkL('共 ' + n + ' 子 · 黑 ' + LK.b + ' · 白 ' + LK.w + '',
                       'Total ' + n + ' / Black ' + LK.b + ' / White ' + LK.w + '');
}

function lkPaintBoard() {
  var cv = LK.canvas;
  if (!cv) return;
  var ctx = cv.getContext('2d');
  var cs = getComputedStyle(document.body);
  var css = function (k, dft) { var v = cs.getPropertyValue(k); return (v && v.trim()) || dft; };
  var W = cv.width, H = cv.height, N = 15;

  var R = { inner: 4 / 15, coord: 13 / 15, gap: 6 / 15, top: 8 / 15, bot: 22 / 15,
            font: 8 / 15, stone: 21 / 50, star: 2 / 15, line: 1 / 15 };
  var uw = 14 + 2 * R.coord + 2 * R.inner, uh = R.top + 14 + R.bot;
  var cell = Math.min(W / uw, H / uh);
  var ox = (W - cell * uw) / 2 + cell * (R.inner + R.coord);
  var oy = (H - cell * uh) / 2 + cell * R.top;
  var span = cell * 14, gapPx = cell * R.gap, r = cell * R.stone;
  ctx.setTransform(1, 0, 0, 1, 0, 0);
  ctx.clearRect(0, 0, W, H);
  ctx.fillStyle = css('--board', '#d9b878');
  ctx.fillRect(0, 0, W, H);

  ctx.strokeStyle = css('--line', '#24282c');
  // 2026-10-30: Link board grid lines at half the previous thickness; the frame keeps
  // its 2:1 ratio to the inner grid. Stone outlines below stay unchanged.
  var gridLw = Math.max(1, cell * R.line) * 0.5;
  ctx.lineWidth = gridLw;
  ctx.beginPath();
  for (var i = 0; i < N; i++) {
    var o = cell * i;
    ctx.moveTo(ox, oy + o); ctx.lineTo(ox + span, oy + o);
    ctx.moveTo(ox + o, oy); ctx.lineTo(ox + o, oy + span);
  }
  ctx.stroke();

  // Same as the main board: frame twice as thick as the inner lines.
  ctx.save();
  ctx.lineWidth = gridLw * 2;
  ctx.strokeRect(ox, oy, span, span);
  ctx.restore();

  ctx.fillStyle = css('--axis', '#3d4247');
  ctx.font = '400 ' + Math.max(6, cell * R.font) + 'px "Segoe UI",system-ui,sans-serif';
  ctx.textBaseline = 'middle';
  for (i = 0; i < N; i++) {
    var cy = oy + cell * i, cx = ox + cell * i, row = String(N - i);
    ctx.textAlign = 'right';  ctx.fillText(row, ox - gapPx, cy);
    ctx.textAlign = 'left';   ctx.fillText(row, ox + span + gapPx, cy);
    ctx.textAlign = 'center';
    ctx.fillText(String.fromCharCode(65 + i), cx, oy + span + gapPx + cell * (R.coord / 2));
  }

  ctx.fillStyle = css('--star', '#14171a');
  [3, 7, 11].forEach(function (sa) {
    [3, 7, 11].forEach(function (sb) {
      ctx.beginPath();
      ctx.arc(ox + sa * cell, oy + sb * cell, Math.max(1.2, cell * R.star), 0, Math.PI * 2);
      ctx.fill();
    });
  });

  var bd = LK.board;

  if (LK.best && LK.best.x >= 0 && LK.best.y >= 0) {
    var bpx = ox + LK.best.x * cell, bpy = oy + LK.best.y * cell, br2 = cell * 0.46;
    ctx.beginPath(); ctx.arc(bpx, bpy, br2, 0, Math.PI * 2);
    ctx.strokeStyle = 'rgba(47,216,255,.95)'; ctx.lineWidth = Math.max(2, cell * 0.09); ctx.stroke();
    ctx.beginPath(); ctx.arc(bpx, bpy, br2 * 0.8, 0, Math.PI * 2);
    ctx.strokeStyle = 'rgba(255,255,255,.55)'; ctx.lineWidth = 1; ctx.stroke();
  }

  var stoneN = 0;
  for (var y = 0; y < N; ++y) for (var x = 0; x < N; ++x) {
    var st = bd && bd[y] && bd[y][x];
    if (!st) continue;
    stoneN++;
    stoneDraw(ctx, ox + x * cell, oy + y * cell, r, st, Math.max(0.75, cell * R.line * 0.75),
              css('--blk', '#111111'), css('--blk-edge', '#e8ecf5'),
              css('--wht', '#fcfcfc'), css('--blk', '#111111'));
  }

  // The link board is rebuilt from recognition, so it has no move order: numbering it would
  // just count scan order. Off by default, opt in through LK.nums.
  if (LK.nums && bd) {
    var bn = 0, wn = 0;
    ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
    for (var y2 = 0; y2 < N; ++y2) for (var x2 = 0; x2 < N; ++x2) {
      var st3 = bd[y2] && bd[y2][x2];
      if (!st3) continue;
      var lnTxt = '';
      if (st3 === 1) { bn += 2; lnTxt = String(bn - 1); ctx.fillStyle = '#fff'; }
      else { wn += 2; lnTxt = String(wn); ctx.fillStyle = '#555'; }
      fitStoneNum(ctx, lnTxt, Math.max(6, cell * 0.42), r, NUM_WEIGHT);
      ctx.fillText(lnTxt, ox + x2 * cell, oy + y2 * cell);
    }
  }

  var detected = !!LK.detected || LK.frame === 'locked';
  var hint = !detected ? lkL('尚未识别到棋盘', 'No board detected yet')
           : (stoneN === 0 ? lkL('准备中…', 'Preparing…') : '');
  if (hint) {
    ctx.fillStyle = css('--sub', '#8a8a86');
    ctx.font = Math.max(10, cell * 0.85) + 'px "Segoe UI",system-ui,sans-serif';
    ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
    ctx.fillText(hint, ox + span / 2, oy + span / 2);
  }
}

function lkPaintCurve() {
  var cv = LK.curveCv;
  if (!cv) return;
  var ax = document.getElementById('lkCurveAxis'),
      scroll = document.getElementById('lkCurveScroll');
  if (!cv || !ax || !scroll) return;
  var dpr = window.devicePixelRatio || 1;
  var cs = getComputedStyle(document.body);
  var sub = (cs.getPropertyValue('--sub') || '#8a8a86').trim();
  var blk = (cs.getPropertyValue('--blk') || '#1b1916').trim();
  var bdc = (cs.getPropertyValue('--border') || '#c8c4b8').trim();
  var H = Math.round(scroll.clientHeight || 100);
  if (H < 80) H = 100;
  var padT = 6, padB = 16, y0 = padT, y1 = H - padB;
  var pts = LK.curve || [];
  var mx = 10;
  pts.forEach(function (p) { var v = Math.abs(p.b || 0); if (v > mx) mx = v; });
  var tier = 10;
  [10, 50, 150, 500, 1500].some(function (t) { tier = t; return mx <= t; });
  function yOf(v) {
    var t = (tier - v) / (2 * tier);
    return y0 + (y1 - y0) * Math.max(0, Math.min(1, t));
  }
  var steps = (tier <= 50) ? (tier / 5) : (tier / 4);
  var AXW = 34;

  ax.style.width = AXW + 'px'; ax.style.height = H + 'px';
  ax.width = Math.round(AXW * dpr); ax.height = Math.round(H * dpr);
  var ac = ax.getContext('2d');
  ac.setTransform(1, 0, 0, 1, 0, 0); ac.clearRect(0, 0, ax.width, ax.height);
  ac.scale(dpr, dpr);
  ac.font = '8px sans-serif'; ac.textBaseline = 'middle'; ac.textAlign = 'right';
  for (var g = -tier; g <= tier; g += steps) {
    var gy = yOf(g);
    ac.strokeStyle = (Math.abs(g) < 1e-9) ? sub : bdc;
    ac.lineWidth = (Math.abs(g) < 1e-9) ? 1.2 : 1;
    ac.beginPath(); ac.moveTo(AXW - 5, gy); ac.lineTo(AXW, gy); ac.stroke();
    ac.fillStyle = sub;
    ac.fillText((g > 0 ? '+' : '') + Math.round(g), AXW - 7, gy);
  }

  var availW = Math.max(140, scroll.clientWidth - 2);
  var stepX = 14, maxPly = 0;
  pts.forEach(function (p) { maxPly = Math.max(maxPly, p.i || 0); });
  var need = 12 + Math.max(0, maxPly) * stepX + 12;
  var w = Math.max(availW, need);
  cv.style.width = w + 'px'; cv.style.height = H + 'px';
  cv.width = Math.round(w * dpr); cv.height = Math.round(H * dpr);
  var ctx = cv.getContext('2d');
  ctx.setTransform(1, 0, 0, 1, 0, 0); ctx.clearRect(0, 0, cv.width, cv.height);
  ctx.scale(dpr, dpr);
  ctx.lineWidth = 1;
  for (var g2 = -tier; g2 <= tier; g2 += steps) {
    var gy2 = yOf(g2);
    ctx.strokeStyle = (Math.abs(g2) < 1e-9) ? sub : bdc;
    ctx.lineWidth = (Math.abs(g2) < 1e-9) ? 1.2 : 1;
    ctx.beginPath(); ctx.moveTo(0, gy2); ctx.lineTo(w, gy2); ctx.stroke();
  }
  if (pts.length) {
    ctx.strokeStyle = blk;
    ctx.lineWidth = Math.max(1.3, H * 0.03);
    ctx.beginPath();
    pts.forEach(function (p, idx) {
      var px = 4 + (w - 8) * (pts.length === 1 ? 0.5 : idx / (pts.length - 1));
      var py = yOf(Math.max(-tier, Math.min(tier, p.b || 0)));
      if (idx === 0) ctx.moveTo(px, py); else ctx.lineTo(px, py);
    });
    ctx.stroke();
  }
  ctx.fillStyle = sub;
  ctx.font = '8px sans-serif';
  ctx.textAlign = 'left'; ctx.textBaseline = 'bottom';
  ctx.fillText((S.lang !== 'en') ? ('第 ' + (pts.length ? pts[pts.length - 1].i : 0) + ' 手') : ('Ply ' + (pts.length ? pts[pts.length - 1].i : 0)), 4, H - 3);
}

function bootLink() {
  try {
    // legacy key of the old link persistence line - gone (single authority: settings.v1)
    try { localStorage.removeItem('gbcalc.settings.link.v1'); } catch (eLK) {}
    // the link window STARTS from the main window's current settings: look fields AND
    // every AI parameter (cores / hash / weights / turnMs / aiB / aiW / rule ...)
    var st = JSON.parse(localStorage.getItem('gbcalc.settings.v1') || '{}');
    for (var k in st) if (S.hasOwnProperty(k)) S[k] = st[k];
    var rgLk = loadRuleGlobal();
    if (rgLk != null) S.rule = rgLk;
  } catch (e) {}
  applyFontVars();
  try { applyColors(); } catch (eLC0) {}
  document.body.setAttribute('data-theme', themeKey());
  document.body.classList.add('link');
  document.title = lkL('Link', 'Link');

  function lkBrandHTML(){

    return '<i>Meter</i> Gomoku Link';
  }
  var lkBootBrand = document.querySelector('#boot .brand');
  if (lkBootBrand) lkBootBrand.innerHTML = lkBrandHTML();

  applyFontVars();
  grab();
  var pane = document.createElement('div');
  pane.id = 'linkPane';
  pane.innerHTML =
    '<div class="lk-body">' +
      '<div class="lk-panel">' +
        '<div id="lkFnBox">' +
        '<div class="lk-sec lk-fn">' +
          '<div class="seg s3" id="lk_rule">' +
            '<button data-rule="0">' + lkL('无禁手', 'Freestyle') + '</button>' +
            '<button data-rule="1">' + lkL('长连不赢', 'Overline') + '</button>' +
            '<button data-rule="2">' + lkL('有禁手', 'Renju') + '</button>' +
          '</div>' +
        '</div>' +
        '<div class="lk-sec lk-fn lk-btns lk-twoline">' +
          '<div class="lk-btns-row">' +
            '<button id="lk_select" class="btn">' + lkL('框选棋盘', 'Frame Board') + '</button>' +
            '<button id="lk_rcparam" class="btn" title="' +
            lkL('识别参数：把棋盘上方的按键区换成棋盘/棋子识别阈值（灰度/黑白偏差与占比、同步时间间隔），调节即时生效',
                'Recog params: swap the button area above the board for the board/stone recognition thresholds '
               + '(gray / black / white offsets and percents, interval); changes take effect live') +
            '">' + lkL('识别参数', 'Recog Params') + '</button>' +
          '</div>' +
          '<div class="lk-btns-row">' +
            '<button id="lk_real" class="btn lk-tgl" title="' +
            lkL('真实点击：鼠标会真的移到落点去按左键 —— 应对只认真实鼠标输入的程序（如 QQ 五子棋 等）。'
               + '打开期间会占用你的鼠标。',
                'Real click: the mouse really moves to the point and presses — for programs that only '
               + 'accept real mouse input (e.g. QQ Gomoku). It takes over your cursor while enabled.') +
            '">' + lkL('真实点击', 'Real Click') + '</button>' +
            '<button id="lk_auto" class="btn lk-tgl">' + lkL('自动落子', 'Auto Drop') + '</button>' +
            '<button id="lk_adcount" class="btn" title="' + lkL('落子次数：每个落点连点几下（1~3 循环）', 'Clicks per move (cycles 1-3)') + '">×1</button>' +
          '</div>' +
        '</div>' +
        '<div class="lk-sec lk-fn lk-side">' +
          '<div class="lk-ai-row">' +
            '<span class="ai-grp">' +
              '<button id="lk_black" data-ai="b" class="tglbtn"><span class="tgl-txt">' + lkL('AI执黑', 'AI Black') + '</span></button>' +
              '<button id="lk_white" data-ai="w" class="tglbtn"><span class="tgl-txt">' + lkL('AI执白', 'AI White') + '</span></button>' +
            '</span>' +
            '<span class="ai-grp">' +
              '<span class="ai-turn">' + lkL('思考时间', 'Think Time') + '</span>' +
              '<span class="numbox ainum"><input id="lk_turn" type="number" min="0.2" max="300" step="0.1" value="2"><span class="unit">s</span></span>' +
            '</span>' +
          '</div>' +
        '</div>' +
        '<div class="lk-sec lk-fn lk-btns">' +
          '<span class="dashed-group" id="lkSwGrp">' +
          '<span class="seg balseg lk-balseg" id="lkBalSeg">' +
          '<button id="lk_bal" class="segbtn" type="button">' + lkL('平衡点', 'Balance') + '</button>' +
          '<span class="seg-div" aria-hidden="true"></span>' +
          '<button id="lk_baln" class="segbtn seg-n" type="button">' + lkL('2 点', '2 pt') + '</button>' +
          '</span>' +
          '<button id="lk_eval" class="btn">' + lkL('交换评估', 'Swap Eval') + '</button>' +
          '<button id="lk_swxcancel" class="btn">' + lkL('取消', 'Cancel') + '</button>' +
          '</span>' +
        '</div>' +
        '</div>' +
        '<div class="lk-sec lk-fn lk-rcbox" id="lkRcBox" hidden></div>' +
        '<div class="lk-stats">' +
          '<div class="lk-stat"><span class="k">' + lkL('深度', 'Depth') + '</span><span class="v" id="lk_s_depth">-</span></div>' +
          '<div class="lk-stat"><span class="k">' + lkL('速度', 'Speed') + '</span><span class="v" id="lk_s_speed">-</span></div>' +
          '<div class="lk-stat"><span class="k">' + lkL('节点', 'Nodes') + '</span><span class="v" id="lk_s_nodes">-</span></div>' +
          '<div class="lk-stat"><span class="k">' + lkL('评估', 'Eval') + '</span><span class="v" id="lk_s_eval">-</span></div>' +
        '</div>' +
        '<div id="lkStatus" class="lk-status"></div>' +
      '</div>' +
      '<div class="lk-boardcol">' +
        '<div class="lk-count" id="lkCount"></div>' +
        '<canvas id="lkBoard" width="640" height="640"></canvas>' +
      '</div>' +
    '</div>' +
    '<div class="lk-drmask" id="lkSlotMask" hidden></div>' +
    '<div class="lk-drawer" id="lkSlotDrawer" hidden>' +
      '<div class="lk-dr-hd">' +
        '<span class="lk-dr-ttl" id="lk_slotInfo"></span>' +
        '<button id="lk_slotX" class="lk-dr-x" aria-label="close" title="' + lkL('关闭', 'Close') + '">&#215;</button>' +
      '</div>' +
      '<div class="lk-dr-frame">' +
        '<div class="lk-dr-list" id="lkSlotList"></div>' +
      '</div>' +
      '<div class="lk-dr-keys">' +
        '<button id="lk_slotPick" class="btn">' + lkL('加载', 'Load') + '</button>' +
        '<button id="lk_slotAll" class="btn">' + lkL('全选', 'All') + '</button>' +
        '<button id="lk_slotDel" class="btn">' + lkL('删除', 'Delete') + '</button>' +
        '<button id="lk_slotUndo" class="btn">' + lkL('撤销', 'Undo') + '</button>' +
      '</div>' +
    '</div>' +
    '<div class="lk-namemask" id="lkNameMask" hidden>' +
      '<div class="lk-namebox">' +
        '<div class="lk-nm-hd">' +
          '<span class="lk-nm-ttl" id="lk_nameTtl"></span>' +
          '<span class="lk-nm-keys">' +
            '<button id="lk_nameOk" class="btn"></button>' +
            '<button id="lk_nameNo" class="btn"></button>' +
          '</span>' +
        '</div>' +
        '<input id="lk_nameInp" type="text" maxlength="45" autocomplete="off">' +
      '</div>' +
    '</div>' +
    '<div class="lk-brand" id="lkBrandEl"></div>';
  document.body.appendChild(pane);
  var lkBrandEl = document.getElementById('lkBrandEl');
  if (lkBrandEl) lkBrandEl.innerHTML = lkBrandHTML();

  var c = lkCfg();
  // (4.47) AI parameters start from the main window's current settings:
  // think time (and below: AI sides). Recognition thresholds keep their own archive.
  if (S.turnMs >= 200 && S.turnMs <= 300000) c.turnMs = S.turnMs;
  c.auto = false;
  lkSaveCfg(c);
  LK.canvas = document.getElementById('lkBoard');
  LK.curveCv = document.getElementById('lkCurve');
  var q = function (id) { return document.getElementById(id); };
  var segBtns = document.querySelectorAll('#lk_rule button');
  function ruleSync() {
    [].forEach.call(segBtns, function (b) {
      b.classList.toggle('on', +b.getAttribute('data-rule') === (c.rule >= 0 && c.rule <= 2 ? c.rule : 0));
    });
  }
  c.rule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule
         : ((c.rule >= 0 && c.rule <= 2) ? +c.rule : 0);
  lkSaveCfg(c);
  ruleSync();
  q('lk_auto').classList.toggle('on', !!c.auto);

  c.aiB = !!S.aiB; c.aiW = !!S.aiW;   // (4.47) follow the main window
  if (c.aiB === true && c.aiW === true) c.aiW = false;
  q('lk_auto').onclick = function () {
    c.auto = !(c.auto === true); lkSaveCfg(c);
    q('lk_auto').classList.toggle('on', c.auto === true); lkSendCfg();
    if (c.auto === true) lkBridgeSide(c.aiB ? 0 : (c.aiW ? 1 : -1));
    lkBridgeAuto(c.auto === true);

    if (!lkFramedNow()) lkRemindFrame();
  };

  function lkSyncTgl() {
    q('lk_black').classList.toggle('on', c.aiB === true);
    q('lk_white').classList.toggle('on', c.aiW === true);
  }
  q('lk_black').onclick = function () {
    c.aiB = !(c.aiB === true);
    if (c.aiB) c.aiW = false;
    lkSaveCfg(c); lkSyncTgl(); lkSendCfg();
    lkBridgeSide(c.aiB ? 0 : (c.aiW ? 1 : -1));
    if (!lkFramedNow()) lkRemindFrame();
  };
  q('lk_white').onclick = function () {
    c.aiW = !(c.aiW === true);
    if (c.aiW) c.aiB = false;
    lkSaveCfg(c); lkSyncTgl(); lkSendCfg();
    lkBridgeSide(c.aiW ? 1 : (c.aiB ? 0 : -1));
    if (!lkFramedNow()) lkRemindFrame();
  };
  q('lk_select').onclick = function () { tellHost({ type: 'linkSelect' }); };

  if (!migFlag('realClickOff')) c.realClick = false;
  if (c.realClick !== true && c.realClick !== false) c.realClick = false;
  lkSaveCfg(c);
  function lkSyncReal() {
    var rc = document.getElementById('__gb_realclick');
    if (!rc) return;
    if (c.realClick === true) rc.setAttribute('data-on', '1');
    else rc.removeAttribute('data-on');
  }
  window.__lkSyncReal = lkSyncReal;
  if (q('lk_real')) {
    q('lk_real').classList.toggle('on', c.realClick === true);
    q('lk_real').onclick = function () {
      c.realClick = !(c.realClick === true);
      lkSaveCfg(c);
      q('lk_real').classList.toggle('on', c.realClick === true);
      lkSyncReal();
    };
  }
  lkSyncTgl();

  var rcState = { interval: 200, gray_offset: 50, black_offset: 96,
                  white_offset: 96, black_percent: 33, white_percent: 33 };
  if (c.linkRecog && typeof c.linkRecog === 'object') {
    for (var rk in rcState) if (typeof c.linkRecog[rk] === 'number') rcState[rk] = c.linkRecog[rk] | 0;
  }
  var RC_FIELDS = [
    { key: 'interval',      id: 'lk_rc_interval', lo: 40, hi: 2000, step: 10,
      label: lkL('同步时间间隔(ms)', 'Interval (ms)'),
      hint: lkL('调小更灵敏、更跟手，但更占 CPU', 'Smaller = faster but more CPU') },
    { key: 'gray_offset',   id: 'lk_rc_gray',     lo: 0,  hi: 255,  step: 1,
      label: lkL('灰度偏差(0-255)', 'Gray offset (0-255)'),
      hint: lkL('调大更易判成棋子，调小更严格（可能漏子）', 'Larger = easier to detect, smaller = stricter') },
    { key: 'black_offset',  id: 'lk_rc_blackoff', lo: 0,  hi: 255,  step: 1,
      label: lkL('黑色偏差(0-255)', 'Black offset (0-255)'),
      hint: lkL('黑子识别过多 → 调小；黑子漏识 → 调大', 'Too many black stones -> lower; missing -> raise') },
    { key: 'black_percent', id: 'lk_rc_blackpct', lo: 0,  hi: 100,  step: 1,
      label: lkL('黑色占比(0-100)', 'Black percent (0-100)'),
      hint: lkL('黑子识别过多 → 调小；黑子漏识 → 调大', 'Too many black stones -> lower; missing -> raise') },
    { key: 'white_offset',  id: 'lk_rc_whiteoff', lo: 0,  hi: 255,  step: 1,
      label: lkL('白色偏差(0-255)', 'White offset (0-255)'),
      hint: lkL('白子识别过多 → 调小；白子漏识 → 调大', 'Too many white stones -> lower; missing -> raise') },
    { key: 'white_percent', id: 'lk_rc_whitepct', lo: 0,  hi: 100,  step: 1,
      label: lkL('白色占比(0-100)', 'White percent (0-100)'),
      hint: lkL('白子识别过多 → 调小；白子漏识 → 调大', 'Too many white stones -> lower; missing -> raise') }
  ];
  var rcBox = q('lkRcBox'), lkFnBox = q('lkFnBox');
  if (rcBox) {
    var rcHTML = '';
    for (var ri = 0; ri < RC_FIELDS.length; ri++) {
      var rf = RC_FIELDS[ri];
      rcHTML +=
        '<div class="lk-rcitem">' +
          '<div class="lk-rcnameline">' +
            '<span class="lk-rclab">' + rf.label + '</span>' +
            '<input class="lk-rcinp" type="text" inputmode="numeric" autocomplete="off" id="' + rf.id +
            '" data-min="' + rf.lo + '" data-max="' + rf.hi + '" title="' + rf.hint + '">' +
          '</div>' +
          '<input class="lk-rcsld" type="range" id="' + rf.id + '_s" min="' + rf.lo +
          '" max="' + rf.hi + '" step="' + rf.step + '" tabindex="-1">' +
        '</div>';
    }
    rcHTML +=
      '<div class="lk-rcbtns">' +
        '<button id="lk_rcGeneral" class="btn" title="' +
        lkL('通用：载入识别默认值（interval 200 / 灰度 50 / 黑偏差 96 / 黑占比 33 / 白偏差 96 / 白占比 33），可识别绝大部分棋盘',
            'General: load the recognition defaults (interval 200 / gray 50 / blackOff 96 / blackPct 33 / whiteOff 96 / whitePct 33)') +
        '">' + lkL('通用', 'General') + '</button>' +
        '<span class="lk-slotbox">' +
          '<button id="lk_rcSlotSave" class="btn" title="' +
          lkL('存档：把当前这 6 项参数按主题名称存起来（最多 50 个）',
              'Save: store the current 6 params under a theme name (max 50)') + '">' +
          lkL('存档', 'Save') + '</button>' +
          '<button id="lk_rcSlotLoad" class="btn" title="' +
          lkL('读档：展开抽屉，载入之前存档的参数', 'Load: open the drawer and load a saved preset') + '">' +
          lkL('读档', 'Load') + '</button>' +
        '</span>' +
        '<span class="lk-rcbtns-r">' +
          '<button id="lk_rcApply" class="btn">' + lkL('应用', 'Apply') + '</button>' +
          '<button id="lk_rcCancel" class="btn">' + lkL('取消', 'Cancel') + '</button>' +
        '</span>' +
      '</div>';
    rcBox.innerHTML = rcHTML;
  }
  function rcSnapshot() {
    return { interval: rcState.interval, gray_offset: rcState.gray_offset,
             black_offset: rcState.black_offset, white_offset: rcState.white_offset,
             black_percent: rcState.black_percent, white_percent: rcState.white_percent };
  }
  function rcPaint() {
    for (var pi = 0; pi < RC_FIELDS.length; pi++) {
      var pf = RC_FIELDS[pi], pv = String(rcState[pf.key]);
      var ps = q(pf.id + '_s'), pt = q(pf.id);
      if (ps) ps.value = pv;
      if (pt) pt.value = pv;
    }
  }
  var rcTimer = 0, rcOrig = null, rcOrigApplied = null;
  function rcLive() {
    clearTimeout(rcTimer);
    rcTimer = setTimeout(function () {
      tellHost({ type: 'linkRecogPreview', recog: rcSnapshot() });
    }, 120);
  }
  var rcStats = document.querySelector('#linkPane .lk-stats');
  var rcStatusSaved = null;
  var rcStatusH = 0;
  function rcPanelExtra(hide) {
    if (rcStats) rcStats.hidden = !!hide;
    var paneEl = document.getElementById('linkPane');
    if (paneEl) paneEl.classList.toggle('rcmode', !!hide);
    var st = q('lkStatus');
    if (!st) return;
    if (hide) {
      if (rcStatusSaved === null) {
        rcStatusSaved = st.innerHTML;
        if (rcStatusH > 0) { st.style.height = rcStatusH + 'px'; st.style.overflowY = 'auto'; }
      }
      var html = '';
      for (var hi = 0; hi < RC_FIELDS.length; hi++) {
        html += '<div>' + RC_FIELDS[hi].label + '：' + RC_FIELDS[hi].hint + '</div>';
      }
      st.innerHTML = html;
      st.scrollTop = 0;
    } else {
      st.style.height = '';
      st.style.overflowY = '';
      rcStatusH = 0;
      if (rcStatusSaved !== null) {
        st.innerHTML = rcStatusSaved;
        rcStatusSaved = null;
      }
    }
  }
  function rcOpen() {
    rcOrig = rcSnapshot();
    rcOrigApplied = c.linkRecog
      ? { interval: c.linkRecog.interval, gray_offset: c.linkRecog.gray_offset,
          black_offset: c.linkRecog.black_offset, white_offset: c.linkRecog.white_offset,
          black_percent: c.linkRecog.black_percent, white_percent: c.linkRecog.white_percent }
      : rcSnapshot();
    var st0 = q('lkStatus');
    rcStatusH = (st0 && st0.offsetHeight) ? Math.round(st0.offsetHeight * 0.75) : 0;
    rcPaint();
    if (lkFnBox) lkFnBox.hidden = true;
    if (rcBox) rcBox.hidden = false;
    rcPanelExtra(true);
    rcLive();
  }
  function rcClose() {
    if (rcBox) rcBox.hidden = true;
    if (lkFnBox) lkFnBox.hidden = false;
    lkSlotClose();
    lkNameClose();
    rcPanelExtra(false);
  }
  for (var fi = 0; fi < RC_FIELDS.length; fi++) {
    (function (f) {
      var s = q(f.id + '_s'), t = q(f.id);
      if (s && t) s.addEventListener('input', function () {
        var v = parseInt(s.value, 10);
        if (isNaN(v)) return;
        rcState[f.key] = v; t.value = String(v); t.__rcPrev = v; rcLive();
      });
      if (!t) return;
      t.addEventListener('focus', function () { t.__rcPrev = rcState[f.key]; });
      t.addEventListener('input', function () {
        var v = t.value.replace(/[^0-9]/g, '');
        if (v !== t.value) t.value = v;
      });
      function rcCommit() {
        var v = parseInt(t.value, 10);
        var lo = +t.getAttribute('data-min'), hi = +t.getAttribute('data-max');
        if (isNaN(v) || v < lo || v > hi) {
          t.value = String(t.__rcPrev != null ? t.__rcPrev : rcState[f.key]);
          return;
        }
        rcState[f.key] = v; t.value = String(v); t.__rcPrev = v;
        if (s) s.value = String(v);
        rcLive();
      }
      t.addEventListener('change', rcCommit);
      t.addEventListener('blur', rcCommit);
    })(RC_FIELDS[fi]);
  }
  if (q('lk_rcparam')) q('lk_rcparam').onclick = rcOpen;
  var RC_GENERAL = { interval: 200, gray_offset: 50, black_offset: 96,
                     white_offset: 96, black_percent: 33, white_percent: 33 };
  if (q('lk_rcGeneral')) q('lk_rcGeneral').onclick = function () {
    for (var gk in RC_GENERAL) rcState[gk] = RC_GENERAL[gk];
    rcPaint();
    rcLive();
  };
  if (q('lk_rcApply')) q('lk_rcApply').onclick = function () {
    c.linkRecog = rcSnapshot();
    lkSaveCfg(c);
    tellHost({ type: 'linkRecogCfg', recog: c.linkRecog });
    rcClose();
    var stRc = document.getElementById('lkStatus');
    if (stRc) stRc.textContent = lkL('识别参数已应用', 'Recognition params applied');
  };
  if (q('lk_rcCancel')) q('lk_rcCancel').onclick = function () {
    rcState = { interval: rcOrig.interval, gray_offset: rcOrig.gray_offset,
                black_offset: rcOrig.black_offset, white_offset: rcOrig.white_offset,
                black_percent: rcOrig.black_percent, white_percent: rcOrig.white_percent };
    rcPaint();
    tellHost({ type: 'linkRecogCancel', recog: rcOrigApplied });
    rcClose();
  };

  // ═══════════════════════════════════════════════════════════════════════════════════════
  // ═══════════════════════════════════════════════════════════════════════════════════════
  var LK_SLOTS_KEY = 'gbcalc.linkrecog.slots';
  var LK_SLOTS_MAX = 50;
  var LK_RC_KEYS = ['interval', 'gray_offset', 'black_offset',
                    'white_offset', 'black_percent', 'white_percent'];
  var lkSlots = [], lkSlotSel = {}, lkSlotUndo = [];
  var slotDrawer = q('lkSlotDrawer'), slotMask = q('lkSlotMask');
  function lkSlotsFromLocal() {
    try {
      var a = JSON.parse(localStorage.getItem(LK_SLOTS_KEY) || '[]');
      if (a && typeof a.length === 'number') return a;
    } catch (e) {}
    return [];
  }
  function lkSlotRecog(sl) {
    var r = (sl && sl.recog) || {}, o = {};
    for (var i = 0; i < LK_RC_KEYS.length; i++) {
      var k = LK_RC_KEYS[i];
      o[k] = (typeof r[k] === 'number') ? (r[k] | 0) : RC_GENERAL[k];
    }
    return o;
  }
  function lkSlotsStore() {
    if (lkSlots.length > LK_SLOTS_MAX) lkSlots = lkSlots.slice(0, LK_SLOTS_MAX);
    try { localStorage.setItem(LK_SLOTS_KEY, JSON.stringify(lkSlots)); } catch (e) {}
    tellHost({ type: 'linkRecogSlots', json: JSON.stringify(lkSlots) });
  }
  function lkEsc(s) {
    return String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;')
                    .replace(/>/g, '&gt;').replace(/"/g, '&quot;');
  }
  function lkSlotTime(ts) {
    var d = new Date(ts), p = function (v) { return (v < 10 ? '0' : '') + v; };
    return d.getFullYear() + '-' + p(d.getMonth() + 1) + '-' + p(d.getDate()) + ' ' +
           p(d.getHours()) + ':' + p(d.getMinutes());
  }
  function lkSlotSelNames() {
    var out = [];
    for (var i = 0; i < lkSlots.length; i++) if (lkSlotSel[lkSlots[i].name]) out.push(lkSlots[i].name);
    return out;
  }
  function lkSlotHas(name) {
    for (var i = 0; i < lkSlots.length; i++) if (lkSlots[i].name === name) return true;
    return false;
  }
  function lkSlotPaint() {
    var list = q('lkSlotList');
    if (!list) return;
    var sel = lkSlotSelNames();
    var html = '';
    if (!lkSlots.length) {
      html = '<div class="lk-dr-empty">' + lkL(
        '还没有存档 —— 先把参数调好，点「存档」命名保存（最多 50 个）',
        'No presets yet - tune the params, then press Save (max 50)') + '</div>';
    } else {
      for (var i = 0; i < lkSlots.length; i++) {
        var sl = lkSlots[i];
        html += '<div class="lk-dr-item' + (lkSlotSel[sl.name] ? ' on' : '') +
                '" data-name="' + lkEsc(sl.name) + '" title="' + lkEsc(sl.name) + '">' +
                  '<span class="lk-dr-ck">✓</span>' +
                  '<span class="lk-dr-nm">' + lkEsc(sl.name) + '</span>' +
                  '<span class="lk-dr-tm">' + lkEsc(sl.ts ? lkSlotTime(sl.ts) : '') + '</span>' +
                '</div>';
      }
    }
    list.innerHTML = html;
    // Click toggles the row, double click loads it. A double click fires two clicks first,
    // so a click is debounced by 190 ms and dropped when a second click arrives.
    [].forEach.call(list.querySelectorAll('.lk-dr-item'), function (it) {
      var nm = it.getAttribute('data-name'), hit = 0;
      it.onclick = function () {
        if (hit) { clearTimeout(hit); hit = 0; return; }      // second click: let dblclick win
        hit = setTimeout(function () { hit = 0; lkSlotToggle(nm); }, 190);
      };
      it.ondblclick = function (ev) {
        if (ev) ev.preventDefault();
        if (hit) { clearTimeout(hit); hit = 0; }
        lkSlotApply(nm);                                      // double click loads this save
      };
    });
    var ai = q('lk_slotAll');
    if (ai) ai.textContent = (lkSlots.length && sel.length === lkSlots.length)
      ? lkL('取消全选', 'Clear') : lkL('全选', 'All');
    var info = q('lk_slotInfo');
    if (info) info.textContent = lkL('已存档 ' + lkSlots.length + '/' + LK_SLOTS_MAX +
                                     ' 个 · 已选 ' + sel.length + ' 个',
                                     lkSlots.length + '/' + LK_SLOTS_MAX + ' saved · ' + sel.length + ' selected');
  }
  function lkSlotToggle(name) {
    if (lkSlotSel[name]) delete lkSlotSel[name];
    else lkSlotSel[name] = 1;
    lkSlotPaint();
  }
  function lkSlotOpen() { lkSlotSel = {}; lkSlotUndo = []; lkSlotPaint(); if (slotMask) slotMask.hidden = false; if (slotDrawer) slotDrawer.hidden = false; }
  function lkSlotClose() { if (slotDrawer) slotDrawer.hidden = true; if (slotMask) slotMask.hidden = true; }
  function lkSlotAll() {
    var all = lkSlots.length > 0 && lkSlotSelNames().length === lkSlots.length;
    lkSlotSel = {};
    if (!all) for (var i = 0; i < lkSlots.length; i++) lkSlotSel[lkSlots[i].name] = 1;
    lkSlotPaint();
  }
  // A name passed by the double click skips the single-selection check; the Load button
  // still needs exactly one row selected.
  function lkSlotApply(name) {
    var st = q('lkStatus'), nm = name || '';
    if (!nm) {
      var names = lkSlotSelNames();
      if (names.length !== 1) {
        if (st) st.textContent = lkL('请先选中 1 个存档，再点「加载」',
                                     'Select exactly one preset, then press Load');
        return;
      }
      nm = names[0];
    }
    var r = null;
    for (var i = 0; i < lkSlots.length; i++) if (lkSlots[i].name === nm) r = lkSlotRecog(lkSlots[i]);
    if (!r) { if (st) st.textContent = lkL('找不到这个存档', 'Preset not found'); return; }
    rcState = { interval: r.interval, gray_offset: r.gray_offset, black_offset: r.black_offset,
                white_offset: r.white_offset, black_percent: r.black_percent,
                white_percent: r.white_percent };
    rcPaint(); rcLive();                      // apply now (rcLive also hands the params to the host)
    lkSlotClose();
    if (st) st.textContent = lkL('已加载「' + nm + '」并即时生效', 'Loaded preset "' + nm + '" (live)');
  }
  function lkSlotDel() {
    var st = q('lkStatus'), names = lkSlotSelNames();
    if (!names.length) {
      if (st) st.textContent = lkL('请先选中要删除的存档', 'Select the presets to delete first');
      return;
    }
    var batch = [];
    lkSlots = lkSlots.filter(function (sl) {
      if (lkSlotSel[sl.name]) { batch.push(sl); return false; }
      return true;
    });
    lkSlotUndo.push(batch);                   // undo stack for the last delete
    lkSlotSel = {};
    lkSlotsStore(); lkSlotPaint();
    if (st) st.textContent = lkL('已删除 ' + batch.length + ' 个存档（点「撤销」可找回）',
                                 'Deleted ' + batch.length + ' preset(s) - Undo restores them');
  }
  function lkSlotUndoFn() {
    var st = q('lkStatus');
    if (!lkSlotUndo.length) { if (st) st.textContent = lkL('没有可撤销的删除', 'Nothing to undo'); return; }
    var batch = lkSlotUndo.pop(), back = 0;
    for (var i = 0; i < batch.length; i++) {
      if (!lkSlotHas(batch[i].name) && lkSlots.length < LK_SLOTS_MAX) { lkSlots.push(batch[i]); back++; }
    }
    lkSlotsStore(); lkSlotPaint();
    if (st) st.textContent = lkL('已撤销删除（恢复 ' + back + ' 个存档）', 'Undo done (' + back + ' restored)');
  }
  // Save-name dialog: fixed left-aligned title, no rename path (click selects, double
  // click loads), prefilled with the lowest free "Parameter N", capped at 20 chars for
  // CJK names and 45 for ASCII ones (input and confirm both truncate).
  var LK_NAME_CJK = /[\u2e80-\u9fff\uf900-\ufaff\uff00-\uffef\u3000-\u303f]/;
  function lkNameClip(s) {
    s = String(s == null ? '' : s);
    var lim = LK_NAME_CJK.test(s) ? 20 : 45;
    return s.length > lim ? s.slice(0, lim) : s;
  }
  function lkDefaultName() {
    for (var n = 1; n <= LK_SLOTS_MAX + 1; n++) {
      var nm = 'Parameter ' + n;
      if (!lkSlotHas(nm)) return nm;
    }
    return 'Parameter ' + (lkSlots.length + 1);
  }
  function lkNameOpen() {
    var box = q('lkNameMask'), inp = q('lk_nameInp');
    var tt = q('lk_nameTtl'), ok = q('lk_nameOk'), no = q('lk_nameNo');
    if (tt) tt.textContent = lkL('存档命名', 'Preset Name');
    if (ok) ok.textContent = lkL('确定', 'OK');
    if (no) no.textContent = lkL('取消', 'Cancel');
    if (inp) { inp.maxLength = 45; inp.value = lkDefaultName(); }
    if (box) box.hidden = false;
    setTimeout(function () { try { if (inp) { inp.focus(); inp.select(); } } catch (e) {} }, 30);
  }
  function lkNameClose() { var b = q('lkNameMask'); if (b) b.hidden = true; }
  function lkNameOk() {
    var st = q('lkStatus'), inp = q('lk_nameInp');
    var nm = lkNameClip(((inp && inp.value) || '').replace(/^\s+|\s+$/g, ''));
    if (!nm) nm = lkDefaultName();                    // empty name falls back to Parameter N
    var rec = rcSnapshot(), hit = false;
    for (var i = 0; i < lkSlots.length; i++) {
      if (lkSlots[i].name === nm) { lkSlots[i].recog = rec; lkSlots[i].ts = Date.now(); hit = true; break; }
    }
    if (!hit && lkSlots.length >= LK_SLOTS_MAX) {
      if (st) st.textContent = lkL('存档已满（最多 50 个）—— 请先删掉一些，或换个名字覆盖同名存档',
                                   'Preset list full (max 50) - delete some or overwrite a name');
      lkNameClose(); return;
    }
    if (!hit) lkSlots.unshift({ name: nm, recog: rec, ts: Date.now() });
    lkNameClose();
    lkSlotsStore();
    if (slotDrawer && !slotDrawer.hidden) lkSlotPaint();
    if (st) st.textContent = lkL('已存档「' + nm + '」（共 ' + lkSlots.length + ' 个）',
                                 'Saved preset "' + nm + '" (' + lkSlots.length + ' total)');
  }
  // Save opens the naming dialog; Load uses the selected save (no name passed).
  if (q('lk_rcSlotSave')) q('lk_rcSlotSave').onclick = function () { lkNameOpen(); };
  if (q('lk_rcSlotLoad')) q('lk_rcSlotLoad').onclick = function () {
    if (slotDrawer && !slotDrawer.hidden) lkSlotClose();
    else lkSlotOpen();
  };
  if (slotMask) slotMask.onclick = lkSlotClose;
  if (q('lk_slotPick')) q('lk_slotPick').onclick = function () { lkSlotApply(); };
  if (q('lk_slotAll')) q('lk_slotAll').onclick = lkSlotAll;
  if (q('lk_slotDel')) q('lk_slotDel').onclick = lkSlotDel;
  if (q('lk_slotUndo')) q('lk_slotUndo').onclick = lkSlotUndoFn;
  // The ✕ in the drawer header collapses the drawer, nothing else.
  if (q('lk_slotX')) q('lk_slotX').onclick = lkSlotClose;
  if (q('lk_nameOk')) q('lk_nameOk').onclick = lkNameOk;
  if (q('lk_nameNo')) q('lk_nameNo').onclick = lkNameClose;
  // The naming dialog has no ✕: confirm or cancel only.
  if (q('lkNameMask')) q('lkNameMask').onclick = function (ev) { if (ev && ev.target === this) lkNameClose(); };
  if (q('lk_nameInp')) {
    // hard cap while typing: 20 CJK / 45 ASCII chars
    q('lk_nameInp').addEventListener('input', function () {
      var v = lkNameClip(this.value);
      if (v !== this.value) this.value = v;
    });
    q('lk_nameInp').addEventListener('keydown', function (ev) {
      if (ev.key === 'Enter') { ev.preventDefault(); lkNameOk(); }
      else if (ev.key === 'Escape') { ev.preventDefault(); lkNameClose(); }
    });
  }
  lkSlots = lkSlotsFromLocal();               // local cache first, host pushes the authoritative copy once ready

  window.__lkRcOpen = rcOpen;
  window.__lkRcPaint = rcPaint;

  [].forEach.call(segBtns, function (b) {
    b.onclick = function () {
      c.rule = +b.getAttribute('data-rule'); lkSaveCfg(c); ruleSync(); lkSendCfg();
      lkBridgeRule(c.rule);
      saveRuleGlobal(c.rule);                  // Also write the global rule key so the main window starts on it.
      if (!lkFramedNow()) lkRemindFrame();
    };
  });

  q('lk_bal').onclick = function () {

    if (!lkFramedNow()) { lkRemindFrame(); return; }
    c.aiB = false; c.aiW = false;
    lkSaveCfg(c); lkSyncTgl(); lkSendCfg();
    var sb = document.getElementById('__gb_swbal');
    if (sb) {

      sb.click();
    } else {
      lkBridgeSide(-1);
      if (typeof linkBalanceSwap === 'function') linkBalanceSwap();
    }
  };

  // Points (N) cycles 1 -> 2 -> 3 -> 1. The value is kept in the bridge so the balance search
  // and the auto-drop queue always agree on how many points to produce.
  if (q('lk_baln')) q('lk_baln').onclick = function () {
    var n = parseInt(localStorage.getItem('gb_bal_point_n') || '2', 10);
    if (!(n >= 1 && n <= 3)) n = 2;
    n = n % 3 + 1;
    if (typeof window.GB_LINK_SETBALN === 'function') {
      try { n = window.GB_LINK_SETBALN(n); } catch (eBn) {}
    } else {
      try { localStorage.setItem('gb_bal_point_n', String(n)); } catch (eBn2) {}
    }
    this.textContent = lkL(n + ' 点', n + ' pt');
    var st = document.getElementById('lkStatus');
    if (st) st.textContent = lkL('平衡点数已设为 ' + n, 'Balance point count set to ' + n);
  };

  q('lk_eval').onclick = function () {
    if (!lkFramedNow()) { lkRemindFrame(); return; }
    c.aiB = false; c.aiW = false;
    lkSaveCfg(c); lkSyncTgl(); lkSendCfg();
    var se = document.getElementById('__gb_sweval');
    if (se) se.click();
    else linkBalanceEval();
  };

  // Real stop / mark clearing lives in bridge.js (GB_LINK_SWAPCANCEL); this page only
  // calls it and reports the result.
  if (q('lk_swxcancel')) q('lk_swxcancel').onclick = function () {
    var ok = false;
    if (typeof window.GB_LINK_SWAPCANCEL === 'function') {
      try { window.GB_LINK_SWAPCANCEL(); ok = true; } catch (eSc) {
        try { console.warn('[link] swap cancel failed:', eSc); } catch (eSc2) {}
      }
    }
    var sc = document.getElementById('lkStatus');
    if (sc) {
      sc.textContent = ok
        ? lkL('已取消平衡计算，平衡标记与待落点已清除',
              'Balance cancelled; marks and pending moves cleared')
        : lkL('当前没有进行中的平衡计算', 'No balance calculation is running');
    }
  };

  (function lkBridgeSetup() {
    window.GB_STANDALONE = true;
    var BS = window.GB_S = (window.GB_S || {});
    BS.lang = S.lang; BS.dark = (S.theme !== 'light');
    BS.rule = (c.rule >= 0 && c.rule <= 2) ? c.rule : 0;
    BS.customTurnSec = Math.round((c.turnMs >= 200 ? c.turnMs : 2000) / 100) / 10;

    BS.turnMs = (c.turnMs >= 200 ? c.turnMs : 2000); BS.customSec = 600; BS.hashMB = 0;
    // storage events reach other windows only and wait for the next write, so a link window
    // opened later would never start pondering: read the shared key on boot.
    try {
      var _bst = JSON.parse(localStorage.getItem('gbcalc.settings.v1') || '{}');
      if (_bst && typeof _bst.bgThink === 'boolean') BS.bgThink = _bst.bgThink;
    } catch (eBT) {}
    if (typeof BS.bgThink !== 'boolean') BS.bgThink = false;
    BS.side = -1; BS.heatmap = false;
    BS.history = []; BS.candCache = []; BS.myEval = '-'; BS.rawEval = '';

    var bh = document.createElement('div');
    bh.id = '__gb_panel';
    bh.style.cssText = 'position:fixed;left:-9999px;top:0;width:1px;height:1px;overflow:hidden;';
    bh.innerHTML =
      '<canvas id="__gb_frame" width="8" height="8"></canvas>' +
      '<div id="__gb_hdr"></div><div id="__gb_body"></div><div id="__gb_bottombar"></div>' +
      '<span id="__gb_side_black"></span><span id="__gb_side_white"></span><span id="__gb_side_txt"></span>' +
      '<button id="__gb_autodrop"></button><button id="__gb_adcount"></button>' +

      '<button id="__gb_realclick"></button>' +
      '<button id="__gb_swbal"></button><select id="__gb_balpoint" class="sel"><option value="1">1</option><option value="2" selected>2</option><option value="3">3</option></select><button id="__gb_sweval"></button>' +
      '<span id="__gb_st_depth"></span><span id="__gb_st_eval"></span><span id="__gb_st_speed"></span>' +
      '<span id="__gb_st_nodes"></span><span id="__gb_st_line"></span>' +
      '<button data-rule="0"></button><button data-rule="1"></button><button data-rule="2"></button>';
    document.body.appendChild(bh);

    var lastBestKey = '';
    window.GBUI = {
      T: function (k) {
        var m = { connecting: lkL('连接引擎…', 'Connecting engine…'),
                  black: lkL('黑', 'Black'), white: lkL('白', 'White'),
                  no_board: lkL('未检测到棋盘', 'No board detected') };
        return m[k] || k;
      },
      initState: function () {
        try {
          var sv = JSON.parse(localStorage.getItem('gbcalc.assist.s') || '{}');
          for (var k in sv) {
            if (!BS.hasOwnProperty(k)) continue;

            if (k === 'lang' || k === 'dark') continue;
            // Rule is not restored from the assistant state (a stale key); the global rule key is the
            // only source, see bootLink / lkBridgeRule.
            if (k === 'rule') continue;
            BS[k] = sv[k];
          }
        } catch (e) {}
      },
      save: function () {
        try { localStorage.setItem('gbcalc.assist.s', JSON.stringify({
          side: BS.side, rule: BS.rule, customTurnSec: BS.customTurnSec,
          customSec: BS.customSec, hashMB: BS.hashMB, dark: BS.dark, lang: BS.lang })); }
        catch (e) {}
      },
      applyPreset: function () { BS.turnMs = Math.round((BS.customTurnSec || 2) * 1000);
                                 BS.matchMs = Math.round((BS.customSec || 600) * 1000); },
      setStatPanel: function (c0) {
        function put(id, v) { var el = document.getElementById(id); if (el) el.textContent = v; }
        put('lk_s_depth', c0 && c0.depth != null ? c0.depth : '-');
        put('lk_s_speed', c0 && c0.speed != null ? c0.speed : '-');
        put('lk_s_nodes', c0 && c0.nodes != null ? c0.nodes : '-');
        put('lk_s_eval', BS.myEval || '-');
      },
      drawChart: function () {
        try {
          var c0 = (BS.candCache && BS.candCache[0]) || null;
          var key = c0 ? (c0.x + ',' + c0.y) : '';
          if (key !== lastBestKey) {
            lastBestKey = key;
            LK.best = c0 ? { x: c0.x, y: c0.y } : null;
            if (typeof lkPaintBoard === 'function') lkPaintBoard();
          }
        } catch (e) {}
      },
      setN: function () {}, applyDark: function () {}, applyLang: function () {},
      applyOpacity: function () {}, applyBlur: function () {}, applyHash: function () {},
      paintHeat: function () {}, paintOpp: function () {}, paintSel: function () {},
      paintToggle: function () {},
      setStatus: function (html) {
        var el = document.getElementById('lkStatus');
        if (el) el.innerHTML = String(html == null ? '' : html);
      },
    };

    var sc = document.createElement('script');
    sc.src = 'bridge.js';
    sc.onload = function () {
      try {
        lkBridgeSide(c.aiB === true ? 0 : (c.aiW === true ? 1 : -1));
        lkBridgeAuto(c.auto === true);
        lkBridgeRule((c.rule >= 0 && c.rule <= 2) ? c.rule : 0);
        var srcAC = document.getElementById('__gb_adcount'), dstAC = document.getElementById('lk_adcount');
        if (srcAC && dstAC) {
          dstAC.textContent = srcAC.textContent;
          new MutationObserver(function () { dstAC.textContent = srcAC.textContent; })
            .observe(srcAC, { childList: true, characterData: true, subtree: true });
          dstAC.onclick = function () { srcAC.click(); };
        }

        var srcAD = document.getElementById('__gb_autodrop'), dstAD = document.getElementById('lk_auto');
        if (srcAD && dstAD) {
          var syncAD = function () {
            var raw = srcAD.getAttribute('data-ad-on');
            if (raw !== '0' && raw !== '1') return;
            var on = (raw === '1');
            dstAD.classList.toggle('on', on);

            if ((c.auto === true) !== on) { c.auto = on; lkSaveCfg(c); }
          };
          new MutationObserver(syncAD)
            .observe(srcAD, { attributes: true, attributeFilter: ['data-ad-on'] });
          syncAD();
        }
      } catch (e) {}
    };
    sc.onerror = function () {
      var el = document.getElementById('lkStatus');
      if (el) el.textContent = lkL('助手算法核心（bridge.js）加载失败', 'Failed to load bridge.js');
    };
    document.head.appendChild(sc);
  })();

  if (window.__lkSyncReal) window.__lkSyncReal();

  function lkBridgeSide(side) {
    var BS = window.GB_S;
    if (!BS) return;
    if (side === -1) {
      if (BS.side === 0 || BS.side === 1) {
        var cur = document.getElementById(BS.side === 0 ? '__gb_side_black' : '__gb_side_white');
        if (cur) cur.click();
      }
      return;
    }
    var el = document.getElementById(side === 0 ? '__gb_side_black' : '__gb_side_white');
    if (el && BS.side !== side) el.click();
  }
  function lkBridgeAuto(on) {
    var b = document.getElementById('__gb_autodrop');
    if (b && (b.getAttribute('data-ad-on') === '1') !== !!on) b.click();
  }
  function lkBridgeRule(rule) {
    var BS = window.GB_S;
    if (!BS || BS.rule === rule) return;
    BS.rule = rule;
    var b = document.querySelector('#__gb_panel [data-rule="' + rule + '"]');
    if (b) b.click();
  }
  var turnIn = q('lk_turn');
  if (turnIn) {
    turnIn.value = String((c.turnMs >= 200 && c.turnMs <= 300000) ? (c.turnMs / 1000) : 2);
    turnIn.onchange = function () {
      var v = parseFloat(turnIn.value);
      if (isNaN(v) || v < 0.2) v = 2;
      if (v > 300) v = 300;
      c.turnMs = Math.round(v * 1000); lkSaveCfg(c); lkSendCfg();

      if (window.GB_S) {
        window.GB_S.customTurnSec = Math.round(v * 100) / 100;
        window.GB_S.turnMs = Math.round(v * 1000);
      }
      // (4.47) the link window owns no archive: push the change through the patch channel
      S.turnMs = Math.round(v * 1000);
      try { save(); } catch (eS) {}
      var st2 = document.getElementById('lkStatus');
      if (st2) st2.textContent = lkL('思考时间已设为 ' + v + ' 秒', 'Think time set to ' + v + ' s');
    };
  }

  // Link window boots through bootLink, which had no panel init: .pinkey / .dash had no
  // handlers and loadLayout never ran, so a saved pin / layout stayed invisible there.
  try {
    prefsApplyToS();
    initPanels();
    applyLayout();
    wireColors();
    wireCards();
    wireAnalysis();
    try { syncPinKeys(); } catch (e1) {}
  } catch (ePanel) {}

  lkStatus(); lkSyncCount(); lkPaintBoard(); lkPaintCurve();
  bootDone();
  if (HOST) {
    window.chrome.webview.addEventListener('message', function (ev) {
      tellHostDefer = true;
      try { onLinkHostMsg(ev); } finally { tellHostDefer = false; }
    });
    window.chrome.webview.postMessage({ type: 'ready', theme: themeKey(), bg: pageBgHex(), lang: S.lang });
    lkSendCfg();
  }

  function onLinkHostMsg(ev) {
    var m = ev.data; if (!m) return;
    if (m.type === 'setSync') { try { setPatchApply(m.patch || null); } catch (eSL) {} return; }
    if (m.type === 'uiTheme') {

      if (m.lang === 'zh' || m.lang === 'en') { S.lang = m.lang; }
      if (m.theme === 'light' || m.theme === 'dark') document.body.setAttribute('data-theme', m.theme);
      if (m.cssVars !== undefined) { S.cssVars = m.cssVars || null; applyColorVars(S.cssVars); }
      var BSS = window.GB_S;
      if (BSS) { BSS.lang = S.lang; BSS.dark = (m.theme === 'dark'); }
      lkStatus(); lkSyncCount(); lkPaintBoard(); lkPaintCurve();
      var lkBe = document.getElementById('lkBrandEl'); if (lkBe) lkBe.innerHTML = lkBrandHTML();
      return;
    }
    if (m.type === 'linkState') {
      LK.frame = m.frame || LK.frame;

      if (LK.frame === 'locked') LK.detected = true;
      lkStatus();
      lkPaintBoard();
      return;
    }
    if (m.type === 'linkBoard') {
      var bd = newBoard();
      (m.black || []).forEach(function (p) { if (p && bd[p[1]]) bd[p[1]][p[0]] = 1; });
      (m.white || []).forEach(function (p) { if (p && bd[p[1]]) bd[p[1]][p[0]] = 2; });
      LK.board = bd;
      LK.b = m.b | 0; LK.w = m.w | 0;
      LK.frame = 'locked';
      LK.detected = true;
      lkPaintBoard(); lkSyncCount(); lkStatus();
      return;
    }
    if (m.type === 'linkEval' && m.curve) {
      LK.curve = m.curve;
      lkPaintCurve();
      return;
    }
    if (m.type === 'linkCfgSync') {
      // A rule pushed from the main window must also update BS.rule, or the engine keeps the
      // rule it already had.
      if (m.rule >= 0 && m.rule <= 2) {
        c.rule = m.rule; ruleSync(); lkBridgeRule(m.rule);
        saveRuleGlobal(m.rule);              // keep the global rule key in sync
      }
      return;
    }
    if (m.type === 'linkRecog' && m.recog) {
      // The host owns the recognition params: fill in on ready, and again after every apply.
      var rr = m.recog;
      if (typeof rr.interval === 'number')      rcState.interval = rr.interval | 0;
      if (typeof rr.gray_offset === 'number')   rcState.gray_offset = rr.gray_offset | 0;
      if (typeof rr.black_offset === 'number')  rcState.black_offset = rr.black_offset | 0;
      if (typeof rr.white_offset === 'number')  rcState.white_offset = rr.white_offset | 0;
      if (typeof rr.black_percent === 'number') rcState.black_percent = rr.black_percent | 0;
      if (typeof rr.white_percent === 'number') rcState.white_percent = rr.white_percent | 0;
      c.linkRecog = { interval: rcState.interval, gray_offset: rcState.gray_offset,
                      black_offset: rcState.black_offset, white_offset: rcState.white_offset,
                      black_percent: rcState.black_percent, white_percent: rcState.white_percent };
      lkSaveCfg(c);
      rcPaint();
      return;
    }
    if (m.type === 'linkRecogSlots' && typeof m.json === 'string') {
      // The host file is the authority for saves (localStorage commits late); seed it from the
      // local cache only while it is still empty.
      var arr = [];
      try { arr = JSON.parse(m.json) || []; } catch (eS) { arr = []; }
      if (!(arr && typeof arr.length === 'number')) arr = [];
      if (arr.length) lkSlots = arr.slice(0, LK_SLOTS_MAX);
      else {
        var loc = lkSlotsFromLocal();
        lkSlots = loc.slice(0, LK_SLOTS_MAX);
        if (lkSlots.length) lkSlotsStore();
      }
      if (slotDrawer && !slotDrawer.hidden) lkSlotPaint();
      return;
    }
    if (m.type === 'linkBalanceDone') {
      var st3 = document.getElementById('lkStatus');
      if (st3 && m.kind === 'bal1')
        st3.textContent = lkL(LK_BAL_TXT.riffy[0] + '  ' + (m.move || '') + '  ' + (m.ev || ''),
                              LK_BAL_TXT.riffy[1] + '  ' + (m.move || '') + '  ' + (m.ev || ''));
      else if (st3 && m.kind === 'bal2')
        st3.textContent = lkL(LK_BAL_TXT.done2[0] + ' ' + (m.move || '') + '  ' + (m.ev || ''),
                              LK_BAL_TXT.done2[1] + ' ' + (m.move || '') + '  ' + (m.ev || ''));

      lkPaintBoard();
      return;
    }
    if (m.type === 'linkBalanceRun') {
      var st4 = document.getElementById('lkStatus');
      if (st4) st4.textContent = lkL(LK_BAL_TXT.run[0], LK_BAL_TXT.run[1]);
      return;
    }
    if (m.type === 'linkStats') {
      // lk_s_eval has one source: this window's bridge (BS.myEval → GBUI.setStatPanel). The
      // eval relayed from the main window belongs to another board, and two writers made the
      // number flip sign.
      var sMap = { depth: 'lk_s_depth', speed: 'lk_s_speed', nodes: 'lk_s_nodes' };
      for (var sk in sMap) {
        var elv = document.getElementById(sMap[sk]);
        if (elv && m[sk] != null && m[sk] !== '') elv.textContent = m[sk];
      }

      if (m.st != null && m.st !== '') {
        var stEl = document.getElementById('lkStatus');
        if (stEl) stEl.textContent = m.st;
        lkStOverride = Date.now();

      }

      if (m.auto === false && c.auto === true) {
        c.auto = false; lkSaveCfg(c);
        var laEl = document.getElementById('lk_auto');
        if (laEl) laEl.classList.remove('on');
      }

      if (typeof m.best === 'string' && /^[a-o](?:[1-9]|1[0-5])$/.test(m.best.trim())) {
        var bt = m.best.trim();
        LK.best = { x: bt.charCodeAt(0) - 97, y: 15 - parseInt(bt.slice(1), 10) };
        lkPaintBoard();
      } else if (m.best === '') {
        LK.best = null;
        lkPaintBoard();
      }
      return;
    }
    if (m.type === 'autodropDone') {
      var el2 = document.getElementById('lkStatus');
      if (el2) el2.textContent = lkL('自动落子已点击 (' + m.x + ',' + m.y + ') × ' + m.count,
                                     'Dropped (' + m.x + ',' + m.y + ') x ' + m.count);
      return;
    }
  }
}
