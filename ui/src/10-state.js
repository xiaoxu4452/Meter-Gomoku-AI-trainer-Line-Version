// ---- state: S is persisted (gbcalc.settings.v1), G is runtime only ----
var S = {
  lang: 'zh', theme: 'light',
  mode: 'pve',

  egSeq: true, egColor: 1,

  egLocked: false, egBase: null,

  aiB: false, aiW: false,
  side: '',

  turnMs: 2000,
  rule: 0,
  cores: 0, hashMB: 0,
  weights: '',
  candRange: 3, maxDepth: 100, maxNodes: 0,
  variant: '',
  hashDefMig: false,
  coresDefault: '',

  coach: false,

    bgThink: true,
  stoneSound: 'place',
  dynTime: true,

  showNum: true,
  logOn: true,
  codeOn: true,
  coordOn: true,
  anaData: true,

  rvNum: false,
  rvSpeedSec: 1,
  paused: false,

  boardColor: '', pageBgColor: '', cssVars: null,

  customColors: { board: '', page: '' },

  previewOn: true,
  undoMark: true,
  customBase: 'light',
  // Default 1 analysis point: a single-PV search reaches ~2 ply deeper than a 3-PV search
  // at the same 10 s budget (measured 27 vs 25), so full-strength analysis is the default
  // and multi-point routes stay opt-in through the Analysis-points setting.
  nbest: 1,

  cards: null,

    uiFont: null,
};

var G = {
  moves: [],
  board: null,
  busy: false,
  engineOffline: false,
  retryTimer: 0,
  retryLeft: null,

  sideSettle: false,
  sideSettleT: 0,
  sideSettleWasBusy: false,
  reconBoost: false,
  over: false,
  overWinner: 0,
  overKind: '',
  overForbid: '',
  lastStat: null,
  curve: [],
  heat: [],
  heatGen: 0,
  heatColors: 2,

  coach: [],
  coachGen: 0,
  heatLen: -1,
  nums: [],
  think: [],
  missRings: [],
  redo: [],
  rvRecord: null,
  loaded: null,
  review: null,
  rvPlaying: false,
  rvTimer: 0,

  host: { cpu: 4, threadsDefault: 2, threadsMax: 3, memMB: 4096, native: false },
  hover: null,

  ana: { gen: 0, busy: false, kind: '', marks: [], rows: [],

         defWinUntil: 0, defRefining: false, autoDefend: false, defTimer: null,

         deferTmr: null },

  fwd: { on: false, gen: 0, line: [], idx: -1, hover: -1, busy: false, timer: 0,
         committed: -1, hold: false, sel: -1, hoverTimer: 0, base: 0, kind: '', atk: 0,

         wantVcx: false, want: '', want2: '', vcxAt: -1, vcxMarks: [] },
};

function newBoard() {
  var m = [], y, x, row;
  for (y = 0; y < N; y++) { row = []; for (x = 0; x < N; x++) row.push(0); m.push(row); }
  return m;
}
function hideReviewNav() {
  els.btn_rv_prev.hidden = els.btn_rv_next.hidden = els.rvPos.hidden = els.btn_rv_exit.hidden = true;

  rvStopPlay();
  if (els.btn_rv_play) els.btn_rv_play.hidden = true;
  if (els.rvSpeed) els.rvSpeed.hidden = true;
}
function setMissBox() {
  var n = G.review ? G.review.miss : 0;
  els.rvMiss.textContent = T('miss') + ' ' + n;
}
function resetGame(keepLoaded) {
  engMsgClear();
    try { LocalAI.markDirty(); } catch (eRG0) {}
  G.moves = []; G.board = newBoard(); G.curve = [];
  clearHeat();
  clearCoach();
  anaReset();
    liveAnaBoardChanged();
  G.ana.autoDefend = false;
  if (els.swapPop) els.swapPop.hidden = true;
  G.missRings = []; G.redo = []; G.review = null; G.lastStat = null;
  G.over = false; G.overWinner = 0; G.overKind = ''; G.overForbid = '';

  S.egLocked = false; S.egBase = null;
  if (!keepLoaded) G.loaded = null;
  els.dockL.style.display = '';
  els.dockR.style.display = '';
  hideReviewNav();
  setMissBox();
  persistGame();
  paint();
}
function curColor() { return (G.moves.length % 2 === 0) ? 1 : 2; }

function myColor() { return (!!S.aiB === !!S.aiW) ? 0 : (S.aiB ? 2 : 1); }

