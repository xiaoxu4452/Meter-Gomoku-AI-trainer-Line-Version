// ---- recognition panel (?vis=1): image drawer, crop, read, manual edit ----
function visAddImage(dataUrl, select) {
  if (!dataUrl || String(dataUrl).indexOf('data:image') !== 0) return false;
  visMakeRoom();
  VIS.list.push({ t: 'img', d: String(dataUrl) });
  if (select) VIS.idx = VIS.list.length - 1;
  visPersist();
  visRefreshView();
  return true;
}

function visAddCode(txt, select) {
  var code = String(txt || '').trim();
  var mv = parseCode(code);
  if (!mv.length) { visMsg(T('visCodeBad')); return false; }
  visMakeRoom();

  var cur = VIS.list[VIS.idx];
  if (cur && cur.t === 'code' && select === 'replace') {
    cur.code = code; cur.moves = mv;
  } else {
    VIS.list.push({ t: 'code', code: code, moves: mv });
    VIS.idx = VIS.list.length - 1;
  }
  visRefreshView();
  visShowMoves(mv);
  visMsg('');
  return true;
}

var CROP = { open: false, img: null, sel: null, drag: null, scale: 1, cssW: 1, cssH: 1, dpr: 1 };

function cropOpen() {
  var it = VIS.list[VIS.idx];
  if (!it || it.t !== 'img') { visMsg(T('visCropNone')); return; }
  var im = new Image();
  im.onload = function () {
    if (!im.naturalWidth || !im.naturalHeight) { visMsg(T('visCropFail')); return; }
    CROP.img = im; CROP.sel = null; CROP.drag = null;

    var maxW = Math.max(240, window.innerWidth * 0.9);
    var maxH = Math.max(200, window.innerHeight * 0.84);
    CROP.scale = Math.min(maxW / im.naturalWidth, maxH / im.naturalHeight, 1);
    CROP.dpr = Math.max(1, window.devicePixelRatio || 1);
    CROP.cssW = Math.max(1, Math.round(im.naturalWidth * CROP.scale));
    CROP.cssH = Math.max(1, Math.round(im.naturalHeight * CROP.scale));
    var cv = els.cropCanvas;
    cv.width = Math.max(1, Math.round(CROP.cssW * CROP.dpr));
    cv.height = Math.max(1, Math.round(CROP.cssH * CROP.dpr));
    cv.style.width = CROP.cssW + 'px';
    cv.style.height = CROP.cssH + 'px';
    CROP.open = true;
    els.visCrop.hidden = false;
    cropDraw(); cropSizeText();
  };
  im.onerror = function () { visMsg(T('visCropFail')); };
  im.src = it.d;
}

function cropDraw() {
  var cv = els.cropCanvas, ctx = cv.getContext('2d');
  var W = CROP.cssW, H = CROP.cssH;
  ctx.setTransform(CROP.dpr, 0, 0, CROP.dpr, 0, 0);
  ctx.clearRect(0, 0, W, H);
  if (CROP.img) ctx.drawImage(CROP.img, 0, 0, W, H);
  var s = CROP.sel;
  if (!s || s.w < 1 || s.h < 1) return;
  ctx.save();
  ctx.fillStyle = 'rgba(0,0,0,.45)';
  ctx.beginPath();
  ctx.rect(0, 0, W, H);
  ctx.rect(s.x, s.y, s.w, s.h);
  ctx.fill('evenodd');
  ctx.strokeStyle = 'rgba(90,190,255,.98)';
  ctx.lineWidth = 1.5;
  ctx.strokeRect(s.x + .5, s.y + .5, s.w - 1, s.h - 1);
  ctx.strokeStyle = 'rgba(90,190,255,.42)';
  ctx.lineWidth = 1;
  ctx.beginPath();
  for (var k = 1; k <= 2; k++) {
    ctx.moveTo(s.x + s.w * k / 3, s.y); ctx.lineTo(s.x + s.w * k / 3, s.y + s.h);
    ctx.moveTo(s.x, s.y + s.h * k / 3); ctx.lineTo(s.x + s.w, s.y + s.h * k / 3);
  }
  ctx.stroke();
  ctx.fillStyle = 'rgba(90,190,255,.98)';
  var hs = 3.5;
  [[s.x, s.y], [s.x + s.w, s.y], [s.x, s.y + s.h], [s.x + s.w, s.y + s.h]].forEach(function (p) {
    ctx.fillRect(p[0] - hs, p[1] - hs, hs * 2, hs * 2);
  });
  ctx.restore();
}

function cropSizeText() {
  if (!els.t_visCropSize) return;
  var s = CROP.sel;
  if (!s || s.w < 1 || s.h < 1 || !CROP.img) { els.t_visCropSize.textContent = ''; return; }
  els.t_visCropSize.textContent = Math.round(s.w / CROP.scale) + ' × ' + Math.round(s.h / CROP.scale);
}

function cropClose() {
  CROP.open = false; CROP.drag = null;
  if (els.visCrop) els.visCrop.hidden = true;
}
function cropReset() { CROP.sel = null; cropDraw(); cropSizeText(); }

function cropNorm(a, b) {
  var x1 = Math.max(0, Math.min(CROP.cssW, Math.min(a.x, b.x)));
  var y1 = Math.max(0, Math.min(CROP.cssH, Math.min(a.y, b.y)));
  var x2 = Math.max(0, Math.min(CROP.cssW, Math.max(a.x, b.x)));
  var y2 = Math.max(0, Math.min(CROP.cssH, Math.max(a.y, b.y)));
  return { x: x1, y: y1, w: x2 - x1, h: y2 - y1 };
}
function cropPos(ev) {
  var r = els.cropCanvas.getBoundingClientRect();
  return { x: ev.clientX - r.left, y: ev.clientY - r.top };
}

