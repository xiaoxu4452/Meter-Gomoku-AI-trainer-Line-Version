// ---- card layout: docking, reorder, collapse, hide ----
// Link mode: collect every card into the left dock, so the empty right dock collapses to
// zero width and the board gets a wider viewport. Mirrors cardOrderBySelect()'s link test,
// so cards opened later from Settings land on the left too.
function applyLayout() {
  var l = loadLayout();
  var order = l.order || {};
  var fresh = !order.L && !order.R;
  LAY_SIDE = (l.side === 'R') ? 'R' : 'L';

  restoreWideOrder(l);
  if (fresh) { if (linkSessionOn()) defaultLayoutLink(); else defaultLayout(); }

  var mode = dockMode();
  var compact = mode === 'single';
  if (compact) mergeCardsToSide(LAY_SIDE);
  document.body.classList.toggle('compactDock', compact);
  document.body.classList.toggle('docksTight', mode === 'tight');

  var col = l.collapsed || {};
  [].forEach.call(document.querySelectorAll('.card'), function (card) {
    setCardFolded(card, !!col[card.getAttribute('data-id')], true);
  });

  applyCardVis();
}
function persistLayout() {
  var l = loadLayout();
  var compact = isCompactLayout();
  if (compact) {
    // keep the wide-window order intact; only the compact side is stored
    l.side = LAY_SIDE;
    if (!l.order || (!l.order.L && !l.order.R)) {
      // no wide-window order yet: remember the factory split, not the merged single column
      l.order = { L: ['engine'], R: CARD_IDS.filter(function (id) { return id !== 'engine'; }) };
    }
  } else {
    l.order = {};
    ['dockL', 'dockR'].forEach(function (dn) {
      l.order[dn === 'dockL' ? 'L' : 'R'] = [].map.call(els[dn].querySelectorAll('.card'),
        function (c) { return c.getAttribute('data-id'); });
    });
  }

  l.collapsed = {};
  [].forEach.call(document.querySelectorAll('.card'), function (c) {
    if (c.classList.contains('collapsed')) l.collapsed[c.getAttribute('data-id')] = 1;
  });
  saveLayout(l);
  syncDocks();

  buildCardMenu();
}
// Window width crossing COMPACT_W: merge every card to the remembered side, or restore the
// wide-window two-column order. Never calls persistLayout (that would overwrite the wide order).
function syncResponsiveDock() {
  if (SET_MODE || LINK_MODE || RV_MODE || VIS_MODE) return;
  if (!els.dockL || !els.dockR) return;
  var mode = dockMode();
  var compact = mode === 'single';
  var tight = mode === 'tight';
  var was = document.body.classList.contains('compactDock');
  var wasTight = document.body.classList.contains('docksTight');
  // A resize frame that does not cross a stage boundary has nothing to do here: rebuilding
  // the card menu and re-syncing the docks on every tick was pure work with no visible effect.
  if (compact === was && tight === wasTight) {
    if (!compact) return;
    if (!(els.dockL.querySelector('.card') && els.dockR.querySelector('.card'))) return;
  }
  if (compact) {
    // merge whenever the columns are split (or the class was stale), not only when the right
    // dock holds a card: a right-side merge must also catch cards left on the other side
    var split = els.dockL.querySelector('.card') && els.dockR.querySelector('.card');
    if (!was || split) mergeCardsToSide(LAY_SIDE);
  } else if (was) {
    var l = loadLayout(), order = l.order || {};
    if (!order.L && !order.R) {
      // first boot while narrow: rebuild the standard two-column layout from scratch
      var eng = document.querySelector('.card[data-id="engine"]');
      if (eng && els.dockL) els.dockL.appendChild(eng);
      CARD_IDS.forEach(function (id) {
        if (id === 'engine') return;
        var c = document.querySelector('.card[data-id="' + id + '"]');
        if (c && els.dockR) els.dockR.appendChild(c);
      });
    } else {
      restoreWideOrder(l);
      var known = {};
      (order.L || []).concat(order.R || []).forEach(function (id) { known[id] = 1; });
      [].forEach.call(document.querySelectorAll('.card'), function (c) {
        if (!known[c.getAttribute('data-id')]) els.dockR.appendChild(c);
      });
    }
  }
  document.body.classList.toggle('compactDock', compact);
  document.body.classList.toggle('docksTight', tight);
  // The dock count changed, so the window floor (and the cached stage geometry) is stale.
  minWinInvalidate();
  syncDocks();
  buildCardMenu();
}

function setCardFolded(card, on, silent) {
  if (!card) return;
  card.classList.toggle('collapsed', !!on);
  if (!silent) layoutBoard();
}
function toggleCardFold(card) {
  if (!card) return;
  setCardFolded(card, !card.classList.contains('collapsed'));
  persistLayout();
}

var drag = null;
function initPanels() {
  [].forEach.call(document.querySelectorAll('.card'), function (card) {
    var h = card.querySelector('.card-h');
    if (h) h.addEventListener('mousedown', onCardDown);

    var dash = card.querySelector('.card-h .dash');
    if (dash) dash.addEventListener('click', function (e) {
      e.stopPropagation();
      toggleCardFold(card);
    });

    var pk = card.querySelector('.card-h .pinkey');
    if (pk) pk.addEventListener('click', function (e) {
      e.stopPropagation();
      var id = card.getAttribute('data-id');
      if (CARD_PIN[id]) {
        delete CARD_PIN[id];
        savePins();
        var v = cardVis(); v[id] = 0; save();
        applyCardVis(); layoutBoard();
      } else {
        CARD_PIN[id] = true;
        savePins();
        pinKeySync(pk, id);
      }
    });
  });
}
function onCardDown(e) {
  var card = e.target.closest('.card');
  if (!card) return;

  if (e.target.closest('button, input, select, a, .dash')) return;
  var r = card.getBoundingClientRect();
  var ph = document.createElement('div');
  ph.className = 'ph';
  ph.style.height = r.height + 'px';
  card.parentNode.insertBefore(ph, card);
  card.classList.add('floating');
  card.style.position = 'fixed';
  card.style.left = r.left + 'px';
  card.style.top = r.top + 'px';
  card.style.width = r.width + 'px';
  card.style.zIndex = 60;
  card.style.pointerEvents = 'none';
  document.body.classList.add('dragging');
  drag = { card: card, ph: ph, dx: e.clientX - r.left, dy: e.clientY - r.top,
           lastY: e.clientY, lastX: e.clientX };
  document.addEventListener('mousemove', onCardMove);
  document.addEventListener('mouseup', onCardUp);
  e.preventDefault();
}
function onCardMove(e) {
  if (!drag) return;
  drag.lastY = e.clientY; drag.lastX = e.clientX;
  drag.card.style.left = (e.clientX - drag.dx) + 'px';
  drag.card.style.top = (e.clientY - drag.dy) + 'px';
  var tgt = els.dockR;
  if (isCompactLayout() && els.boardWrap) {
    // narrow window: dropping on either side of the BOARD picks that dock; all cards follow on drop
    var br = els.boardWrap.getBoundingClientRect();
    tgt = dockBySide(e.clientX < (br.left + br.right) / 2 ? 'L' : 'R');
  } else {
    var docks = [els.dockL, els.dockR], best = 1e9;
    docks.forEach(function (d) {
      var r = d.getBoundingClientRect(), cx = (r.left + r.right) / 2;
      var dist = Math.abs(e.clientX - cx);
      if (dist < best) { best = dist; tgt = d; }
    });
  }
  var kids = [].filter.call(tgt.children, function (c) {
    return c.classList.contains('card') || c.classList.contains('ph');
  });
  var ref = null;
  for (var i = 0; i < kids.length; i++) {
    var r = kids[i].getBoundingClientRect();
    if (e.clientY < (r.top + r.bottom) / 2) { ref = kids[i]; break; }
  }
  if (drag.ph.parentNode !== tgt || drag.ph.nextSibling !== ref) tgt.insertBefore(drag.ph, ref);
}
function insertCardAtY(tgt, card, y) {
  var kids = [].filter.call(tgt.children, function (c) { return c.classList.contains('card'); });
  var ref = null;
  for (var i = 0; i < kids.length; i++) {
    var r = kids[i].getBoundingClientRect();
    if (y < (r.top + r.bottom) / 2) { ref = kids[i]; break; }
  }
  tgt.insertBefore(card, ref);
}
function onCardUp() {
  if (!drag) return;
  var card = drag.card, ph = drag.ph, lastY = drag.lastY;
  card.classList.remove('floating');
  card.style.position = ''; card.style.left = ''; card.style.top = '';
  card.style.width = ''; card.style.zIndex = ''; card.style.pointerEvents = '';
  document.body.classList.remove('dragging');

  var droppedSide = (ph.parentNode === els.dockR) ? 'R' : (ph.parentNode === els.dockL ? 'L' : '');
  var compactCross = isCompactLayout() && droppedSide && droppedSide !== LAY_SIDE;
  if (compactCross) {
    // "move to the other side" in a narrow window moves EVERY card there, and remembers the side
    LAY_SIDE = droppedSide;
    var tgt = dockBySide(droppedSide), other = dockBySide(otherSide(droppedSide));
    [].forEach.call(other.querySelectorAll('.card'), function (c) { tgt.appendChild(c); });
    if (ph.parentNode) ph.parentNode.removeChild(ph);
    insertCardAtY(tgt, card, lastY);
  } else {
    ph.parentNode.insertBefore(card, ph);
    if (ph.parentNode) ph.parentNode.removeChild(ph);
  }
  document.removeEventListener('mousemove', onCardMove);
  document.removeEventListener('mouseup', onCardUp);
  drag = null;
  layoutBoard(); persistLayout();
}