function isAiColor(c) { return (c === 1) ? !!S.aiB : !!S.aiW; }


function aiVsAi() { return !!S.aiB && !!S.aiW; }

function humanBoth() { return !S.aiB && !S.aiW; }

function setAiSides(b, w) {

  if (linkSessionOn() && LINK_CFG_LAST &&
      typeof LINK_CFG_LAST.aiB === 'boolean' && typeof LINK_CFG_LAST.aiW === 'boolean') {
    b = LINK_CFG_LAST.aiB === true; w = LINK_CFG_LAST.aiW === true;
  }
  S.aiB = !!b; S.aiW = !!w;
  S.side = (S.aiB === S.aiW) ? '' : (S.aiB ? 'w' : 'b');
  try { dashEvalRefresh(); } catch (e) {}
  try { bgThinkYield(); } catch (e2) {}
}

var els = {};
function grab() {
  ['t_title','t_ver','btn_history','btn_lang','btn_color','btn_about','about','ab_body','ab_close','t_about',
   'board','boardWrap',
   'btn_pause','btn_first','btn_prev','btn_next','btn_last','btn_reset','btn_save','boardBtns',
   'btn_rot','btn_mirror','btn_shift','mirrorPop','shiftPop','t_mirrorTtl','t_shiftTtl',
   'btn_mv_fv','btn_mv_fh','btn_mv_d1','btn_mv_d2','btn_mv_close',
   'btn_mv_up','btn_mv_down','btn_mv_left','btn_mv_right','btn_shift_close',
   'btn_ten','btn_balcall','yamaDecl','taraSwap','btn_tara_yes','btn_tara_no',
   'openBar','openHint','boardFoot','swapPop','t_swapTtl','btn_swap_first','btn_swap_second',
   't_code','inp_code','btn_copy','btn_paste','btn_import_code','inp_code_file','btn_load',
   't_dbTtl','btn_dbSave','btn_dbNew','btn_dbOpen','btn_dbClear','btn_dbAnnot','dbNameTag',
   'btn_review','rvBar','rvGroup','btn_recite','btn_replay','rvMiss',
   'btn_rv_prev','btn_rv_next','btn_rv_exit','rvPos','btn_redo_rv','btn_save_rv','btn_rv_hist',
   'btn_rv_play','rvSpeed',

   'btn_link', 'linkPane','linkStatus','lk_auto','lk_bal','lk_eval',
   'lk_select','lk_black','lk_white',
   'btn_vis','visPane','visView','visBox','visInput','visImg','visPos','btn_vis_del',
   'btn_vis_prev','btn_vis_next','btn_vis_upload','btn_vis_shot',
   'btn_vis_rec','btn_vis_rc','visRcBox','btn_vis_load','btn_vis_vc','visMsg','file_vis',

   'btn_vis_crop','visCrop','cropStage','cropCanvas','t_visCropTitle','t_visCropHint','t_visCropSize',
   'btn_crop_reset','btn_crop_cancel','btn_crop_ok',

   'btn_vis_edit','visEditBar','btn_ve_swap','btn_ve_del','btn_ve_add','btn_ve_addb',
   'btn_ve_addw','veAddKeys','btn_ve_fillb','btn_ve_fillw','btn_ve_undo',
   'visCodeBar','visCode','btn_vis_codecopy','t_visCode',
   'btn_vd_sel','btn_vd_all','btn_vd_del',
   'visDrawer','vdList','vdCount','btn_vd_close','t_visDrawer','t_vdTip',
   'stage','dockL','dockR','boardCol',
   't_setup','seg_mode','seg_side','t_mode','t_side','t_turn','sideHint',
   'egBar','btn_eg_ok','btn_eg_seq','btn_eg_free','egKeys','btn_eg_b','btn_eg_w',
   'num_turn','t_rule','sel_rule','ruleHint',
   'sysInfo','t_cores','sel_cores','coresHint','t_hash','sel_hash','t_variant','sel_variant','variantHint','t_weights','sel_weights','weightsHint','t_candRange','sel_candRange','candRangeHint','t_multiPv','sel_multiPv','multiPvHint',
   't_maxDepth','sel_maxDepth','inp_maxDepth','t_maxNodes','sel_maxNodes','inp_maxNodes',

   't_secGame','t_secEngine','t_secView','t_secCode',

   'hashInfo',
   't_coach','chk_coach','t_coachHint',
   'heatLegend','t_heatBest','t_heatGood','t_heatFair','t_heatPoor',
   't_showNum','chk_num','t_showNumHint',
   't_showLog','chk_log','t_showLogHint',
   't_showCode','chk_code','t_showCodeHint',
   't_showCoord','chk_coord','t_showCoordHint',
   't_bgThink','btn_bgThink','t_bgThinkHint',
   't_dynTime','btn_dynTime','t_dynTimeHint',
   'btn_rv_num',
   't_preview','chk_preview','t_previewHint',
   't_undoMark','chk_undoMark','t_undoMarkHint','t_stoneSound','chk_stoneSound','t_stoneSoundHint',
   'fwdBox','btn_fwd','btn_fwd_vcf','btn_fwd_vct','btn_fwd_ok','btn_fwd_prev','btn_fwd_next','fwdBody','fwdMsg','fwdSeq','fwdLg','fwdLgB','fwdLgW','btn_fwd_clear',
   'vcxPop','vcxPopBody','vcxPop_close','t_vcxPop',
   't_engine','t_depth','t_speed','t_nodes','t_time','t_eval','t_best',
   'st_depth','st_speed','st_nodes','st_time','st_eval','st_best','st_line','pvBox',

  'turnPill',
   't_curve','t_curveTtl','curve','curveAxis','curveScroll','curveWrap','curveHover','curveInfo',
   't_blackCurve','t_whiteCurve','ci_b_score','ci_b_win','ci_w_score','ci_w_win',
   'drawer','drList','drCount','dr_save','dr_open','dr_del','dr_close','dr_all',
   'dr_exp','dr_imp','ctxMenu','file_imp',

   'btn_color','colorPop','t_color','cp_close','cp_target','cp_sv','cp_hue',
   'cp_r','cp_g','cp_b','cp_rn','cp_gn','cp_bn','cp_hex','cp_presets','cp_prev','cp_hint','cp_reset',
   'cpPresetRow','cp_theme_presets',
   'cpThemesView','cpCustomView','cp_custom','cp_custom_back','t_cpCustom',
   't_cpTarget','t_cpHex','t_cpPreset',
   'btn_set','btn_settings','setPop','btn_aiside','btn_nums','aiSidePop','btn_ai_close',
   'ai_side_b','ai_side_w','t_aiTurn','num_turn2','btn_live',
   't_analysis','btn_an_calc','btn_an_bal','btn_an_baln','btn_an_defend',
   'routesBox','rtList',
   'num_nbest','t_nbest','t_nbestHint',
   't_history','t_saved','t_drTip','ab_home'].forEach(function (id) {
    els[id] = document.getElementById(id);
  });
}