function cropApply() {
  var s = CROP.sel, im = CROP.img;
  if (!s || !im) { visMsg(T('visCropSmall')); return; }
  var sw = Math.round(s.w / CROP.scale), sh = Math.round(s.h / CROP.scale);
  if (sw < 8 || sh < 8) { visMsg(T('visCropSmall')); return; }
  var sx = Math.max(0, Math.round(s.x / CROP.scale)), sy = Math.max(0, Math.round(s.y / CROP.scale));
  sw = Math.max(1, Math.min(sw, im.naturalWidth - sx));
  sh = Math.max(1, Math.min(sh, im.naturalHeight - sy));
  var cv = document.createElement('canvas');
  cv.width = sw; cv.height = sh;
  cv.getContext('2d').drawImage(im, sx, sy, sw, sh, 0, 0, sw, sh);
  var url = '';
  try { url = cv.toDataURL('image/png'); } catch (e) { url = ''; }
  if (!url || url.indexOf('data:image') !== 0) { visMsg(T('visCropFail')); return; }
  var it = VIS.list[VIS.idx];
  if (!it || it.t !== 'img') { visMsg(T('visCropNone')); return; }
  it.d = url;
  VIS.result = null;
  visPersist();
  visRefreshView();
  cropClose();
  visMsg(T('visCropDone').replace('{w}', String(sw)).replace('{h}', String(sh)));
}

function wireCrop() {
  if (!els.cropCanvas) return;
  els.cropCanvas.addEventListener('mousedown', function (ev) {
    if (ev.button !== 0) return;
    ev.preventDefault();
    CROP.drag = cropPos(ev);
    CROP.sel = { x: CROP.drag.x, y: CROP.drag.y, w: 0, h: 0 };
    cropDraw(); cropSizeText();
  });
  window.addEventListener('mousemove', function (ev) {
    if (!CROP.open || !CROP.drag) return;
    CROP.sel = cropNorm(CROP.drag, cropPos(ev));
    cropDraw(); cropSizeText();
  });
  window.addEventListener('mouseup', function () {
    if (!CROP.drag) return;
    CROP.drag = null;
    if (CROP.sel && (CROP.sel.w < 3 || CROP.sel.h < 3)) { CROP.sel = null; cropDraw(); cropSizeText(); }
  });
  document.addEventListener('keydown', function (ev) {
    if (CROP.open && ev.key === 'Escape') { ev.preventDefault(); cropClose(); }
  });
  if (els.btn_crop_reset) els.btn_crop_reset.onclick = cropReset;
  if (els.btn_crop_cancel) els.btn_crop_cancel.onclick = cropClose;
  if (els.btn_crop_ok) els.btn_crop_ok.onclick = cropApply;
  if (els.visCrop) els.visCrop.addEventListener('mousedown', function (ev) {
    if (ev.target === els.visCrop) cropClose();
  });
}

function visRemoveCurrent() { visRemoveAt(VIS.idx); }

function visRemoveAt(i) {
  if (i < 0 || i >= VIS.list.length) return;
  VIS.list.splice(i, 1);
  if (VIS.idx >= VIS.list.length) VIS.idx = Math.max(0, VIS.list.length - 1);
  VIS.anchor = -1;
  if (VIS.sel) VIS.sel.clear();
  VIS.result = null;
  visMsg('');
  visPersist();
  if (!VIS.list.length) {
    visRefreshView();
    G.board = newBoard(); G.moves = []; paint();
    if (els.visInput) els.visInput.focus();
    return;
  }
  visRefreshView();
  var it = VIS.list[VIS.idx];
  if (it.t === 'code') visShowMoves(it.moves);
}

function visRemoveSelected() {
  var sel = VIS.sel && VIS.sel.size ? Array.from(VIS.sel) : [];
  if (!sel.length) { visMsg(T('visNoSel')); return; }
  var n = sel.length;
  sel.sort(function (a, b) { return b - a; }).forEach(function (i) {
    if (i >= 0 && i < VIS.list.length) VIS.list.splice(i, 1);
  });
  VIS.sel = null; VIS.anchor = -1;
  if (VIS.idx >= VIS.list.length) VIS.idx = Math.max(0, VIS.list.length - 1);
  VIS.result = null;
  visMsg(T('visDelDone').replace('{n}', String(n)));
  visPersist();
  if (!VIS.list.length) {
    visRefreshView();
    G.board = newBoard(); G.moves = []; paint();
    return;
  }
  visRefreshView();
  var it = VIS.list[VIS.idx];
  if (it && it.t === 'code') visShowMoves(it.moves);
}

function visImageExt(d) {
  var m = /^data:image\/([a-z0-9.+-]+)/i.exec(String(d || ''));
  var e = m ? m[1].toLowerCase() : 'png';
  if (e === 'jpeg' || e === 'jpg') e = 'jpg';
  else if (e === 'svg+xml') e = 'svg';
  else if (e.indexOf('+') >= 0) e = 'png';
  return e;
}

function visOpenImage(i) {
  var it = VIS.list[i];
  if (!it || it.t !== 'img' || !it.d) return false;
  var ext = visImageExt(it.d);
  if (HOST) {
    tellHost({ type: 'openImage', idx: i + 1, ext: ext, data: it.d });
    return true;
  }
  try {
    var a = document.createElement('a');
    a.href = it.d;
    a.download = 'gomoku-vision-' + (i + 1) + '.' + ext;
    document.body.appendChild(a);
    a.click();
    document.body.removeChild(a);
  } catch (e) { return false; }
  return true;
}