function applyLang() {
  var d = I18N[S.lang];
  // 2026-10-31: <... data-i18n="key"> is the declarative form used by the static markup. Nothing
  // used to apply it, so a handful of labels (e.g. the balance-point caption) stayed Chinese in
  // the English UI. Apply it generically: text from `key`, tooltip from `key` + "Ttl" when present.
  try {
    [].forEach.call(document.querySelectorAll('[data-i18n]'), function (el) {
      var k = el.getAttribute('data-i18n');
      if (d[k] !== undefined) el.textContent = d[k];
      if (d[k + 'Ttl'] !== undefined) el.title = d[k + 'Ttl'];
    });
  } catch (eI18N) {}
  var cpaA = document.getElementById('cp_apply');
  if (cpaA && d.cpApply) { cpaA.textContent = d.cpApply; cpaA.title = d.cpApplyTtl || ''; }
  ['title','setup','mode','side','turn','rule','cores','hash','variant','weights','candRange','multiPv','maxDepth','maxNodes','heat','heatHint',
   'showNum','showNumHint','showLog','showLogHint','showCode','showCodeHint',
   'showCoord','showCoordHint','bgThink','preview','previewHint','undoMark','undoMarkHint','stoneSound','stoneSoundHint','engine','hist','depth','speed','nodes','time','eval','best','curve',
   'blackCurve','whiteCurve','curveHint','reciteHint','code','drTip',
   'heatBest','heatGood','heatFair','heatPoor','coach','coachHint',
   'swapTtl','swapFirst','swapSecond',
   'secGame','secEngine','secView','secCode'].forEach(function (k) {
    var el = els['t_' + k];
    if (el) el.textContent = d[k];
  });
  try { dashEvalRefresh(); } catch (eEV) {}
  try { sfxApplySelect(); } catch (eSS2) {}
  try { rtRender(); } catch (eRT) {}
  try { if (els.t_bgThinkHint) els.t_bgThinkHint.removeAttribute('data-base'); } catch (eBH1) {}
  try { bgThinkHintSync(); } catch (eBH2) {}
  els.btn_reset.textContent = d.reset;
  els.btn_pause.textContent = S.paused ? '▶' : '❚❚';
  els.btn_pause.title = S.paused ? (aiVsAi() ? d.spResume : d.resume)
                                 : (aiVsAi() ? d.spPause : d.assistHint);

  els.btn_prev.title = d.prev;
  els.btn_next.title = d.next;
  if (els.btn_first) els.btn_first.title = d.first;
  if (els.btn_last) els.btn_last.title = d.last;
  els.btn_rot.title = d.rotTtl;
  els.btn_mirror.title = d.mirrorTtl;
  els.btn_shift.title = d.shiftBtnTtl;
  els.t_mirrorTtl.textContent = d.mirrorTtl;
  els.t_shiftTtl.textContent = d.shiftTtl;
  els.btn_mv_fv.textContent = d.mvFv; els.btn_mv_fv.title = d.mvFvT;
  els.btn_mv_fh.textContent = d.mvFh; els.btn_mv_fh.title = d.mvFhT;
  els.btn_mv_d1.textContent = d.mvD1; els.btn_mv_d1.title = d.mvD1T;
  els.btn_mv_d2.textContent = d.mvD2; els.btn_mv_d2.title = d.mvD2T;
  els.btn_mv_close.title = d.closeTtl;
  els.btn_shift_close.title = d.closeTtl;
  els.btn_mv_up.title = d.mvUpT; els.btn_mv_down.title = d.mvDownT;
  els.btn_mv_left.title = d.mvLeftT; els.btn_mv_right.title = d.mvRightT;
  els.btn_save.textContent = d.savePos;
  els.btn_review.textContent = d.review;
  if (els.btn_link) els.btn_link.textContent = (S.lang === 'en') ? 'Link' : '连线';
  els.btn_copy.title = d.copy; els.btn_copy.setAttribute('aria-label', d.copy);
  els.btn_paste.title = d.pasteLoad || d.paste;
  els.btn_paste.setAttribute('aria-label', els.btn_paste.title);
  if (els.btn_import_code) {
    els.btn_import_code.title = d.posImport;
    els.btn_import_code.setAttribute('aria-label', d.posImport);
  }
  if (els.t_dbTtl) els.t_dbTtl.textContent = d.dbTtl;
  var dbLabels = {btn_dbSave:'dbSave', btn_dbNew:'dbNew', btn_dbOpen:'dbOpen', btn_dbClear:'dbClear', btn_dbAnnot:'dbAnnot'};
  Object.keys(dbLabels).forEach(function (id) {
    var b = els[id]; if (!b) return;
    var txt = d[dbLabels[id]];
    b.textContent = txt; b.title = (id === 'btn_dbAnnot' ? d.dbAnnotTtl : txt); b.setAttribute('aria-label', txt);
  });
  if (els.dbNameTag) els.dbNameTag.title = d.dbTtl;
  if (els.t_style) els.t_style.textContent = d.styleTtl;
  var styleLabels = {btn_styleVcf:['styleVcf','styleVcfTtl'],
                     btn_styleVct:['styleVct','styleVctTtl']};
  Object.keys(styleLabels).forEach(function (id) {
    var b = els[id]; if (!b) return;
    var txt = d[styleLabels[id][0]] || '';
    b.textContent = txt;
    b.title = d[styleLabels[id][1]] || txt;
    b.setAttribute('aria-label', txt);
  });
  if (els.btn_vis_codecopy) els.btn_vis_codecopy.textContent = d.copy;
  els.btn_recite.textContent = d.recite;
  els.btn_replay.textContent = d.replay;
  els.btn_rv_exit.textContent = d.exit;
  els.btn_redo_rv.textContent = d.redo;
  els.btn_save_rv.textContent = d.savePos;

  syncRvNumBtn();
  if (els.btn_history) els.btn_history.textContent = d.openDrawer;

  if (!RV_MODE) {
    if (els.btn_color) els.btn_color.textContent = d.color;
    if (els.t_color) els.t_color.textContent = d.color;
    els.cp_close.textContent = d.cpClose;
    els.cp_reset.textContent = d.cpReset;
    els.t_cpTarget.textContent = d.cpTarget;
    els.t_cpHex.textContent = d.cpHex;
    els.t_cpPreset.textContent = d.cpPreset;
    if (els.t_cpCustom) els.t_cpCustom.textContent = d.cpCustom;
    if (els.cp_custom) els.cp_custom.textContent = d.cpCustom;
    var cpaL = document.getElementById('cp_apply');
    if (cpaL && d.cpApply) { cpaL.textContent = d.cpApply; cpaL.title = d.cpApplyTtl || ''; }
    if (els.cp_custom_back) {
      els.cp_custom_back.title = d.cpBackThemes;
      els.cp_custom_back.setAttribute('aria-label', d.cpBackThemes);
    }
    try { cpPaintThemes(); } catch (eCPT) {}
    var ctt = els.cp_target.querySelectorAll('button');
    if (ctt[0]) ctt[0].textContent = d.cpBoard;
    if (ctt[1]) ctt[1].textContent = d.cpPage;

    if (els.btn_set) els.btn_set.textContent = d.btnSet;
    if (els.btn_settings) { els.btn_settings.textContent = d.setWin; els.btn_settings.title = d.setWin; }
    buildCardMenu();
    if (els.btn_aiside) els.btn_aiside.textContent = d.btnAiside;
    try { syncTrainerNumBtn(); } catch (eNB) {}
    if (els.ai_side_b && els.ai_side_b.querySelector('.tgl-txt')) els.ai_side_b.querySelector('.tgl-txt').textContent = d.aiSideB;
    if (els.ai_side_w && els.ai_side_w.querySelector('.tgl-txt')) els.ai_side_w.querySelector('.tgl-txt').textContent = d.aiSideW;
    if (els.t_aiTurn) els.t_aiTurn.textContent = d.aiTurnLbl;
    [].forEach.call(document.querySelectorAll('.pinkey'), function (pk) {
      var cd = pk.closest('.card');
      pinKeySync(pk, cd ? cd.getAttribute('data-id') : '');
    });
    if (els.btn_live) liveAnaUI();
    els.t_analysis.textContent = d.analysis;
    if (els.t_curveTtl) els.t_curveTtl.textContent = d.curve;
    [].forEach.call(document.querySelectorAll('.ci-score'), function (el) { el.textContent = d.score; });
    [].forEach.call(document.querySelectorAll('.ci-win'), function (el) { el.textContent = d.winRate; });
    drawCurveInfo();
    els.btn_an_defend.textContent = (G.ana.busy && G.ana.kind === 'defend') ? d.anStopScan : d.anDefend;
    balUI();               
    balPNLabel();

    document.body.setAttribute('data-lang', S.lang || 'zh');
    anaCalcUI();
    els.t_nbest.textContent = d.nbest;
    if (els.t_nbestHint) els.t_nbestHint.textContent = d.nbestHint;
    if (els.t_multiPv) els.t_multiPv.textContent = d.multiPv;
    if (els.multiPvHint) els.multiPvHint.textContent = d.multiPvHint;
    if (els.candRangeHint) els.candRangeHint.textContent = d.candRangeHint || '';
    if (els.sel_candRange) els.sel_candRange.title = d.candRangeHint || '';
    if (els.inp_maxDepth) { els.inp_maxDepth.placeholder = d.phNone || ''; els.inp_maxDepth.title = d.phDepth || ''; }
    if (els.inp_maxNodes) { els.inp_maxNodes.placeholder = d.phNone || ''; els.inp_maxNodes.title = d.phNodes || ''; }
    if (els.sel_maxDepth) els.sel_maxDepth.title = d.phDepth || '';
    if (els.sel_maxNodes) els.sel_maxNodes.title = d.phNodes || '';
    if (els.sel_multiPv) els.sel_multiPv.value = String(Math.max(1, Math.min(MAX_AN_POINTS, Math.round(+S.nbest || 1))));
    cpSyncSegs();
    applyCardVis();
    if (!G.ana.busy && !G.ana.rows.length) renderAna(d.anIdle, true);

    renderSysInfo();
    renderHashInfo();
    var hostNow = G.host || {};
    if (els.coresHint) els.coresHint.textContent = T('coresHint')
      .replace('{n}', String(hostNow.cpu | 0))
      .replace('{m}', String(Math.max(1, hostNow.threadsMax | 0)));
    if (els.weightsHint) els.weightsHint.textContent = T('weightsHint');
  }
  els.t_history.textContent = d.history;
  els.t_saved.textContent = d.saved;
  els.dr_save.textContent = d.saveSel;
  els.dr_open.textContent = d.openSel;
  els.dr_exp.textContent = d.drExp;
  els.dr_imp.textContent = d.drImp;
  els.dr_del.textContent = d.delSel;
  els.dr_close.textContent = d.closeDr;

  if (els.dr_all) els.dr_all.textContent = drAllSelected() ? d.selNone : d.selAll;
  els.btn_rv_hist.textContent = d.history;
  document.documentElement.lang = S.lang;
  var mm = els.seg_mode.querySelectorAll('button');

  if (mm[0]) mm[0].textContent = S.lang === 'en' ? 'Play' : '对弈';
  if (mm[1]) mm[1].textContent = S.lang === 'en' ? 'Free' : '摆盘';
  if (mm[2]) mm[2].textContent = S.lang === 'en' ? 'Endgame' : '残局';

  if (els.btn_eg_ok) els.btn_eg_ok.textContent = S.egLocked ? d.egOkOn : d.egOk;
  if (els.btn_eg_seq) els.btn_eg_seq.textContent = d.egSeq;
  if (els.btn_eg_free) els.btn_eg_free.textContent = d.egFree;
  if (els.btn_eg_b) els.btn_eg_b.textContent = d.egB;
  if (els.btn_eg_w) els.btn_eg_w.textContent = d.egW;
  var ss = els.seg_side.querySelectorAll('button');

  if (ss[0]) { var t0 = ss[0].querySelector('.tgl-txt'); if (t0) t0.textContent = d.sideAiB; else ss[0].textContent = d.sideAiB; }
  if (ss[1]) { var t1 = ss[1].querySelector('.tgl-txt'); if (t1) t1.textContent = d.sideAiW; else ss[1].textContent = d.sideAiW; }

  if (els.sideHint) els.sideHint.textContent = aiVsAi()
    ? (S.mode === 'pve' ? d.sideHintBoth : d.sideHintBothPlace)
    : humanBoth() ? d.sideHintNone : (S.aiB ? d.sideHintB : d.sideHintW);

  var rn = I18N[S.lang].ruleName || {};
  [].forEach.call(els.sel_rule.querySelectorAll('option'), function (o) {
    if (rn[o.value]) o.textContent = rn[o.value];
  });
  // The engine selects are filled once (buildSelects) with T() text, so a runtime language switch
  // used to leave the old language inside the list (and in the self-drawn mirror label) until the
  // next host handshake. Re-label them here; values/selectedIndex stay untouched.
  try {
    var wKeys = ['wNnue', 'wClassic'];
    if (els.sel_weights) [].forEach.call(els.sel_weights.options, function (o, i) {
      if (d[wKeys[i]]) o.textContent = d[wKeys[i]];
    });
    var crKeys = ['cr2', 'cr2l3', 'cr3', 'cr3l4', 'cr4', 'crFull'];
    if (els.sel_candRange) [].forEach.call(els.sel_candRange.options, function (o, i) {
      if (d[crKeys[i]]) o.textContent = d[crKeys[i]];
    });
    if (els.sel_maxDepth) [].forEach.call(els.sel_maxDepth.options, function (o) {
      o.textContent = (+o.value === 0) ? d.mdNone : String(+o.value);
    });
    if (els.sel_maxNodes) [].forEach.call(els.sel_maxNodes.options, function (o) {
      o.textContent = (+o.value === 0) ? d.mnNone : ((+o.value / 1000000) + 'M');
    });
    if (els.sel_variant) fillVariantSelect();
  } catch (eOptLang) {}
  els.btn_ten.textContent = d.ten;

  if (els.btn_balcall) {
    els.btn_balcall.textContent = d.balCall;
    els.btn_balcall.title = d.balCallT;
  }

  if (els.btn_tara_yes) els.btn_tara_yes.textContent = d.taraYes;
  if (els.btn_tara_no) els.btn_tara_no.textContent = d.taraNo;
  if (els.btn_about) els.btn_about.textContent = T('about');
  if (els.t_about) els.t_about.textContent = T('about');
  if (els.ab_close) els.ab_close.textContent = T('aboutClose');
  renderAbout();

  [].forEach.call(document.querySelectorAll('[data-tip]'), function (e) {
    var k = e.getAttribute('data-tip');
    if (k && d[k]) e.title = d[k];
  });

  if (!RV_MODE && !VIS_MODE) document.title = T('docTitle');

  if (els.btn_vis) els.btn_vis.textContent = d.vis;
  if (els.t_visTtl) els.t_visTtl.textContent = d.visTtl;
  if (els.t_visHint) els.t_visHint.textContent = d.visHint;
  if (els.btn_vis_upload) els.btn_vis_upload.textContent = d.visUpload;
  if (els.btn_vis_shot) els.btn_vis_shot.textContent = d.visShot;

  if (els.btn_vis_crop) els.btn_vis_crop.textContent = d.visCrop;
  if (els.t_visCropTitle) els.t_visCropTitle.textContent = d.visCropTitle;
  if (els.t_visCropHint) els.t_visCropHint.textContent = d.visCropHint;
  if (els.btn_crop_reset) els.btn_crop_reset.textContent = d.visCropReset;
  if (els.btn_crop_cancel) els.btn_crop_cancel.textContent = d.visCropCancel;
  if (els.btn_crop_ok) els.btn_crop_ok.textContent = d.visCropOk;
  if (els.btn_vis_del) els.btn_vis_del.title = d.visDelTitle;

  if (els.t_visDrawer) els.t_visDrawer.textContent = d.visDrawerTtl;
  if (els.t_vdTip) els.t_vdTip.textContent = d.visVdTip;
  if (els.visPos) els.visPos.title = d.visPillTip;
  if (VIS_MODE && els.visInput && document.activeElement !== els.visInput) els.visInput.placeholder = T('visBoxHintCode');
  if (els.btn_vis_rec) els.btn_vis_rec.textContent = d.visRec;
  if (els.btn_vis_rc) els.btn_vis_rc.textContent = d.visRc;
  if (els.btn_vis_rc) els.btn_vis_rc.title = d.visRc;
  if (els.btn_vis_load) els.btn_vis_load.textContent = d.visLoad;

  if (els.btn_vis_edit) els.btn_vis_edit.textContent = d.visEdit;
  if (els.btn_vis_vc) { els.btn_vis_vc.textContent = d.visVc; els.btn_vis_vc.title = d.visVcTip; }
  if (els.btn_ve_swap) els.btn_ve_swap.textContent = d.veSwap;
  if (els.btn_ve_del) els.btn_ve_del.textContent = d.veDel;
  if (els.btn_ve_add) els.btn_ve_add.textContent = d.veAdd;
  if (els.btn_ve_addb) els.btn_ve_addb.textContent = d.veAddB;
  if (els.btn_ve_addw) els.btn_ve_addw.textContent = d.veAddW;
  if (els.btn_ve_undo) els.btn_ve_undo.textContent = d.veUndo;

  if (els.btn_ve_fillb) els.btn_ve_fillb.textContent = d.veFillB;
  if (els.btn_ve_fillw) els.btn_ve_fillw.textContent = d.veFillW;
  if (els.t_visCode) els.t_visCode.textContent = d.visCode;
  if (els.btn_vd_sel) els.btn_vd_sel.textContent =
    els.btn_vd_sel.classList.contains('accent') ? d.visSelOn : d.visSelOff;
  if (els.btn_vd_all) els.btn_vd_all.textContent = d.visSelAll;
  if (els.btn_vd_del) els.btn_vd_del.textContent = d.visDelSel;
  if (VIS_MODE) document.title = T('visTitle');

  if (HOST) tellHost({ type: 'uiTheme', theme: themeKey(), bg: pageBgHex(), lang: S.lang, cssVars: S.cssVars });
  setLangBtn();
  applyRuleHint();
  renderDrawer();
  drawCurve();
    try { batchApplyLang(); } catch (eBLang) {}
}