var BOARD_MIN_DPR = 2;
function boardDpr() { return Math.max(BOARD_MIN_DPR, window.devicePixelRatio || 1); }

var _boardSide = 0, _boardPx = 0;
function layoutBoard() {
  var box = els.boardWrap.getBoundingClientRect();

  var pad = 4;
  // Small windows used to clip the right-hand columns: clamp to the real wrap size.
  var availW = Math.max(0, Math.floor(box.width) - pad * 2);
  var availH = Math.max(0, Math.floor(box.height) - pad * 2);
  var side = Math.min(availW, availH);
  if (!(side > 0)) side = 120;
  var dpr = boardDpr();
  var px = Math.round(side * dpr);
  // Assigning canvas.width/height reallocates the backing store and wipes it. Doing that on
  // every layout pass (a fold, a hover repaint, a resize tick that did not move the edge) was
  // the most expensive single thing in the frame; only touch it when the pixel size moved.
  if (px !== _boardPx || side !== _boardSide) {
    _boardSide = side;
    _boardPx = px;
    els.board.style.width = side + 'px';
    els.board.style.height = side + 'px';
    els.board.width = px;
    els.board.height = px;
  }
  paint();
  drawCurve();
}

/* ---- one layout pass per animation frame ------------------------------------------------
   Each mode used to install its own window resize listener and its own ResizeObserver on
   #boardWrap, and every one of them ran fitFont() + layoutBoard() + a mode draw. A drag
   therefore ran the whole chain four to six times per frame, each pass restyling the
   document and forcing its own synchronous layout - that is what made resizing stutter.
   Layout work is now coalesced: one frame -> one measure -> one relayout. */