function visCopyImage(idx) {
  var it = (typeof idx === 'number' && VIS.list[idx]) ? VIS.list[idx] : null;
  if (!it && VIS.sel && VIS.sel.size) {
    var first = Array.from(VIS.sel).sort(function (a, b) { return a - b; })[0];
    it = VIS.list[first] || null;
  }
  if (!it) it = VIS.list[VIS.idx];
  if (!it || it.t !== 'img') { visMsg(T('visCopyFail')); return; }
  var im = new Image();
  im.onload = function () {
    try {
      var cv = document.createElement('canvas');
      cv.width = im.naturalWidth; cv.height = im.naturalHeight;
      cv.getContext('2d').drawImage(im, 0, 0);
      cv.toBlob(function (blob) {
        if (!blob) { visMsg(T('visCopyFail')); return; }
        try {
          navigator.clipboard.write([new ClipboardItem({ 'image/png': blob })])
            .then(function () { visMsg(T('visCopied')); })
            .catch(function () { visMsg(T('visCopyFail')); });
        } catch (e) { visMsg(T('visCopyFail')); }
      }, 'image/png');
    } catch (e) { visMsg(T('visCopyFail')); }
  };
  im.src = it.d;
}

function visRenderDrawer() {
  if (!els.vdList || !els.visDrawer || els.visDrawer.hidden) return;
  els.vdList.textContent = '';
  var sel = VIS.sel || new Set();
  var selMode = !!(els.btn_vd_sel && els.btn_vd_sel.classList.contains('accent'));
  VIS.list.forEach(function (it, i) {
    var d = document.createElement('button');
    d.type = 'button';
    d.setAttribute('data-idx', String(i));
    d.className = 'vd-item' + (i === VIS.idx ? ' sel' : '') + (sel.has(i) ? ' chk' : '');
    if (it.t === 'img') {
      var im = document.createElement('img');
      im.src = it.d; im.alt = '';
      d.appendChild(im);
    } else {
      var c = document.createElement('span');
      c.className = 'vd-code';
      c.textContent = it.code;
      d.appendChild(c);
    }
    var n = document.createElement('span');
    n.className = 'idx';
    n.textContent = String(i + 1);
    d.appendChild(n);
    var chk = document.createElement('span');
    chk.className = 'vd-chk';
    chk.textContent = '✓';
    d.appendChild(chk);
    var del = document.createElement('span');
    del.className = 'vd-del';
    del.textContent = '✕';
    del.title = T('visDelTitle');
    del.onclick = function (ev) { ev.stopPropagation(); visRemoveAt(i); };
    d.appendChild(del);
    d.onclick = function (ev) { visItemClick(ev, i); };

    d.ondblclick = function (ev) { ev.preventDefault(); ev.stopPropagation(); visOpenImage(i); };
    if (it.t === 'img') d.title = T('visOpenTip');
    d.oncontextmenu = function (ev) {
      ev.preventDefault();
      ev.stopPropagation();
      visShowMenu(ev, [
        [T('visSel') + (sel.has(i) ? ' ✓' : ''), false, function () {
          var s = visSelSet();
          if (s.has(i)) s.delete(i); else { s.add(i); VIS.anchor = i; }
          visRenderDrawer();
        }],
        [T('visSelAll'), false, function () {
          var s = visSelSet();
          VIS.list.forEach(function (_, k) { s.add(k); });
          visRenderDrawer();
        }],

        [T('visOpenApp'), false, function () { visOpenImage(i); }],
        [T('visCopy'), false, function () { visCopyImage(i); }],
        [T('visDelSel'), true, function () {
          var s = visSelSet();
          s.clear(); s.add(i);
          visRemoveSelected();
        }],
      ]);
    };
    d._selMode = selMode;
    els.vdList.appendChild(d);
  });
  if (els.vdCount) els.vdCount.textContent = String(VIS.list.length);
}

function visItemClick(ev, i) {
  var sel = visSelSet();
  var selMode = !!(els.btn_vd_sel && els.btn_vd_sel.classList.contains('accent'));
  if (ev.shiftKey && VIS.anchor >= 0) {
    var lo = Math.min(VIS.anchor, i), hi = Math.max(VIS.anchor, i);
    for (var k = lo; k <= hi; k++) sel.add(k);
  } else if (ev.ctrlKey || ev.metaKey || selMode) {
    if (sel.has(i)) sel.delete(i);
    else { sel.add(i); VIS.anchor = i; }
  } else {
    if (sel.size) sel.clear();
    VIS.anchor = i;
    if (VIS.idx !== i) VIS.idx = i;
  }
  visRefreshView();
}

function visShowMenu(ev, items) {
  var m = els.ctxMenu;
  if (!m) return;
  m.innerHTML = '';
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
}

function visAddFiles(files) {
  var arr = [].slice.call(files || []);
  if (!arr.length) return;
  visMakeRoom();
  var pending = Math.min(arr.length, VIS_LIST_MAX), done = 0, firstAt = VIS.list.length;
  arr.slice(0, pending).forEach(function (f) {
    var rd = new FileReader();
    rd.onload = function () {
      visMakeRoom();
      VIS.list.push({ t: 'img', d: String(rd.result || '') });
      if (++done === pending) {
        VIS.idx = firstAt;
        if (VIS.idx >= VIS.list.length) VIS.idx = VIS.list.length - 1;
        visPersist();
        visRefreshView();
        visMsg('');
      }
    };
    rd.readAsDataURL(f);
  });
}