function setLangBtn() {
  if (els && els.btn_lang) els.btn_lang.textContent = (S.lang === 'en') ? '中' : 'EN';
}
function applyRuleHint() {
  var h = (I18N[S.lang].ruleHint || {})[+S.rule];
  els.ruleHint.textContent = h || '';
}

function themeKey() { return (S.theme === 'custom') ? (S.customBase === 'dark' ? 'dark' : 'light')
                                                    : (S.theme || 'light'); }
function applyTheme() {
  document.body.setAttribute('data-theme', themeKey());

  applyColors();
  paint();
  drawCurve();
  if (els.btn_color) els.btn_color.title = T('color');
  cpSyncSegs();
  // the colour chip in the settings window follows the theme
  try { syncSetKeys(); } catch (eSK) {}

  if (HOST) tellHost({ type: 'uiTheme', theme: themeKey(), bg: pageBgHex(), lang: S.lang, cssVars: S.cssVars });
}
window.GB_onHost = function (m) {
  if (!m) return;
  try {
    G.host = G.host || {};
    G.host.threadsMax = m.threadsMax | 0;
    G.host.threadsDefault = m.threadsDefault | 0;
    G.host.cpu = m.cpu | 0;
    G.host.physCores = m.physCores | 0;
    G.host.userThreads = m.userThreads | 0;
    G.host.userHashMB = m.userHashMB | 0;
    if (typeof m.avx2 === 'boolean') {
      G.host.sse = !!m.sse; G.host.avx2 = !!m.avx2; G.host.avx512 = !!m.avx512;
      G.host.avx512vnni = !!m.avx512vnni; G.host.avxvnni = !!m.avxvnni;
      G.host.variant = m.variant || '';
      G.host.variantBench = m.variantBench || '';
      try { fillVariantSelect(); } catch (eV) {}
    }
  } catch (e0) {}
  var maxT = m.threadsMax | 0;
  if (!(maxT >= 1)) return;
  if (m.userThreads >= MIN_THREADS) S.cores = m.userThreads;
  if (!(S.cores >= 10 && S.cores <= 12 && maxT > S.cores)) return;
  if (migFlag('threadsTopo3')) return;
  var _old = S.cores;
  S.cores = maxT;
  try { enginePrefSet(S.cores, S.hashMB); } catch (e1) {}
  try { save(); } catch (e2) {}
  try { applyEngineConfig(); } catch (e3) {}
  try { console.log('[threads] topo migrate ' + _old + ' -> ' + maxT); } catch (e4) {}
};