var __lyHooks = [], __lyRaf = 0, __lyBound = false;
function onLayout(fn) {
  if (typeof fn !== 'function') return;
  if (__lyHooks.indexOf(fn) < 0) __lyHooks.push(fn);
}
function runLayoutPass() {
  __lyRaf = 0;
  if (document.hidden) return;
  // Measure first, write afterwards: reportMinWinWidth reads geometry, and letting it run
  // between two style writes turned every pass into layout thrashing.
  try { reportMinWinWidth(); } catch (eMW) {}
  for (var i = 0; i < __lyHooks.length; i++) {
    try { __lyHooks[i](); } catch (eLY) {}
  }
}
function scheduleLayout() {
  if (__lyRaf) return;
  __lyRaf = (window.requestAnimationFrame || function (f) { return setTimeout(f, 16); })(runLayoutPass);
}
function bindLayoutLoop() {
  if (__lyBound) return;
  __lyBound = true;
  window.addEventListener('resize', scheduleLayout);
  if (window.ResizeObserver && els.boardWrap) {
    new ResizeObserver(scheduleLayout).observe(els.boardWrap);
  }
  try {
    if (document.fonts && document.fonts.ready && document.fonts.ready.then)
      document.fonts.ready.then(function () { minWinInvalidate(); scheduleLayout(); });
  } catch (eF) {}
}

/* All keys are one non-wrapping row. The window floor is that row plus a little
   breathing room: at the minimum size the board column is as wide as the whole key
   row, and nothing (board, axis labels, keys) may be clipped. The floor is derived
   from the stage geometry instead of "innerWidth - column": when the column is
   already pinned at min-content that shortcut under-reports and the window stops
   too early, cutting the right edge of the board. */