var VIS_REC_TO = 12000;
function visClearWatchdog() { if (VIS.wd) { clearTimeout(VIS.wd); VIS.wd = 0; } }
function visArmWatchdog() {
  visClearWatchdog();
  VIS.wd = setTimeout(function () {
    VIS.wd = 0;
    if (!VIS.busy) return;
    VIS.busy = false; VIS.queued = false;
    if (els.btn_vis_rec) els.btn_vis_rec.disabled = false;
    if (HOST) tellHost({ type: 'status', text: 'VIS timeout ' + VIS_REC_TO + 'ms retry=' + VIS.retry });
    var it = VIS.list[VIS.idx];
    if (it && it.t === 'img' && VIS.retry < 1) {
      VIS.retry++;
      visMsg(T('visRetry'));
      visRecognize();
    } else {
      visMsg(T('visTimeout'));
    }
  }, VIS_REC_TO);
}

function visRecognize() {
  var it = VIS.list[VIS.idx];
  if (!it) { visMsg(T('visNone')); return; }
  if (it.t === 'code') {
    visShowMoves(it.moves);
    var b = 0, w = 0;
    it.moves.forEach(function (m) { if (m[2] === 1) b++; else w++; });
    visMsg(T('visOk').replace('{b}', String(b)).replace('{w}', String(w)));
    return;
  }
  if (VIS.busy) { VIS.queued = true; return; }
  VIS.busy = true;
  VIS.seq++;
  VIS.reqSeq = VIS.seq;
  visArmWatchdog();
  if (els.btn_vis_rec) els.btn_vis_rec.disabled = true;
  visMsg(T('visWorking'));

  tellHost({ type: 'visRecognize', mode: 'image', data: it.d, seq: VIS.reqSeq,
             recog: visRcSnapshot() });
}

function visRecognizeDone() {
  var was = VIS.busy;
  VIS.busy = false;
  VIS.retry = 0;
  visClearWatchdog();
  if (els.btn_vis_rec) els.btn_vis_rec.disabled = false;
  if (was && VIS.queued) { VIS.queued = false; visAutoRecognize(); }
}

function visHandleResult(m) {
  visRecognizeDone();
  if (typeof m.seq === 'number' && m.seq !== VIS.seq) return;
  var r = m.result || {};
  if (!r.ok) { visMsg(T('visBad') + (r.err ? ' (' + r.err + ')' : '')); return; }
  var bl = r.black || [], wh = r.white || [];
  if (!bl.length && !wh.length) {
    if (VIS.result) { VIS.result = null; visShowMoves([]); }
    visMsg(T('visNoStones'));
    return;
  }
  VIS.result = { black: bl, white: wh };
  visShowResult(r);
  var msg = (r.suspect ? T('visSuspect') : '') + (r.partial ? T('visPartial') : '') +
            T('visOk').replace('{b}', String(bl.length)).replace('{w}', String(wh.length));
  var it = VIS.list[VIS.idx];
  if (it && it.t === 'img' && it.w && Math.min(it.w, it.h) < 320) {
    msg += ' ' + T('visLowRes').replace('{w}', String(it.w)).replace('{h}', String(it.h));
  }
  visMsg(msg);
  visFillGuide();

  if (visGate()) visMsg(T('visCountBad')
    .replace('{b}', String(bl.length)).replace('{w}', String(wh.length)));
  else if (VIS.vc && VIS.gateBad) visMsg(T('visVcPass')
    .replace('{b}', String(bl.length)).replace('{w}', String(wh.length)));
}

function visLoadPractice() {
  if (!VIS.result) { visMsg(T('visNone')); return; }
  if (visGate()) { visMsg(T('visCountBad')
    .replace('{b}', String(visCounts().b)).replace('{w}', String(visCounts().w))); return; }
  if (HOST) {
    tellHost({ type: 'visToTrainer', payload: { src: 'vis', black: VIS.result.black, white: VIS.result.white, vc: !!VIS.vc } });
    visMsg(T('visLoaded'));
  } else {
    try { localStorage.setItem('gbcalc.vis.pending', JSON.stringify({ black: VIS.result.black, white: VIS.result.white, vc: !!VIS.vc })); } catch (e) {}
    window.open('calc.html');
  }
}

function visCounts() {
  var b = 0, w = 0;
  for (var y = 0; y < N; y++)
    for (var x = 0; x < N; x++) {
      if (G.board[y][x] === 1) b++;
      else if (G.board[y][x] === 2) w++;
    }
  return { b: b, w: w };
}

function visSyncResult() {
  var mv = [], bl = [], wh = [];
  for (var y = 0; y < N; y++)
    for (var x = 0; x < N; x++) {
      var v = G.board[y][x];
      if (!v) continue;
      mv.push({ x: x, y: y, c: v });
      if (v === 1) bl.push({ x: x, y: y }); else wh.push({ x: x, y: y });
    }
  G.moves = mv;
  VIS.result = { black: bl, white: wh };
  visFillGuide();
  visUpdateCode();
  visGate();
}

function visEditHint(t) { visMsg(t); }

function visFillGuide() {
  if (!els.btn_ve_fillb || !els.btn_ve_fillw) return;
  var c = visCounts();

  var canB = VIS.vc ? true : (c.b <= c.w);
  var canW = VIS.vc ? true : (c.w < c.b);
  els.btn_ve_fillb.disabled = !canB;
  els.btn_ve_fillw.disabled = !canW;
  els.btn_ve_fillb.classList.toggle('accent', canB);
  els.btn_ve_fillw.classList.toggle('accent', canW);
  if (VIS.edit && !VIS.vc && !VIS.pick) {
    if (c.w < c.b) visEditHint(T('veFillGuideW').replace('{d}', String(c.b - c.w)));
    else if (c.b < c.w) visEditHint(T('veFillGuideB').replace('{d}', String(c.w - c.b)));
  }
}

