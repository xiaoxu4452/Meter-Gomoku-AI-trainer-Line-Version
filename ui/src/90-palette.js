// ---- palette window: board colours, page background, themes ----
function wireColors() {
  if (els.btn_color) els.btn_color.onclick = function () { openColorPop(); };
  els.cp_close.onclick = closeColorPop;
  els.colorPop.addEventListener('click', function (e) { if (e.target === els.colorPop) closeColorPop(); });
  if (els.cp_custom) els.cp_custom.onclick = function () { cpShowCustom(true); };
  if (els.cp_custom_back) els.cp_custom_back.onclick = function () { cpShowCustom(false); };
  var cpa = document.getElementById('cp_apply');
  if (cpa) {
    cpa.textContent = T('cpApply');
    cpa.title = T('cpApplyTtl');
    cpa.onclick = function () { cpApplyCustom(); };
  }
  els.cp_target.onclick = function (e) {
    var b = e.target.closest('button'); if (!b) return;
    CP.target = (b.getAttribute('data-tg') === 'page') ? 'page' : 'board';
    cpSyncSegs();
    cpFromColor(cpCurrentHex());
  };

  els.cp_presets.innerHTML = CP_PRESETS.map(function (c) {
    return '<button type="button" data-c="' + c + '" style="background:' + c + '" title="' + c + '"></button>';
  }).join('');
  [].forEach.call(els.cp_presets.querySelectorAll('button'), function (b) {

    b.onclick = function () { cpFromColor(b.getAttribute('data-c')); cpCommit(true); };
  });
  try { cpMigrateThemes(); } catch (eMig) {}
  cpPaintThemes();
  cpBindDrag(els.cp_sv, 'sv', function (x, y) {
    CP.s = x; CP.v = 1 - y; cpLive();
  });
  cpBindDrag(els.cp_hue, 'hue', function (x) {
    CP.h = x * 360; cpLive();
  });

  [['cp_r', 'cp_rn', 0], ['cp_g', 'cp_gn', 1], ['cp_b', 'cp_bn', 2]].forEach(function (t) {
    var s = els[t[0]], n = els[t[1]], idx = t[2];
    function set(v, commit) {
      var rgb = cpRGB(); rgb[idx] = Math.max(0, Math.min(255, Math.round(+v || 0)));
      cpFromRGB(rgb[0], rgb[1], rgb[2]);
      if (commit) cpCommit(); else cpLive();
    }
    if (s) {
      s.oninput = function () { set(s.value, false); };
      s.onchange = function () { set(s.value, true); };
    }
    if (n) n.onchange = function () { set(n.value, true); };
  });
  els.cp_hex.onchange = function () {
    var rgb = hexToRgb255(els.cp_hex.value);
    if (!rgb) { toast(T('cpBad')); cpSyncFields(); return; }
    cpFromRGB(rgb[0], rgb[1], rgb[2]);
    cpCommit();
  };
  els.cp_reset.onclick = function () {
    if (!S.customColors || typeof S.customColors !== 'object') S.customColors = {};
    S.boardColor = ''; S.pageBgColor = '';

    S.customColors.board = ''; S.customColors.page = ''; S.customColors.accent = '';

    if (S.theme === 'custom') { S.theme = 'light'; S.customBase = 'light'; }

    applyColors();
    save();
    applyTheme();
    cpFromColor(cpCurrentHex());
    toast(T('cpReset'));
  };
}

var CARD_IDS = ['setup', 'analysis', 'engine', 'hist'];
var DEFAULT_CARDS = { setup: 0, analysis: 0, engine: 1, hist: 0 };

var MIN_THREADS = 2;
var PREFS_KEY = 'gbcalc.prefs.v1';
// cores / hashMB are not in this table: the four pages (main / link / replay / vision) each
// own an S over one localStorage, so a stale window's save() overwrote them. They live in
// ENGINE_PREF_KEY and are written only on an explicit change.
var PREF_FIELDS = ['cores', 'hashMB', 'turnMs', 'rule', 'lang', 'theme',
                   'cards', 'customBase', 'aiB', 'aiW', 'linkAuto', 'linkClicks',
                   'candRange', 'maxDepth', 'maxNodes', 'uiFont', 'stoneSound'];