function variantCapsNorm(x) {
  x = x || {};
  return {
    hasSSE:        !!(x.hasSSE        !== undefined ? x.hasSSE        : x.sse),
    hasAVX2:       !!(x.hasAVX2       !== undefined ? x.hasAVX2       : x.avx2),
    hasAVX512:     !!(x.hasAVX512     !== undefined ? x.hasAVX512     : x.avx512),
    hasAVX512VNNI: !!(x.hasAVX512VNNI !== undefined ? x.hasAVX512VNNI : x.avx512vnni),
    hasAVXVNNI:    !!(x.hasAVXVNNI    !== undefined ? x.hasAVXVNNI    : x.avxvnni)
  };
}
function fillVariantSelect() {
  var el = els.sel_variant;
  if (!el) return;
  var cur = variantPrefGet();
  S.variant = cur;
  var vHint = function (val) {
    var h = els.variantHint;
    if (!h) return;
    var txt;
    if (!val) {
      txt = T('vHintAuto');
      var b = (G.host || {}).variantBench || (G.sysInfo || {}).variantBench;
      if (b) txt += ' · ' + T('vHintBench').replace('{v}', b);
    } else {
      txt = T('vHint' + (val === 'avx512vnni' ? '512vnni' :
                         val === 'avx512' ? '512' :
                         val === 'avxvnni' ? 'Vnni' :
                         val === 'avx2' ? '2' : 'Sse'));
    }
    if (h.textContent !== txt) h.textContent = txt;
  };
  vHint(cur);
  var mk = function (c) {
    c = variantCapsNorm(c);
    var list = [];
    if (c.hasAVX512VNNI) list.push(['avx512vnni', 'AVX-512 VNNI', 'vHint512vnni']);
    if (c.hasAVX512)     list.push(['avx512', 'AVX-512', 'vHint512']);
    if (c.hasAVXVNNI)    list.push(['avxvnni', 'AVX-VNNI', 'vHintVnni']);
    if (c.hasAVX2)       list.push(['avx2', 'AVX2', 'vHint2']);
    if (c.hasSSE)        list.push(['sse', 'SSE', 'vHintSse']);
    var html = '<option value=""' + (cur ? '' : ' selected') + ' title="' + escHtml(T('vHintAuto')) + '">' + T('vAuto') + '</option>' +
      list.map(function (o) {
        return '<option value="' + o[0] + '"' + (o[0] === cur ? ' selected' : '') +
               ' title="' + escHtml(T(o[2])) + '">' + o[1] + '</option>';
      }).join('');
    if (el.innerHTML !== html) el.innerHTML = html;
  };
  var html0 = '<option value=""' + (cur ? '' : ' selected') + '>' + T('vAuto') + '</option>';
  if (el.innerHTML !== html0) el.innerHTML = html0;

  var h = G.host || {};
  if (typeof h.avx2 === 'boolean' || typeof h.hasAVX2 === 'boolean') { mk(h); return; }
  if (G.capsCache2) { mk(G.capsCache2); return; }
  try {
    LocalAI.caps().then(function (c) {
      c = c || {};
      if (!c.hasSSE) return;
      G.capsCache2 = { hasSSE: c.hasSSE, hasAVX2: c.hasAVX2, hasAVX512: c.hasAVX512,
                       hasAVX512VNNI: c.hasAVX512VNNI, hasAVXVNNI: c.hasAVXVNNI };
      mk(G.capsCache2);
    });
  } catch (e) {}
}

function selSyncCustom(el, v, fmt) {
  if (!el) return;
  var has = false;
  [].forEach.call(el.options, function (o) { if (+o.value === v) has = true; });
  if (!has) {
    var o = document.createElement('option');
    o.value = String(v);
    o.textContent = fmt(v);
    el.appendChild(o);
  }
  el.value = String(v);
}