function visEditExitPick() {
  VIS.pick = null; VIS.delPts = []; VIS.swapSel = null; VIS.ghosts = []; G.missRings = [];

  if (els.btn_ve_addb) els.btn_ve_addb.classList.remove('sel-b');
  if (els.btn_ve_addw) els.btn_ve_addw.classList.remove('sel-w');
  paint();
}

function visEditToggle() {
  VIS.edit = !VIS.edit;
  if (!VIS.edit) VIS.undoStack = [];
  if (!VIS.edit) { VIS.addOpen = false; if (els.btn_ve_add) els.btn_ve_add.classList.remove('add-on'); }
  if (els.visEditBar) els.visEditBar.hidden = !VIS.edit;
  if (els.btn_vis_edit) els.btn_vis_edit.classList.toggle('accent', VIS.edit);
  if (els.veAddKeys) els.veAddKeys.hidden = true;
  if (VIS.edit) {
    var c = visCounts();

    visEditHint(VIS.vc ? T('visVcEditTip')
      : T('veEditOn') + ' · ' + T('visOk').replace('{b}', String(c.b)).replace('{w}', String(c.w)));
  } else {
    visEditHint('');
    visEditExitPick();
  }
  paint();
}

function visEditSwap() {
  if (VIS.pick === 'swap') { visEditExitPick(); visEditHint(T('veEditOn')); return; }
  VIS.pick = 'swap'; VIS.swapSel = null; VIS.delPts = []; VIS.ghosts = []; G.missRings = [];
  visEditHint(T('veSwapHint'));
  paint();
}

function visEditPick(kind) {

  var c0 = visCounts();
  if (!VIS.vc) {
    if (kind === 'fillb' && c0.b > c0.w) { visEditHint(T('veFillBFull')); visFillGuide(); return; }
    if (kind === 'fillw' && c0.w >= c0.b) { visEditHint(T('veFillWFull')); visFillGuide(); return; }
  }
  VIS.pick = kind; VIS.delPts = []; VIS.swapSel = null; VIS.ghosts = []; G.missRings = [];

  if (els.btn_ve_addb) els.btn_ve_addb.classList.toggle('sel-b', kind === 'addb');
  if (els.btn_ve_addw) els.btn_ve_addw.classList.toggle('sel-w', kind === 'addw');
  visEditHint(kind === 'del' ? T(VIS.vc ? 'veDelVcHint' : 'veDelHint')
    : kind === 'fillb' ? T(VIS.vc ? 'veFillVcHint' : 'veFillBHint')
    : kind === 'fillw' ? T(VIS.vc ? 'veFillVcHint' : 'veFillWHint')
    : kind === 'addb' ? T('veAddBHint') : T('veAddWHint'));
  paint();
}

function visAddToggle() {
  VIS.addOpen = !VIS.addOpen;
  if (els.btn_ve_add) els.btn_ve_add.classList.toggle('add-on', VIS.addOpen);
  if (els.veAddKeys) els.veAddKeys.hidden = !VIS.addOpen;
  if (VIS.addOpen) visEditPick('addb');
  else if (VIS.pick === 'addb' || VIS.pick === 'addw') visEditExitPick();
}

function visSnapPush() {
  if (!VIS.edit) return;
  VIS.undoStack.push(G.board.map(function (row) { return row.slice(); }));
  if (VIS.undoStack.length > 100) VIS.undoStack.shift();
}

function visUndo() {
  if (!VIS.edit || !VIS.undoStack.length) {
    if (VIS.edit) visEditHint(T('veUndoNone'));
    return;
  }
  G.board = VIS.undoStack.pop();
  VIS.ghosts = []; VIS.delPts = []; VIS.swapSel = null; G.missRings = [];
  visSyncResult();
  var c = visCounts();
  visEditHint(T('veEdited').replace('{b}', String(c.b)).replace('{w}', String(c.w)));
  paint();
}

function visGate() {
  var c = visCounts();
  var bad = (c.w > c.b) || (c.b - c.w > 1);
  VIS.gateBad = bad;
  if (VIS.vc) bad = false;
  if (els.btn_vis_load) els.btn_vis_load.disabled = bad;
  return bad;
}

function visVcToggle() {
  VIS.vc = !VIS.vc;
  if (els.btn_vis_vc) els.btn_vis_vc.classList.toggle('accent', VIS.vc);
  visGate();
  visFillGuide();

  visMsg(T(VIS.vc ? 'visVcEditTip' : 'visVcOff'));
}

function visGhostsCommit() {
  var gs = VIS.ghosts || [];
  VIS.ghosts = [];
  if (gs.length < 2) { paint(); return; }
  visSnapPush();
  gs.forEach(function (p) { G.board[p.y][p.x] = p.c; });
  visSyncResult();
  var c = visCounts();
  visEditHint(T('veEdited').replace('{b}', String(c.b)).replace('{w}', String(c.w)));
  paint();
}