var __mwKey = '', __mwRef = 0;
function minWinInvalidate() { __mwKey = ''; _dockMemoW = -1; }
function reportMinWinWidth(force) {
  var foot = document.getElementById('boardFoot');
  var col = document.getElementById('boardCol');
  if (!foot || !col || document.body.classList.contains('rva')) return;
  var inner = window.innerWidth || document.documentElement.clientWidth;
  // The floor only depends on the key row, the dock widths, the stage padding and the
  // window chrome - none of which move with the window width. While none of them has
  // changed (idle fold, hover, redundant observer tick) the whole measurement is skipped.
  var key = inner + '|' + document.body.className + '|' + (window.devicePixelRatio || 1);
  if (!force && __mwRef === inner && key === __mwKey) return;
  // #boardFoot is width:max-content, so its box is the natural one-row width no
  // matter how wide the window is (no clamping, no squeezed children). Its right edge
  // is measured too: when the window is already narrower than the row, that edge is the
  // exact width the row needs, with no estimate in between.
  var footRect = foot.getBoundingClientRect();
  var need = Math.ceil(footRect.width);
  if (!(need > 0)) return;
  var PAD = 2;                        // 1-2 px of slack so the last key never sits on the edge
  var minCss = 0;
  var stage = document.getElementById('stage');
  if (stage) {
    var ss = getComputedStyle(stage);
    var padX = (parseFloat(ss.paddingLeft) || 0) + (parseFloat(ss.paddingRight) || 0);
    var gap = parseFloat(ss.columnGap) || 0;
    var content = stage.clientWidth - padX;   // room for the flex children
    // The floor is measured against ONE dock, never against the dock count currently on
    // screen. Summing the visible docks made the floor jump by a whole dock the moment the
    // layout switched between two columns and one, and the host then force-resized the window
    // mid-drag - the snap that looked like an animation. One dock is also the true minimum:
    // at that width the columns are already merged.
    var dockShown = false;
    [].forEach.call(stage.children, function (c) {
      if (c === col) return;
      var s2 = getComputedStyle(c);
      if (s2.display === 'none' || s2.position === 'absolute') return;
      if (c.getBoundingClientRect().width > 0) dockShown = true;
    });
    var oneDock = dockShown ? Math.round(dockBaseWidth() * 0.8) : 0;
    // Everything outside the stage content box, plus that one dock and the two flex gaps
    // around the column, plus the key row itself.
    minCss = Math.ceil((inner - content) + oneDock + gap * 2 + need + PAD);
  } else {
    minCss = Math.ceil(inner - col.clientWidth + need + PAD);
  }
  // Self-correcting bound: if the row already reaches past the client edge, the window
  // must be at least as wide as that edge. The composed estimate above loses a few pixels
  // to sub-pixel padding and rounding, and those few pixels are exactly what kept cutting
  // the tail of the last key; measuring the overflow instead of predicting it closes the
  // gap on the next pass, whatever the cause.
  var cover = Math.ceil(footRect.right) + 1;
  if (cover > inner && cover > minCss) minCss = cover;
  if (minCss < 520) minCss = 520;
  if (minCss > 2400) minCss = 2400;
  __mwKey = key; __mwRef = inner;
  var dprNow = window.devicePixelRatio || 1;
  var prev = window.__minWinCssW || 0;
  var dprChanged = Math.abs(dprNow - (window.__minWinDpr || 0)) > 0.001;
  // A growth is always reported (even by one pixel - that is the clipped key); a shrink
  // needs 2 px so a rounding wobble cannot make the floor breathe during a drag. A
  // monitor/zoom change keeps the floor but changes its device mapping, so it is resent.
  if (!dprChanged) {
    if (minCss > prev) { if (minCss - prev < 1) return; }
    else if (prev - minCss < 2) return;
  }
  // Only latch after a successful post: during early boot chrome.webview may not
  // exist yet, and caching then would suppress every later retry (min floor stuck).
  try {
    if (!window.chrome || !window.chrome.webview) return;
    // dpr travels with the floor: it is the exact CSS->device factor this document was
    // laid out with. The host used to guess it from clientWidth/innerWidth when the
    // message arrived, which raced the drag (the numbers came from different instants,
    // the log showed 1.79...2.00 for one window) and mapped the floor ~8% short - the
    // window could then be dragged until the last key hung outside the client area.
    window.chrome.webview.postMessage({
      type: 'minWinW', w: minCss, inner: inner, dpr: dprNow
    });
    window.__minWinCssW = minCss;
    window.__minWinDpr = dprNow;
  } catch (e) {}
}
// The row width depends on fonts, language and which cards are visible, not on the window
// size, so a few late kicks at boot are enough - no permanent resize polling.
[400, 1500, 3500].forEach(function (t) {
  setTimeout(function () { try { minWinInvalidate(); reportMinWinWidth(true); } catch (e) {} }, t);
});
var _footObs = null;
function closeAiSidePop() {
  if (els.aiSidePop) els.aiSidePop.hidden = true;
  if (els.btn_aiside) els.btn_aiside.classList.remove('on');
}
// 弹窗互斥：移动棋谱弹窗与 AI 执子面板不同时停留，避免两个悬浮卡叠在棋盘上。
function closeMovePops() {
  if (els.mirrorPop) els.mirrorPop.hidden = true;
  if (els.shiftPop) els.shiftPop.hidden = true;
}
function syncFootPops() {
  // The popups float above the button row and are position:absolute, so opening
  // them must not re-measure or re-lay-out the footer (that used to jitter the board).
  var foot = document.getElementById('boardFoot');
  if (!foot) return;
  foot.classList.remove('pop-ai', 'pop-shift', 'pop-mirror');
  foot.style.minHeight = '';
  ['aiSidePop', 'shiftPop', 'mirrorPop'].forEach(function (id) {
    var el = document.getElementById(id);
    if (el) el.style.minHeight = '';
  });
}
function footPopsWatch() {
  if (_footObs || !window.MutationObserver) return;
  _footObs = new MutationObserver(function () { syncFootPops(); });
  ['aiSidePop', 'shiftPop', 'mirrorPop'].forEach(function (id) {
    var el = document.getElementById(id);
    if (el) _footObs.observe(el, { attributes: true, attributeFilter: ['hidden'] });
  });
}

/* Theme colours are read by the canvas painters many times per frame (grid, frame, axis,
   stars, every chart tick). getComputedStyle forces a style resolve each call, so the values
   are memoised and dropped whenever the palette is rewritten (applyColorVars) - that keeps a
   repaint down to one style read instead of dozens. */
var __cssCache = Object.create(null);
function css(name, def) {
  var v = __cssCache[name];
  if (v === undefined) {
    try { v = getComputedStyle(document.body).getPropertyValue(name); } catch (e) { v = ''; }
    v = (v || '').trim();
    __cssCache[name] = v;
  }
  return v || (def !== undefined ? def : '');
}
function cssInvalidate() {
  __cssCache = Object.create(null);
  CURVE_SIG = '';                 // the chart bakes the palette into its pixels
}

function geom() {
  var cv = els.board, dpr = boardDpr();
  var size = cv.width / dpr;
  var axis = Math.max(14, size * 0.055);
  var pad = axis + Math.max(4, size * 0.012);
  var gap = (size - pad * 2) / (N - 1);
  return { size: size, dpr: dpr, axis: axis, pad: pad, gap: gap };
}