function applyEngineConfig() {
  // Send threads/hash from the dedicated engine key (S may have been polluted by another
  // window's save). This is the single gate that keeps the link window and the main UI in
  // sync with the engine: whatever window triggers it, the host gets the user's real choice.
  var eo = enginePrefGet();
  if (eo.cores >= MIN_THREADS) S.cores = eo.cores;
  if (eo.hashMB >= 1) S.hashMB = eo.hashMB;
  if (!S.weights) S.weights = weightsPrefGet();
  var wMode = (S.weights === 'classic' || S.weights === 'nnue') ? S.weights : defaultWeightsMode();
  if (!S.variant) S.variant = variantPrefGet();
  var extra = { caution: (S.candRange >= 0 && S.candRange <= 5) ? S.candRange : 3,
                maxDepth: S.maxDepth || 0, maxNodes: S.maxNodes || 0,
                variant: S.variant || '', style: styleNow() };
  LocalAI.config(S.cores, S.hashMB, wMode, extra);

  tellHost({ type: 'engineConfig', threads: S.cores || 0, hashMB: S.hashMB || 0, weights: wMode,
             caution: extra.caution, maxDepth: extra.maxDepth, maxNodes: extra.maxNodes,
             variant: extra.variant, style: extra.style });
}

// 棋风 (Yixin-style checks): 0 = 不检查 (pure evaluation), 1 = 检查VCF, 2 = 检查VCT.
// One accessor so every engine-config hop forwards the same sanitised value.
function styleNow() {
  var v = +S.style;
  return (v === 1 || v === 2) ? v : 0;
}

function defaultWeightsMode() {
  var h = G.host || {};
  if (h.hasAVX2 === false || h.avx2 === false) return 'classic';
  return 'nnue';
}

function hexToRgb255(hex) {
  var s = String(hex == null ? '' : hex).trim();
  var m = /^#?([0-9a-f]{6})$/i.exec(s);
  if (m) { var v = parseInt(m[1], 16); return [(v >> 16) & 255, (v >> 8) & 255, v & 255]; }

  var m3 = /rgba?\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)/i.exec(s);
  return m3 ? [+m3[1], +m3[2], +m3[3]] : null;
}
function rgbToHex(r, g, b) {
  function h(n) { n = Math.max(0, Math.min(255, Math.round(n))); return ('0' + n.toString(16)).slice(-2); }
  return '#' + h(r) + h(g) + h(b);
}
function mixHex(hex, other, t) {
  var a = hexToRgb255(hex), b = hexToRgb255(other);
  if (!a || !b) return hex;
  return rgbToHex(a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t);
}

function rgbToHsv(r, g, b) {
  r /= 255; g /= 255; b /= 255;
  var mx = Math.max(r, g, b), mn = Math.min(r, g, b), d = mx - mn, h = -1;
  if (d > 1e-6) {
    if (mx === r) h = ((g - b) / d) % 6;
    else if (mx === g) h = (b - r) / d + 2;
    else h = (r - g) / d + 4;
    h *= 60; if (h < 0) h += 360;
  }
  return { h: h, s: mx ? d / mx : 0, v: mx };
}
function hsvToRgb(h, s, v) {
  h = ((h % 360) + 360) % 360;
  var c = v * s, x = c * (1 - Math.abs(((h / 60) % 2) - 1)), m = v - c;
  var t = (h < 60) ? [c, x, 0] : (h < 120) ? [x, c, 0] : (h < 180) ? [0, c, x]
        : (h < 240) ? [0, x, c] : (h < 300) ? [x, 0, c] : [c, 0, x];
  return [(t[0] + m) * 255, (t[1] + m) * 255, (t[2] + m) * 255];
}
function lum255(rgb) { return (0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2]) / 255; }

function boardVarsFrom(hex) {
  var rgb = hexToRgb255(hex);
  if (!rgb) return null;
  var hsv = rgbToHsv(rgb[0], rgb[1], rgb[2]);
  var f = (hsv.v < 0.55) ? 1 : -1;
  function shade(dv, ds) {
    return rgbToHex.apply(null, hsvToRgb(hsv.h, Math.max(0.08, Math.min(0.92, hsv.s + ds)),
                                        Math.max(0.08, Math.min(0.98, hsv.v + f * dv))));
  }
  return {
    '--board': rgbToHex(rgb[0], rgb[1], rgb[2]),
    '--line': shade(0.20, 0.06),
    '--star': shade(0.34, 0.08),
    '--axis': shade(0.28, 0.06),
  };
}

function pageVarsFrom(hex) {
  var rgb = hexToRgb255(hex);
  if (!rgb) return null;
  var base = rgbToHex(rgb[0], rgb[1], rgb[2]);
  if (lum255(rgb) < 0.5) {
    return {
      '--bg': base, '--card': mixHex(base, '#ffffff', 0.07), '--chip': mixHex(base, '#ffffff', 0.13),
      '--border': mixHex(base, '#ffffff', 0.22), '--ink': '#e7e9ec', '--sub': '#9aa0a6',
      '--chip-on': '#e7e9ec', '--chip-on-ink': mixHex(base, '#000000', 0.3),
    };
  }
  return {
    '--bg': base, '--card': mixHex(base, '#ffffff', 0.55), '--chip': mixHex(base, '#ffffff', 0.3),
    '--border': mixHex(base, '#000000', 0.12), '--ink': '#191919', '--sub': '#8a8a86',
    '--chip-on': '#191919', '--chip-on-ink': '#ffffff',
  };
}

var COLOR_VARS = ['--board', '--line', '--star', '--axis',
                  '--bg', '--card', '--chip', '--border', '--ink', '--sub',
                  '--chip-on', '--chip-on-ink', '--accent', '--accent-ink'];

function computeColorVars() {
  var vars = {}, k;
  var b = boardVarsFrom(S.boardColor); if (b) for (k in b) vars[k] = b[k];
  var p = pageVarsFrom(S.pageBgColor); if (p) for (k in p) vars[k] = p[k];
  // a preset interface theme also carries its own muted accent (buttons / selected tabs)
  var a = (S.customColors && typeof S.customColors === 'object') ? hexToRgb255(S.customColors.accent) : null;
  if (a) {
    vars['--accent'] = rgbToHex(a[0], a[1], a[2]);
    vars['--accent-ink'] = (lum255(a) > 0.62) ? '#1b1b1b' : '#ffffff';
  }
  S.cssVars = Object.keys(vars).length ? vars : null;
  return S.cssVars;
}

function applyColorVars(vars) {
  COLOR_VARS.forEach(function (n) { document.body.style.removeProperty(n); });
  if (vars) for (var k in vars) document.body.style.setProperty(k, vars[k]);
  cssInvalidate();
}
// 2026-10-31 (user): sky-blue option labels, but never blue-on-blue.
function _colRGB(str) {
  if (!str) return null;
  var t = String(str).trim();
  var m = /rgba?\(\s*([\d.]+)[,\s]+([\d.]+)[,\s]+([\d.]+)(?:[,\s\/]+([\d.]+))?\s*\)/i.exec(t);
  if (m) return [+m[1], +m[2], +m[3], m[4] === undefined ? 1 : +m[4]];
  m = /^#([0-9a-f]{6})$/i.exec(t);
  if (m) { var n = parseInt(m[1], 16); return [(n >> 16) & 255, (n >> 8) & 255, n & 255, 1]; }
  m = /^#([0-9a-f]{3})$/i.exec(t);
  if (m) return [parseInt(m[1][0] + m[1][0], 16), parseInt(m[1][1] + m[1][1], 16), parseInt(m[1][2] + m[1][2], 16), 1];
  return null;
}
function _relLum(c) {
  function f(v) { v /= 255; return v <= 0.03928 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4); }
  return 0.2126 * f(c[0]) + 0.7152 * f(c[1]) + 0.0722 * f(c[2]);
}
function _contrastRatio(a, b) {
  var la = _relLum(a), lb = _relLum(b), hi = Math.max(la, lb), lo = Math.min(la, lb);
  return (hi + 0.05) / (lo + 0.05);
}
function _rgb2hsl(c) {
  var r = c[0] / 255, g = c[1] / 255, b = c[2] / 255;
  var mx = Math.max(r, g, b), mn = Math.min(r, g, b), d = mx - mn, h = 0, sat = 0, l = (mx + mn) / 2;
  if (d > 0) {
    sat = l > 0.5 ? d / (2 - mx - mn) : d / (mx + mn);
    if (mx === r) h = (g - b) / d + (g < b ? 6 : 0);
    else if (mx === g) h = (b - r) / d + 2;
    else h = (r - g) / d + 4;
    h *= 60;
  }
  return { h: h, s: sat, l: l };
}
function syncLabelAccent() {
  var dark = document.body.getAttribute('data-theme') === 'dark';
  var sky = dark ? [0x5c, 0xb8, 0xf2] : [0x2f, 0x9a, 0xe0];
  var bg = _colRGB(getComputedStyle(document.body).backgroundColor);
  if (!bg || bg[3] < 0.5) bg = _colRGB(getComputedStyle(document.body).getPropertyValue('--bg'));
  if (!bg || bg[3] < 0.5) bg = dark ? [38, 39, 42] : [246, 246, 244];
  // Blue labels only fail on a background that is itself blue: judge by hue, not by the WCAG
  // ratio - sky blue on a neutral light page is only ~2.8:1 yet still perfectly readable.
  var hsl = _rgb2hsl(bg);
  var blueish = hsl.h >= 170 && hsl.h <= 235 && hsl.s > 0.10;
  var tooClose = _contrastRatio(sky, bg) < 1.9;
  var ink = sky;
  if (blueish || tooClose) ink = (hsl.l > 0.52) ? [22, 24, 28] : [255, 255, 255];
  document.body.style.setProperty('--lbl-accent', 'rgb(' + ink[0] + ',' + ink[1] + ',' + ink[2] + ')');
}
function applyColors() { applyColorVars(computeColorVars()); try { syncLabelAccent(); } catch (eLA) {} }