function visBoardClick(ev) {
  if (!VIS.edit || !VIS.pick) return;
  var rect = els.board.getBoundingClientRect();
  var g = geom();
  var hit = cellAt(ev.clientX - rect.left, ev.clientY - rect.top);
  var x = hit ? hit.x : -1, y = hit ? hit.y : -1;
  var inside = x >= 0 && y >= 0 && x < N && y < N;

  if (VIS.pick === 'addb' || VIS.pick === 'addw') {
    var startC = (VIS.pick === 'addb') ? 1 : 2;
    if (!inside) { visGhostsCommit(); return; }
    if (G.board[y][x]) return;
    var gs = VIS.ghosts;
    if (gs.length >= 2) {
      visGhostsCommit();
      if (!G.board[y][x]) { VIS.ghosts = [{ x: x, y: y, c: startC }]; visEditHint(T('veGhost2')); }
      paint();
      return;
    }
    if (gs.length === 1 && gs[0].x === x && gs[0].y === y) { VIS.ghosts = []; paint(); return; }
    gs.push({ x: x, y: y, c: gs.length ? (3 - startC) : startC });
    visEditHint(gs.length === 1
      ? T('veGhost1').replace('{c}', startC === 1 ? T('veGhostB') : T('veGhostW'))
      : T('veGhost2'));
    paint();
    return;
  }

  if (!inside) return;

  if (VIS.pick === 'fillb' || VIS.pick === 'fillw') {
    if (G.board[y][x]) return;
    var fc = (VIS.pick === 'fillb') ? 1 : 2;
    var fc0 = visCounts();

    if (!VIS.vc) {
      if (fc === 1 && fc0.b > fc0.w) { visEditHint(T('veFillBFull')); visFillGuide(); return; }
      if (fc === 2 && fc0.w >= fc0.b) { visEditHint(T('veFillWFull')); visFillGuide(); return; }
    }
    visSnapPush();
    G.board[y][x] = fc;
    visSyncResult();
    var fc1 = visCounts();
    visEditHint(T('veEdited').replace('{b}', String(fc1.b)).replace('{w}', String(fc1.w)));
    paint();
    return;
  }

  if (VIS.pick === 'del') {
    if (!G.board[y][x]) return;
    var col = G.board[y][x];

    if (VIS.vc) {
      visSnapPush();
      G.board[y][x] = 0;
      visSyncResult(); VIS.delPts = []; G.missRings = [];
      var cvc = visCounts();
      visEditHint(T('veDelDone').replace('{x}', '1').replace('{b}', String(cvc.b)).replace('{w}', String(cvc.w)));
      paint();
      return;
    }
    var cnt0 = visCounts();

    var singleOk = (col === 1) ? (cnt0.b === cnt0.w + 1) : (cnt0.b === cnt0.w);
    var dup = -1;
    for (var i = 0; i < VIS.delPts.length; i++)
      if (VIS.delPts[i].x === x && VIS.delPts[i].y === y) dup = i;
    if (dup >= 0) { VIS.delPts.splice(dup, 1); G.missRings = VIS.delPts.slice(); paint(); return; }
    if (VIS.delPts.length && G.board[VIS.delPts[0].y][VIS.delPts[0].x] !== col) {

      visSnapPush();
      G.board[VIS.delPts[0].y][VIS.delPts[0].x] = 0;
      G.board[y][x] = 0;
      visSyncResult(); VIS.delPts = []; G.missRings = [];
      var c = visCounts();
      visEditHint(T('veDelDone').replace('{x}', '2').replace('{b}', String(c.b)).replace('{w}', String(c.w)));
      paint();
      return;
    }
    if (singleOk) {
      visSnapPush();
      G.board[y][x] = 0;
      visSyncResult(); VIS.delPts = []; G.missRings = [];
      var c1 = visCounts();
      visEditHint(T('veDelDone').replace('{x}', '1').replace('{b}', String(c1.b)).replace('{w}', String(c1.w)));
      paint();
      return;
    }
    VIS.delPts = [{ x: x, y: y }];
    G.missRings = VIS.delPts.slice();
    visEditHint(T('veDelPair'));
    paint();
    return;
  }

  if (VIS.pick === 'swap') {
    if (!G.board[y][x]) return;
    var col2 = G.board[y][x];
    if (!VIS.swapSel) {
      VIS.swapSel = { x: x, y: y };
      visEditHint(T('veSwapNext'));
      paint();
      return;
    }
    if (VIS.swapSel.x === x && VIS.swapSel.y === y) { VIS.swapSel = null; paint(); return; }
    var s = VIS.swapSel, sc = G.board[s.y][s.x];
    if (sc === col2) { VIS.swapSel = { x: x, y: y }; paint(); return; }
    visSnapPush();
    G.board[s.y][s.x] = col2;
    G.board[y][x] = sc;
    visSyncResult();
    VIS.swapSel = null;
    var c3 = visCounts();
    visEditHint(T('veSwapDone').replace('{b}', String(c3.b)).replace('{w}', String(c3.w)));
    paint();
    return;
  }
}

function visBoardCtx(ev) {
  if (!VIS.edit) return;
  ev.preventDefault();
  ev.stopPropagation();
  visShowMenu(ev, [
    [T('veSwap'), false, visEditSwap],
    [T('veDel'), false, function () { visEditPick('del'); }],
    [T('veFillB'), false, function () { visEditPick('fillb'); }],
    [T('veFillW'), false, function () { visEditPick('fillw'); }],
    [T('veAdd'), false, function () {
      VIS.addOpen = true;
      if (els.btn_ve_add) els.btn_ve_add.classList.add('add-on');
      if (els.veAddKeys) els.veAddKeys.hidden = false;
      visEditHint(T('veAddBHint') + ' / ' + T('veAddWHint'));
    }],
    [T('veUndo'), false, visUndo],
  ]);
}