function numShown() { return (RV_MODE || RVA_MODE) ? !!S.rvNum : !!S.showNum; }

function applyShowOptions() {
  try { paint(); } catch (eP) {}
}

// Move numbers: serif face (Source Han Serif / Noto Serif SC), centred by glyph box instead of
// the em box - with a serif face the em middle sits visibly high inside the stone.
var NUM_FONT = '"Source Han Serif SC","Noto Serif SC","Noto Serif CJK SC","思源宋体","SimSun",serif';
var NUM_SCALE = 0.5;              // small .44 / normal .50 / large .58
var NUM_WEIGHT = 700;             var NUM_ITALIC = false;
var STONE_STYLE = 'flat';         function numFontStr(px, weight) {
  var w = (weight === undefined || weight === null) ? NUM_WEIGHT : weight;
  return (NUM_ITALIC ? 'italic ' : '') + w + ' ' + px + 'px ' + NUM_FONT;
}
function numGlyphDy(ctx, txt) {
  var m = ctx.measureText(txt);
  var a = m.actualBoundingBoxAscent, d = m.actualBoundingBoxDescent;
  return (isFinite(a) && isFinite(d)) ? (a - d) / 2 : 0;
}

function pxy(p) { return p.x !== undefined ? [p.x, p.y] : [p[0], p[1]]; }
function pset(p, x, y) { if (p.x !== undefined) { p.x = x; p.y = y; } else { p[0] = x; p[1] = y; } }

function layoutTip(msg) {
  setStat(null, msg);
  var host = document.getElementById('boardCol');
  if (!host) return;
  var old = document.getElementById('layTip');
  if (old && old.parentNode) old.parentNode.removeChild(old);
  var d = document.createElement('div');
  d.id = 'layTip'; d.className = 'laytip'; d.textContent = msg;
  host.appendChild(d);
  setTimeout(function () { if (d && d.parentNode) d.parentNode.removeChild(d); }, 1800);
}
function layoutAlive() {
  if (RV_MODE || G.review) { layoutTip(T('layoutRV')); return false; }
  if (G.busy) { layoutTip(T('layoutBusy')); return false; }
  return true;
}

function layoutApply(map) {
  if (!layoutAlive()) return false;
  var lists = [G.moves], r, i, p, q;
    if (G.redo) for (r = 0; r < G.redo.length; r++) lists.push(G.redo[r].moves || G.redo[r]);
  if (S.egBase) lists.push(S.egBase);
  if (G.loaded && G.loaded.moves) lists.push(G.loaded.moves);
  for (r = 0; r < lists.length; r++)
    for (i = 0; i < lists[r].length; i++) {
      q = map.apply(null, pxy(lists[r][i]));
      if (q[0] < 0 || q[1] < 0 || q[0] >= N || q[1] >= N) { setStat(null, T('shiftOOB')); return false; }
    }
  for (r = 0; r < lists.length; r++)
    for (i = 0; i < lists[r].length; i++) {
      p = lists[r][i]; q = map.apply(null, pxy(p)); pset(p, q[0], q[1]);
    }
  G.board = newBoard();
  for (i = 0; i < G.moves.length; i++) { p = G.moves[i]; G.board[p.y][p.x] = p.c; }
  G.hover = null;
  clearHeat();
  G.coach = []; G.coachGen++;
  anaReset();
  G.missRings = [];
  if (G.fwd && G.fwd.on && !G.fwd.hold) fwdQueue();
  paint();
  syncCodeUI();
  return true;
}

var ROT_CW  = function (x, y) { return [N - 1 - y, x]; };
var ROT_CCW = function (x, y) { return [y, N - 1 - x]; };
var FLIP_H  = function (x, y) { return [N - 1 - x, y]; };
var FLIP_V  = function (x, y) { return [x, N - 1 - y]; };
var DIAG_1  = function (x, y) { return [y, x]; };
var DIAG_2  = function (x, y) { return [N - 1 - y, N - 1 - x]; };
var SHIFT_U = function (x, y) { return [x, y - 1]; };
var SHIFT_D = function (x, y) { return [x, y + 1]; };
var SHIFT_L = function (x, y) { return [x - 1, y]; };
var SHIFT_R = function (x, y) { return [x + 1, y]; };

function cellAt(px, py) {
  var g = geom();
  var x = Math.round((px - g.pad) / g.gap), y = Math.round((py - g.pad) / g.gap);
  if (x < 0 || y < 0 || x >= N || y >= N) return null;
  return { x: x, y: y };
}