var CP = { h: 40, s: 0.45, v: 0.85, target: 'board', drag: 0 };

var CP_PRESETS = ['#d9b878', '#e3be6f', '#ecdcbb', '#c3cbb4', '#a5804e'];

// 36 themes = 2 regular (light / dark) + 34 colour families. Every theme is a calm,
// low-saturation palette: a page tone (the theme is mostly the page), a board tone that
// stones read on without glare, and one quiet accent. `prev` keeps the palette shipped
// before the softening pass so an existing selection can migrate instead of dropping to
// "custom". Light / dark keep the classic wood board.
var CP_THEMES = [
  { id: 'light', kind: 'light', page: '#f6f6f4', board: '#d9b878', accent: '#2f86d6', prev: { page: '#f6f6f4', board: '#d9b878', accent: '#2f86d6' } },
  { id: 'dark', kind: 'dark', page: '#26272a', board: '#d9b878', accent: '#2e6da4', prev: { page: '#26272a', board: '#d9b878', accent: '#2e6da4' } },
  { id: 'paper', base: 'light', page: '#f7f6f2', board: '#d2c5b3', accent: '#86694a', prev: { page: '#f5f2ec', board: '#d8c3a5', accent: '#86694a' } },
  { id: 'celadon', base: 'light', page: '#f2f5f3', board: '#c4d0c7', accent: '#5a7c68', prev: { page: '#ecf2ee', board: '#bcd1c2', accent: '#5a7c68' } },
  { id: 'mist', base: 'light', page: '#f3f6f9', board: '#c1ced8', accent: '#4f7592', prev: { page: '#ecf2f7', board: '#b6cbdd', accent: '#4f7592' } },
  { id: 'bluegray', base: 'light', page: '#f0f2f4', board: '#b2bbc2', accent: '#465c6b', prev: { page: '#e9edf0', board: '#a8b7c3', accent: '#465c6b' } },
  { id: 'dune', base: 'light', page: '#f6f0e7', board: '#beab91', accent: '#795a34', prev: { page: '#f5ead9', board: '#c8a87c', accent: '#795a34' } },
  { id: 'tundra', base: 'light', page: '#f3f5ee', board: '#b6bead', accent: '#596b4c', prev: { page: '#eef2e6', board: '#b2bfa3', accent: '#596b4c' } },
  { id: 'dusk', base: 'dark', page: '#2d343d', board: '#6c7782', accent: '#aec4d8', prev: { page: '#222932', board: '#5e6d7c', accent: '#aec4d8' } },
  { id: 'walnut', base: 'dark', page: '#312c2b', board: '#807061', accent: '#c9ab87', prev: { page: '#262120', board: '#7a6551', accent: '#c9ab87' } },
  { id: 'pine', base: 'dark', page: '#293432', board: '#617e77', accent: '#9cc3b5', prev: { page: '#1e2927', board: '#52786f', accent: '#9cc3b5' } },
  { id: 'wine', base: 'dark', page: '#352c2f', board: '#7f6569', accent: '#cda3a8', prev: { page: '#2a2124', board: '#79565b', accent: '#cda3a8' } },
  { id: 'ink', base: 'dark', page: '#24272d', board: '#545e6c', accent: '#9db1c8', prev: { page: '#191c21', board: '#445164', accent: '#9db1c8' } },
  { id: 'mauve', base: 'dark', page: '#2f2a36', board: '#746980', accent: '#c1afd5', prev: { page: '#241f2b', board: '#6a5b79', accent: '#c1afd5' } },
  { id: 'slate', base: 'light', page: '#eff3f4', board: '#9cb0b5', accent: '#336168', prev: { page: '#e7eff0', board: '#8fb0b7', accent: '#336168' } },
  { id: 'navy', base: 'dark', page: '#252d3b', board: '#515d70', accent: '#94aed1', prev: { page: '#1a2230', board: '#415069', accent: '#94aed1' } },
  { id: 'silver', base: 'light', page: '#f5f5f4', board: '#c7c8c7', accent: '#5c6265', prev: { page: '#f1f1ef', board: '#c3c5c3', accent: '#5c6265' } },
  { id: 'graphite', base: 'dark', page: '#2b2c2e', board: '#66686b', accent: '#a8aeb3', prev: { page: '#202123', board: '#5a5d60', accent: '#a8aeb3' } },
  { id: 'dawn', base: 'light', page: '#f9f4f3', board: '#cbbbbf', accent: '#a26770', prev: { page: '#f7efed', board: '#cdb2b9', accent: '#a26770' } },
  { id: 'aurora', base: 'dark', page: '#263034', board: '#5d8083', accent: '#d6ab6c', prev: { page: '#1b2529', board: '#4c7a7e', accent: '#d6ab6c' } },
  { id: 'latte', base: 'light', page: '#f6f3f0', board: '#c8bdb1', accent: '#7a5c3e' },
  { id: 'bamboo', base: 'light', page: '#f1f5f2', board: '#b4c5b6', accent: '#4f6b4a' },
  { id: 'lotus', base: 'light', page: '#f5f1f3', board: '#c4b5bc', accent: '#8c5f72' },
  { id: 'lavender', base: 'light', page: '#f3f1f5', board: '#bbb4c5', accent: '#6b5f8a' },
  { id: 'apricot', base: 'light', page: '#f7f3f0', board: '#cabbb0', accent: '#8a6136' },
  { id: 'jade', base: 'light', page: '#f1f5f5', board: '#b4c5c2', accent: '#3f6f63' },
  { id: 'clay', base: 'light', page: '#f6f2f1', board: '#c6b9b3', accent: '#7d5a44' },
  { id: 'fog', base: 'light', page: '#f2f3f4', board: '#babdc0', accent: '#5a6268' },
  { id: 'glacier', base: 'light', page: '#f1f4f6', board: '#b3c0c7', accent: '#3c627a' },
  { id: 'wheat', base: 'light', page: '#f6f5f0', board: '#c8c2b1', accent: '#7a6329' },
  { id: 'plum', base: 'dark', page: '#2a2126', board: '#6c5b66', accent: '#c6aab8' },
  { id: 'forest', base: 'dark', page: '#202a24', board: '#5a6d60', accent: '#a6bfa9' },
  { id: 'indigo', base: 'dark', page: '#1e202c', board: '#575a70', accent: '#9fadd2' },
  { id: 'cocoa', base: 'dark', page: '#2b2420', board: '#6e6159', accent: '#c4a98c' },
  { id: 'rosewood', base: 'dark', page: '#2c211e', board: '#705c57', accent: '#cda396' },
  { id: 'ocean', base: 'dark', page: '#1c2a2f', board: '#526c75', accent: '#96bccd' },
    { id: 'sky', base: 'light', page: '#eef8fe', board: '#bcd9ea', accent: '#2f9fdd' },
  { id: 'azure', base: 'light', page: '#eef4fc', board: '#b8cbe3', accent: '#3f7fd1' },
  { id: 'aqua', base: 'light', page: '#ecf8f7', board: '#b5d9d5', accent: '#2fa39b' },
  { id: 'mint', base: 'light', page: '#eff9f2', board: '#bfdcc8', accent: '#3fa46d' },
  { id: 'peach', base: 'light', page: '#fdf3ee', board: '#e3c6b8', accent: '#cf7a5e' },
  { id: 'lemon', base: 'light', page: '#fcf9ea', board: '#ded6aa', accent: '#ab922f' },
  { id: 'lilac', base: 'light', page: '#f6f2fb', board: '#cdc1e2', accent: '#866bc2' },
  { id: 'rose', base: 'light', page: '#fcf2f5', board: '#e1c1cc', accent: '#bd6787' },
];