function bootVis() {
  try {
    var st = JSON.parse(localStorage.getItem('gbcalc.settings.v1') || '{}');
    if (st && (st.theme === 'light' || st.theme === 'dark' || st.theme === 'custom')) S.theme = st.theme;
    if (st && (st.customBase === 'light' || st.customBase === 'dark')) S.customBase = st.customBase;
    if (st && st.lang) S.lang = (st.lang === 'en') ? 'en' : 'zh';
    if (st && st.boardColor) S.boardColor = st.boardColor;
    if (st && st.pageBgColor) S.pageBgColor = st.pageBgColor;
    if (st && st.customColors) S.customColors = st.customColors;
    if (st && st.cssVars) { S.cssVars = st.cssVars; applyColorVars(st.cssVars); }
    if (st && st.uiFont) S.uiFont = st.uiFont;
  } catch (e) {}
  applyFontVars();
  try { applyColors(); } catch (eVS) {}
  document.body.setAttribute('data-theme', themeKey());
  document.body.classList.add('vis');
  document.title = T('visTitle');
  grab();
  if (!G.board) G.board = newBoard();
  els.visPane.hidden = false;
  els.btn_vis_upload.onclick = function () { els.file_vis.click(); };
  els.file_vis.onchange = function () {
    visAddFiles(els.file_vis.files);
    els.file_vis.value = '';
  };
  els.btn_vis_shot.onclick = visTakeShot;

  if (els.btn_vis_crop) els.btn_vis_crop.onclick = cropOpen;
  wireCrop();
  els.btn_vis_prev.onclick = function () { if (VIS.idx > 0) { VIS.idx--; visRefreshView(); } };
  els.btn_vis_next.onclick = function () { if (VIS.idx < VIS.list.length - 1) { VIS.idx++; visRefreshView(); } };

  if (els.visImg) {
    els.visImg.ondblclick = function () { visOpenImage(VIS.idx); };
    els.visImg.title = T('visOpenTip');
  }
  els.btn_vis_rec.onclick = visRecognize;
  if (els.btn_vis_rc) els.btn_vis_rc.onclick = visRcToggle;
  els.btn_vis_load.onclick = visLoadPractice;
  if (els.btn_vis_vc) els.btn_vis_vc.onclick = visVcToggle;

  els.btn_vis_del.onclick = visRemoveCurrent;

  els.visPos.onclick = function () {
    if (!els.visDrawer) return;
    els.visDrawer.hidden = !els.visDrawer.hidden;
    visRenderDrawer();
  };
  if (els.btn_vd_close) els.btn_vd_close.onclick = function () {
    if (els.visDrawer) els.visDrawer.hidden = true;
  };

  if (els.btn_vd_sel) els.btn_vd_sel.onclick = function () {
    var on = els.btn_vd_sel.classList.toggle('accent');
    els.btn_vd_sel.textContent = on ? T('visSelOn') : T('visSelOff');
    visMsg(on ? T('visSelTip') : '');
  };
  if (els.btn_vd_all) els.btn_vd_all.onclick = function () {
    var sel = visSelSet();
    VIS.list.forEach(function (_, i) { sel.add(i); });
    visRenderDrawer();
    visMsg(T('visSelTip'));
  };
  if (els.btn_vd_del) els.btn_vd_del.onclick = visRemoveSelected;

  if (els.btn_vis_edit) els.btn_vis_edit.onclick = visEditToggle;
  if (els.btn_ve_swap) els.btn_ve_swap.onclick = visEditSwap;
  if (els.btn_ve_del) els.btn_ve_del.onclick = function () { visEditPick('del'); };
  if (els.btn_ve_add) els.btn_ve_add.onclick = function () { visAddToggle(); };
  if (els.btn_ve_addb) els.btn_ve_addb.onclick = function () { visEditPick('addb'); };
  if (els.btn_ve_addw) els.btn_ve_addw.onclick = function () { visEditPick('addw'); };
  if (els.btn_ve_undo) els.btn_ve_undo.onclick = function () { visUndo(); };

  document.addEventListener('keydown', function (e) {
    if (!(e.ctrlKey || e.metaKey) || String(e.key).toLowerCase() !== 'z') return;
    if (!VIS.edit) return;
    var t = e.target;
    if (t && (t.tagName === 'INPUT' || t.tagName === 'TEXTAREA')) return;
    e.preventDefault();
    visUndo();
  });

  if (els.btn_ve_fillb) els.btn_ve_fillb.onclick = function () { visEditPick('fillb'); };
  if (els.btn_ve_fillw) els.btn_ve_fillw.onclick = function () { visEditPick('fillw'); };

  if (els.btn_vis_codecopy) {
    els.btn_vis_codecopy.onclick = function () {
      var txt = els.visCode ? els.visCode.value : '';
      if (!txt) return;
      var done = function () { visMsg(T('visCodeCopied')); };
      var legacy = function () {
        try {
          els.visCode.removeAttribute('readonly');
          els.visCode.select();
          document.execCommand('copy');
          els.visCode.setAttribute('readonly', '');
          window.getSelection && window.getSelection().removeAllRanges();
        } catch (e) {}
        done();
      };
      if (navigator.clipboard && navigator.clipboard.writeText)
        navigator.clipboard.writeText(txt).then(done, legacy);
      else legacy();
    };
  }
  els.board.addEventListener('click', visBoardClick);
  els.board.addEventListener('contextmenu', visBoardCtx);

  bindBoardHover();

  document.addEventListener('click', function (e) {
    if (els.ctxMenu && !els.ctxMenu.hidden && !els.ctxMenu.contains(e.target)) closeCtx();
  });
  document.addEventListener('contextmenu', function (e) {
    if (e.defaultPrevented) return;
    var onItem = !!(e.target && e.target.closest && e.target.closest('#ctxMenu'));
    if (els.ctxMenu && !els.ctxMenu.hidden && !onItem) closeCtx();
  });

  if (els.visDrawer) els.visDrawer.addEventListener('click', function (ev) {
    var t = ev.target;
    if (t === els.visDrawer || t === els.vdList || (t && t.id === 't_vdTip')) {
      els.file_vis.click();
    }
  });
  document.addEventListener('keydown', function (ev) {
    if (ev.key === 'Escape') {
      if (els.ctxMenu && !els.ctxMenu.hidden) closeCtx();
      if (VIS.edit && VIS.pick) { visEditExitPick(); visEditHint(T('veEditOn')); return; }
      if (els.visDrawer && !els.visDrawer.hidden) { els.visDrawer.hidden = true; }
      return;
    }

    if ((ev.ctrlKey || ev.metaKey) && (ev.key === 'a' || ev.key === 'A') &&
        els.visDrawer && !els.visDrawer.hidden &&
        document.activeElement !== els.visInput) {
      ev.preventDefault();
      var sel = visSelSet();
      VIS.list.forEach(function (_, i) { sel.add(i); });
      visRenderDrawer();
    }
  });

  onLayout(function () { fitFont(); layoutBoard(); });
  bindLayoutLoop();

  els.visInput.addEventListener('paste', function (ev) {
    var items = (ev.clipboardData && ev.clipboardData.items) || [];
    var hit = null;
    for (var i = 0; i < items.length; i++) {
      if (items[i] && items[i].type && items[i].type.indexOf('image/') === 0) { hit = items[i]; break; }
    }
    if (hit) {
      ev.preventDefault();
      var f = hit.getAsFile();
      if (!f) return;
      var rd = new FileReader();
      rd.onload = function () {
        if (visAddImage(String(rd.result || ''), true)) visMsg('');
        else visMsg(T('visNone'));
      };
      rd.readAsDataURL(f);
      return;
    }
    var txt = ev.clipboardData ? ev.clipboardData.getData('text') : '';
    if (txt && txt.trim()) {
      ev.preventDefault();
      var cur = VIS.list[VIS.idx];
      visAddCode(txt, cur && cur.t === 'code' ? 'replace' : undefined);
    }
  });
  els.visInput.addEventListener('keydown', function (ev) {
    if (ev.key !== 'Enter') return;
    ev.preventDefault();
    var txt = els.visInput.value;
    if (!txt.trim()) return;
    var cur = VIS.list[VIS.idx];
    visAddCode(txt, cur && cur.t === 'code' ? 'replace' : undefined);
  });

  document.addEventListener('paste', function (ev) {
    if (document.activeElement === els.visInput) return;
    var items = (ev.clipboardData && ev.clipboardData.items) || [];
    var hit = null;
    for (var i = 0; i < items.length; i++) {
      if (items[i] && items[i].type && items[i].type.indexOf('image/') === 0) { hit = items[i]; break; }
    }
    if (!hit) return;
    ev.preventDefault();
    var f = hit.getAsFile();
    if (!f) return;
    var rd = new FileReader();
    rd.onload = function () {
      if (visAddImage(String(rd.result || ''), true)) visMsg('');
      else visMsg(T('visNone'));
    };
    rd.readAsDataURL(f);
  });

  visRestore(function () {
    visRefreshView();
    layoutBoard();
    visLayout();
    refreshUI();
  });
  visRefreshView();
  layoutBoard();
  visLayout();
  refreshUI();

  function visTakeShot() {
    visMsg(T('visShotBusy'));
    tellHost({ type: 'visShot' });
  }

  function onVisHostMsg(ev) {
    var m = ev.data; if (!m) return;
    if (m.type === 'setSync') { try { setPatchApply(m.patch || null); } catch (eSV) {} return; }
    if (m.type === 'visShotData') { visAddImage(m.data, true); visMsg(''); }
    else if (m.type === 'visShotFail') visMsg(T('visShotFail'));
    else if (m.type === 'visShotCancel') visMsg('');
    else if (m.type === 'visResult') visHandleResult(m);
    else if (m.type === 'visRecog') visRcFill(m.recog);
    else if (m.type === 'uiTheme') {
      S.theme = (m.theme === 'light') ? 'light' : 'dark';
      document.body.setAttribute('data-theme', S.theme);
      if (m.cssVars !== undefined) { S.cssVars = m.cssVars || null; applyColorVars(S.cssVars); }
      paint();
    }
  }

  if (HOST) {
    window.chrome.webview.addEventListener('message', function (ev) {
      tellHostDefer = true;
      try { onVisHostMsg(ev); } finally { tellHostDefer = false; }
    });
    window.chrome.webview.postMessage({ type: 'ready', theme: themeKey(), bg: pageBgHex(), lang: S.lang });
  }
  applyLang();
  bootDone();
}


function pageBgHex() {
  var c = getComputedStyle(document.body).backgroundColor;
  if (!c || c === 'transparent' || /rgba\(\s*0,\s*0,\s*0,\s*0\s*\)/.test(c)) {
    c = getComputedStyle(document.documentElement).backgroundColor;
  }
  var m = /rgba?\((\d+),\s*(\d+),\s*(\d+)/.exec(c || '');
  if (!m) return '';
  function h(n) { return ('0' + (+n).toString(16)).slice(-2); }
  return '#' + h(m[1]) + h(m[2]) + h(m[3]);
}