function prefsAll() {
  var o = null;
  try { o = JSON.parse(localStorage.getItem(PREFS_KEY) || 'null'); } catch (e) { o = null; }
  return (o && typeof o === 'object') ? o : {};
}
function prefGet(k, def) {
  var o = prefsAll();
  return (o[k] === undefined || o[k] === null) ? def : o[k];
}
function prefSet(k, v) {
  try {
    var o = prefsAll();
    if (v === undefined) delete o[k]; else o[k] = v;
    localStorage.setItem(PREFS_KEY, JSON.stringify(o));
  } catch (e) {}
}
function prefsSyncFromS() {
  try {
    var o = prefsAll(), ch = false;
    PREF_FIELDS.forEach(function (k) {
      if (S[k] === undefined) return;
      if (k === 'cores' && !(S[k] >= MIN_THREADS)) return;
      if (k === 'hashMB' && !(S[k] >= 1)) return;
      var a = S[k], b = o[k];
      if (typeof a === 'object') { if (JSON.stringify(a) !== JSON.stringify(b)) { o[k] = a; ch = true; } }
      else if (a !== b) { o[k] = a; ch = true; }
    });
    if (ch) localStorage.setItem(PREFS_KEY, JSON.stringify(o));
  } catch (e) {}
}
function prefsApplyToS() {
  try {
    var o = prefsAll();
    PREF_FIELDS.forEach(function (k) {
      if (o[k] === undefined || !S.hasOwnProperty(k)) return;
      var v = S[k];
      var bad = (v === undefined || v === null || v === '');
      if (k === 'cores') bad = !(v >= MIN_THREADS);
      if (k === 'hashMB') bad = !(v >= 1);
      if (k === 'cards') bad = !v || typeof v !== 'object';
      if (bad) S[k] = o[k];
    });
  } catch (e) {}
}
// Threads / hash: engine parameters, not UI state. One dedicated key (ENGINE_PREF_KEY) is the
// single source of truth; only an explicit user change or the factory default writes it, and
// every boot / host-dispatch path reads it.
var ENGINE_PREF_KEY = 'gbcalc.engine.v1';
function enginePrefAll() {
  var o = null;
  try { o = JSON.parse(localStorage.getItem(ENGINE_PREF_KEY) || 'null'); } catch (e) { o = null; }
  return (o && typeof o === 'object') ? o : null;
}
// Read: accept only already-valid values from the dedicated key (no merging); 0 = fall back.
function enginePrefGet() {
  var o = enginePrefAll() || {};
  return { cores: (o.cores >= MIN_THREADS) ? o.cores : 0,
           hashMB: (o.hashMB >= 1) ? o.hashMB : 0 };
}
// Write: the only entry point. Keeps the old value when cores/hashMB are invalid.
function enginePrefSet(cores, hashMB) {
  var o = enginePrefAll() || {};
  if (cores >= MIN_THREADS) o.cores = cores;
  if (hashMB >= 1) o.hashMB = hashMB;
  o.ts = Date.now();
  try { localStorage.setItem(ENGINE_PREF_KEY, JSON.stringify(o)); } catch (e) {}
}

var WEIGHTS_PREF_KEY = 'gbcalc.engine.weights';
var VARIANT_PREF_KEY = 'gbcalc.engine.variant';
function variantPrefGet() {
  try { var v = localStorage.getItem(VARIANT_PREF_KEY); return v || ''; } catch (e) { return ''; }
}
function variantPrefSet(v) { try { localStorage.setItem(VARIANT_PREF_KEY, v || ''); } catch (e) {} }
function weightsPrefGet() {
  try {
    var v = localStorage.getItem(WEIGHTS_PREF_KEY);
    return (v === 'nnue' || v === 'classic') ? v : '';
  } catch (e) { return ''; }
}
function weightsPrefSet(v) {
  try {
    if (v === 'nnue' || v === 'classic') localStorage.setItem(WEIGHTS_PREF_KEY, v);
  } catch (e) {}
}
// One-time migration: when the key does not exist yet, seed it with the valid values from the
// legacy prefs / settings.v1 (leave it empty when neither has a valid value, so an explicit
// user change writes it later).
function enginePrefEnsure() {
  if (enginePrefAll()) return;
  var pc = prefGet('cores', 0), ph = prefGet('hashMB', 0);
  if (!(pc >= MIN_THREADS) || !(ph >= 1)) {
    try {
      var s = JSON.parse(localStorage.getItem('gbcalc.settings.v1') || '{}');
      if (!(pc >= MIN_THREADS) && s.cores >= MIN_THREADS) pc = s.cores;
      if (!(ph >= 1) && s.hashMB >= 1) ph = s.hashMB;
    } catch (e) {}
  }
  if (pc >= MIN_THREADS || ph >= 1) enginePrefSet(pc, ph);
}
// Align this page's S engine fields with the source of truth (only when the key holds a valid
// value). Called on boot / link-mode switch / before every save().
function enginePrefApplyToS() {
  if (S.hasOwnProperty('cores')) { var c = enginePrefGet().cores; if (c >= MIN_THREADS) S.cores = c; }
  if (S.hasOwnProperty('hashMB')) { var h = enginePrefGet().hashMB; if (h >= 1) S.hashMB = h; }
}

function savePins() { prefSet('pins', CARD_PIN); }

var CARD_PIN = (function () {
  var p = prefGet('pins', null);
  if (p && typeof p === 'object') {
    var o = {};
    for (var k in p) o[k] = !!p[k];
    return o;
  }
  return { engine: true };
})();

function cardVis() {

  if (S.cards && S.cards.curve !== undefined) S.cards = null;
  if (!S.cards || typeof S.cards !== 'object') S.cards = {};
  CARD_IDS.forEach(function (id) {
    if (S.cards[id] === undefined) S.cards[id] = DEFAULT_CARDS[id];
  });
  return S.cards;
}
function applyCardVis() {
  if (SET_MODE) return;   // the settings page has no card docks; its embedded copy stays visible
  var v = cardVis();
  CARD_IDS.forEach(function (id) {
    var el = document.querySelector('.card[data-id="' + id + '"]');
    if (!el) return;
    if (RVA_MODE && RVA.anaOpen && id === 'analysis') { el.hidden = false; return; }
    el.hidden = !v[id];
  });
  buildCardMenu();
  syncDocks();
  // Show/hide changes the dock widths, which is exactly what the window floor is made of.
  try { minWinInvalidate(); } catch (eCV2) {}

  syncPinKeys();
}

