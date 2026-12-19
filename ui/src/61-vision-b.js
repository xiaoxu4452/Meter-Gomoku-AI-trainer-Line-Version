function batchImportFiles(files) {
  var list = [].slice.call(files || []);
  if (!list.length) return;
  var tasks = list.map(function (f) {
    if (f.size > 50 * 1024) return Promise.resolve({ bad: true, items: [] });
    return f.text().then(function (txt) {
      var base = String(f.name || '').replace(/\.[^.]+$/, '') || batchNowName();
      var items = [];
            if (/\.sgf$/i.test(f.name)) {
        var sg = sgfParse(txt);
        if (sg && sg.moves.length) {
          items.push({ name: base, code: movesToCode(sg.moves), _mv: sg.moves, res: null, analyzed: false,
                        rule: (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0,
            ruleDefined: false,
            created: Date.now(), date: batchDate() });
        }
        return { bad: !items.length, items: items };         }
            if (!items.length && (/\.json$/i.test(f.name) || /^\s*[\[{]/.test(txt.replace(/^\uFEFF/, '')))) {
        items = batchParseJson(txt, base);
      }
            if (!items.length &&
          (/\.(tsv|csv)$/i.test(f.name) || txt.indexOf('\t') >= 0 || /^\s*[^,\n]+,[^,\n]+/.test(txt))) {
        batchParseTsvMany(txt, base).forEach(function (one) {
          if (one.analyzed) {
            if (one.rule == null) one.rule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
            one.ruleDefined = true;
          } else {
            one.rule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
            one.ruleDefined = false;
          }
          items.push(one);
        });
      }
      if (!items.length) {
        var codes = batchCodesFromTxt(txt);
        codes.forEach(function (code, i) {
          items.push({ name: batchLimitName(codes.length > 1 ? base + '（' + (i + 1) + '）' : base),
            code: code, _mv: parseCode(code), res: null, analyzed: false, ruleDefined: false,
            rule: (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0,
            created: Date.now(), date: batchDate() });
        });
      }
            items.forEach(function (it) { it._file = base; });
      return { bad: !items.length, items: items };
    }).catch(function () { return { bad: true, items: [] }; });
  });
  Promise.all(tasks).then(function (all) {
    var add = [], bad = 0;
    all.forEach(function (r) {
      if (r.bad) bad++;
      var its = r.items || [];
                  if (its.length > 1) {
        var g = String(its[0]._file || '');
        if (g) {
          its.forEach(function (it) { it._grp = g; it._group = true; it._fromCode = false; });
          if (BATCH.groups.indexOf(g) < 0) BATCH.groups.push(g);
          BATCH.fileOpen[g] = 1;
        }
      }
      add = add.concat(its);
    });
    if (!add.length) { batchMsg(rvaT('bpImportBad')); return; }
    if (batchEditRoute(add)) return;
    if (BATCH.items.length + add.length > BATCH_LIMIT) {
      batchMsg(rvaT('bpTooManyImport'));
      return;
    }
    add.forEach(function (it) { it.id = batchNewId(); it.name = batchUniqueName(it.name); batchHistWrite(it); });
    BATCH.items = add.concat(BATCH.items);
    BATCH.hist = false; batchSave(); batchRender(); batchStartBtn();
    batchMsg(bad ? rvaT('bpImportedBad', { n: add.length, b: bad }) : rvaT('bpImported', { n: add.length }));
  });
}
function batchMsg(txt) {
  var m = rvaEl('bpMsg');
  if (m) m.textContent = txt || '';
}
function batchStartBtn() {
  var b = rvaEl('rvaBatchStart');
  if (!b) return;
  var can = BATCH.items.length > 0;
  b.style.display = BATCH.open ? '' : 'none';
  b.disabled = !can && !BATCH.running;
  b.classList.toggle('ready', can || BATCH.running);
  b.textContent = BATCH.running ? (BATCH.pause ? rvaT('batchResume') : rvaT('batchPause'))
    : (BATCH.paused ? rvaT('batchResume') : rvaT('batchStart'));
    var ib = rvaEl('bpIndep');
  if (ib) ib.style.display = BATCH.open ? '' : 'none';
}
function batchApplyLang() {
  function tx(id, key) {
    var b = rvaEl(id);
    if (b && key) b.textContent = rvaT(key);
  }
  tx('bpFileBtn', 'bpFile');
  tx('bpCodeBtn', (function () {
    var w = rvaEl('bpCodeWrap');
    return (w && w.classList.contains('on')) ? 'bpCodeClose' : 'bpCode';
  })());
  tx('bpCodeLoad', 'bpLoad');
  tx('bpSelAllH', 'bpSelAll');
  tx('bpExpH', 'bpExport');
  tx('bpDelH', 'bpDelete');
  tx('bpExpAll', 'bpExportAll');
  tx('bpJsonBtn', 'bpJson');
  tx('bpSelAll', 'bpSelAll');
  try { batchGroupMark(); } catch (eG) {}     var nb = rvaEl('bpNewGrp');
  if (nb) { nb.title = rvaT('bpGrpNew'); nb.setAttribute('aria-label', rvaT('bpGrpNew')); }
  var pb = rvaEl('bpPenBtn');
  if (pb) pb.title = BATCH.penOn ? (rvaT('bpPenOff') + ' · ' + BATCH.penGrp) : rvaT('bpPen');
    var tb = rvaEl('bpTrainerHist');
  if (tb) { tb.hidden = !!RVA_MODE; tb.textContent = rvaT('bpTrainerHist'); tb.title = rvaT('bpTrainerHistTtl'); }
  var ttl = rvaEl('bpTtl');
  if (ttl) ttl.textContent = BATCH.hist ? rvaT('bpHistory') : rvaT('bpImport');
  var hb = rvaEl('bpHistBtn');
  if (hb) hb.textContent = BATCH.hist ? rvaT('bpBack') : rvaT('bpHistory');
  rvaSyncPin();
  var ioff2 = rvaEl('rvaIndepOff');
  if (ioff2) { ioff2.title = rvaT('indepCancel'); ioff2.setAttribute('aria-label', rvaT('indepCancel')); }
  var bbtn = rvaEl('rvaBatchBtn');
  if (bbtn) bbtn.textContent = BATCH.open ? rvaT('batchCancel') : rvaT('batch');
  if (rvaEl('bpList')) {
    if (BATCH.hist) batchRenderHist(); else batchRender();
  }
  try { batchDatePopRender(); } catch (eD) {}
  batchStartBtn();
}
function batchToggle(force) {
  BATCH.open = (force == null) ? !BATCH.open : !!force;
  var p = rvaEl('rvaBatchP'), b = rvaEl('rvaBatchBtn');
  if (p) p.style.display = BATCH.open ? 'flex' : 'none';
  if (b) b.textContent = BATCH.open ? rvaT('batchCancel') : rvaT('batch');
  if (!BATCH.open && BATCH.running) {
    BATCH.pause = true; BATCH.paused = true;
    rvaJobStopAll();
  }
  if (!BATCH.open && BATCH.hist) batchHistShow(false);
  if (!BATCH.open) {
    try { batchCodeShow(false); } catch (eC) {}
    if (HOST && S.codeOn !== false) { try { tellHost({ type: 'codeClipWatchOn' }); } catch (eW) {} }
    batchStartBtn();
    return;
  }
    BATCH.paused = false;
  batchRender(); batchStartBtn();
  setTimeout(batchSyncTrainerHist, 350);     try { rvaLayoutSave(); } catch (eLS) {}
}

var __rvaIndepDrag = null;
function rvaIndepInitDrag() {
  ['rvaPane', 'rvaHistPane'].forEach(function (id) {
    var p = rvaEl(id);
    if (!p || p._rvaIndepDrag) return;
    p._rvaIndepDrag = true;
    var h = p.querySelector('.card-h');
    if (h) h.addEventListener('mousedown', function (e) { rvaIndepDown(e, p); });
  });
}
function rvaIndepDown(e, panel) {
  if (!RVA.indep || e.button !== 0) return;
  if (e.target && e.target.closest && e.target.closest('button,input,select,textarea,a')) return;
  var r = panel.getBoundingClientRect();
  if (!r.width) return;
  var ph = document.createElement('div');
  ph.className = 'rva-ph';
  ph.style.height = r.height + 'px';
  panel.parentNode.insertBefore(ph, panel);
  panel.classList.add('rva-floating');
  panel.style.position = 'fixed';
  panel.style.left = r.left + 'px';
  panel.style.top = r.top + 'px';
  panel.style.width = r.width + 'px';
  panel.style.height = r.height + 'px';
  panel.style.zIndex = 70;
  panel.style.pointerEvents = 'none';
  document.body.classList.add('rva-dragging');
  __rvaIndepDrag = { panel: panel, ph: ph, dx: e.clientX - r.left, dy: e.clientY - r.top, side: '' };
  document.addEventListener('mousemove', rvaIndepMove);
  document.addEventListener('mouseup', rvaIndepUp);
  e.preventDefault();
}
function rvaIndepSide(x) {
  var br = els.boardWrap.getBoundingClientRect();
  var narrow = (window.innerWidth || document.documentElement.clientWidth || 0) < 1180;
  if (narrow) {
    var rp = rvaEl('rvaPane');
    return (rp && rp.parentNode === els.dockR) ? 'R' : 'L';
  }
  return x < (br.left + br.right) / 2 ? 'L' : 'R';
}
function rvaIndepMove(e) {
  if (!__rvaIndepDrag) return;
  var d = __rvaIndepDrag;
  d.panel.style.left = (e.clientX - d.dx) + 'px';
  d.panel.style.top = (e.clientY - d.dy) + 'px';
  var side = rvaIndepSide(e.clientX);
  d.side = side;
  var dock = (side === 'R') ? els.dockR : els.dockL;
  if (!dock) return;
  if (!dock.classList.contains('has')) {
    dock.classList.add('has');
    dock.style.setProperty('--dock-w', '324px');
  }
  var kids = [].filter.call(dock.children, function (c) {
    return c.classList.contains('card') || c === d.ph;
  });
  var ref = null;
  for (var i = 0; i < kids.length; i++) {
    var rr = kids[i].getBoundingClientRect();
    if (e.clientY < (rr.top + rr.bottom) / 2) { ref = kids[i]; break; }
  }
  if (ref === d.ph) return;
  dock.insertBefore(d.ph, ref);
}
function rvaIndepUp() {
  if (!__rvaIndepDrag) return;
  var d = __rvaIndepDrag;
  __rvaIndepDrag = null;
  document.removeEventListener('mousemove', rvaIndepMove);
  document.removeEventListener('mouseup', rvaIndepUp);
  document.body.classList.remove('rva-dragging');
  d.panel.classList.remove('rva-floating');
  d.panel.style.position = ''; d.panel.style.left = ''; d.panel.style.top = '';
  d.panel.style.width = ''; d.panel.style.height = ''; d.panel.style.zIndex = '';
  d.panel.style.pointerEvents = '';
  var dock = d.ph.parentNode;
  if (dock) { dock.insertBefore(d.panel, d.ph); d.ph.parentNode.removeChild(d.ph); }
  RVA.indepAuto = false;
  rvaIndepSyncDocks();
  try { layoutBoard(); } catch (e1) {}
  rvaIndepLayout();
  rvaLayoutSave();      }
function rvaIndepSyncDocks() {
  [els.dockL, els.dockR].forEach(function (d) {
    if (!d) return;
    var has = !!d.querySelector('#rvaPane, #rvaHistPane');
    d.classList.toggle('has', has);
    if (has) d.style.setProperty('--dock-w', '324px');
  });
}
function rvaIndepLayout() {
  if (!RVA.indep) return;
  var hist = rvaEl('rvaHistPane'), rev = rvaEl('rvaPane');
  if (!hist) return;
  hist.style.height = '';
  var hd = hist.parentNode;
  if (!hd) return;
  if (rev && rev.parentNode === hd) {
        hist.style.height = 'calc(100vh - 1.2rem)';
  } else {
        hist.style.height = Math.max(320, hd.clientHeight) + 'px';
  }
}
function rvaIndepAutoFit() {
  if (!RVA.indep) return;
  var rev = rvaEl('rvaPane'), hist = rvaEl('rvaHistPane');
  if (!rev || !hist) return;
  if (window.innerWidth < 1180) {
    if (hist.parentNode !== rev.parentNode) {
      var d = rev.parentNode;
      if (!d) return;
      d.appendChild(hist);
      RVA.indepAuto = true;
      rvaIndepSyncDocks();
      try { layoutBoard(); } catch (e0) {}
      rvaIndepLayout();
    }
  } else if (RVA.indepAuto) {
    var other = (rev.parentNode === els.dockL) ? els.dockR : els.dockL;
    if (other && hist.parentNode !== other) {
      other.appendChild(hist);
      RVA.indepAuto = false;
      rvaIndepSyncDocks();
      try { layoutBoard(); } catch (e1) {}
      rvaIndepLayout();
    }
  }
}
function rvaIndepBuild() {
  var rev = rvaEl('rvaPane'), bp = rvaEl('rvaBatchP');
  if (!rev || !bp || !els.dockL || !els.dockR || rvaEl('rvaHistPane')) return;
  var hist = document.createElement('section');
  hist.className = 'card rva-card';
  hist.id = 'rvaHistPane';
  hist.innerHTML =
    '<div class="card-h rva-hd">' +
      '<button type="button" class="btn rva-indep-off" id="rvaIndepOff" title="' + rvaT('indepCancel') +
        '" aria-label="' + rvaT('indepCancel') + '">' +
        '<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M9 3h6l1 6 3 3v2H5v-2l3-3 1-6z"/><path d="M12 14v7"/><path d="M3.2 3.2l17.6 17.6"/></svg>' +
      '</button>' +
      '<span class="ttl" id="rvaHistTitle">' + rvaT('histTitle') + '</span>' +
      '<span class="grow"></span>' +
      '<span id="rvaHistStartSlot"></span>' +
    '</div>' +
    '<div class="card-b rva-histbody" id="rvaHistBody"></div>';
  document.body.classList.add('rvaIndep');
    var brow = document.querySelector('.rva-batchrow');
  if (brow) brow.style.display = 'none';
  var ioff = hist.querySelector('#rvaIndepOff');
  if (ioff) ioff.onclick = function () { rvaIndepToggle(); };
  var start = rvaEl('rvaBatchStart');
  if (start) hist.querySelector('#rvaHistStartSlot').appendChild(start);
  hist.querySelector('#rvaHistBody').appendChild(bp);
  bp.style.display = 'flex';
  els.dockR.classList.add('has');
  els.dockR.style.setProperty('--dock-w', '324px');
  els.dockR.appendChild(hist);
  rvaSyncPin();
  var ob = rvaEl('rvaBatchBtn');
  if (ob) ob.style.display = 'none';
  try { batchToggle(true); } catch (e0) {}
  try { batchStartBtn(); batchRender(); } catch (e1) {}
  rvaIndepInitDrag();
  rvaIndepLayout();
  try { layoutBoard(); } catch (e2) {}
}
function rvaIndepTeardown() {
  var hist = rvaEl('rvaHistPane'), rev = rvaEl('rvaPane'), bp = rvaEl('rvaBatchP');
  var start = rvaEl('rvaBatchStart'), box = rvaEl('rvaBatchBox');
  RVA.indepAuto = false;
  document.body.classList.remove('rvaIndep');
  var brow = document.querySelector('.rva-batchrow');
  if (brow) brow.style.display = '';
  if (BATCH.hist) { try { batchHistShow(false); } catch (eH) {} }
  try { batchToggle(false); } catch (eT) {}
  if (bp && rev) {
    var cb = rev.querySelector('.card-b'), log = rvaEl('rvaLogBox');
    if (cb) cb.insertBefore(bp, log || null);
  }
  if (start && box) { box.appendChild(start); start.style.display = 'none'; }
  if (hist && hist.parentNode) hist.parentNode.removeChild(hist);
  var ob = rvaEl('rvaBatchBtn');
  if (ob) ob.style.display = '';
  if (rev && els.dockL) {
    els.dockL.classList.add('has');
    els.dockL.style.setProperty('--dock-w', '324px');
    els.dockL.appendChild(rev);
  }
  rvaIndepSyncDocks();
  try { layoutBoard(); } catch (eL) {}
  try { rvaDrawChart(); } catch (eC) {}
}
function rvaSyncPin() {
  var b = rvaEl('bpIndep');
  if (!b) return;
  var on = !!RVA.indep;
  var t = rvaT(on ? 'indepCancel' : 'indep');
  b.title = t;
  b.setAttribute('aria-label', t);
  b.setAttribute('aria-pressed', on ? 'true' : 'false');
  b.classList.toggle('on', on);
}
var RVA_LAYOUT_KEY = 'gbcalc.rva.layout.v1';
function rvaPaneSide(p) {
  if (!p || !p.parentNode) return '';
  if (p.parentNode === els.dockR) return 'R';
  if (p.parentNode === els.dockL) return 'L';
  return '';
}
function rvaLayoutSave() {
  try {
    var rev = rvaEl('rvaPane'), hist = rvaEl('rvaHistPane');
    localStorage.setItem(RVA_LAYOUT_KEY, JSON.stringify({
      indep: !!RVA.indep,
      rev: rvaPaneSide(rev) || 'L',
      hist: rvaPaneSide(hist) || 'R',
      histOpen: !!BATCH.open
    }));
  } catch (e) {}
}
function rvaLayoutLoad() {
  try {
    var o = JSON.parse(localStorage.getItem(RVA_LAYOUT_KEY) || 'null');
    return (o && typeof o === 'object') ? o : null;
  } catch (e) { return null; }
}
function rvaLayoutRestore() {
  var o = rvaLayoutLoad();
  if (!o) return;
  var rev = rvaEl('rvaPane'), hist = rvaEl('rvaHistPane');
  if (o.indep && !hist) {
    RVA.indep = true;
    try { rvaIndepBuild(); } catch (e1) { return; }
    hist = rvaEl('rvaHistPane');
        var hd = (o.hist === 'L') ? els.dockL : els.dockR;
    if (hist && hd && hist.parentNode !== hd) {
      try { hd.appendChild(hist); } catch (e2) {}
      if (hd === els.dockL) els.dockL.classList.add('has');
      if (hd === els.dockR) els.dockR.classList.add('has');
    }
    var rd = (o.rev === 'R') ? els.dockR : els.dockL;
    if (rev && rd && rev.parentNode !== rd) {
      try { rd.appendChild(rev); } catch (e3) {}
      if (rd === els.dockL) els.dockL.classList.add('has');
      if (rd === els.dockR) els.dockR.classList.add('has');
    }
    try { rvaSyncPin(); rvaIndepSyncDocks(); rvaIndepAutoFit(); rvaIndepLayout(); } catch (e4) {}
  } else if (!o.indep && hist) {
    RVA.indep = true;
    try { rvaIndepToggle(); } catch (e5) {}
  }
  if (o.histOpen && !BATCH.open) { try { batchToggle(true); } catch (e6) {} }
  try { layoutBoard(); paint(); rvaDrawChart(); } catch (e7) {}
}
function rvaIndepToggle() {
  RVA.indep = !RVA.indep;
  if (RVA.indep) rvaIndepBuild(); else rvaIndepTeardown();
  rvaSyncPin();
  if (RVA.indep) { try { rvaIndepAutoFit(); } catch (e0) {} }
  try { if (RVA.indep) rvaIndepLayout(); } catch (e1) {}
  try { layoutBoard(); } catch (e2) {}
  try { rvaDrawChart(); } catch (e3) {}
  rvaLayoutSave();
}
function batchGroupHead(key, label, open, kind) {
  var penBtn = (kind === 'date' || kind === 'file')
    ? '' : '<button type="button" class="bp-icon bp-grp-ed' + (BATCH.penOn && BATCH.penGrp === key ? ' on' : '') +
      '" data-pengrp="' + batchEsc(key) + '" title="' + rvaT('bpPen') + '">✎</button>';
  return '<div class="bp-grp-h" data-kind="' + kind + '">' +
    '<button type="button" class="bp-grp-t' + (open ? ' open' : '') + '" data-grp="' + batchEsc(key) +
      '" data-kind="' + kind + '" title="' + (open ? (S.lang === 'en' ? 'Collapse' : '收起')
        : (S.lang === 'en' ? 'Expand' : '展开')) + '">▶</button>' +
    '<span class="bp-grp-line' + (kind === 'date' ? ' blue' : '') + '"></span>' +
    '<span class="bp-grp-name" data-grpname="' + batchEsc(key) + '" title="' +
      batchEsc(label + ' · ' + rvaT('bpGrpHintR')) + '">' + batchEsc(label) + '</span>' +
    '<span class="bp-grp-line' + (kind === 'date' ? ' blue' : '') + '"></span>' + penBtn + '</div>';
}
function batchItemHtml(it) {
  var an = !!it.analyzed;
  var rr = batchRuleVal(it);
  var ruleTag = (rr == null || !batchRuleKnown(it)) ? '' : '<span class="bp-rule ' + batchRuleClass(rr) + '">' +
    batchEsc(batchRuleName(rr)) + '</span>';
  return '<div class="bp-item" data-id="' + batchEsc(it.id) + '" draggable="true">' +
    '<div class="bp-nm" title="' + batchEsc(rvaT('bpDblRename')) + '">' + batchEsc(it.name) + '</div>' +
    '<div class="bp-meta"><span>' + rvaT('bpMoves', { n: batchMoves(it).length }) + '</span>' +
    batchStatusChip(it) + ruleTag + '<span class="grow"></span>' +
    (an ? '<button type="button" class="bp-exp" data-exp="1">' + rvaT('bpExport') + '</button>' : '') +
    '<span class="bp-date">' + batchEsc(it.date || '') + '</span></div></div>';
}
function batchGroupOrder(vis) {
  var out = (BATCH.groups || []).slice();
  vis.forEach(function (it) {
    var g = it._grp || (it._group ? it._file : '') || '';
    if (g && out.indexOf(g) < 0) out.push(g);
  });
  return out.filter(function (g) { return g && g !== rvaT('bpGrpDefault'); });
}
function batchRender() {
  var list = rvaEl('bpList');
  if (!list) return;
  var stick = list.scrollTop;
  if (BATCH.hist) { batchRenderHist(); return; }
  var html = '', vis = BATCH.items.filter(batchVisibleItem);
  var order = batchGroupOrder(vis), grpMap = {}, plain = [];
  order.forEach(function (g) { grpMap[g] = []; });
  vis.forEach(function (it) {
    var g = it._grp || (it._group ? it._file : '') || '';
    if (g && grpMap[g]) grpMap[g].push(it);
    else plain.push(it);
  });
  order.forEach(function (g) {
    var open = BATCH.fileOpen[g] !== 0;
    var penOn = !!(BATCH.penOn && BATCH.penGrp === g);
    var curOn = !penOn && BATCH.curGrp === g;
        html += '<div class="bp-grpbox' + (penOn ? ' pen' : (curOn ? ' cur' : '')) + '" data-boxgrp="' + batchEsc(g) +
      '" data-dropgrp="' + batchEsc(g) + '">' + batchGroupHead(g, g, open, 'grp');
    if (open) {
      html += '<div class="bp-grpbody" data-dropgrp="' + batchEsc(g) + '">' +
        grpMap[g].map(function (it) { return batchItemHtml(it); }).join('') + '</div>';
    }
    html += '</div>';
  });
  plain.forEach(function (it) { html += batchItemHtml(it); });
  list.innerHTML = html || '<div class="bp-msg">' +
    (BATCH.trainerOnly ? rvaT('bpTrainerEmpty') : rvaT('bpEmpty')) + '</div>';
  list.scrollTop = stick;
  batchPaintSel();
  batchStartBtn();
  try { batchPenBtnUI(); } catch (eP) {}
  try { batchGroupMark(); } catch (eG) {}
}
function batchHistSrc(it) {
  if (!it) return 'code';
  var v = String(it.src || it._src || '').toLowerCase();
  if (v === 'trainer' || v === 'review' || v === 'code') return v;
  if (batchIsTrainerItem(it)) return 'trainer';
  var n = String(it.name || '').replace(/\.(tsv|sgf)$/i, '');
  if (/^\d{4}-\d{2}-\d{2}_\d{4}$/.test(n)) return RVA_MODE ? 'review' : 'trainer';
  return 'code';
}
function batchSrcText(v) {
  var en = S.lang === 'en';
  return v === 'trainer' ? (en ? 'Trainer' : '训练器')
    : v === 'review' ? (en ? 'Review' : '复盘器')
    : v === 'code' ? rvaT('bpSrcCode') : (en ? 'All sources' : '全部来源');
}
function batchHistFile(it) {
  return String((it && (it.file || it._srcFile || it._file || it.name)) || '').replace(/\.(tsv|sgf)$/i, '');
}
function batchHistDates() {
  var seen = {}, out = [];
  BATCH.histItems.forEach(function (it) {
    if (it.date && !seen[it.date]) { seen[it.date] = 1; out.push(it.date); }
  });
  out.sort(function (a, b) { return a < b ? 1 : (a > b ? -1 : 0); });
  return out;
}
function batchHistFilterText(f) {
  f = f || BATCH.histFilter || 'all';
  var en = S.lang === 'en';
  var base = (f === 'all') ? (en ? 'All' : '全部')
    : (f === 'month') ? (en ? 'Last month' : '近1个月')
    : (f === 'week') ? (en ? 'Last week' : '近一周') : f;
  var src = (BATCH.srcFilter && BATCH.srcFilter !== 'all') ? batchSrcText(BATCH.srcFilter) : '';
  var parts = [];
  if (src) parts.push(src);
  if (BATCH.trainerOnly) parts.push(rvaT('bpTrainerHist'));
  if (f !== 'all' || !parts.length) parts.push(base);
  return parts.join(' · ');
}
function batchHistFiltered() {
  var f = BATCH.histFilter || 'all', arr = BATCH.histItems.slice();
  if (BATCH.trainerOnly) {
    arr = arr.filter(function (it) { return batchIsTrainerItem(it); });
  }
  if (BATCH.srcFilter && BATCH.srcFilter !== 'all') {
    arr = arr.filter(function (it) { return batchHistSrc(it) === BATCH.srcFilter; });
  }
  if (f === 'month' || f === 'week') {
    var d = new Date();
    d.setHours(0, 0, 0, 0);
    if (f === 'week') d.setDate(d.getDate() - 6); else d.setDate(d.getDate() - 29);
    var lim = batchDate(d);
    arr = arr.filter(function (it) { return it.date >= lim; });
  } else if (/^\d{4}-\d{2}-\d{2}$/.test(f)) {
    if (batchHistDates().indexOf(f) < 0) { BATCH.histFilter = 'all'; return BATCH.histItems.slice(); }
    arr = arr.filter(function (it) { return it.date === f; });
  }
  arr.sort(function (a, b) {
    if (a.date !== b.date) return a.date < b.date ? 1 : -1;
    var af = batchHistFile(a), bf = batchHistFile(b);
    if (af !== bf) return af < bf ? -1 : 1;
    var an = String(a.name || ''), bn = String(b.name || '');
    return an < bn ? -1 : (an > bn ? 1 : 0);
  });
  return arr;
}
function batchDatePopRender() {
  var pop = rvaEl('bpDatePop');
  if (!pop) return;
  var f = BATCH.histFilter || 'all', en = S.lang === 'en';
  function opt(v, t) {
    return '<button type="button" class="bp-dopt' + (f === v ? ' on' : '') +
      '" data-dv="' + batchEsc(v) + '">' + batchEsc(t) + '</button>';
  }
  var h = '<div class="bp-dh">' + batchEsc(rvaT('bpSrc')) + '</div>';
  ['all', 'trainer', 'review', 'code'].forEach(function (v) {
    h += '<button type="button" class="bp-dopt' + ((BATCH.srcFilter || 'all') === v ? ' on' : '') +
      '" data-sv="' + v + '">' + batchEsc(v === 'all' ? rvaT('bpSrcAll') : batchSrcText(v)) + '</button>';
  });
  h += '<div class="bp-dsplit"></div><div class="bp-dh">' + batchEsc(rvaT('bpTime')) + '</div>' +
    opt('all', en ? 'All' : '全部') + opt('month', en ? 'Last month' : '近1个月') +
    opt('week', en ? 'Last week' : '近一周') + '<div class="bp-dsplit"></div>';
  batchHistDates().forEach(function (d) { h += opt(d, d); });
  pop.innerHTML = h;
  var txt = rvaEl('bpDateTxt');
  if (txt) txt.textContent = batchHistFilterText(f);
  var btn = rvaEl('bpDateBtn');
  if (btn && txt) btn.title = txt.textContent;
}
function batchDateClose() {
  var p = rvaEl('bpDatePop');
  if (p) p.hidden = true;
}
function batchDatePick(v) {
  if (v === '__trainer') {
        BATCH.trainerOnly = !BATCH.trainerOnly;
    BATCH.histSel = {};
    batchRenderHist();
    return;
  }
  BATCH.histFilter = v || 'all';
  BATCH.histSel = {};
  batchDateClose();
  batchRenderHist();
}
function batchRenderHist() {
  var list = rvaEl('bpList');
  if (!list) return;
  var stick = list.scrollTop;
  var arr = batchHistFiltered();
  batchDatePopRender();
    var html = '', dayHtml = '', last = '', open = true, dayN = 0;
  function flushDay() {
    if (!dayHtml) return;
    html += '<div class="bp-daygrp' + (dayN % 2 ? ' alt1' : '') + '">' + dayHtml + '</div>';
    dayN++;
    dayHtml = '';
  }
  arr.forEach(function (it) {
    var id = it.date + '/' + it.name;
    if (it.date !== last) {
      flushDay();
      open = BATCH.dateOpen[it.date] !== 0;
      dayHtml += batchGroupHead(it.date, it.date, open, 'date');
      last = it.date;
    }
    if (!open) return;
    var rr = batchRuleVal(it);
    var ruleTag = (rr == null || !batchRuleKnown(it)) ? '' : '<span class="bp-rule ' + batchRuleClass(rr) + '">' +
      batchEsc(batchRuleName(rr)) + '</span>';
    dayHtml += '<div class="bp-item" data-hid="' + batchEsc(id) + '" data-date="' + batchEsc(it.date) +
      '" data-name="' + batchEsc(it.name) + '">' +
      '<div class="bp-nm">' + batchEsc(it.name.replace(/\.(tsv|sgf)$/i, '')) + '</div>' +
      '<div class="bp-meta">' + ruleTag + '<span class="grow"></span>' +
      '<span class="bp-date">' + rvaT('bpHistory') + '</span>' + batchStatusChip(it) + '</div></div>';
  });
  flushDay();
  if (!html) {
    html = '<div class="bp-msg">' + (BATCH.trainerOnly
      ? rvaT('bpTrainerEmpty')
      : (BATCH.histItems.length
        ? (S.lang === 'en' ? 'No games in the selected date range.' : '当前日期范围内没有局面。')
        : (S.lang === 'en' ? 'Analyze history is empty.' : 'Analyze history 文件夹还是空的。'))) + '</div>';
  }
  list.innerHTML = html;
  list.scrollTop = stick;
  batchPaintSel();
  try { batchGroupMark(); } catch (eG) {}
}
function batchGroupItems(key, kind) {
  var out = [];
  if (BATCH.hist) {
    var arr = batchHistFiltered();
    if (kind === 'date') return arr.filter(function (it) { return it.date === key; });
    if (kind === 'file') {
      var slash = key.indexOf('/', 5);
      var d = key.slice(5, slash), f = key.slice(slash + 1);
      return arr.filter(function (it) { return it.date === d && batchHistFile(it) === f; });
    }
    return out;
  }
  if (kind === 'grp') {
    return BATCH.items.filter(function (it) {
      return batchVisibleItem(it) && ((it._grp || (it._group ? it._file : '') || '') === key);
    });
  }
  if (kind !== 'file') return out;
  return BATCH.items.filter(function (it) { return batchVisibleItem(it) && (it._file || '') === key; });
}
function batchGroupMark() {
  var list = rvaEl('bpList');
  if (list && !BATCH.hist) {
    [].forEach.call(list.querySelectorAll('.bp-grpbox'), function (box) {
      box.classList.toggle('cur', box.getAttribute('data-boxgrp') === BATCH.curGrp && !!BATCH.curGrp);
    });
  }
  var del = rvaEl('bpGrpDel');
  if (del) {
    var cur = BATCH.curGrp || '';
    var known = !!cur && ((BATCH.groups || []).indexOf(cur) >= 0 ||
      BATCH.items.some(function (it) { return (it._grp || (it._group ? it._file : '') || '') === cur; }));
    del.disabled = !known || !!BATCH.hist;
    del.title = known ? (rvaT('bpGrpDel') + '：' + cur) : rvaT('bpGrpDelNone');
    del.setAttribute('aria-label', del.title);
  }
  var one = rvaEl('bpDelOne');
  if (one) {
    var nSel = BATCH.hist ? Object.keys(BATCH.histSel || {}).length : Object.keys(BATCH.sel || {}).length;
    one.title = rvaT('bpDelOne'); one.setAttribute('aria-label', one.title); one.disabled = !nSel;
  }
  var all = rvaEl('bpDelAll');
  if (all) { all.title = rvaT('bpDelAll'); all.setAttribute('aria-label', all.title); }
}
function batchGroupVisit(key, kind) {
  if (BATCH.hist || kind !== 'grp' || !key) return;
  if (BATCH.curGrp === key) return;
  BATCH.curGrp = key;
  batchGroupMark();
  batchSave();
}
function batchGroupSelect(key, kind) {
  var arr = batchGroupItems(key, kind);
    if (!BATCH.hist && kind === 'grp' && key) BATCH.curGrp = key;
  if (BATCH.hist) {
    BATCH.histSel = {};
    arr.forEach(function (it) { BATCH.histSel[it.date + '/' + it.name] = 1; });
  } else {
    BATCH.sel = {};
    arr.forEach(function (it) { BATCH.sel[it.id] = 1; });
  }
  batchPaintSel();
  batchGroupMark();
  if (!BATCH.hist) batchSave();
}
function batchGroupMenu(ev, key, kind) {
  var arr = batchGroupItems(key, kind);
    if (!arr.length && kind !== 'grp') return;
  var menu = [];
  if (arr.length) menu.push(
    { act: 'sel', label: rvaT('bpGrpSel') },
    { act: 'json', label: rvaT('bpJsonGroup') },
    { act: 'csv', label: rvaT('bpGrpCsv') }
  );
  menu.push({ act: 'pen', label: rvaT('bpPen') },
    { act: 'rename', label: rvaT('bpGrpEdit') },
    { act: 'fold', label: rvaT('bpGrpFold') });
    if (kind === 'grp') menu.push({ act: 'dissolve', label: rvaT('bpGrpDissolve') });
  menu.push({ act: 'del', label: rvaT('bpGrpDel') });
  batchMenuShow(ev, menu, function (act) {
    if (act === 'sel') { batchGroupSelect(key, kind); return; }
    if (act === 'pen') { batchPenSet(key); return; }
    if (act === 'rename') { batchPenSet(key, true); setTimeout(function () { batchGrpRename(key); }, 0); return; }
    if (act === 'json') { batchGroupSelect(key, kind); batchExportJson(BATCH.hist ? batchHistSelItems() : batchSelItems(), kind === 'date' ? key : (kind === 'file' ? key.split('/').pop() : rvaT('bpJson'))); return; }
    if (act === 'csv') { batchGroupSelect(key, kind); if (BATCH.hist) batchHistExportSel(); else batchExportMany(batchSelItems()); return; }
    if (act === 'fold') {
      var m = kind === 'date' ? BATCH.dateOpen : BATCH.fileOpen;
      m[key] = m[key] === 0 ? 1 : 0;
      batchSave();
      if (BATCH.hist) batchRenderHist(); else batchRender();
      return;
    }
    if (act === 'dissolve') {
      batchGroupItems(key, 'grp').forEach(function (it) { it._grp = ''; it._group = false; });
      batchGroupForget(key);
      batchRender(); batchStartBtn();
      batchMsg(rvaT('bpGrpDissolved', { name: key }));
      return;
    }
    if (act === 'del') batchGroupDelete(key, kind);
  });
}
function batchGroupDelete(key, kind) {
  if (BATCH.hist && BATCH.trainerOnly) return;
  if (!key) { batchMsg(rvaT('bpGrpDelNone')); return; }
  var arr = batchGroupItems(key, kind);
  batchGroupForget(key);
  if (arr.length) {
    if (BATCH.hist) {
      var keys = {};
      arr.forEach(function (it) { keys[it.date + '/' + it.name] = 1; });
      batchHistDeleteKeys(keys, true);
    } else {
      batchDeleteIds(arr.map(function (it) { return it.id; }), true);
    }
    batchSave(); batchGroupMark(); batchStartBtn();
  } else {
    batchSave(); if (BATCH.hist) batchRenderHist(); else batchRender();
    batchStartBtn();
  }
  batchMsg(rvaT('bpGrpRemoved', { name: key }));
}
function batchGroupDeleteCur() {
  var g = BATCH.curGrp || BATCH.penGrp;
  if (BATCH.hist || !g || (BATCH.groups || []).indexOf(g) < 0) { batchMsg(rvaT('bpGrpDelNone')); return; }
  batchGroupDelete(g, 'grp');
}
function batchDeleteOneCur() {
  if (BATCH.hist) batchHistDeleteSel(); else batchDeleteSelected();
}
function batchGroupForget(key) {
  BATCH.groups = (BATCH.groups || []).filter(function (g) { return g !== key; });
  delete BATCH.fileOpen[key];
  if (BATCH.penOn && BATCH.penGrp === key) { BATCH.penOn = false; BATCH.penGrp = ''; }
  if (BATCH.curGrp === key) BATCH.curGrp = '';
}
function batchDragIds() {
  var ids = BATCH.dragIds || [];
  if (!ids.length) return [];
  return ids.slice();
}
function batchDragStart(ev, id, hist) {
  if (!ev || !ev.dataTransfer) return;
  BATCH.dragging = true; BATCH.dragDone = false; BATCH.dragOut = false;
  if (hist) {
    var hid = id;
    var arr = (BATCH.histSel[hid] && batchHistSelItems().length > 1)
      ? batchHistSelItems().map(function (h) { return h.date + '/' + h.name; }) : [hid];
    BATCH.dragIds = arr; BATCH.dragHist = true;
  } else {
    var sel = batchSelItems();
    var ids = (BATCH.sel[id] && sel.length > 1) ? sel.map(function (x) { return x.id; }) : [id];
    BATCH.dragIds = ids; BATCH.dragHist = false;
  }
  try {
    ev.dataTransfer.effectAllowed = 'copyMove';
    ev.dataTransfer.setData('text/plain', BATCH.dragIds.join('\n'));
    ev.dataTransfer.setData('application/x-meter-batch', hist ? 'hist' : 'item');
  } catch (e) {}
}
function batchDragEnd(ev) {
  if (!BATCH.dragging) return;
  BATCH.dragging = false;
  var ids = batchDragIds();
  if (!ids.length) return;
  var out = BATCH.dragOut || !BATCH.dragDone;
  if (!out) return;
    var title;
  if (ids.length > 1) title = batchDate() + ' Meter';
  else if (BATCH.dragHist) {
    var p = ids[0].split('/'); title = String(p[p.length - 1] || '').replace(/\.(tsv|sgf)$/i, '');
  } else {
    var it = batchFind(ids[0]); title = it ? it.name : batchNowName();
  }
  if (BATCH.dragHist) {
        BATCH.histJsonQueue = ids.map(function (x) { var p = x.split('/');
      return { date: p[0], name: p.slice(1).join('/') }; });
    BATCH.histJsonAcc = []; BATCH.histJsonTitle = title;
    if (BATCH.histJsonQueue.length) batchHistLoad(BATCH.histJsonQueue[0].date, BATCH.histJsonQueue[0].name);
  } else {
    var arr = ids.map(function (id) { return batchFind(id); }).filter(Boolean);
    if (arr.length) { batchExportJson(arr, title); batchMsg(rvaT('bpDragJson', { name: title + '.json' })); }
  }
  BATCH.dragIds = [];
}
function batchDragMoveTo(grp, beforeId) {
  var ids = batchDragIds();
  if (!ids.length) return;
  var picked = ids.map(function (id) { return batchFind(id); }).filter(Boolean);
  if (!picked.length) return;
  if (grp) {
    if (BATCH.groups.indexOf(grp) < 0) BATCH.groups.push(grp);
    picked.forEach(function (it) { it._grp = grp; it._group = true; it._fromCode = false; });
    BATCH.fileOpen[grp] = 1;
  } else {
    picked.forEach(function (it) { it._grp = ''; it._group = false; });
  }
    var rest = BATCH.items.filter(function (it) { return ids.indexOf(it.id) < 0; });
  var ins = -1;
  if (beforeId && ids.indexOf(beforeId) < 0)
    for (var i = 0; i < rest.length; i++) if (rest[i].id === beforeId) { ins = i; break; }
  if (ins < 0 && grp) {
    for (var j = rest.length - 1; j >= 0; j--) {
      var g = rest[j]._grp || (rest[j]._group ? rest[j]._file : '') || '';
      if (g === grp) { ins = j + 1; break; }
    }
  }
  if (ins < 0) ins = 0;
  rest.splice.apply(rest, [ins, 0].concat(picked));
  BATCH.items = rest;
  BATCH.sel = {}; picked.forEach(function (it) { BATCH.sel[it.id] = 1; });
  BATCH.dragDone = true; BATCH.dragIds = [];
  batchSave(); batchRender(); batchStartBtn();
  batchMsg(grp ? rvaT('bpMovedGrp', { n: picked.length, name: grp }) : (S.lang === 'en' ? 'Moved to default group' : '已移回默认组'));
}
function batchNewGroupName() {
  var base = (S.lang === 'en' ? 'Group ' : '分组 ') + (BATCH.groups.length + 1);
  var nm = base, i = 2;
  while (BATCH.groups.indexOf(nm) >= 0) { nm = base + ' (' + (i++) + ')'; }
  return nm;
}
function batchGroupNew() {
  if (BATCH.hist) return;
  var nm = batchNewGroupName();
  BATCH.groups.push(nm);
  BATCH.fileOpen[nm] = 1;
  batchPenSet(nm, true);               batchSave(); batchRender(); batchStartBtn();
  batchMsg(rvaT('bpPenOn', { name: nm }));
}
function batchPenBtnUI() {
  var b = rvaEl('bpPenBtn');
  if (!b) return;
  b.classList.toggle('on', !!BATCH.penOn);
  b.title = BATCH.penOn ? (rvaT('bpPenOff') + ' · ' + BATCH.penGrp) : rvaT('bpPen');
}
function batchPenSet(name, forceOn) {
  if (BATCH.hist) return;
  if (!name) { BATCH.penOn = false; BATCH.penGrp = ''; batchSave(); batchPenBtnUI(); batchRender(); return; }
  if (BATCH.groups.indexOf(name) < 0) BATCH.groups.push(name);
  BATCH.curGrp = name;
  var same = BATCH.penOn && BATCH.penGrp === name;
  BATCH.penOn = forceOn ? true : !same;
  BATCH.penGrp = BATCH.penOn ? name : '';
  BATCH.fileOpen[name] = 1;            batchSave(); batchPenBtnUI(); batchRender();
  batchMsg(BATCH.penOn ? rvaT('bpPenOn', { name: name }) : rvaT('bpPenOff'));
}
function batchPenToggleTop() {
  if (BATCH.hist) return;
  if (!BATCH.penOn) {
    var name = BATCH.curGrp || (BATCH.groups.length ? BATCH.groups[0] : '');
    if (!name) { batchGroupNew(); return; }
    batchPenSet(name, true);
  } else batchPenSet(BATCH.penGrp);
}
function batchGrpRename(old) {
  if (BATCH.hist || !old) return;
  var it = null;
  try {
    var b = rvaEl('bpList');
    var nmEl = b && b.querySelector('.bp-grp-name[data-grpname="' + (window.CSS && CSS.escape ? CSS.escape(old) : old.replace(/"/g, '\\"')) + '"]');
    if (!nmEl) return;
    var inp = document.createElement('input');
    inp.className = 'bp-ren bp-grp-ren'; inp.type = 'text'; inp.maxLength = 35; inp.value = old;
    nmEl.textContent = ''; nmEl.appendChild(inp);
    var hd = nmEl.closest ? nmEl.closest('.bp-grp-h') : null;
    if (hd) hd.classList.add('ren');           var fitRen = function () {
      try {
        var cs = getComputedStyle(inp);
        var cv = fitRen._cv || (fitRen._cv = document.createElement('canvas'));
        var cx = cv.getContext('2d');
        if (!cx) return;
        cx.font = (cs.fontWeight || '700') + ' ' + (cs.fontSize || '12px') + ' ' + (cs.fontFamily || 'sans-serif');
        var hostW = hd ? hd.clientWidth : 0;
        var cap = Math.max(72, Math.min(hostW ? hostW * 0.60 : 240, 288));
        var w = Math.ceil(cx.measureText(inp.value || '').width) + 28;
        inp.style.width = Math.max(72, Math.min(w, cap)) + 'px';
      } catch (eW) { inp.style.width = ''; }
    };
    fitRen();
    inp.addEventListener('input', fitRen);
    inp.focus(); inp.select();
    var done = false;
    function commit(ok) {
      if (done) return; done = true;
      var val = batchLimitName((inp.value || '').trim() || old);
      if (ok && val !== old && BATCH.groups.indexOf(val) < 0) {
        var gi = BATCH.groups.indexOf(old);
        if (gi >= 0) BATCH.groups[gi] = val;
        BATCH.items.forEach(function (x) {
          if ((x._grp || '') === old) x._grp = val;
          if (x._group && (x._file || '') === old) x._file = val;
        });
        if (BATCH.fileOpen[old] !== undefined) { BATCH.fileOpen[val] = BATCH.fileOpen[old]; delete BATCH.fileOpen[old]; }
        if (BATCH.penGrp === old) BATCH.penGrp = val;
        if (BATCH.curGrp === old) BATCH.curGrp = val;
        batchSave(); batchMsg(rvaT('bpGrpRenamed', { name: val }));
      }
      batchRender();
    }
    inp.addEventListener('keydown', function (e) {
      e.stopPropagation();
      if (e.key === 'Enter') { e.preventDefault(); commit(true); }
      else if (e.key === 'Escape') { e.preventDefault(); commit(false); }
    });
    inp.addEventListener('blur', function () { commit(true); });
    inp.addEventListener('click', function (e) { e.stopPropagation(); });
  } catch (e) {}
}
function batchMoveToGroup(ids, name) {
  if (!name) return;
  if (BATCH.groups.indexOf(name) < 0) BATCH.groups.push(name);
  ids.forEach(function (id) {
    var it = batchFind(id);
    if (it) { it._grp = name; it._group = true; }
  });
  BATCH.fileOpen[name] = 1;
  batchSave(); batchRender(); batchStartBtn();
  batchMsg(rvaT('bpMovedGrp', { n: ids.length, name: name }));
}
function batchSelItems() {
  return BATCH.items.filter(function (it) { return !!BATCH.sel[it.id]; });
}
function batchHistSelItems() {
  var out = [];
  BATCH.histItems.forEach(function (it) { if (BATCH.histSel[it.date + '/' + it.name]) out.push(it); });
  return out;
}
function batchPaintSel() {
  var list = rvaEl('bpList');
  if (!list) return;
  var map = BATCH.hist ? BATCH.histSel : BATCH.sel;
  [].forEach.call(list.querySelectorAll('.bp-item'), function (el) {
    var id = el.getAttribute('data-id') || el.getAttribute('data-hid');
    el.classList.toggle('sel', !!map[id]);
  });
  try { batchGroupMark(); } catch (eG) {}   }
function batchFind(id) {
  for (var i = 0; i < BATCH.items.length; i++) if (BATCH.items[i].id === id) return BATCH.items[i];
  return null;
}
function batchSelectOnly(id) {
  BATCH.sel = {}; if (id) BATCH.sel[id] = 1; BATCH.anchor = id || '';
  batchPaintSel();
}
function batchManualAfter(fn) {
  setTimeout(function () {
    BATCH.paused = false;
    try { batchStartBtn(); } catch (e0) {}
    try { fn(); } catch (e1) {}
  }, 0);
}
function batchPauseForManual() {
  if (!BATCH.running) return;
  BATCH.pause = true; BATCH.paused = true;
  try { batchStartBtn(); batchMsg(rvaT('bpPauseSingle')); } catch (e) {}
    (function waitStopped() {
    if (!BATCH.running) {
      BATCH.paused = false;
      try { batchStartBtn(); } catch (e2) {}
      return;
    }
    setTimeout(waitStopped, 60);
  })();
}
function batchCommitDirty() {
  var it = BATCH.cur;
    if (BATCH.curHist) { try { batchHistEditPersist(true); } catch (eHE) {} }
  if (!it || !G.moves || !G.moves.length) return false;
  if (it._trainerHist) return false;            if (batchCurMatches()) return false;          it._mv = G.moves.map(function (m) { return [m.x, m.y, m.c]; });
  try { it.code = movesToCode(G.moves) || it.code; } catch (e0) {}
  it.res = null;
  it.analyzed = false;
  it.ruleDefined = false;
  it.running = false;
  try { batchSave(); } catch (e1) {}
  try { batchHistWrite(it); } catch (e2) {}
    try {
    var base = String(it._histFile || batchFileBase(it)).replace(/\.tsv$/i, '');
    for (var i = 0; i < BATCH.histItems.length; i++) {
      var h = BATCH.histItems[i];
      if (h === it) continue;
      if ((h.date === it.date && String(h.name || '').replace(/\.tsv$/i, '') === base)) {
        h._mv = it._mv.slice(); h.code = it.code; h.res = null; h.analyzed = false;
      }
    }
  } catch (e3) {}
  if (BATCH.hist) { try { batchRenderHist(); } catch (e4) {} } else { try { batchRender(); } catch (e5) {} }
  try { batchStartBtn(); } catch (e6) {}
  return true;
}
function batchOpenItem(it) {
  if (!it) return;
    try { if (BATCH.cur && BATCH.cur !== it) batchCommitDirty(); } catch (eCD) {}
      batchLoadBoard(it);
  batchStartBtn();
}
function batchLoadBoard(it) {
  if (!it) return;
  BATCH.cur = it;
  BATCH.curHist = it._histFile ? { date: it._histDate || it.date, name: it._histFile } : null;
      var rr = batchRuleVal(it);
  if (rr == null || (!it.analyzed && !it.ruleDefined && !batchIsTrainerItem(it)))
    rr = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
  if (!ruleManualOn()) {
    it.rule = rr;
    if (+S.rule !== rr) {
      S.rule = rr;
      try { rvaSaveRuleSetting(rr); } catch (eR) {}
    }
  }
  try {
    if (RVA.anaOpen) { try { rvaToggleAna(); } catch (e1) {} }
        var oldJob = rvaJobForCurrent();
    if (oldJob) oldJob.ui = false;
    var mv = batchMoves(it).map(function (m) { return { x: m[0], y: m[1], c: m[2] }; });
            var job = rvaJobForItem(it);
    if (!job && RVA_JOB && !RVA_JOB.discard && !RVA_JOB.stop && !RVA_JOB.finished &&
        RVA_JOB.key === rvaJobKeyOf(mv, rr)) job = RVA_JOB;
    G.moves = mv; G.board = newBoard(); G.redo = [];
        G.missRings = []; G.navMark = null; G.review = null; G.over = false;
    G.hover = null; G.lastStat = null;
    G.curve = []; G.heat = []; G.nums = []; G.coach = [];
    mv.forEach(function (m) { G.board[m.y][m.x] = m.c; });
    if (job) {
      job.ui = true;
      RVA.res = job.res;
      RVA.pos = job.pos;
      RVA.run = !!job.run;
      RVA.stop = !!job.stop;
      RVA.lastCompleted = false;
      RVA.everRan = true;
      if (!job.item) {
        job.item = it;
        job.item.res = job.res;
        job.item.running = !!job.run;
      }
      if (!job.hist && it._histFile) {
        job.hist = { date: it._histDate || it.date, name: it._histFile };
      }
    } else {
            RVA.res = (it.res && typeof it.res === 'object') ? it.res : {};
      RVA.pos = {};
      RVA.run = false; RVA.stop = false;
      RVA.lastCompleted = !!it.analyzed;
      if (rvaSanitizeRes()) { RVA.lastCompleted = false; RVA.everRan = false; }
      RVA.doneN = RVA.lastCompleted ? mv.length : 0;
      RVA.everRan = !!(it.analyzed || Object.keys(RVA.res).length);
    }
    RVA._openKey = '';
    RVA.hover = 0; RVA.hoverPart = ''; RVA.hoverSeries = ''; RVA.hoverText = '';
    RVA.vA = 0; RVA.vB = 0; RVA.rangeN = 0; RVA.rangeUser = false;
    try { layoutBoard(); } catch (e2) {}
    try { paint(); } catch (e3) {}
    try { rvaSyncCode(); } catch (e4) {}
    try { rvaRangeEnsure(true); } catch (e5) {}
    try { rvaDrawChart(); } catch (e6) {}
    try { rvaSyncPane(); } catch (e7) {}
    try { rvaStatusRender(); } catch (e8) {}
    if (job && job.run) {
      rvaStatusTickStart();
      if (job.total) {
        rvaStatus(rvaT('statusProgress', {
          i: Math.max(1, job.curPos), n: mv.length, k: Math.max(1, job.k),
          t: job.total, s: job.secs
        }));
      } else {
        rvaStatus(rvaT('statusRunning'));
      }
    } else if (!RVA.lastCompleted && Object.keys(RVA.res).length) {
      rvaStatus(rvaT('statusAnalyzed', { k: rvaAnalyzedTo(), n: mv.length }));
    }
  } catch (e) {}
}
function batchHistWrite(it) {
  if (!HOST || !it) return;
    if (it._trainerHist) return;
    var hmv = [];
  try { hmv = batchMoves(it); } catch (eM) {}
  if (!hmv.length) return;
  it.date = it.date || batchDate();
  try { tellHost({ type: 'batchHistSave', name: it._histFile || batchFileBase(it), date: it.date, data: batchTsv(it) }); } catch (e) {}
}
function batchCurMatches() {
  if (!BATCH.cur) return false;
  var code = '';
  try { code = movesToCode(G.moves) || ''; } catch (e) { return false; }
  return !!code && !!BATCH.cur.code && code === BATCH.cur.code;
}
function batchNameKey(s) { return String(s || '').replace(/\.tsv$/i, '').trim(); }
function batchSameGame(a, b) {
  if (!a || !b) return false;
  var ca = '', cb = '';
  try { ca = movesToCode(batchMoves(a)) || ''; cb = movesToCode(batchMoves(b)) || ''; } catch (e) {}
  return !!ca && ca === cb;
}
function batchSameEval(a, b) {
  if (!batchSameGame(a, b)) return false;
  var ra = batchRuleVal(a), rb = batchRuleVal(b);
  return ra != null && rb != null && ra === rb;
}
function batchMarkGameAnalyzed(src) {
  if (!src || !src.analyzed) return;
  var res = src.res ? JSON.parse(JSON.stringify(src.res)) : null;
  function apply(x) {
    if (!x || x === src || !batchSameEval(x, src)) return;
    x.analyzed = true;
    x.ruleDefined = true;
    if (res) x.res = JSON.parse(JSON.stringify(res));
  }
  BATCH.items.forEach(apply);
  BATCH.histItems.forEach(apply);
}
function batchReconcileLists() {
  var changed = false;
    BATCH.histItems.forEach(function (h) {
    if (h.rule != null) return;
    for (var i = 0; i < BATCH.items.length; i++) {
      var x = BATCH.items[i];
      if (x.rule == null || !batchRuleKnown(x)) continue;
      if (batchNameKey(x.name) === batchNameKey(h.name) || batchSameGame(x, h)) {
        h.rule = x.rule; changed = true; break;
      }
    }
  });
  BATCH.items.forEach(function (it) {
    if (it.analyzed) return;
    for (var i = 0; i < BATCH.histItems.length; i++) {
      var h = BATCH.histItems[i];
      if (!h.analyzed) continue;
      var ri = batchRuleVal(it), rh = batchRuleVal(h);
      if (ri != null && rh != null) { if (ri !== rh) continue; }
      else if (batchNameKey(it.name) !== batchNameKey(h.name)) continue;
      if (batchSameGame(it, h) || batchNameKey(it.name) === batchNameKey(h.name)) {
        it.analyzed = true;
        if (it.rule == null && h.rule != null) it.rule = h.rule;
        if (h.res && !it.res) it.res = JSON.parse(JSON.stringify(h.res));
        changed = true; break;
      }
    }
  });
  BATCH.histItems.forEach(function (h) {
    if (h.analyzed) return;
    for (var i = 0; i < BATCH.items.length; i++) {
      var it = BATCH.items[i];
      if (!it.analyzed) continue;
      var ri = batchRuleVal(it), rh = batchRuleVal(h);
      if (ri != null && rh != null) { if (ri !== rh) continue; }
      else if (batchNameKey(it.name) !== batchNameKey(h.name)) continue;
      if (batchSameGame(it, h) || batchNameKey(it.name) === batchNameKey(h.name)) {
        h.analyzed = true;
        if (h.rule == null && it.rule != null) h.rule = it.rule;
        if (it.res && !h.res) h.res = JSON.parse(JSON.stringify(it.res));
        changed = true; break;
      }
    }
  });
  if (changed) batchSave();
}
function batchSyncSelected() {
  if (!BATCH.cur) return false;
  if (!RVA.lastCompleted || !RVA.res || !Object.keys(RVA.res).length) return false;
  if (!batchCurMatches()) { BATCH.cur = null; BATCH.curHist = null; return false; }
  var it = BATCH.cur;
  it._mv = G.moves.map(function (m) { return [m.x, m.y, m.c]; });
  try { it.code = movesToCode(G.moves) || it.code; } catch (e0) {}
  it.res = JSON.parse(JSON.stringify(RVA.res));
  it.analyzed = true;
  it.ruleDefined = true;
  it.rule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : (batchRuleVal(it) == null ? 0 : it.rule);
  if (BATCH.curHist) { it.date = BATCH.curHist.date; it._histFile = BATCH.curHist.name; }
  else it.date = it.date || batchDate();
  batchMarkGameAnalyzed(it);
  batchSave();
  batchHistWrite(it);
  var base = String(it._histFile || batchFileBase(it)).replace(/\.tsv$/i, '');
  for (var i = 0; i < BATCH.histItems.length; i++) {
    var h = BATCH.histItems[i];
    if (h.date === it.date && String(h.name || '').replace(/\.tsv$/i, '') === base) {
      h.analyzed = true;
      h.rule = it.rule;
      h.code = it.code;
      h._mv = it._mv;
      if (it.res) h.res = JSON.parse(JSON.stringify(it.res));
    }
  }
  if (BATCH.hist) batchRenderHist(); else batchRender();
  batchStartBtn();
  return true;
}
function batchHistEditPersist(force) {
  if (!HOST || !BATCH.curHist || !G.moves) return false;
  // The history list is a read-only browser. persistGame() runs after every state change
  // (move, undo, rule switch, new game), and while a history item was loaded it rewrote the
  // stored SGF/TSV with whatever is on the board now - including an empty new game. Only an
  // explicit edit (force) or an open batch editor that is not the history list writes back.
  if (!force && BATCH.hist) return false;
  var code = '';
  try { code = movesToCode(G.moves) || ''; } catch (e) { return false; }
  if (!code) return false;
    if (BATCH.cur && code === (BATCH.cur.code || '')) return false;     var now = Date.now();
  if (!force && now - (BATCH._histEditT || 0) < 1200) return false;
  BATCH._histEditT = now;
  var h = BATCH.curHist;
  var it = { name: h.name, date: h.date, code: code,
    _mv: G.moves.map(function (m) { return [m.x, m.y, m.c]; }),
    res: (BATCH.cur && BATCH.cur.res) ? BATCH.cur.res : null,
    analyzed: !!(BATCH.cur && BATCH.cur.analyzed),
    ruleDefined: !!(BATCH.cur && BATCH.cur.ruleDefined),
    rule: (BATCH.cur && batchRuleVal(BATCH.cur) != null) ? batchRuleVal(BATCH.cur)
      : ((+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0) };
    if (/\.sgf$/i.test(String(h.name || ''))) {
    var sgf = sgfOfMoves(G.moves, it.rule, String(h.name || '').replace(/\.sgf$/i, ''));
    try { tellHost({ type: 'saveSgf', map: true, quiet: true, name: h.name, data: sgf, rule: it.rule }); } catch (eS) {}
  } else {
    try { tellHost({ type: 'batchHistSave', name: h.name, date: h.date, data: batchTsv(it) }); } catch (e2) {}
  }
  if (BATCH.cur) { BATCH.cur.code = code; BATCH.cur._mv = it._mv; }
  for (var i = 0; i < BATCH.histItems.length; i++) {
    if (BATCH.histItems[i].date === h.date && BATCH.histItems[i].name === h.name) {
      BATCH.histItems[i].code = code; BATCH.histItems[i]._mv = it._mv;
    }
  }
  batchSave();
  if (BATCH.hist) batchRenderHist(); else batchRender();
  return true;
}
function batchBoardHistory(force) {
  if (!HOST || !G.moves || !G.moves.length) return;
    try { if (batchHistEditPersist(force)) return; } catch (eHE) {}
    if (BATCH.cur && batchCurMatches()) return;
  var now = Date.now();
  if (!force && now - BATCH._boardT < 2500) return;
  BATCH._boardT = now;
  if (!BATCH.sessName) { BATCH.sessName = batchNowName(); BATCH.sessDate = batchDate(); }
  var code = '';
  try { code = movesToCode(G.moves) || ''; } catch (e) { return; }
  if (!code) return;
  var res = (RVA.lastCompleted && RVA.res && Object.keys(RVA.res).length)
    ? JSON.parse(JSON.stringify(RVA.res)) : null;
  var it = { name: BATCH.sessName, date: BATCH.sessDate, code: code,
    _mv: G.moves.map(function (m) { return [m.x, m.y, m.c]; }),
    res: res, analyzed: !!res, ruleDefined: true,
    rule: (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0 };
  try { tellHost({ type: 'batchHistSave', name: batchFileBase(it), date: it.date, data: batchTsv(it) }); } catch (e2) {}
}
function batchEditRoute(add) {
  if (!BATCH.penOn || !BATCH.penGrp) return false;
  var g = BATCH.penGrp;
  add.forEach(function (it) { it._grp = g; it._group = true; it._fromCode = false; });
  if (BATCH.groups.indexOf(g) < 0) BATCH.groups.push(g);
  BATCH.fileOpen[g] = 1;
  batchSave();
  batchMsg(rvaT('bpAdded', { n: add.length }) + ' · ' + g);
  return false;
}
function batchPuzzleJson(items, title) {
  var arr = items || [];
  var puzzles = arr.map(function (it, i) {
    var mv = batchMoves(it);
    var side = (mv.length && mv[0][2] === 2) ? 2 : 1;
    var rule = batchRuleVal(it);
    if (!(rule === 0 || rule === 1 || rule === 2)) rule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
    var stones = mv.map(function (m) { return coordName(m[0], m[1]).toUpperCase(); }).join('');
    var o = { side: side, rule: rule === 2 ? 2 : (rule === 1 ? 1 : 0), size: 15,
      randomRotate: true, mode: (it && it.analyzed) ? 67 : 64, stones: stones,
      name: String((it && it.name) || '').replace(/[\r\n\t]+/g, ' '),
      code: batchCodeOf(it) };
    if (it && it.analyzed && it.res && typeof it.res === 'object') o.res = it.res;
    o['//第' + String(i + 1).padStart(3, '0') + '题'] = o.name || ('题 ' + (i + 1));
    return o;
  });
  return JSON.stringify({
    link: 'https://lfz084.gitee.io/renju/puzzle.html',
    defaultSettings: { title: String(title || (S.lang === 'en' ? 'Gomoku puzzles' : '五子棋题库')) },
    puzzles: puzzles
  }, null, 2);
}
function batchSaveJson(name, data) {
  if (HOST) { try { tellHost({ type: 'saveJson', name: name, data: data }); } catch (e) {} return; }
  try {
    var a = document.createElement('a');
    a.href = URL.createObjectURL(new Blob([data], { type: 'application/json;charset=utf-8' }));
    a.download = name; a.click(); setTimeout(function () { URL.revokeObjectURL(a.href); }, 2000);
  } catch (e2) {}
}
function batchExportJson(items, title) {
  var arr = items || [];
  if (!arr.length) { batchMsg(rvaT('bpSelectExport')); return; }
  var nm = batchLimitName(String(title || (S.lang === 'en' ? 'puzzles' : '题库'))).replace(/[\\/:*?"<>|]/g, '_');
  batchSaveJson((nm || 'puzzles') + '.json', batchPuzzleJson(arr, nm));
  batchMsg(rvaT('bpJsonDone', { name: nm + '.json' }));
}
function batchParseTsvMany(text, fallbackName) {
  var raw = String(text || '').replace(/^\uFEFF/, '');
  var lines = raw.split(/\r?\n/);
  function cells(line) {
    if (line.indexOf('\t') >= 0) return line.split('\t');
    if (line.indexOf(',') >= 0) return batchSplitCsvLine(line);
    return [line];
  }
  var starts = [];
  lines.forEach(function (l, i) {
    var c = cells(l).map(function (x) { return String(x || '').trim(); });
    if (/^(局名|name)$/i.test(c[0] || '') || /^(代码|code)$/i.test(c[0] || '')) starts.push(i);
  });
  if (!starts.length) {
    var one = batchParseTsv(raw, fallbackName);
    return one ? [one] : [];
  }
  var out = [];
  starts.forEach(function (st, si) {
    var en = (si + 1 < starts.length) ? starts[si + 1] : lines.length;
    var chunk = lines.slice(st, en);
        var txt = chunk.join('\n');
    var it = batchParseTsv(txt, fallbackName + (starts.length > 1 ? '（' + (si + 1) + '）' : ''));
    if (it) out.push(it);
  });
  return out;
}
function batchStonesToCode(s) {
  var a = String(s || '').toUpperCase().match(/[A-O](?:1[0-5]|[1-9])/g) || [];
  var seen = {}, out = '';
  a.forEach(function (t) {
    var key = t.toLowerCase();
    if (seen[key]) return;
    seen[key] = 1; out += key;
  });
  return out;
}
function batchExportData(it) {
  return it.analyzed ? batchCsv(it)
    : batchSepLine([S.lang === 'en' ? 'Code' : '代码', batchCodeOf(it)], ',') + '\n';
}
function batchSaveCsv(name, data) {
  if (HOST) { try { tellHost({ type: 'saveTsv', name: name, data: data }); } catch (e) {} return; }
  try {
    var a = document.createElement('a');
    a.href = URL.createObjectURL(new Blob(['\uFEFF' + data], { type: 'text/csv;charset=utf-8' }));
    a.download = name; a.click(); setTimeout(function () { URL.revokeObjectURL(a.href); }, 2000);
  } catch (e2) {}
}
function batchExportOne(it) {
  if (!it) return;
  batchSaveCsv(batchFileBase(it) + '.csv', batchExportData(it));
}
function batchExportSgf(it) {
  if (!it) return;
  var mv = batchMoves(it);
  if (!mv || !mv.length) { batchMsg(rvaT('bpSgfBad')); return; }
  var name = batchFileBase(it) + '.sgf';
  var data = sgfOfMoves(mv, batchRuleVal(it), it.name);
  if (HOST) {
    try { tellHost({ type: 'saveSgf', map: false, name: name, data: data }); } catch (e) {}
  } else {
    try {
      var a = document.createElement('a');
      a.href = URL.createObjectURL(new Blob([data], { type: 'application/x-go-sgf' }));
      a.download = name; a.click();
      setTimeout(function () { URL.revokeObjectURL(a.href); }, 2000);
    } catch (e2) {}
  }
  batchMsg(rvaT('bpExportingSgf'));
}
function batchExportMany(arr) {
  if (!arr || !arr.length) return;
  var data = arr.map(batchExportData).join('\r\n');
  var base = (S.lang === 'en' ? 'batch-export' : '全部导出') + '_' + batchNowName();
  batchSaveCsv(base + '.csv', data);
  batchMsg(rvaT('bpExporting', { n: arr.length }));
}
function batchExportSelected() {
  var arr = BATCH.items.filter(function (it) { return BATCH.sel[it.id]; });
  if (!arr.length) { batchMsg(rvaT('bpSelectExport')); return; }
  if (arr.length === 1) { batchExportOne(arr[0]); return; }
  batchExportMany(arr);
}
function batchHistDeleteFiles(pairs) {
  if (!HOST || !pairs || !pairs.length) return false;
  BATCH.delQuietUntil = Date.now() + 900;
  pairs.forEach(function (p) {
    try { tellHost({ type: 'batchHistDelete', date: p.date, name: p.name }); } catch (e) {}
  });
  setTimeout(function () {
    try { tellHost({ type: 'batchHistList' }); } catch (e) {}
  }, 260);
  return true;
}
function batchDeleteIds(ids, silent) {
  ids = (ids || []).filter(Boolean);
  var dels = [], gone = {};
  ids.forEach(function (id) {
    var it = batchFind(id);
    if (!it) return;
    gone[id] = 1;
    var j = rvaJobAnyForItem(it);
    if (j) { rvaJobStop(j, true); rvaJobDetachUI(j); }
    rvaJobCancelQueuedItem(it);
    dels.push({ date: it._histDate || it.date || batchDate(),
      name: it._histFile || (batchFileBase(it) + '.tsv') });
  });
  var n = Object.keys(gone).length;
  if (!n) return;
  batchHistDeleteFiles(dels);
  BATCH.items = BATCH.items.filter(function (it) { return !gone[it.id]; });
  Object.keys(gone).forEach(function (id) { delete BATCH.sel[id]; });
  batchSave(); batchRender(); batchStartBtn();
  if (!silent) batchMsg(rvaT('bpDeleted', { n: n }));
}
function batchDeleteSelected() {
  var ids = Object.keys(BATCH.sel).filter(function (id) { return BATCH.sel[id]; });
  if (!ids.length) { batchMsg(rvaT('bpSelectDelete')); return; }
  batchDeleteIds(ids);
}
function batchCopySelected() {
  var arr = BATCH.items.filter(function (it) { return BATCH.sel[it.id]; });
  if (!arr.length) return;
  var txt = arr.map(function (it) { return batchExportData(it); }).join('\n');
  try { if (navigator.clipboard) navigator.clipboard.writeText(txt); } catch (e) {}
  if (HOST) try { tellHost({ type: 'copy', text: txt }); } catch (e2) {}
  batchMsg(rvaT('bpCopied', { n: arr.length }));
}
function batchRenameInline(id) {
  var list = rvaEl('bpList');
  var el = list && list.querySelector('.bp-item[data-id="' + id + '"] .bp-nm');
  var it = batchFind(id);
  if (!el || !it) return;
  el.innerHTML = '<input class="bp-ren" type="text" maxlength="35">';
  var inp = el.firstChild;
  inp.value = it.name; inp.focus(); inp.select();
  var done = false;
  function commit(ok) {
    if (done) return; done = true;
    if (ok) {
      it.name = batchLimitName(inp.value);
      batchSave(); batchHistWrite(it); batchRender();
    } else batchRender();
  }
  inp.onblur = function () { commit(true); };
  inp.onkeydown = function (e) {
    if (e.key === 'Enter') { e.preventDefault(); commit(true); }
    else if (e.key === 'Escape') { e.preventDefault(); commit(false); }
  };
}
function batchMenuShow(ev, items, onAct) {
  var menu = rvaEl('bpMenu');
  if (!menu) return;
    if (BATCH.trainerCard && items && items.length) {
    items = items.filter(function (x) {
      return x.act !== 'report' && x.act !== 'reana' && x.act !== 'clear';
    });
  }
  var html = '';
  items.forEach(function (it) {
    var dis = !!it.disabled;
    var subs = Array.isArray(it.sub) ? it.sub : null;
    html += '<div class="bp-mi' + (subs ? ' has-sub' : '') + '">' +
      '<button type="button" data-act="' + batchEsc(it.act) + '"' +
      (dis ? ' class="dis" disabled aria-disabled="true"' : '') +
      (it.title ? ' title="' + batchEsc(it.title) + '"' : '') +
      '>' + batchEsc(it.label) + (subs ? ' <span class="bp-subarrow">▸</span>' : '') + '</button>';
    if (subs && subs.length) {
      html += '<div class="bp-submenu">' + subs.map(function (s) {
        return '<button type="button" data-act="' + batchEsc(s.act) + '">' + batchEsc(s.label) + '</button>';
      }).join('') + '</div>';
    }
    html += '</div>';
  });
  menu.innerHTML = html;
  menu.style.left = '0px'; menu.style.top = '0px';
  menu.classList.add('on');
  var mw = menu.offsetWidth, mh = menu.offsetHeight;
  menu.style.left = Math.max(4, Math.min(ev.clientX, window.innerWidth - mw - 6)) + 'px';
  menu.style.top = Math.max(4, Math.min(ev.clientY, window.innerHeight - mh - 6)) + 'px';
  menu.onclick = function (e) {
    var b = e.target && e.target.closest ? e.target.closest('button[data-act]') : null;
    if (!b || b.disabled) return;
    menu.classList.remove('on');
    onAct(b.getAttribute('data-act'));
  };
}
function batchMoveGroupMenuItems() {
  return (BATCH.groups || []).filter(function (g) { return !!g; }).map(function (g) {
    return { act: 'mv:' + g, label: g };
  });
}
function batchMenuReportItem(it) {
  var ok = !!(it && it.analyzed);
  return { act: 'report', label: rvaT('bpReport'), disabled: !ok, title: ok ? '' : rvaT('bpReportOff') };
}
function batchItemHasAnalysis(it) {
  return !!(it && (it.analyzed || it.running ||
    (it.res && typeof it.res === 'object' && Object.keys(it.res).length)));
}
function batchMenuClearItem(it) {
  var ok = batchItemHasAnalysis(it);
  return { act: 'clear', label: rvaT('bpClearAna'), disabled: !ok };
}
function batchClearBoardAnalysis() {
  if (RVA_JOB && !RVA_JOB.discard && rvaJobDisplayed(RVA_JOB)) rvaJobStop(RVA_JOB, true);
  rvaJobCancelQueuedFor(rvaJobKeyOf(G.moves, +S.rule || 0), null);
  RVA.res = {};
  RVA.pos = {};
  RVA.run = false; RVA.stop = false;
  RVA.lastCompleted = false; RVA.everRan = false; RVA.doneN = 0;
  RVA.anaMs = 0; RVA.runStart = 0;
  RVA.vA = 0; RVA.vB = 0; RVA.scrollN = 0;
  RVA._hoverKey = ''; RVA.hover = 0; RVA.hoverText = '';
  RVA.hoverPart = ''; RVA.hoverSeries = '';
  try { rvaLogClear(); } catch (e0) {}
  try { rvaLog(rvaT('statusAnaCleared')); } catch (e1) {}
  try { paint(); } catch (e2) {}
  try { rvaDrawChart(); } catch (e3) {}
  try { rvaSyncPane(); } catch (e4) {}
  try { rvaStatus(rvaT('statusAnaCleared')); } catch (e5) {}
  try { rvaSaveGameNow(); } catch (e6) {}
}
function batchClearAnalysis(it, histRef) {
  if (!it) return false;
  var had = batchItemHasAnalysis(it) || batchItemHasAnalysis(histRef);
  var job = rvaJobAnyForItem(it) || (histRef ? rvaJobAnyForItem(histRef) : null);
  if (job) { rvaJobStop(job, true); had = true; }
  rvaJobCancelQueuedItem(it);
  var code = '';
  try { code = movesToCode(batchMoves(it)) || ''; } catch (e0) {}
  var rule = batchRuleVal(it);
  if (rule == null) rule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
  function clearOne(x) {
    if (!x) return;
    if (batchItemHasAnalysis(x)) had = true;
    x.res = null;
    x.analyzed = false;
    x.running = false;
    if (!batchIsTrainerItem(x)) x.ruleDefined = false;
  }
  clearOne(it);
  if (histRef && histRef !== it) clearOne(histRef);
  function sameGame(x) {
    if (!x || x === it || x === histRef) return false;
    var xr = batchRuleVal(x);
    if (xr == null) xr = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
    if (xr !== rule) return false;
    var xc = '';
    try { xc = movesToCode(batchMoves(x)) || ''; } catch (e1) {}
    if (code && xc) return xc === code;
    if (it._histFile && x.date === (it._histDate || it.date) &&
        String(x.name || '').replace(/\.(tsv|sgf)$/i, '') ===
        String(it._histFile).replace(/\.(tsv|sgf)$/i, '')) return true;
    return false;
  }
  BATCH.items.forEach(function (x) {
    if (!sameGame(x)) return;
    var j = rvaJobAnyForItem(x);
    if (j) rvaJobStop(j, true);
    clearOne(x);
  });
  BATCH.histItems.forEach(function (x) {
    if (!sameGame(x)) return;
    var j = rvaJobAnyForItem(x);
    if (j) rvaJobStop(j, true);
    clearOne(x);
  });
  try { batchSave(); } catch (e2) {}
    try { if (!batchIsTrainerItem(it)) batchHistWrite(it); } catch (e3) {}
  var curCode = rvaJobCode(G.moves);
  var curRule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
  if ((BATCH.cur === it && batchCurMatches()) ||
      (code && code === curCode && rule === curRule)) {
    batchClearBoardAnalysis();
  }
  if (BATCH.open) {
    if (BATCH.hist) batchRenderHist(); else batchRender();
  }
  batchStartBtn();
  return had;
}
function batchReanalyze(it) {
  if (!it) return;
  batchPauseForManual();
    batchClearAnalysis(it, null);
  rvaJobStopAll();
  batchManualAfter(function () {
    batchLoadBoard(it);
    batchStartBtn();
    try {
      var sp = rvaJobSpecFromCurrent(false);
      if (sp) { sp.item = it; rvaJobRequest(sp); }
    } catch (e) {}
  });
}
function batchContextMenu(ev, id) {
  var it = batchFind(id);
  if (!it) return;
  if (!BATCH.sel[id]) batchSelectOnly(id);
  var lonely = !it._grp && !(it._group && it._file);
  var mvMenu = lonely ? [{ act: 'movegp', label: rvaT('bpMoveGrp'),
    sub: batchMoveGroupMenuItems(), disabled: !(BATCH.groups || []).length }] : [];
  batchMenuShow(ev, mvMenu.concat([
    { act: 'load', label: rvaT('bpLoadBoard') },
    { act: 'rename', label: rvaT('bpRename') },
    { act: 'copy', label: rvaT('bpCopy') },
    { act: 'export', label: rvaT('bpExport') },
    { act: 'json', label: rvaT('bpJsonSel') },
    { act: 'sgf', label: rvaT('bpExportSgf') },
    batchMenuReportItem(it),
    batchMenuClearItem(it),
    { act: 'reana', label: rvaT('bpReAna') },
    { act: 'del', label: rvaT('bpDelete') }
  ]), function (act) {
    if (act.indexOf('mv:') === 0) {
      batchMoveToGroup(batchSelItems().map(function (x) { return x.id; }), act.slice(3));
      return;
    }
    if (act === 'load') { batchOpenItem(it); batchStartBtn(); }
    else if (act === 'rename') batchRenameInline(id);
    else if (act === 'export') batchExportSelected();
    else if (act === 'json') batchExportJson([it], it.name);
    else if (act === 'sgf') batchExportSgf(it);
    else if (act === 'del') batchDeleteSelected();
    else if (act === 'copy') batchCopySelected();
    else if (act === 'clear') {
      batchClearAnalysis(it, null);
      batchMsg(rvaT('statusAnaCleared'));
    } else if (act === 'reana') {
      batchReanalyze(it);
      batchMsg(rvaT('bpAnalyzing', { name: it.name }));
    } else if (act === 'report') {
      if (!it.analyzed) { batchMsg(rvaT('bpReportOff')); return; }
      batchLoadBoard(it);
      setTimeout(function () { try { rvaExportAnalysis(); } catch (e) {} }, 80);
    }
  });
}
function batchHistMenu(ev, hid) {
  var idx = batchHistIndex(hid);
  var h = BATCH.histItems[idx];
  if (!h) return;
  if (!BATCH.histSel[hid]) { BATCH.histSel = {}; BATCH.histSel[hid] = 1; batchPaintSel(); }
  batchMenuShow(ev, [
    { act: 'load', label: rvaT('bpLoadBoard') },
    { act: 'sgf', label: rvaT('bpExportSgf') },
    { act: 'copy', label: rvaT('bpCopy') },
    { act: 'csv', label: rvaT('bpExport') },
    { act: 'json', label: rvaT('bpJsonSel') },
    batchMenuReportItem(h),
    batchMenuClearItem(h),
    { act: 'reana', label: rvaT('bpReAna') },
    { act: 'del', label: rvaT('bpDelete') }
  ], function (act) {
    if (act === 'load') { batchHistLoadView(h.date, h.name); return; }
    if (act === 'reana') { batchHistReanalyze(h); return; }
    if (act === 'sgf') { batchHistExportSgf(h); return; }
    if (act === 'json') { batchExportJson([h], String(h.name || '').replace(/\.(tsv|sgf)$/i, '')); return; }
    if (act === 'del') { batchHistDeleteSel(); return; }
    BATCH.histActionQueue = { date: h.date, name: h.name, act: act };
    batchHistLoad(h.date, h.name);
  });
}
function batchHistExportSgf(h) {
  if (!h) return;
  BATCH.sgfExportQueue = { date: h.date, name: h.name };
  batchMsg(rvaT('bpExportingSgf'));
  batchHistLoad(h.date, h.name);
}
function batchHistShow(on) {
  BATCH.hist = !!on;
  var ttl = rvaEl('bpTtl'), acts = rvaEl('bpActs'), norm = rvaEl('bpNormActs'),
      histB = rvaEl('bpHistBtn'), foot = rvaEl('bpFoot'), dateBar = rvaEl('bpDateBar');
  var srcBox = rvaEl('rvaBatchP') && rvaEl('rvaBatchP').querySelector('.bp-src');
  if (srcBox) srcBox.classList.toggle('hist', !!on);     if (ttl) ttl.textContent = on ? rvaT('bpHistory') : rvaT('bpImport');
  if (acts) acts.hidden = !on;
  if (norm) norm.hidden = on;
  if (histB) histB.textContent = on ? rvaT('bpBack') : rvaT('bpHistory');
  if (dateBar) dateBar.hidden = !on;
    var newB = rvaEl('bpNewGrp'), penB = rvaEl('bpPenBtn');
  if (newB) newB.hidden = !!on;
  if (penB) penB.hidden = !!on;
  batchDateClose();
  if (foot) foot.hidden = !!on;                 if (!on) BATCH.trainerOnly = false;
  var tb = rvaEl('bpTrainerHist');
  if (tb) tb.classList.toggle('on', !!BATCH.trainerOnly);
  if (on) {
    BATCH.trainerSync = false; BATCH.trainerQ = []; BATCH.trainerCur = null;
    try { batchCodeShow(false); } catch (eC) {}
    try { batchBoardHistory(true); } catch (eBH) {}
    if (HOST) setTimeout(function () { try { tellHost({ type: 'batchHistList' }); } catch (e) {} }, 280);
    batchReconcileLists();
    batchRenderHist();
  } else {
    BATCH.histFilter = 'all'; BATCH.srcFilter = 'all';
    batchReconcileLists();
    batchRender();
    setTimeout(batchSyncTrainerHist, 250);
  }
}
function batchSelectAll() {
  if (BATCH.hist) {
    BATCH.histSel = {};
    batchHistFiltered().forEach(function (it) { BATCH.histSel[it.date + '/' + it.name] = 1; });
  } else {
    BATCH.sel = {};
    BATCH.items.forEach(function (it) { if (batchVisibleItem(it)) BATCH.sel[it.id] = 1; });
  }
  batchPaintSel();
}
function batchClear(withGroups) {
  var groups = BATCH.groups || [];
  if (!BATCH.items.length && (!withGroups || !groups.length)) return;
  var dels = [];
  BATCH.items.forEach(function (x) {
    var j = rvaJobAnyForItem(x);
    if (j) { rvaJobStop(j, true); rvaJobDetachUI(j); }
    rvaJobCancelQueuedItem(x);
                if (x._histFile) {
      dels.push({ date: x._histDate || x.date || batchDate(), name: x._histFile });
    }
  });
  batchHistDeleteFiles(dels);
  BATCH.items = []; BATCH.sel = {};
  if (withGroups) {
        BATCH.groups = []; BATCH.fileOpen = {};
    BATCH.penOn = false; BATCH.penGrp = ''; BATCH.curGrp = '';
  }
  BATCH.sessName = ''; BATCH.sessDate = '';     batchSave(); batchRender(); batchStartBtn();
  batchMsg(rvaT(withGroups ? 'bpAllRemoved' : 'bpCleared'));
}
function batchDeleteAll() {
  if (BATCH.hist) {
    var keys = {};
    BATCH.histItems.forEach(function (it) { keys[it.date + '/' + it.name] = 1; });
    batchHistDeleteKeys(keys);
    return;
  }
  batchClear(true);
}
function batchSelectFirstUnanalyzed() {
  for (var i = 0; i < BATCH.items.length; i++) {
    var it = BATCH.items[i];
    if (!it.analyzed && batchVisibleItem(it)) return it;
  }
  return null;
}
function rvaJobSpecForItem(it, auto) {
  if (!it) return null;
  var mv = batchMoves(it).map(function (m) { return { x: m[0], y: m[1], c: m[2] }; });
  if (!mv.length) return null;
  var rule = batchRuleVal(it);
  if (rule == null) rule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
    var fv = (it === BATCH.cur) ? (rvaEl('rvaFrom') ? rvaEl('rvaFrom').value : RVA.from) : RVA.from;
  var from = Math.max(1, Math.min(Math.round(+fv || 1), mv.length));
  var secs = rvaClampSecs(it === BATCH.cur ? (rvaEl('rvaSecs') ? rvaEl('rvaSecs').value : RVA.secs) : RVA.secs);
  var res = (it.res && typeof it.res === 'object') ? it.res : {};
  var hist = it._histFile ? { date: it._histDate || it.date, name: it._histFile } : null;
  return { key: rvaJobKeyOf(mv, rule), moves: mv, res: res, pos: {}, from: from, secs: secs,
           rule: rule, item: it, hist: hist, auto: !!auto };
}
function rvaJobRequest(spec) {
  if (!spec) return Promise.resolve(null);
  if (RVA_JOB) {
    if (rvaJobSameBoard(RVA_JOB, spec)) return RVA_JOB.promise;
    return rvaJobQueue(spec);
  }
  var job = rvaJobStart(spec);
  return job ? job.promise : Promise.resolve(null);
}
async function batchRun() {
  if (BATCH.running) return;
  if (!BATCH.items.length) { batchMsg(rvaT('bpListEmpty')); return; }
  BATCH.running = true; BATCH.pause = false; BATCH.paused = false; BATCH.userNav = false;
  BATCH.items.forEach(function (x) { x.running = false; });
  batchStartBtn(); batchRender();
  while (!BATCH.pause) {
    var it = batchSelectFirstUnanalyzed();
    if (!it) break;
    it.running = true;
        if (!BATCH.userNav) batchSelectOnly(it.id);
    var spec;
    if (BATCH.userNav) {
            spec = rvaJobSpecForItem(it, true);
    } else {
      batchLoadBoard(it);
      spec = rvaJobSpecFromCurrent(true);
      if (spec) spec.item = it;
    }
    batchRender();
    batchMsg(rvaT('bpAnalyzing', { name: it.name }));
    try {
      if (RVA.anaOpen) { try { rvaToggleAna(); } catch (e1) {} }
      var jr = await rvaJobRequest(spec);
      if (!jr) { it.running = false; batchRender(); break; }
            if (it.analyzed) {
        try { batchHistWrite(it); } catch (eH) {}
      }
    } catch (e2) {}
    it.running = false;
    batchRender();
    batchMsg(rvaT('bpAnalyzing', { name: it.name }));
  }
  BATCH.items.forEach(function (x) { x.running = false; });
  BATCH.running = false; BATCH.userNav = false;
  batchStartBtn(); batchRender();
  batchMsg(rvaT(BATCH.pause ? 'bpPaused' : 'bpDone'));
}
function batchToggleRun() {
  if (BATCH.running) {
    BATCH.pause = true; BATCH.paused = true;
    rvaJobStopAll();
    batchStartBtn(); batchMsg(rvaT('bpPausing')); return;
  }
  BATCH.paused = false;
  batchRun();
}
function batchHistLoad(date, name) {
  if (HOST) { try { tellHost({ type: 'batchHistRead', date: date, name: name }); } catch (e) {} }
  batchMsg(rvaT('bpLoadingHist', { name: name }));
}
function batchHistLoadView(date, name) {
  BATCH.histPendingView = { date: date, name: name, auto: false };
  batchHistLoad(date, name);
}
function batchHistReanalyze(h) {
  if (!h) return;
  batchPauseForManual();
  rvaJobStopAll();
  BATCH.histActionQueue = { date: h.date, name: h.name, act: 'reana' };
  batchHistLoad(h.date, h.name);
}
function batchHistDeleteKeys(keys, silent) {
  var dels = [];
  Object.keys(keys || {}).forEach(function (id) {
    var it = BATCH.histItems.filter(function (x) { return x.date + '/' + x.name === id; })[0];
    if (it) dels.push({ date: it.date, name: it.name });
  });
  if (!dels.length) return;
    BATCH.histItems = BATCH.histItems.filter(function (x) { return !keys[x.date + '/' + x.name]; });
  Object.keys(keys).forEach(function (id) { delete BATCH.histSel[id]; });
  if (BATCH.hist) batchRenderHist();
  batchHistDeleteFiles(dels);
  if (!silent) batchMsg(rvaT('bpHistDeleteReq', { n: dels.length }));
}
function batchHistDeleteSel() {
  var ids = Object.keys(BATCH.histSel).filter(function (k) { return BATCH.histSel[k]; });
  if (!ids.length) return;
  var keys = {};
  ids.forEach(function (id) { keys[id] = 1; });
  batchHistDeleteKeys(keys);
}
function batchHistExportSel() {
  var ids = Object.keys(BATCH.histSel).filter(function (k) { return BATCH.histSel[k]; });
  if (!ids.length) { batchMsg(rvaT('bpSelectHist')); return; }
  BATCH.histExportQueue = ids.map(function (id) {
    var it = BATCH.histItems.filter(function (x) { return x.date + '/' + x.name === id; })[0];
    return it ? { date: it.date, name: it.name } : null;
  }).filter(Boolean);
  var q = BATCH.histExportQueue;
  if (q.length) batchHistLoad(q[0].date, q[0].name);
}
function batchOnHost(d) {
  if (!d || !d.type) return;
  if (d.type === 'batchHistList') {
    BATCH.histItems = Array.isArray(d.items) ? d.items : [];
        BATCH.histItems.forEach(function (h) { h.src = h.src || ''; h.file = h.file || ''; });
            batchReconcileLists();
    if (BATCH.hist) batchRenderHist();
    else if (BATCH.trainerSync) {
      BATCH.trainerQ = BATCH.histItems.filter(function (h) {
        return /^Trainer-/i.test(String(h.name || '')) && /\.sgf$/i.test(String(h.name || '')) &&
          !batchHasTrainerHist(h);
      });
      BATCH.trainerInsert = 0;
      batchTrainerSyncNext();
    }
  } else if (d.type === 'batchHistText') {
    var bname = String(d.name || '').replace(/\.(tsv|sgf)$/i, '');
    var isSgf = /\.sgf$/i.test(d.name || '');
        if (BATCH.trainerSync && BATCH.trainerCur &&
        BATCH.trainerCur.date === d.date && BATCH.trainerCur.name === d.name) {
      BATCH.trainerCur = null;
      if (isSgf) {
        var sgT = sgfParse(d.text);
        if (sgT && sgT.moves.length && !batchHasTrainerHist(d)) {
          var syncIt = { id: batchNewId(), name: bname, code: movesToCode(sgT.moves),
            _mv: sgT.moves, res: null, analyzed: false, rule: sgT.rule, ruleDefined: true,
            _trainerHist: true, _histFile: d.name, _histDate: d.date,
            created: Date.now(), date: d.date || batchDate() };
                    BATCH.items.splice(BATCH.trainerInsert || 0, 0, syncIt);
          BATCH.trainerInsert = (BATCH.trainerInsert || 0) + 1;
          batchSave();
          var pS = rvaEl('rvaBatchP');
          if ((BATCH.open || (pS && pS.offsetParent !== null)) && !BATCH.hist) { batchRender(); batchStartBtn(); }
        }
      }
      batchTrainerSyncNext();
      return;
    }
    var nowRule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
    var trainerSgf = /^Trainer-/i.test(String(d.name || ''));
    var it = null;
    if (isSgf) {
      var sg = sgfParse(d.text);
      if (sg && sg.moves.length) {
        it = { name: bname, code: movesToCode(sg.moves), _mv: sg.moves, res: null, analyzed: false,
                    rule: trainerSgf ? sg.rule : nowRule,
          ruleDefined: trainerSgf };
      }
    } else {
      it = batchParseTsv(d.text, bname);
      if (it) {
        if (d.src) it.src = d.src;
        if (d.file) it._srcFile = d.file;
        if (it.analyzed) {
          if (it.rule == null) it.rule = nowRule;
          it.ruleDefined = true;
        } else {
          it.rule = nowRule;
          it.ruleDefined = false;
        }
      }
    }
        if (BATCH.histJsonQueue && BATCH.histJsonQueue.length &&
        BATCH.histJsonQueue[0].date === d.date && BATCH.histJsonQueue[0].name === d.name) {
      BATCH.histJsonQueue.shift();
      if (it) { it.id = 'h:' + d.date + ':' + d.name; BATCH.histJsonAcc.push(it); }
      if (BATCH.histJsonQueue.length) {
        var nxj = BATCH.histJsonQueue[0]; batchHistLoad(nxj.date, nxj.name);
      } else {
        var acc = BATCH.histJsonAcc || [];
        if (acc.length) {
          batchExportJson(acc, BATCH.histJsonTitle || batchDate());
          batchMsg(rvaT('bpDragJson', { name: (BATCH.histJsonTitle || batchDate()) + '.json' }));
        }
        BATCH.histJsonQueue = []; BATCH.histJsonAcc = []; BATCH.dragIds = [];
      }
      return;
    }
        if (BATCH.sgfExportQueue && BATCH.sgfExportQueue.date === d.date && BATCH.sgfExportQueue.name === d.name) {
      BATCH.sgfExportQueue = null;
      if (it) {
        try { tellHost({ type: 'saveSgf', map: false, name: bname + '.sgf',
          data: sgfOfMoves(it._mv || parseCode(it.code), it.rule, bname) }); } catch (eS) {}
      } else batchMsg(rvaT('bpSgfBad'));
      return;
    }
    if (BATCH.histExportQueue && BATCH.histExportQueue.length &&
        BATCH.histExportQueue[0].date === d.date && BATCH.histExportQueue[0].name === d.name) {
      var q = BATCH.histExportQueue.shift();
      if (it) batchExportOne(it);
      if (BATCH.histExportQueue.length) {
        var nx = BATCH.histExportQueue[0];
        batchHistLoad(nx.date, nx.name);
      }
      return;
    }
        var hq = BATCH.histActionQueue;
    if (hq && hq.date === d.date && hq.name === d.name) {
      BATCH.histActionQueue = null;
      if (!it) { batchMsg(rvaT('bpHistBad', { name: d.name })); return; }
      it.id = 'h:' + d.date + ':' + d.name;
      it.name = bname || it.name;
      it.date = d.date; it._histFile = d.name; it._histDate = d.date;
      if (it.rule == null) it.rule = nowRule;
      var hiR = null;
      for (var zr = 0; zr < BATCH.histItems.length; zr++) {
        var hzr = BATCH.histItems[zr];
        if (hzr.date === d.date && hzr.name === d.name) { hiR = hzr; break; }
      }
            if (hiR && hiR.res && !it.res) {
        it.res = JSON.parse(JSON.stringify(hiR.res));
        it.analyzed = true;
        if (it.rule == null && hiR.rule != null) it.rule = hiR.rule;
      }
            if (isSgf) it._trainerHist = true;
      if (hq.act === 'clear' || hq.act === 'reana') {
        var hadAna = batchClearAnalysis(it, hiR);
        if (hq.act === 'clear') {
          batchMsg(rvaT(hadAna ? 'statusAnaCleared' : 'statusNoClear'));
          if (BATCH.hist) batchRenderHist();
          return;
        }
        batchLoadBoard(it);
        if (BATCH.hist) batchRenderHist();
        BATCH.paused = false; batchStartBtn();
        setTimeout(function () {
          try {
            var sp = rvaJobSpecFromCurrent(false);
            if (sp) { sp.item = it; rvaJobRequest(sp); }
          } catch (eRA) {}
        }, 30);
        batchMsg(rvaT('bpAnalyzing', { name: bname }));
        return;
      }
      if (hq.act === 'copy') {
        var cpTxt = batchExportData(it);
        try { if (navigator.clipboard) navigator.clipboard.writeText(cpTxt); } catch (eCP) {}
        if (HOST) try { tellHost({ type: 'copy', text: cpTxt }); } catch (eCP2) {}
        batchMsg(rvaT('bpCopied', { n: 1 }));
        return;
      }
      if (hq.act === 'csv') { batchExportOne(it); return; }
      if (hq.act === 'report') {
        if (!it.analyzed) { batchMsg(rvaT('bpReportOff')); return; }
        if (hiR) {
          hiR.analyzed = it.analyzed; hiR.rule = it.rule; hiR.code = it.code;
          hiR._mv = it._mv; hiR.res = it.res ? JSON.parse(JSON.stringify(it.res)) : null;
        }
        batchLoadBoard(it);
        if (BATCH.hist) batchRenderHist();
        setTimeout(function () { try { rvaExportAnalysis(); } catch (eRPT) {} }, 120);
        return;
      }
    }
    if (it) {
      var pv = BATCH.histPendingView;
      var pvHit = !!(pv && pv.date === d.date && pv.name === d.name);
      if (pvHit) BATCH.histPendingView = null;
      it.id = 'h:' + d.date + ':' + d.name;
      it.name = bname || it.name;
      it.date = d.date;
      it._histFile = d.name;
      it._histDate = d.date;
      if (it.rule == null) it.rule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
      var hi = null;
      for (var z = 0; z < BATCH.histItems.length; z++) {
        var hz = BATCH.histItems[z];
        if (hz.date === d.date && hz.name === d.name) { hi = hz; break; }
      }
      if (hi) {
        hi.analyzed = it.analyzed;
        hi.rule = it.rule;
        hi.code = it.code;
        hi._mv = it._mv;
        hi.res = it.res ? JSON.parse(JSON.stringify(it.res)) : null;
      }
      batchReconcileLists();
      batchLoadBoard(it);
      if (BATCH.hist) batchRenderHist();
      batchMsg(rvaT('bpHistLoaded', { name: d.name }));
      if (pvHit) {
        if (pv.auto) BATCH.paused = false;
        batchStartBtn();
      }
    } else batchMsg(rvaT('bpHistBad', { name: d.name }));
  } else if (d.type === 'batchHistDeleted') {
        if (BATCH.delQuietUntil && Date.now() < BATCH.delQuietUntil) return;
    if (d.ok) {
      BATCH.histItems = BATCH.histItems.filter(function (x) { return !(x.date === d.date && x.name === d.name); });
      delete BATCH.histSel[d.date + '/' + d.name];
      if (BATCH.hist) batchRenderHist();
      batchMsg(rvaT('bpHistDeleted'));
    }
  } else if (d.type === 'batchFolderPicked') {
    if (!d.path || !BATCH.exportQueue) { BATCH.exportQueue = null; return; }
    var q2 = BATCH.exportQueue; BATCH.exportQueue = null;
    q2.forEach(function (it) {
      try { tellHost({ type: 'batchWriteToFolder', path: d.path, name: batchFileBase(it) + '.csv', data: batchExportData(it) }); } catch (e) {}
    });
    batchMsg(rvaT('bpExporting', { n: q2.length }));
  } else if (d.type === 'batchFileSaved') {
    if (d.ok) batchMsg(rvaT('bpExported', { name: (d.name || '') }));
  } else if (d.type === 'batchHistSaved') {
    if (!d.ok) batchMsg(rvaT('bpHistSaveFail', { name: (d.name || '') }));
  } else if (d.type === 'batchClip') {
    if (batchUiOn()) batchPasteText(d.text || '', !!d.auto, !!d.auto, !!(d.append || d.auto));
  } else if (d.type === 'tsvSaved') {
    if (d.ok) batchMsg(rvaT('bpCsvSaved'));
  } else if (d.type === 'sgfSaved') {
    if (d.ok !== false) {
      batchMsg(rvaT('bpSgfSaved', { name: d.name || '' }));
            if (d.mapped && !RVA_MODE && BATCH.open !== false) {
        setTimeout(function () { try { batchSyncTrainerHist(); } catch (e) {} }, 260);
      }
    } else batchMsg(rvaT('bpSgfBad'));
  }
}
/* 训练器卡片常驻时 BATCH.open 可能是 false，但「代码」框仍可用；
   剪贴板回执/全局粘贴必须按代码框是否打开判断，不能只看 BATCH.open。 */
function batchUiOn() {
  var w = rvaEl('bpCodeWrap');
  return !!(BATCH.open || BATCH.codeOpen || (w && w.classList.contains('on')));
}
function batchCodeShow(on) {
  var w = rvaEl('bpCodeWrap');
  if (!w) return;
  on = !!on;
  if (on !== BATCH.codeOpen) {
    BATCH.codeOpen = on;
    if (HOST) {
      try { tellHost({ type: on ? 'batchClipWatchOn' : 'batchClipWatchOff' }); } catch (eW) {}
    }
  }
  w.classList.toggle('on', on);
  var b = rvaEl('bpCodeBtn');
  if (b) b.textContent = on ? rvaT('bpCodeClose') : rvaT('bpCode');
  var l = rvaEl('bpCodeLoad');
  if (l) l.style.display = on ? '' : 'none';
  if (on) {
    var c = rvaEl('bpCodeIn');
    if (c) {
      var blk = c.lastElementChild;
      if (!blk) { blk = batchNewBlock(''); c.appendChild(blk); }
      batchFocusBlock(blk);
    }
  }
}
function batchReadClipboard(appendOnly) {
      if (HOST) {
    try { tellHost({ type: 'batchClipRead', append: !!appendOnly }); return; } catch (e0) {}
  }
  if (navigator.clipboard && navigator.clipboard.readText) {
    navigator.clipboard.readText().then(function (t) {
      batchInsertCodeText(t, false, false, !!appendOnly);
    }).catch(function () { batchMsg(rvaT('bpClipFail')); });
  } else batchMsg(rvaT('bpClipNo'));
}
function batchCodeNewAfter(cb, noFocus) {
  var codeIn = rvaEl('bpCodeIn');
  if (!codeIn) return null;
  var nb = batchNewBlock('');
  if (cb && cb.nextSibling) codeIn.insertBefore(nb, cb.nextSibling);
  else codeIn.appendChild(nb);
  if (!noFocus) batchFocusBlock(nb);
  return nb;
}
function batchSanitizeCode(raw, keepPartial) {
      // 参考 banbu-gomoku 的宽容口径：中文输入法复制出来的常是全角代码。
      // 先去 BOM / 全角字母数字 / 不间断空格，再做本项目的 a-o + 1..15 清洗。
      var s = String(raw == null ? '' : raw)
    .replace(/\uFEFF/g, '')
    .replace(/[\uFF01-\uFF5E]/g, function (c) { return String.fromCharCode(c.charCodeAt(0) - 0xFEE0); })
    .replace(/[\u3000\u00A0]/g, ' ')
    .toLowerCase();
  var out = '', seen = {}, i = 0;
  while (i < s.length) {
    var ch = s.charAt(i);
    if (ch < 'a' || ch > 'o') { i++; continue; }
    var j = i + 1, digits = '';
    while (j < s.length) {
      var d = s.charAt(j);
      if (d < '0' || d > '9') break;
      digits += d; j++;
    }
    if (!digits) {
            if (keepPartial && j === s.length) out += ch;
      i = j; continue;
    }
    var val = parseInt(digits, 10);
    var valid = digits.length <= 2 && digits.charAt(0) !== '0' && val >= 1 && val <= 15;
    if (!valid) { i = j; continue; }
    var key = (ch.charCodeAt(0) - 97) + ',' + (15 - val);
    if (seen[key]) break;
    seen[key] = 1;
    out += ch + String(val);
    i = j;
  }
  return out;
}
function batchInsertCodeText(txt, quiet, noFocus, appendOnly) {
  var codeIn = rvaEl('bpCodeIn');
  if (!codeIn) return;
  var parts = String(txt || '').split(/\s+/).filter(Boolean);
  parts = parts.map(function (p) { return batchSanitizeCode(p, false); }).filter(Boolean);
  if (!parts.length) { if (!quiet) batchMsg(rvaT('bpCodeBad')); return; }
  BATCH.lastClipText = String(txt || '');
  BATCH.lastClipAt = Date.now();
  var cb = null;
  try {
    var sel = window.getSelection();
    var node = sel && sel.anchorNode;
    var el = node ? (node.nodeType === 1 ? node : node.parentElement) : null;
    cb = (el && el.closest) ? el.closest('.bp-cb') : null;
  } catch (e0) {}
  if (!cb) {
    try {
      cb = (document.activeElement && document.activeElement.closest)
        ? document.activeElement.closest('.bp-cb') : null;
    } catch (e1) {}
  }
  if (!cb) cb = codeIn.lastElementChild;
  if (!cb) { cb = batchNewBlock(''); codeIn.appendChild(cb); }
  var ref = cb;
  // 宿主自动推送（Win+V / 剪贴板监听）不覆盖当前正在编辑的块，另起一块追加。
  if (appendOnly && cb.textContent) {
    ref = cb;
  } else {
    cb.textContent = parts.shift() || '';
  }
  parts.forEach(function (p2) {
    var nb = batchNewBlock(p2);
    if (ref.nextSibling) codeIn.insertBefore(nb, ref.nextSibling); else codeIn.appendChild(nb);
    ref = nb;
  });
    batchCodeNewAfter(ref, noFocus);
  if (!quiet) batchMsg(rvaT('bpCodeSplit', { n: parts.length + 1 }));
}
function batchPasteText(txt, quiet, noFocus, appendOnly) {
  var s = String(txt == null ? '' : txt);
  if (!s) return;
  // 只对宿主自动推送去重：显式粘贴同一串两次要真的贴两次。
  if (appendOnly && s === BATCH.lastClipText && Date.now() - BATCH.lastClipAt < 900) return;
  batchInsertCodeText(s, quiet, noFocus, appendOnly);
}
function rvaBatchInit() {
  var p = rvaEl('rvaBatchP');
  if (!p || BATCH._init) return;
  BATCH._init = true;
  window.addEventListener('pagehide', function () {
    if (BATCH.codeOpen && HOST) {
      try { tellHost({ type: 'batchClipWatchOff' }); } catch (eU) {}
    }
  });
  p.innerHTML =
    '<div class="bp-top">' +
      '<div class="bp-src">' +
        '<div class="bp-src-h">' +
                    '<button type="button" class="bp-icon bp-pen" id="bpPenBtn" title="' + rvaT('bpPen') + '">✎</button>' +
          '<span class="bp-ttl" id="bpTtl">导入</span>' +
          '<span class="bp-src-btns" id="bpNormActs">' +
            '<button type="button" class="bp-btn bp-blue" id="bpFileBtn">文件</button>' +
            '<button type="button" class="bp-btn bp-blue" id="bpCodeBtn">代码</button>' +
            '<button type="button" class="bp-btn bp-blue" id="bpCodeLoad" style="display:none">加载</button>' +
          '</span>' +
          '<button type="button" class="bp-icon bp-newgrp" id="bpNewGrp">' +
            '<svg viewBox="0 0 16 16" aria-hidden="true"><path d="M8 2.5v11M2.5 8h11"/></svg></button>' +
          '<span class="bp-src-btns" id="bpActs" hidden>' +
            '<button type="button" class="bp-btn bp-blue" id="bpSelAllH">全选</button>' +
            '<button type="button" class="bp-btn bp-blue" id="bpExpH">导出</button>' +
            '<button type="button" class="bp-btn bp-blue" id="bpDelH">删除</button>' +
          '</span>' +
          '<div class="bp-datebar" id="bpDateBar" hidden>' +
            '<div class="bp-datewrap" id="bpDateWrap">' +
              '<button type="button" class="bp-datebtn" id="bpDateBtn">' +
                '<span id="bpDateTxt">全部</span><span class="bp-caret">▾</span></button>' +
              '<div class="bp-datepop" id="bpDatePop" hidden></div>' +
            '</div>' +
          '</div>' +
        '</div>' +
      '</div>' +
      '<button type="button" class="bp-hist bp-btn bp-blue" id="bpHistBtn">历史</button>' +
    '</div>' +
    '<div class="bp-code" id="bpCodeWrap"><div class="bp-code-in" id="bpCodeIn" contenteditable="true" spellcheck="false"></div></div>' +
    '<div class="bp-list" id="bpList" tabindex="0"></div>' +
    '<div class="bp-msg" id="bpMsg"></div>' +
    '<div class="bp-foot" id="bpFoot">' +
      '<button type="button" class="bp-btn bp-blue" id="bpExpAll"></button>' +
      '<span class="bp-foot-mid">' +
        '<button type="button" class="bp-btn bp-blue" id="bpTrainerHist"></button>' +
        '<button type="button" class="bp-btn bp-blue" id="bpJsonBtn"></button>' +
      '</span>' +
      '<span class="bp-foot-r">' +
        '<button type="button" class="bp-btn bp-blue" id="bpSelAll"></button>' +
                '<span class="bp-foot-del">' +
          '<button type="button" class="bp-btn bp-blue bp-sym" id="bpDelOne">' +
            '<svg viewBox="0 0 18 18" aria-hidden="true"><path d="M1.7 1.7 5.3 5.3M5.3 1.7 1.7 5.3' +
            'M7.3 7.5h9.2v3.2H7.3z"/></svg></button>' +
          '<button type="button" class="bp-btn bp-blue bp-sym" id="bpGrpDel">' +
            '<svg viewBox="0 0 18 18" aria-hidden="true"><path d="M1.7 1.7 5.3 5.3M5.3 1.7 1.7 5.3' +
            'M7.2 2.2h9v13.6h-9zM8.7 4.5h6v1.8h-6zM8.7 11.7h6v1.8h-6z"/></svg></button>' +
          '<button type="button" class="bp-btn bp-blue bp-sym" id="bpDelAll">' +
            '<svg viewBox="0 0 18 18" aria-hidden="true"><path d="M1.7 1.7 5.3 5.3M5.3 1.7 1.7 5.3' +
            'M7.2 2.2h9v13.6h-9zM8.7 5.3h6M8.7 9h6M8.7 12.7h6"/></svg></button>' +
        '</span></span></div>' +
    '<input type="file" id="bpFileInput" multiple accept=".txt,.tsv,.csv,.json,.sgf,text/plain,text/csv,application/json" style="display:none">' +
    '<div class="bp-menu" id="bpMenu"></div>';
  var codeIn = rvaEl('bpCodeIn');
  if (codeIn) {
    codeIn.appendChild(batchNewBlock(''));
    codeIn.addEventListener('keydown', function (e) {
            if (e.key !== 'Escape') e.stopPropagation();
      var cb = e.target.closest ? e.target.closest('.bp-cb') : null;
      if ((e.ctrlKey || e.metaKey) && (e.key === 'v' || e.key === 'V')) {
        e.preventDefault();
        batchReadClipboard();
        return;
      }
      if (!cb) return;
      if (e.key === 'Enter' && !e.ctrlKey) {
        e.preventDefault();
        var c1 = batchSanitizeCode(cb.textContent, false);
        cb.textContent = c1;
        if (!c1) return;
        batchCodeNewAfter(cb);
      } else if ((e.key === 'Enter' && e.ctrlKey) || e.key === ' ') {
        e.preventDefault();
        var c2 = batchSanitizeCode(cb.textContent, false);
        cb.textContent = c2;
        if (!c2) return;
        batchCodeNewAfter(cb);
      } else if (e.key === 'Backspace' && !cb.textContent) {
        var prev = cb.previousElementSibling;
        if (prev) { e.preventDefault(); cb.remove(); batchFocusBlock(prev); }
      }
    });
    codeIn.addEventListener('paste', function (e) {
      e.stopPropagation();
      var txt = '';
      try { txt = (e.clipboardData || window.clipboardData).getData('text'); } catch (eP) {}
      e.preventDefault();
      if (!txt) return;
      batchPasteText(txt);
    });
    // 右键菜单走宿主原生剪贴板，和主界面代码框同一条通道；Win+V 历史选中的条目也走它。
    codeIn.addEventListener('contextmenu', function (ev) {
      ev.preventDefault(); ev.stopPropagation();
      if (typeof visShowMenu !== 'function') return;
      visShowMenu(ev, [
        [rvaT('bpPaste'), false, function () { batchReadClipboard(true); }],
        [rvaT('bpLoad'), false, function () { batchCodeAddAll(); }]
      ]);
    });
        document.addEventListener('paste', function (e) {
      if (!batchUiOn() || e.defaultPrevented) return;
      var w = rvaEl('bpCodeWrap');
      if (!w || !w.classList.contains('on')) return;
      var t = e.target;
      if (t && t.closest && (t.closest('#bpCodeIn') || t.closest('#bpList'))) return;
      if (t && (t.tagName === 'INPUT' || t.tagName === 'TEXTAREA' || t.isContentEditable)) return;
      var txt = '';
      try { txt = (e.clipboardData || window.clipboardData).getData('text'); } catch (eP2) {}
      if (!txt) return;
      e.preventDefault();
      batchPasteText(txt);
    });
        codeIn.addEventListener('input', function (e) {
      var cb = e.target && e.target.closest ? e.target.closest('.bp-cb') : null;
      if (!cb) return;
      var raw = cb.innerText || cb.textContent || '';
      if (/\s/.test(raw)) { batchInsertCodeText(raw); return; }
      var clean = batchSanitizeCode(raw, true);
      if (clean !== raw) {
        cb.textContent = clean;
        try {
          var rg = document.createRange();
          rg.selectNodeContents(cb);
          rg.collapse(false);
          var sel = window.getSelection();
          sel.removeAllRanges(); sel.addRange(rg);
        } catch (eCaret) {}
      }
    });
  }
  var list = rvaEl('bpList');
  if (list) {
    list.addEventListener('click', function (e) {
            var ed = e.target.closest ? e.target.closest('.bp-grp-ed') : null;
      if (ed) {
        e.preventDefault(); e.stopPropagation();
        batchPenSet(ed.getAttribute('data-pengrp'));
        return;
      }
            var tg = e.target.closest ? e.target.closest('.bp-grp-t') : null;
      if (tg) {
        e.preventDefault(); e.stopPropagation();
        var gk = tg.getAttribute('data-grp') || '';
        var gkind = tg.getAttribute('data-kind') === 'date' ? 'date' : 'file';
        var gmap = gkind === 'date' ? BATCH.dateOpen : BATCH.fileOpen;
        gmap[gk] = (gmap[gk] === 0) ? 1 : 0;
                if (BATCH.hist || gkind === 'date') batchRenderHist(); else batchRender();
        return;
      }
      if (!BATCH.hist) {
                var gbox = e.target.closest ? e.target.closest('.bp-grpbox') : null;
        if (gbox && !e.target.closest('.bp-item')) {
          e.preventDefault();
          batchGroupVisit(gbox.getAttribute('data-boxgrp'), 'grp');
          return;
        }
      }
      var el = e.target.closest('.bp-item');
      if (!el) return;
      if (e.target.closest('.bp-exp')) {
        var it0 = batchFind(el.getAttribute('data-id'));
        if (it0) batchExportOne(it0);
        return;
      }
      if (BATCH.hist) {
        var id = el.getAttribute('data-hid');
        if (e.ctrlKey || e.metaKey) BATCH.histSel[id] = !BATCH.histSel[id];
        else if (e.shiftKey && BATCH.anchor) {
          var a = batchHistIndex(BATCH.anchor), b = batchHistIndex(id);
          if (a >= 0 && b >= 0) {
            BATCH.histSel = {};
            for (var i = Math.min(a, b); i <= Math.max(a, b); i++) {
              var hi = BATCH.histItems[i]; BATCH.histSel[hi.date + '/' + hi.name] = 1;
            }
          }
        } else { BATCH.histSel = {}; BATCH.histSel[id] = 1; }
        BATCH.anchor = id; BATCH.userNav = true; batchPaintSel();
        batchHistLoadView(el.getAttribute('data-date'), el.getAttribute('data-name'));
        return;
      }
      var id2 = el.getAttribute('data-id');
      if (e.shiftKey && BATCH.anchor) {
        var ia = batchIndex(BATCH.anchor), ib = batchIndex(id2);
        if (ia >= 0 && ib >= 0) {
          BATCH.sel = {};
          for (var j = Math.min(ia, ib); j <= Math.max(ia, ib); j++) BATCH.sel[BATCH.items[j].id] = 1;
        }
      } else if (e.ctrlKey || e.metaKey) {
        BATCH.sel[id2] = !BATCH.sel[id2]; BATCH.anchor = id2;
      } else {
        BATCH.sel = {}; BATCH.sel[id2] = 1; BATCH.anchor = id2;
      }
      batchPaintSel();
      BATCH.userNav = true;
      var it = batchFind(id2);
      if (it) batchOpenItem(it);
    });
    list.addEventListener('dblclick', function (e) {
            var nmg = e.target.closest ? e.target.closest('.bp-grp-name[data-grpname]') : null;
      if (nmg && !BATCH.hist && BATCH.penOn && BATCH.penGrp === nmg.getAttribute('data-grpname')) {
        e.preventDefault();
        batchGrpRename(nmg.getAttribute('data-grpname'));
        return;
      }
      var gh = e.target.closest ? e.target.closest('.bp-grp-h') : null;
      if (gh && !e.target.closest('.bp-grp-t') && !e.target.closest('.bp-grp-ed')) {
        e.preventDefault();
        var gk = gh.querySelector('.bp-grp-t').getAttribute('data-grp');
        var gkind = gh.querySelector('.bp-grp-t').getAttribute('data-kind');
        batchGroupVisit(gk, gkind === 'date' ? 'date' : (gkind === 'grp' ? 'grp' : 'file'));
        return;
      }
      if (BATCH.hist) return;
      var nm = e.target.closest('.bp-nm');
      var el = e.target.closest('.bp-item');
      if (nm && el) { e.preventDefault(); batchRenameInline(el.getAttribute('data-id')); }
    });
    list.addEventListener('contextmenu', function (e) {
      var gh = e.target.closest ? e.target.closest('.bp-grp-h') : null;
      if (gh) {
        e.preventDefault();
        var t0 = gh.querySelector('.bp-grp-t');
        var gkind0 = t0.getAttribute('data-kind');
        batchGroupMenu(e, t0.getAttribute('data-grp'),
          gkind0 === 'date' ? 'date' : (gkind0 === 'grp' ? 'grp' : 'file'));
        return;
      }
      var el = e.target.closest('.bp-item');
      if (!el) return;
      e.preventDefault();
      if (BATCH.hist) { batchHistMenu(e, el.getAttribute('data-hid')); return; }
      batchContextMenu(e, el.getAttribute('data-id'));
    });
        list.addEventListener('dragstart', function (e) {
      var itEl = e.target && e.target.closest ? e.target.closest('.bp-item') : null;
      if (!itEl) return;
      if (BATCH.hist) batchDragStart(e, itEl.getAttribute('data-hid'), true);
      else batchDragStart(e, itEl.getAttribute('data-id'), false);
      try { if (e.dataTransfer) e.dataTransfer.setDragImage(itEl, 20, 12); } catch (eI) {}
    });
    list.addEventListener('dragover', function (e) {
      if (BATCH.dragging) {
        e.preventDefault();
        var itEl = e.target && e.target.closest ? e.target.closest('.bp-item') : null;
        [].forEach.call(list.querySelectorAll('.bp-item.dropbefore'), function (x) { x.classList.remove('dropbefore'); });
        [].forEach.call(list.querySelectorAll('.bp-grpbody.dropgrp,.bp-grpbox.dropgrp'), function (x) { x.classList.remove('dropgrp'); });
                        if (itEl) itEl.classList.add('dropbefore');
        else {
          var box0 = e.target && e.target.closest ? e.target.closest('.bp-grpbody,.bp-grpbox') : null;
          if (box0) box0.classList.add('dropgrp');
        }
        return;
      }
      e.preventDefault(); list.classList.add('drop');
    });
    list.addEventListener('dragleave', function () { list.classList.remove('drop'); });
    list.addEventListener('drop', function (e) {
      e.preventDefault(); list.classList.remove('drop');
      if (BATCH.dragging) {
        var box = e.target && e.target.closest ? e.target.closest('.bp-grpbody,.bp-grpbox') : null;
        var itEl = e.target && e.target.closest ? e.target.closest('.bp-item') : null;
        if (!BATCH.hist) {
          BATCH.dragDone = true;
          var grp = box ? box.getAttribute('data-dropgrp') : '';
                    var before = itEl ? itEl.getAttribute('data-id') : '';
          batchDragMoveTo(grp || '', before || '');
        }
        [].forEach.call(list.querySelectorAll('.dropbefore,.dropgrp'), function (x) { x.classList.remove('dropbefore'); x.classList.remove('dropgrp'); });
        return;
      }
      if (e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files.length)
        batchImportFiles(e.dataTransfer.files);
    });
    document.addEventListener('dragend', function (e) { batchDragEnd(e); });
    document.addEventListener('dragleave', function (e) {
      if (BATCH.dragging && (!e.relatedTarget || e.target === document.documentElement)) BATCH.dragOut = true;
    });
    list.addEventListener('paste', function (e) {
      if (e.clipboardData && e.clipboardData.files && e.clipboardData.files.length) {
        e.preventDefault(); batchImportFiles(e.clipboardData.files); return;
      }
      var t = (e.clipboardData || window.clipboardData).getData('text');
      if (t) { e.preventDefault(); batchAddCode(t); }
    });
    list.addEventListener('mousedown', function (e) {
      if (e.button !== 0 || BATCH.hist) return;
      if (e.target.closest('.bp-item') || e.target.closest('button')) return;
      var r = list.getBoundingClientRect(), sx = e.clientX, sy = e.clientY, box = null, moved = false;
      var baseSel = e.ctrlKey ? JSON.parse(JSON.stringify(BATCH.sel)) : {};
      function move(ev) {
        if (!moved && Math.abs(ev.clientX - sx) + Math.abs(ev.clientY - sy) < 5) return;
        moved = true;
        if (!box) { box = document.createElement('div'); box.className = 'bp-dragbox'; list.appendChild(box); }
        var x0 = Math.min(sx, ev.clientX) - r.left + list.scrollLeft,
            y0 = Math.min(sy, ev.clientY) - r.top + list.scrollTop,
            x1 = Math.max(sx, ev.clientX) - r.left + list.scrollLeft,
            y1 = Math.max(sy, ev.clientY) - r.top + list.scrollTop;
        box.style.left = x0 + 'px'; box.style.top = y0 + 'px';
        box.style.width = Math.max(1, x1 - x0) + 'px'; box.style.height = Math.max(1, y1 - y0) + 'px';
        BATCH.sel = JSON.parse(JSON.stringify(baseSel));
        [].forEach.call(list.querySelectorAll('.bp-item'), function (itEl) {
          var rr = itEl.getBoundingClientRect();
          var ix0 = rr.left - r.left + list.scrollLeft, iy0 = rr.top - r.top + list.scrollTop;
          if (ix0 < x1 && ix0 + rr.width > x0 && iy0 < y1 && iy0 + rr.height > y0)
            BATCH.sel[itEl.getAttribute('data-id')] = 1;
        });
        batchPaintSel();
      }
      function up() {
        document.removeEventListener('mousemove', move);
        if (box) box.remove();
        if (!moved) {
          if (!e.ctrlKey) { BATCH.sel = {}; batchPaintSel(); }
        }
        list.focus();
      }
      document.addEventListener('mousemove', move);
      document.addEventListener('mouseup', up, { once: true });
    });
  }
  var onId = function (id, fn) { var b = rvaEl(id); if (b) b.onclick = fn; };
  onId('bpFileBtn', function () { var f = rvaEl('bpFileInput'); if (f) f.click(); });
  onId('bpCodeBtn', function () {
    var w = rvaEl('bpCodeWrap');
    batchCodeShow(!(w && w.classList.contains('on')));
  });
  onId('bpCodeLoad', batchCodeAddAll);
  onId('bpHistBtn', function () { BATCH.trainerOnly = false; batchHistShow(!BATCH.hist); });
  onId('bpDateBtn', function (e) {
    if (e) { e.preventDefault(); e.stopPropagation(); }
    var p = rvaEl('bpDatePop');
    if (!p) return;
    if (p.hidden) { batchDatePopRender(); p.hidden = false; } else p.hidden = true;
  });
  var db = rvaEl('bpDateBtn');
  if (db) db.addEventListener('dblclick', function (e) {
    e.preventDefault(); e.stopPropagation();
    if (!BATCH.hist) return;
    BATCH.histSel = {};
    batchHistFiltered().forEach(function (it) { BATCH.histSel[it.date + '/' + it.name] = 1; });
    batchPaintSel();
  });
  var dp = rvaEl('bpDatePop');
  if (dp) dp.onclick = function (e) {
    var b = e.target && e.target.closest ? e.target.closest('.bp-dopt') : null;
    if (!b) return;
    e.stopPropagation();       var sv = b.getAttribute('data-sv');
    if (sv) {
      BATCH.srcFilter = sv;
      BATCH.histSel = {};
      batchDatePopRender();
      batchRenderHist();
      return;
    }
    batchDatePick(b.getAttribute('data-dv'));
  };
  document.addEventListener('click', function (e) {
    var w = rvaEl('bpDateWrap');
    if (w && e.target && !w.contains(e.target)) batchDateClose();
  });
  document.addEventListener('keydown', function (e) { if (e.key === 'Escape') batchDateClose(); });
  onId('bpSelAllH', batchSelectAll);
  onId('bpExpH', batchHistExportSel);
  onId('bpDelH', batchHistDeleteSel);
  onId('bpSelAll', batchSelectAll);
  onId('bpExpAll', function () {
    var arr = BATCH.items.filter(function (it) { return it.analyzed; });
    if (!arr.length) { batchMsg(rvaT('bpNoAnalyzed')); return; }
    batchExportMany(arr);
  });
  onId('bpJsonBtn', function () {
    if (BATCH.hist) batchExportJson(batchHistSelItems(), rvaT('bpHistory'));
    else batchExportJson(batchSelItems(), S.lang === 'en' ? 'Gomoku puzzles' : '五子棋题库');
  });
    onId('bpPenBtn', batchPenToggleTop);
  onId('bpNewGrp', batchGroupNew);
  onId('bpGrpDel', batchGroupDeleteCur);
  onId('bpDelOne', batchDeleteOneCur);
  onId('bpDelAll', batchDeleteAll);
  onId('bpIndep', function () { rvaIndepToggle(); });
  onId('bpTrainerHist', function () {
        BATCH.trainerOnly = !BATCH.trainerOnly;
    var tb = rvaEl('bpTrainerHist');
    if (tb) tb.classList.toggle('on', !!BATCH.trainerOnly);
    if (BATCH.hist) batchRenderHist(); else batchRender();
  });
  var fi = rvaEl('bpFileInput');
  if (fi) fi.onchange = function () { batchImportFiles(fi.files); fi.value = ''; };
  var startB = rvaEl('rvaBatchStart');
  if (startB) startB.onclick = batchToggleRun;
  var openB = rvaEl('rvaBatchBtn');
  if (openB) openB.onclick = function () { batchToggle(); };
  document.addEventListener('click', function (e) {
    var m = rvaEl('bpMenu');
    if (m && m.classList.contains('on') && !m.contains(e.target)) m.classList.remove('on');
  });
  document.addEventListener('keydown', function (e) {
        var p = rvaEl('rvaBatchP');
    var vis = !!(p && p.offsetParent !== null);
    if (!BATCH.open && !vis) return;
    var t = e.target, tag = (t && t.tagName || '').toLowerCase();
    if (tag === 'input' || tag === 'textarea' || (t && t.isContentEditable)) return;
            if (e.key === 'Delete') {
      e.preventDefault();
      if (BATCH.hist) batchHistDeleteSel(); else batchDeleteSelected();
      return;
    }
    if (!BATCH.open) return;
    if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'a') { e.preventDefault(); batchSelectAll(); }
    else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'c') { e.preventDefault(); batchCopySelected(); }
  });
  try {
    window.chrome.webview.addEventListener('message', function (ev) {
      var d = ev.data;
      if (typeof d === 'string') { try { d = JSON.parse(d); } catch (e) { return; } }
      batchOnHost(d);
    });
  } catch (e) {}
  batchLoadPref();
  batchApplyLang();
}