function cpNormHex(h) {
  var rgb = hexToRgb255(h);
  return rgb ? rgbToHex(rgb[0], rgb[1], rgb[2]).toLowerCase() : '';
}
function cpThemeById(id) {
  for (var i = 0; i < CP_THEMES.length; i++) if (CP_THEMES[i].id === id) return CP_THEMES[i];
  return null;
}
// A preset stays highlighted even after its palette is softened: the chosen id lives in
// S.themePreset, and hand edits clear it so a bespoke palette highlights "custom" instead.
function cpActiveTheme() {
  if (S.theme === 'light' || S.theme === 'dark') return S.theme;
  if (S.theme !== 'custom') return '';
  var b = cpNormHex(S.boardColor), p = cpNormHex(S.pageBgColor);
  var acc = cpNormHex(S.customColors && S.customColors.accent);
  if (!acc) return '';
  var pin = S.themePreset && cpThemeById(S.themePreset);
  if (pin && b === cpNormHex(pin.board) && p === cpNormHex(pin.page) && acc === cpNormHex(pin.accent)) return pin.id;
  if (pin) return '';
  for (var i = 0; i < CP_THEMES.length; i++) {
    var t = CP_THEMES[i];
    if (t.kind === 'light' || t.kind === 'dark') continue;
    if (b === cpNormHex(t.board) && p === cpNormHex(t.page) && acc === cpNormHex(t.accent)) return t.id;
  }
  return '';
}
// One-shot migration: a palette saved under an older, harsher revision of the same theme
// is moved to the softened values so the user keeps the theme they picked.
function cpMigrateThemes() {
  if (S.theme !== 'custom' || !S.customColors) return false;
  var b = cpNormHex(S.boardColor), p = cpNormHex(S.pageBgColor), acc = cpNormHex(S.customColors.accent);
  if (!b || !p || !acc) return false;
  for (var i = 0; i < CP_THEMES.length; i++) {
    var t = CP_THEMES[i], o = t.prev;
    if (!o) continue;
    if (b === cpNormHex(o.board) && p === cpNormHex(o.page) && acc === cpNormHex(o.accent)) {
      cpApplyTheme(t);
      return true;
    }
  }
  return false;
}
function cpThemeName(t) {
  return T('cpTh' + t.id.charAt(0).toUpperCase() + t.id.slice(1));
}
function cpPaintThemes() {
  var box = els.cp_theme_presets;
  if (!box) return;
  box.innerHTML = CP_THEMES.map(function (t) {
    var nm = cpThemeName(t);
    return '<button type="button" data-thm="' + t.id + '" title="' + nm + '">' +
      '<span class="cp-th-sw" style="background:' + t.page + '">' +
        '<i style="background:' + t.board + '"></i>' +
        '<b style="background:' + t.accent + '"></b>' +
      '</span>' +
      '<span class="cp-th-nm">' + nm + '</span>' +
    '</button>';
  }).join('');
  [].forEach.call(box.querySelectorAll('button'), function (b) {
    b.onclick = function () {
      var t = cpThemeById(b.getAttribute('data-thm'));
      if (t) cpApplyTheme(t);
    };
  });
  cpSyncThemes();
  try { cpPaintHist(); } catch (eH) {}
}
var CP_HIST_KEY = 'gbcalc.themeHist.v1';
function cpHistAll() {
  try {
    var a = JSON.parse(localStorage.getItem(CP_HIST_KEY) || '[]');
    return Array.isArray(a) ? a.filter(function (x) {
      return x && (cpNormHex(x.page) || cpNormHex(x.board));
    }) : [];
  } catch (e) { return []; }
}
function cpHistSet(arr) {
  try { localStorage.setItem(CP_HIST_KEY, JSON.stringify((arr || []).slice(0, 3))); } catch (e) {}
}
function cpHistDateKey() {
  var d = new Date();
  return ('0' + (d.getMonth() + 1)).slice(-2) + '-' + ('0' + d.getDate()).slice(-2);
}
function cpHistLabel(x) {
  var n = (+x.n >= 1) ? +x.n : 1;
  var dk = x.dateKey || '';
  return (S.lang === 'en') ? (dk + ' (' + n + ')') : (dk + '（' + n + '）');
}
function cpPaintHist() {
  var box = document.getElementById('cp_theme_hist');
  if (!box) return;
  var arr = cpHistAll(), h = '';
  for (var i = 0; i < 3; i++) {
    var x = arr[i];
    if (!x) { h += '<span class="cp-hist-item empty" aria-hidden="true"></span>'; continue; }
    var page = cpNormHex(x.page) || 'var(--bg)';
    var board = cpNormHex(x.board) || 'var(--board)';
    var accent = cpNormHex(x.accent) || 'var(--accent)';
    var nm = cpHistLabel(x);
    h += '<button type="button" class="cp-hist-item" data-hi="' + i + '" title="' + nm + '">' +
      '<span class="cp-th-sw" style="background:' + page + '">' +
        '<i style="background:' + board + '"></i><b style="background:' + accent + '"></b>' +
      '</span><span class="cp-hist-nm">' + nm + '</span></button>';
  }
  box.innerHTML = h;
  [].forEach.call(box.querySelectorAll('button[data-hi]'), function (b) {
    b.onclick = function () {
      var list = cpHistAll();
      cpApplyHist(list[+b.getAttribute('data-hi')]);
    };
  });
}
function cpApplyHist(x) {
  if (!x) return;
  S.theme = 'custom';
  S.themePreset = '';
  S.customBase = (x.base === 'dark') ? 'dark' : 'light';
  S.boardColor = cpNormHex(x.board) || '';
  S.pageBgColor = cpNormHex(x.page) || '';
  if (!S.customColors || typeof S.customColors !== 'object') S.customColors = {};
  S.customColors.board = S.boardColor;
  S.customColors.page = S.pageBgColor;
  S.customColors.accent = cpNormHex(x.accent) || '';
  applyColors();
  save();
  applyTheme();
  cpSyncThemes();
  try { cpFromColor(cpCurrentHex()); } catch (eC) {}
}
function cpHistRecord() {
  if (S.theme !== 'custom') return;
  var board = cpNormHex(S.boardColor) || cpNormHex(S.customColors && S.customColors.board);
  var page = cpNormHex(S.pageBgColor) || cpNormHex(S.customColors && S.customColors.page);
  var accent = cpNormHex(S.customColors && S.customColors.accent);
  if (!board && !page) return;
  var arr = cpHistAll();
  function same(x) {
    return cpNormHex(x.board) === (board || '') &&
           cpNormHex(x.page) === (page || '') &&
           cpNormHex(x.accent) === (accent || '');
  }
  if (arr.length && same(arr[0])) return;
  arr = arr.filter(function (x) { return !same(x); });
  var dk = cpHistDateKey(), n = 1;
  arr.forEach(function (x) { if (x.dateKey === dk) n = Math.max(n, (+x.n || 0) + 1); });
  arr.unshift({ board: board || '', page: page || '', accent: accent || '',
    base: (S.customBase === 'dark') ? 'dark' : 'light', dateKey: dk, n: n });
  cpHistSet(arr);
  cpPaintHist();
}
function cpSyncThemes() {
  var box = els.cp_theme_presets;
  if (!box) return;
  var active = cpActiveTheme();
  [].forEach.call(box.querySelectorAll('button'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-thm') === active);
  });
  // a hand-made palette (or custom colours that match no preset) highlights the custom key
  if (els.cp_custom) els.cp_custom.classList.toggle('on', S.theme === 'custom' && !active);
}
function cpApplyTheme(t) {
  if (!t) return;
  S.themePreset = t.id;
  if (!S.customColors || typeof S.customColors !== 'object') S.customColors = {};
  if (t.kind === 'light' || t.kind === 'dark') {
    // the two regular themes use the built-in palette, so drop every custom colour
    S.theme = t.kind;
    S.customBase = t.kind;
    S.boardColor = '';
    S.pageBgColor = '';
    S.customColors.board = '';
    S.customColors.page = '';
    S.customColors.accent = '';
    applyColors();
    save();
    applyTheme();
    cpFromColor(cpCurrentHex());
    return;
  }
  S.theme = 'custom';
  S.customBase = t.base;
  S.boardColor = t.board;
  S.pageBgColor = t.page;
  S.customColors.board = t.board;
  S.customColors.page = t.page;
  S.customColors.accent = t.accent;
  applyColors();
  save();
  applyTheme();
  cpFromColor(cpCurrentHex());
}

function cpRGB() { var c = hsvToRgb(CP.h, CP.s, CP.v); return [Math.round(c[0]), Math.round(c[1]), Math.round(c[2])]; }
function cpResolveHex(target) {
  var fallback = (target === 'page') ? css('--bg') : css('--board');
  var pick = (target === 'page') ? S.pageBgColor : S.boardColor;
  return hexToRgb255(pick) ? pick : (hexToRgb255(fallback) ? fallback : '#d9b878');
}
function cpCurrentHex() {
    if (CP.stage && CP.stage[CP.target] && hexToRgb255(CP.stage[CP.target])) return CP.stage[CP.target];
  return cpResolveHex(CP.target);
}
function cpStageInit() {
  CP.stage = { board: cpResolveHex('board'), page: cpResolveHex('page') };
}
function cpStageSet(hex) {
  if (!CP.stage) cpStageInit();
  if (CP.target === 'page') CP.stage.page = hex; else CP.stage.board = hex;
}
function cpApplyCustom() {
  if (!CP.stage) return;
  var board = cpNormHex(CP.stage.board), page = cpNormHex(CP.stage.page);
  if (!board && !page) return;
  if (S.theme !== 'custom') S.customBase = (S.theme === 'dark') ? 'dark' : 'light';
  S.theme = 'custom';
  S.themePreset = '';
  if (board) S.boardColor = board;
  if (page) S.pageBgColor = page;
  if (!S.customColors || typeof S.customColors !== 'object') S.customColors = {};
  if (board) S.customColors.board = board;
  if (page) S.customColors.page = page;
  applyColors();
  save();
  applyTheme();
  cpSyncThemes();
  try { cpHistRecord(); } catch (eH) {}
  try { toast(T('cpApplyDone')); } catch (eT) {}
}

function cpRender() {
  var sv = els.cp_sv, hue = els.cp_hue;
  if (!sv || !hue) return;
  var dpr = Math.max(1, Math.min(3, window.devicePixelRatio || 1));
  var W = Math.round(sv.clientWidth || 288), H = Math.round(sv.clientHeight || 150);
  var HW = Math.round(hue.clientWidth || W), HH = Math.round(hue.clientHeight || 16);
  if (W < 16) W = 288; if (H < 16) H = 150;
  if (HW < 16) HW = W; if (HH < 6) HH = 16;
  [[sv, W, H], [hue, HW, HH]].forEach(function (t) {
    var bw = Math.round(t[1] * dpr), bh = Math.round(t[2] * dpr);
    if (t[0].width !== bw || t[0].height !== bh) { t[0].width = bw; t[0].height = bh; }
  });
  var sc = sv.getContext('2d'), hc = hue.getContext('2d');
  sc.setTransform(dpr, 0, 0, dpr, 0, 0); hc.setTransform(dpr, 0, 0, dpr, 0, 0);

  var base = hsvToRgb(CP.h, 1, 1);
  var g = sc.createLinearGradient(0, 0, W, 0);
  g.addColorStop(0, '#ffffff'); g.addColorStop(1, rgbToHex(base[0], base[1], base[2]));
  sc.fillStyle = g; sc.fillRect(0, 0, W, H);
  var g2 = sc.createLinearGradient(0, 0, 0, H);
  g2.addColorStop(0, 'rgba(0,0,0,0)'); g2.addColorStop(1, 'rgba(0,0,0,1)');
  sc.fillStyle = g2; sc.fillRect(0, 0, W, H);

  var cx = CP.s * W, cy = (1 - CP.v) * H;
  sc.lineJoin = 'round';
  sc.lineWidth = 1.6; sc.strokeStyle = 'rgba(0,0,0,.55)';
  sc.beginPath(); sc.arc(cx, cy, 6.7, 0, Math.PI * 2); sc.stroke();
  sc.lineWidth = 2.2; sc.strokeStyle = 'rgba(255,255,255,.98)';
  sc.beginPath(); sc.arc(cx, cy, 5.3, 0, Math.PI * 2); sc.stroke();

  var hg = hc.createLinearGradient(0, 0, HW, 0);
  var steps = Math.max(24, Math.min(360, Math.round(HW * dpr)));
  for (var i = 0; i <= steps; i++) {
    var c = hsvToRgb((i / steps) * 360, 1, 1);
    hg.addColorStop(i / steps, rgbToHex(c[0], c[1], c[2]));
  }
  hc.fillStyle = hg; hc.fillRect(0, 0, HW, HH);

  var hx = Math.max(1.5, Math.min(HW - 1.5, (CP.h / 360) * HW));
  hc.fillStyle = 'rgba(255,255,255,.98)'; hc.fillRect(hx - 1.5, 0, 3, HH);
  hc.lineWidth = 1; hc.strokeStyle = 'rgba(0,0,0,.45)'; hc.strokeRect(hx - 1.5, 0.5, 3, HH - 1);
  cpSyncFields();
}
function cpSyncFields() {
  var rgb = cpRGB(), hex = rgbToHex(rgb[0], rgb[1], rgb[2]);
  if (els.cp_r) els.cp_r.value = rgb[0];
  if (els.cp_g) els.cp_g.value = rgb[1];
  if (els.cp_b) els.cp_b.value = rgb[2];
  els.cp_rn.value = rgb[0]; els.cp_gn.value = rgb[1]; els.cp_bn.value = rgb[2];
  if (document.activeElement !== els.cp_hex) els.cp_hex.value = hex;
  els.cp_prev.style.background = hex;
  [].forEach.call(els.cp_presets.querySelectorAll('button'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-c') === hex);
  });
}

function cpLive() {
  cpRender();
  cpStageSet(rgbToHex.apply(null, cpRGB()));
}

function cpCommit(keepTheme) {
    cpStageSet(rgbToHex.apply(null, cpRGB()));
}
function cpSyncSegs() {
  cpSyncThemes();
  if (els.cpPresetRow) els.cpPresetRow.hidden = (CP.target === 'page');
  if (els.cp_target) [].forEach.call(els.cp_target.querySelectorAll('button'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-tg') === CP.target);
  });
  if (els.cp_hint) els.cp_hint.textContent = (CP.target === 'page') ? T('cpHintP') : T('cpHintB');
}
function cpFromColor(hex) {
  var rgb = hexToRgb255(hex);
  if (!rgb) return false;
  var hsv = rgbToHsv(rgb[0], rgb[1], rgb[2]);
  if (hsv.h >= 0) CP.h = hsv.h;
  CP.s = hsv.s; CP.v = hsv.v;
  cpRender();
  return true;
}
function cpFromRGB(r, g, b) {
  var hsv = rgbToHsv(Math.max(0, Math.min(255, +r || 0)),
                     Math.max(0, Math.min(255, +g || 0)),
                     Math.max(0, Math.min(255, +b || 0)));
  if (hsv.h >= 0) CP.h = hsv.h;
  CP.s = hsv.s; CP.v = hsv.v;
  cpRender();
}

function cpBindDrag(cv, name, onPos) {
  if (!cv) return;
  function at(e) {
    var r = cv.getBoundingClientRect();
    onPos(Math.max(0, Math.min(1, (e.clientX - r.left) / Math.max(1, r.width))),
          Math.max(0, Math.min(1, (e.clientY - r.top) / Math.max(1, r.height))));
  }
  cv.addEventListener('mousedown', function (e) { CP.drag = name; at(e); e.preventDefault(); });
  window.addEventListener('mousemove', function (e) { if (CP.drag === name) at(e); });
  window.addEventListener('mouseup', function () { if (CP.drag === name) { CP.drag = 0; cpCommit(); } });
}
// the theme page and the palette are two views of the same card: the palette only appears
function cpShowCustom(on) {
  on = !!on;
  if (els.cpThemesView) els.cpThemesView.hidden = on;
  if (els.cpCustomView) els.cpCustomView.hidden = !on;
  // settings page: the custom key lives in the header, so it hides while the palette is open,
    if (els.cp_custom && els.cp_custom.classList.contains('sp-cust-key')) {
    els.cp_custom.hidden = on;
    document.body.classList.toggle('sp-custing', on);
    var ttl = document.getElementById('t_spColorTtl');
    if (ttl) ttl.textContent = on ? T('cpCustom') : T('color');
  }
  if (on) {
    cpStageInit();                     cpSyncSegs();
    cpFromColor(cpCurrentHex());   // also repaints the picker now that it has a real size
  } else {
    CP.stage = null;                 }
}
function openColorPop() {
  if (els.colorPop) els.colorPop.hidden = false;
  cpShowCustom(false);
  cpSyncSegs();
  cpFromColor(cpCurrentHex());
}
function closeColorPop() { if (els.colorPop) els.colorPop.hidden = true; }
