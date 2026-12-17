// ---- board rendering: grid, stones, marks, guidance ----
var JADE_TEX = { r: -1, dpr: -1, blk: [], wht: [] };
var JADE_SLOTS = 6;
function jadeRand(seed) {
  var t = seed >>> 0;
  return function () {
    t = (t + 0x6D2B79F5) >>> 0;
    var x = t;
    x = Math.imul(x ^ (x >>> 15), x | 1);
    x ^= x + Math.imul(x ^ (x >>> 7), x | 61);
    return ((x ^ (x >>> 14)) >>> 0) / 4294967296;
  };
}
function jadeTexBuild(r, dpr, c, seed) {
  var rr = Math.max(4, r * dpr);
  var side = Math.ceil(rr * 2) + 2;
  var cv = document.createElement('canvas');
  cv.width = side; cv.height = side;
  var z = cv.getContext('2d');
  var cx = side / 2, cy = side / 2;
  z.save();
  z.beginPath(); z.arc(cx, cy, rr, 0, Math.PI * 2); z.clip();
    var g = z.createRadialGradient(cx - rr * 0.32, cy - rr * 0.38, rr * 0.04, cx, cy, rr * 1.04);
  if (c === 1) {                g.addColorStop(0.00, '#3d4643');
    g.addColorStop(0.14, '#2a312e');
    g.addColorStop(0.48, '#171c1a');
    g.addColorStop(0.84, '#0c100f');
    g.addColorStop(1.00, '#050706');
  } else {                      g.addColorStop(0.00, '#fefcf6');
    g.addColorStop(0.26, '#f8f4e7');
    g.addColorStop(0.58, '#ece5d3');
    g.addColorStop(0.84, '#d8d0b8');
    g.addColorStop(1.00, '#c0b79c');
  }
  z.fillStyle = g; z.fillRect(0, 0, side, side);

  var rnd = jadeRand(seed);
    var clouds = 2 + Math.floor(rnd() * 3);
  for (var w = 0; w < clouds; w++) {
    var wx = cx + (rnd() - 0.5) * rr * 1.3, wy = cy + (rnd() - 0.5) * rr * 1.3;
    var wr = rr * (0.22 + rnd() * 0.45);
    var cg = z.createRadialGradient(wx, wy, 0, wx, wy, wr);
    var ca = c === 1 ? (0.055 + rnd() * 0.055) : (0.100 + rnd() * 0.075);
    cg.addColorStop(0, (c === 1 ? 'rgba(206,222,212,' : 'rgba(232,224,200,') + ca.toFixed(3) + ')');
    cg.addColorStop(1, 'rgba(255,255,255,0)');
    z.fillStyle = cg; z.fillRect(0, 0, side, side);
  }
        var layers = 4 + Math.floor(rnd() * 3);
  for (var li = 0; li < layers; li++) {
    var ly = cy + (rnd() - 0.5) * rr * 1.15;
    var amp = rr * (0.02 + rnd() * 0.07) * (rnd() < 0.5 ? 1 : -1);
    var thick = rr * (0.09 + rnd() * 0.15);
    var tilt = (rnd() - 0.5) * 0.5;
    var light = rnd() < 0.55;
        var la = (c === 1)
      ? (light ? (0.020 + rnd() * 0.020) : (0.028 + rnd() * 0.024))
      : (light ? (0.070 + rnd() * 0.055) : (0.300 + rnd() * 0.100));
    z.save();
    z.filter = 'blur(' + Math.max(0.8, rr * 0.075).toFixed(2) + 'px)';
    z.beginPath();
    z.moveTo(cx - rr * 1.35, ly);
    z.bezierCurveTo(cx - rr * 0.45, ly - amp, cx + rr * 0.45, ly + amp, cx + rr * 1.35, ly + tilt * rr);
    z.lineTo(cx + rr * 1.35, ly + tilt * rr + thick);
    z.bezierCurveTo(cx + rr * 0.45, ly + amp + thick, cx - rr * 0.45, ly - amp + thick, cx - rr * 1.35, ly + thick);
    z.closePath();
    z.fillStyle = (c === 1)
      ? (light ? 'rgba(126,144,134,' + la.toFixed(3) + ')' : 'rgba(0,0,0,' + (la * 1.2).toFixed(3) + ')')
      : (light ? 'rgba(255,255,252,' + la.toFixed(3) + ')' : 'rgba(188,180,156,' + la.toFixed(3) + ')');
    z.fill();
    z.restore();
  }

  var dots = Math.round(rr * rr * 0.12);
  for (var i = 0; i < dots; i++) {
    var ang = rnd() * Math.PI * 2, rad = Math.sqrt(rnd()) * rr;
    z.fillStyle = (rnd() < 0.5)
      ? 'rgba(255,255,255,' + (0.010 + rnd() * 0.028).toFixed(3) + ')'
      : 'rgba(0,0,0,' + (0.008 + rnd() * 0.020).toFixed(3) + ')';
    z.fillRect(cx + Math.cos(ang) * rad, cy + Math.sin(ang) * rad, 1, 1);
  }
          z.save();
  z.translate(cx - rr * 0.26, cy - rr * 0.40);
  z.scale(1, 0.82);
  var bigHl = z.createRadialGradient(0, 0, 0, 0, 0, rr * 0.74);
  bigHl.addColorStop(0.00, (c === 1) ? 'rgba(255,255,255,.30)' : 'rgba(255,255,255,.92)');
  bigHl.addColorStop(0.24, (c === 1) ? 'rgba(255,255,255,.16)' : 'rgba(255,255,255,.55)');
  bigHl.addColorStop(0.55, (c === 1) ? 'rgba(255,255,255,.05)' : 'rgba(255,255,255,.16)');
  bigHl.addColorStop(1.00, 'rgba(255,255,255,0)');
  z.fillStyle = bigHl;
  z.beginPath(); z.arc(0, 0, rr * 0.74, 0, Math.PI * 2); z.fill();
  z.restore();
    var spx = cx - rr * 0.33, spy = cy - rr * 0.39;
  var sp = z.createRadialGradient(spx, spy, 0, spx, spy, rr * 0.145);
  sp.addColorStop(0.00, (c === 1) ? 'rgba(255,255,255,.26)' : 'rgba(255,255,255,.95)');
  sp.addColorStop(0.55, (c === 1) ? 'rgba(255,255,255,.06)' : 'rgba(255,255,255,.22)');
  sp.addColorStop(1.00, 'rgba(255,255,255,0)');
  z.fillStyle = sp;
  z.beginPath(); z.arc(spx, spy, rr * 0.145, 0, Math.PI * 2); z.fill();
    var fr = z.createRadialGradient(cx, cy, rr * 0.80, cx, cy, rr * 1.0);
  fr.addColorStop(0.00, 'rgba(255,255,255,0)');
  fr.addColorStop(0.55, (c === 1) ? 'rgba(190,214,206,.06)' : 'rgba(255,255,255,.22)');
  fr.addColorStop(0.92, (c === 1) ? 'rgba(206,230,222,.22)' : 'rgba(255,255,255,.60)');
  fr.addColorStop(1.00, (c === 1) ? 'rgba(206,230,222,.30)' : 'rgba(255,255,255,.72)');
  z.fillStyle = fr; z.fillRect(0, 0, side, side);
    if (c !== 1) {
    var dk = z.createRadialGradient(cx + rr * 0.20, cy + rr * 0.26, rr * 0.30, cx + rr * 0.20, cy + rr * 0.26, rr * 1.02);
    dk.addColorStop(0.00, 'rgba(150,140,116,0)');
    dk.addColorStop(0.72, 'rgba(150,140,116,.06)');
    dk.addColorStop(1.00, 'rgba(132,122,98,.16)');
    z.fillStyle = dk; z.fillRect(0, 0, side, side);
  }
    var rl = z.createRadialGradient(cx + rr * 0.06, cy + rr * 0.60, 0, cx + rr * 0.06, cy + rr * 0.60, rr * 0.62);
  rl.addColorStop(0.00, (c === 1) ? 'rgba(120,150,140,.10)' : 'rgba(255,255,255,.34)');
  rl.addColorStop(1.00, 'rgba(255,255,255,0)');
  z.fillStyle = rl; z.fillRect(0, 0, side, side);
  z.restore();
  return cv;
}
function jadeTexPair(r, dpr) {
  if (JADE_TEX.r === r && JADE_TEX.dpr === dpr && JADE_TEX.blk.length) return JADE_TEX;
  JADE_TEX = { r: r, dpr: dpr, blk: [], wht: [] };
  for (var i = 0; i < JADE_SLOTS; i++) {
    JADE_TEX.blk.push(jadeTexBuild(r, dpr, 1, (0x9E3779B9 ^ Math.imul(i + 1, 2654435761)) >>> 0));
    JADE_TEX.wht.push(jadeTexBuild(r, dpr, 2, (0x85EBCA6B ^ Math.imul(i + 1, 2246822519)) >>> 0));
  }
  return JADE_TEX;
}

var STONE_SHADOW = { r: -1, dpr: -1, cv: null };
function stoneShadowTex(r, dpr) {
  if (STONE_SHADOW.r === r && STONE_SHADOW.dpr === dpr) return STONE_SHADOW.cv;
  var rr = Math.max(4, r * dpr);
  var side = Math.ceil(rr * 2.5);
  var cv = document.createElement('canvas');
  cv.width = side; cv.height = side;
  var z = cv.getContext('2d');
  var mid = side / 2;
  var g = z.createRadialGradient(mid, mid, rr * 0.80, mid, mid, rr * 1.16);
  g.addColorStop(0, 'rgba(0,0,0,.20)');
  g.addColorStop(0.55, 'rgba(0,0,0,.085)');
  g.addColorStop(1, 'rgba(0,0,0,0)');
  z.fillStyle = g;
  z.beginPath(); z.arc(mid, mid, rr * 1.16, 0, Math.PI * 2); z.fill();
  STONE_SHADOW = { r: r, dpr: dpr, cv: cv };
  return cv;
}

function stoneDraw(ctx, px, py, r, c, lw, blkFill, blkEdge, whtFill, whtEdge) {
  if (STONE_STYLE !== 'flat') {
    var dprS = 1;
    try { dprS = ctx.getTransform().a || 1; } catch (eSS) {}
    var sh = stoneShadowTex(r, dprS);
    var shSide = sh.width / dprS;
    // 2026-10-31 (user): nudge the contact shadow to the lower-right, matching the upper-left key light
    ctx.drawImage(sh, px - shSide / 2 + r * 0.11, py - shSide / 2 + r * 0.19, shSide, shSide);
  }
  ctx.beginPath();
  ctx.arc(px, py, r, 0, Math.PI * 2);
  if (STONE_STYLE === 'jade') {
    var dpr = 1;
    try { dpr = ctx.getTransform().a || 1; } catch (eJD) {}
    var pair = jadeTexPair(r, dpr);
    var tex = (c === 1 ? pair.blk : pair.wht)[(((px | 0) * 7 + (py | 0) * 13) % JADE_SLOTS + JADE_SLOTS) % JADE_SLOTS];
    var rr = Math.max(4, r * dpr);
    var sSide = (Math.ceil(rr * 2) + 2) / dpr;       ctx.save();
    ctx.globalAlpha = 0.95;                          ctx.drawImage(tex, px - sSide / 2, py - sSide / 2, sSide, sSide);
    ctx.restore();
        ctx.beginPath();
    ctx.arc(px, py, r - lw * 0.5, 0, Math.PI * 2);
    ctx.strokeStyle = (c === 1) ? 'rgba(210,226,214,.10)' : 'rgba(96,88,68,.34)';
    ctx.lineWidth = lw;
    ctx.stroke();
    return;
  }
  if (STONE_STYLE === 'real') {
                    var gx = px - r * 0.36, gy = py - r * 0.44;
    var g = ctx.createRadialGradient(gx, gy, 0, gx, gy, r * 1.9807);
    if (c === 1) {
      g.addColorStop(0, '#726d67');
      g.addColorStop(0.28, '#4a4540');
      g.addColorStop(0.68, '#241f1b');
      g.addColorStop(1, '#080706');
    } else {
      g.addColorStop(0, '#ffffff');
      g.addColorStop(0.42, '#f8f3e7');
      g.addColorStop(0.80, '#e0d9c7');
      g.addColorStop(1, '#b8b1a0');
    }
    ctx.fillStyle = g;
    ctx.fill();
        ctx.save();
    ctx.beginPath();
    ctx.arc(px, py, Math.max(1, r - lw * 0.5), Math.PI, Math.PI * 2);
    ctx.closePath();
    ctx.clip();
    var hg = ctx.createLinearGradient(px, py - r, px, py - r * 0.72);
    hg.addColorStop(0, (c === 1) ? 'rgba(255,255,255,.16)' : 'rgba(255,255,255,.55)');
    hg.addColorStop(1, 'rgba(255,255,255,0)');
    ctx.fillStyle = hg;
    ctx.fillRect(px - r, py - r, r * 2, r * 0.3);
    ctx.restore();
    ctx.beginPath();
    ctx.arc(px, py, r, 0, Math.PI * 2);
    ctx.strokeStyle = (c === 1) ? 'rgba(255,255,255,.16)' : 'rgba(120,112,98,.55)';
    ctx.lineWidth = lw;
    ctx.stroke();
    return;
  }
  ctx.fillStyle = (c === 1) ? blkFill : whtFill;
  ctx.fill();
  ctx.strokeStyle = (c === 1) ? blkEdge : whtEdge;
  ctx.lineWidth = lw;
  ctx.stroke();
}
function fitStoneNum(ctx, txt, px, r, weight) {
  var fpx = Math.max(1, +px || 1);
  ctx.font = numFontStr(fpx, weight);
  var maxW = Math.max(6, r * 1.62);
  var tw = ctx.measureText(txt).width;
  if (tw > maxW && tw > 0) {
    fpx = Math.max(6, fpx * (maxW / tw));
    ctx.font = numFontStr(fpx, weight);
  }
  return fpx;
}


/* gen = 棋谱库会话号：每次选择/清除库都递增。宿主查询回包会带回 gen，
   旧会话的 marks 即使晚到也不会盖到新库上（切库残留的根因）。 */
var DB_BOOK = {active:false, path:'', file:'', marks:[], key:'', timer:0, seq:0, waitTimer:0,
  gen:0, rule:0, annotMode:false, writable:false, localMarks:{}, annotInp:null};
function dbCoordNow() {
  return (G.moves || []).map(function (m) {
    var x = (m && m.x != null) ? m.x : (m && m[0]);
    var py = (m && m.y != null) ? m.y : (m && m[1]);
    if (x == null || py == null) return '';
        return x + ',' + (N - 1 - py);
  }).filter(Boolean).join(' ');
}
/* 棋盘上的规则选择只决定「新建库」的规则；已打开的库必须用库自己的规则查询，
   否则规则 2 的库（如九天指南）在默认规则 0 下会一条汉字都查不到。 */
function dbUiRule() {
  return (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
}
function dbRuleNow() {
  return DB_BOOK.active ? DB_BOOK.rule : dbUiRule();
}
function dbNodeKey() {
  return dbCoordNow() + '|' + dbRuleNow();
}
/* 每一手都是独立节点：key 变了就立刻撤掉上一手的标注，再查当前节点。 */
function dbQuerySchedule() {
  if (!DB_BOOK.active || typeof tellHost !== 'function') return;
  var key = dbNodeKey();
  if (key === DB_BOOK.key) return;
  DB_BOOK.key = key;
  DB_BOOK.marks = [];
  if (DB_BOOK.timer) clearTimeout(DB_BOOK.timer);
  DB_BOOK.timer = setTimeout(function () {
    DB_BOOK.timer = 0;
    try {
      tellHost({engine:1, op:'db', id:(Date.now() & 0x7fffffff),
                q:{action:'query', coord:dbCoordNow(), rule:DB_BOOK.rule, gen:DB_BOOK.gen}});
    } catch (e) {}
  }, 70);
}
function dbBookTag(file) {
  var el = els.dbNameTag || document.getElementById('dbNameTag');
  if (!el) return;
  DB_BOOK.file = String(file || '');
  if (DB_BOOK.file) {
    el.textContent = '(' + DB_BOOK.file + ')';
    el.hidden = false;
  } else {
    el.textContent = ''; el.hidden = true;
  }
}
/* 只清棋盘上的库标注 / 本次手写标注，不动会话号与库名。 */
function dbMarksReset(repaint) {
  DB_BOOK.marks = []; DB_BOOK.localMarks = {}; DB_BOOK.key = '';
  if (DB_BOOK.timer) { clearTimeout(DB_BOOK.timer); DB_BOOK.timer = 0; }
  if (DB_BOOK.annotInp && DB_BOOK.annotInp.parentNode) DB_BOOK.annotInp.parentNode.removeChild(DB_BOOK.annotInp);
  DB_BOOK.annotInp = null;
  if (DB_BOOK.annotMode) {
    DB_BOOK.annotMode = false;
    try { document.body.classList.remove('annot-on'); } catch (eB) {}
  }
  try { if (typeof dbAnnotBtnSync === 'function') dbAnnotBtnSync(); } catch (eS) {}
  if (repaint) { try { paint(); } catch (eP) {} }
}
/* A confirmed database action (new/open/save/clear) invalidates the old session and clears old annotations immediately. */
function dbSessionBegin() {
  DB_BOOK.gen = (DB_BOOK.gen + 1) | 0;
  DB_BOOK.active = false; DB_BOOK.path = ''; DB_BOOK.writable = false;
  dbMarksReset(false);
  dbBookTag('');
  try { paint(); } catch (eP) {}
}
function dbBookClearUi(quiet) {
  dbSessionBegin();
  if (!quiet && typeof setStat === 'function') setStat(null, T('dbCleared'));
}

function dbDrawBoardText(ctx, pad, gap) {
  // 手数已变但新节点还没查回来：旧标注一律不画，避免串手残留。
  if (!DB_BOOK.active || DB_BOOK.key !== dbNodeKey()) return;
  var list = [], seen = {};
  if (DB_BOOK.marks && DB_BOOK.marks.length) {
    DB_BOOK.marks.forEach(function (mk) {
      if (!mk) return;
      var k = mk.x + ',' + mk.y;
      if (seen[k]) return; seen[k] = 1;
      list.push({x:mk.x, y:mk.y, t:mk.t});
    });
  }
  var lm = (DB_BOOK.localMarks && DB_BOOK.localMarks[DB_BOOK.key]) || {};
  Object.keys(lm).forEach(function (k) {
    var p = k.split(','), t = lm[k], kk = (+p[0]) + ',' + (+p[1]);
    if (p.length !== 2 || !t) return;
    if (seen[kk]) {
      for (var i = 0; i < list.length; i++)
        if (list[i].x == +p[0] && list[i].y == +p[1]) { list[i].t = t; break; }
      return;
    }
    seen[kk] = 1;
    list.push({x:+p[0], y:+p[1], t:t});
  });
  if (!list.length) return;
  ctx.save();
  ctx.textAlign = 'center'; ctx.textBaseline = 'middle'; ctx.lineJoin = 'round';
  list.forEach(function (mk) {
    if (!mk || !(mk.x >= 0) || !(mk.x < N) || !(mk.y >= 0) || !(mk.y < N)) return;
    if (G.board[mk.y] && G.board[mk.y][mk.x]) return;
    var txt = dbClipText(mk.t);
    if (!txt) return;
    // Numbers carrying % * ? + - must stay readable; Chinese labels wrap at two glyphs.
    var numeric = /^[0-9*?+\-.%]+$/.test(txt);
    var chars = Array.from(txt);
    var lines = (!numeric && chars.length > 2)
      ? chars.reduce(function (acc, c) {
          if (acc.length && acc[acc.length - 1].length < 2) acc[acc.length - 1] += c;
          else acc.push(c);
          return acc;
        }, [])
      : [txt];
    var maxW = gap * (numeric ? 0.86 : 0.72);
    var fs = Math.min(numeric ? 17 : 18, gap * (numeric ? 0.44 : 0.46));
    fs = Math.max(numeric ? 8 : 6, fs);
    ctx.font = '700 ' + fs.toFixed(1) + 'px "Segoe UI",system-ui,sans-serif';
    while (Math.max.apply(null, lines.map(function (ln) { return ctx.measureText(ln).width; })) > maxW && fs > 6) {
      fs -= 0.5; ctx.font = '700 ' + fs.toFixed(1) + 'px "Segoe UI",system-ui,sans-serif';
    }
    // Centred on the intersection: no hint dot, no offset text.
    var px = pad + mk.x * gap, py = pad + mk.y * gap;
    var ink = '#0a6f74';
    var pct = txt.match(/(\d+(?:\.\d+)?)%/);
    if (pct) {
      var pv = +pct[1];
      ink = pv >= 60 ? '#6366f1' : (pv >= 30 ? '#38bdf8' : '#bae6fd');
    }
    ctx.lineWidth = Math.max(1.6, fs * 0.22);
    ctx.strokeStyle = 'rgba(255,255,255,.96)';
    ctx.fillStyle = ink;
    lines.forEach(function (ln, i) {
      var ly = py + (i - (lines.length - 1) / 2) * fs * 1.05;
      ctx.strokeText(ln, px, ly);
      ctx.fillText(ln, px, ly);
    });
  });
  ctx.restore();
}

function dbClipText(s) {
  var arr = Array.from(String(s == null ? '' : s).replace(/[\r\n\t\b]/g, ''));
  return arr.slice(0, 5).join('');
}

function paint() {
  var cv = els.board, ctx = cv.getContext('2d');
  var g = geom(), dpr = g.dpr, size = g.size, pad = g.pad, gap = g.gap;
  ctx.setTransform(1, 0, 0, 1, 0, 0);
  ctx.clearRect(0, 0, cv.width, cv.height);
  ctx.scale(dpr, dpr);

  ctx.fillStyle = css('--board');
  ctx.fillRect(0, 0, size, size);

  // Grid: ~1.2 CSS px, snapped to whole device pixels so every line stays crisp on any DPI
  // (2x screen = 2 device px = 1 CSS px; 1x = 1 device px, still crisp and thin).
  var lwDev = Math.max(1, Math.round(1.2 * dpr));
  var even = function (v) { return Math.round(v * dpr) / dpr; };
  var odd = function (v) { return (Math.round(v * dpr) + (lwDev % 2 ? 0.5 : 0)) / dpr; };
  var x0 = even(pad), x1 = even(pad + gap * (N - 1));
  ctx.strokeStyle = css('--line');
  ctx.lineWidth = lwDev / dpr;
  ctx.beginPath();
  for (var i = 0; i < N; i++) {
    var p = odd(pad + i * gap);
    ctx.moveTo(x0, p); ctx.lineTo(x1, p);
    ctx.moveTo(p, x0); ctx.lineTo(p, x1);
  }
  ctx.stroke();

  // Board frame: the outer boundary is drawn twice as thick as the inner grid lines.
  ctx.save();
  ctx.lineWidth = (lwDev * 2) / dpr;
  ctx.strokeRect(x0, x0, x1 - x0, x1 - x0);
  ctx.restore();

  ctx.fillStyle = css('--axis');
  var coordPx = Math.max(10, Math.round(g.axis * 0.52 * dpr));
  ctx.font = '400 ' + (coordPx / dpr) + 'px "Segoe UI",system-ui,-apple-system,sans-serif';
  ctx.textAlign = 'center'; ctx.textBaseline = 'alphabetic';
  var aMid = g.axis * 0.5, aBase = even(size - aMid);
    var coordsOn = (typeof S !== 'undefined') ? (S.coordOn !== false) : true;
  if (RVA_MODE && typeof RVA !== 'undefined' && RVA.coordOn === false) coordsOn = false;
  for (i = 0; coordsOn && i < N; i++) {
    var cx = even(pad + i * gap);
    var letter = String.fromCharCode(65 + i);
    var num = String(N - i);
    var ml = ctx.measureText(letter);
    var dyL = (ml.actualBoundingBoxAscent - ml.actualBoundingBoxDescent) / 2;
    ctx.fillText(letter, cx, even(aMid) + dyL);
    ctx.fillText(letter, cx, aBase + dyL);
    var mn = ctx.measureText(num);
    var dyN = (mn.actualBoundingBoxAscent - mn.actualBoundingBoxDescent) / 2;
    ctx.fillText(num, even(aMid), even(pad + i * gap) + dyN);
    ctx.fillText(num, even(size - aMid), even(pad + i * gap) + dyN);
  }

  ctx.fillStyle = css('--star');
  [[3, 3], [11, 3], [7, 7], [3, 11], [11, 11]].forEach(function (s) {
    ctx.beginPath();
    ctx.arc(pad + s[0] * gap, pad + s[1] * gap, Math.max(1.6, gap * 0.09), 0, Math.PI * 2);
    ctx.fill();
  });

  var HEAT4 = HEAT_PAL[2];
  G.coach.forEach(function (h) {
    ctx.fillStyle = HEAT4[Math.max(0, Math.min(3, h.tier - 1))];
    var s = gap * 0.86;
    ctx.fillRect(pad + h.x * gap - s / 2, pad + h.y * gap - s / 2, s, s);
  });

  if (els.heatLegend) {
    var lgN = S.coach ? 4 : 0;
    if (lgN && els.heatLegend.getAttribute('data-colors') !== String(lgN))
      els.heatLegend.setAttribute('data-colors', String(lgN));
  }

  if (G.hover && S.previewOn !== false) {
    var hsz = gap * 0.92, hr = Math.max(2.5, gap * 0.16);
    var hx = pad + G.hover.x * gap - hsz / 2, hy = pad + G.hover.y * gap - hsz / 2;
    ctx.beginPath();
    ctx.moveTo(hx + hr, hy);
    ctx.lineTo(hx + hsz - hr, hy);
    ctx.quadraticCurveTo(hx + hsz, hy, hx + hsz, hy + hr);
    ctx.lineTo(hx + hsz, hy + hsz - hr);
    ctx.quadraticCurveTo(hx + hsz, hy + hsz, hx + hsz - hr, hy + hsz);
    ctx.lineTo(hx + hr, hy + hsz);
    ctx.quadraticCurveTo(hx, hy + hsz, hx, hy + hsz - hr);
    ctx.lineTo(hx, hy + hr);
    ctx.quadraticCurveTo(hx, hy, hx + hr, hy);
    ctx.closePath();

    var hPurple = !!(VIS && VIS.edit);

    var hForbid = (!VIS && !RV_MODE && renjuRule() && forbiddenAt(G.hover.x, G.hover.y));
    ctx.fillStyle = hPurple ? 'rgba(186,152,255,.28)'
      : (hForbid ? 'rgba(226,59,46,.26)' : 'rgba(150,168,196,.20)');
    ctx.fill();
    ctx.strokeStyle = hPurple ? 'rgba(158,120,246,.80)'
      : (hForbid ? 'rgba(226,59,46,.88)' : 'rgba(150,168,196,.66)');
    ctx.lineWidth = Math.max(1.4, gap * 0.055);
    ctx.stroke();
  }

  var r = gap * 0.47;

  if (typeof VIS !== 'undefined' && VIS.edit) {
    (VIS.ghosts || []).forEach(function (gp) {
      var px = pad + gp.x * gap, py = pad + gp.y * gap;
      ctx.save();
      ctx.globalAlpha = 0.45;
      stoneDraw(ctx, px, py, r, gp.c, Math.max(0.68, gap * 0.0195),
                css('--blk'), css('--blk-edge'), css('--wht'), css('--blk'));
      ctx.restore();
    });
    if (VIS.ghosts && VIS.ghosts.length === 2) {
      var gx = [VIS.ghosts[0].x, VIS.ghosts[1].x], gy = [VIS.ghosts[0].y, VIS.ghosts[1].y];
      var bx0 = pad + Math.min.apply(null, gx) * gap - r - gap * 0.10;
      var by0 = pad + Math.min.apply(null, gy) * gap - r - gap * 0.10;
      var bx1 = pad + Math.max.apply(null, gx) * gap + r + gap * 0.10;
      var by1 = pad + Math.max.apply(null, gy) * gap + r + gap * 0.10;
      ctx.save();
      ctx.setLineDash([Math.max(4, gap * 0.16), Math.max(3, gap * 0.10)]);
      ctx.strokeStyle = '#b58cff';
      ctx.lineWidth = Math.max(1.6, gap * 0.06);
      ctx.strokeRect(bx0, by0, bx1 - bx0, by1 - by0);
      ctx.restore();
    }
    if (VIS.swapSel) {
      ctx.save();
      ctx.strokeStyle = '#f0a63c';
      ctx.lineWidth = Math.max(2, gap * 0.08);
      ctx.beginPath();
      ctx.arc(pad + VIS.swapSel.x * gap, pad + VIS.swapSel.y * gap, r * 1.18, 0, Math.PI * 2);
      ctx.stroke();
      ctx.restore();
    }
  }

  var wl = findWinLine(G.board, ruleForRender());
  if (wl) {
    var w0 = wl.cells[0], w1 = wl.cells[wl.cells.length - 1];
    ctx.save();
    ctx.globalAlpha = 0.68;
    ctx.lineCap = 'round';
    ctx.strokeStyle = css('--winline');
    ctx.lineWidth = Math.max(2, gap * 0.07);
    ctx.beginPath();
    ctx.moveTo(pad + w0.x * gap, pad + w0.y * gap);
    ctx.lineTo(pad + w1.x * gap, pad + w1.y * gap);
    ctx.stroke();
    ctx.restore();
  }

  drawForbiddenMarks(ctx, g);

  if ((G.heat.length || G.coach.length) && S.mode !== 'place' && S.mode !== 'endgame' && aiDecorOn()) {
    ctx.textAlign = 'center'; ctx.textBaseline = 'middle';

    ctx.font = '500 ' + Math.max(8, gap * 0.26) + 'px "Segoe UI",system-ui,sans-serif';
    ctx.lineJoin = 'round';
    var drawHeatNum = function (h) {
      if (!h.ev) return;
      var px = pad + h.x * gap, py = pad + h.y * gap;
      ctx.lineWidth = Math.max(2.4, gap * 0.1);
      ctx.strokeStyle = 'rgba(255,255,255,.9)';
      ctx.strokeText(h.ev, px, py);
      ctx.fillStyle = '#241f1a';
      ctx.fillText(h.ev, px, py);
    };
    G.coach.forEach(drawHeatNum);
    G.heat.forEach(drawHeatNum);
  }

  if (G.busy && G.think.length && aiDecorOn()) {
    // Static candidate rings while the engine thinks - the same quiet treatment the review
    // window gives its analysis marks. No breathing/fading loop: it needs a repaint every
    // frame and reads as decoration rather than information.
    ctx.strokeStyle = '#7a5af8';
    ctx.lineWidth = Math.max(1.6, gap * 0.07);
    ctx.globalAlpha = 0.62;
    G.think.forEach(function (p) {
      ctx.beginPath();
      ctx.arc(pad + p.x * gap, pad + p.y * gap, gap * 0.3, 0, Math.PI * 2);
      ctx.stroke();
    });
    ctx.globalAlpha = 1;
  }

  if (openActive() && aiDecorOn() && OPEN.kind === 'tar' && OPEN.tar && OPEN.tar.called.length) {
    ctx.strokeStyle = '#00bfa5';
    ctx.lineWidth = Math.max(1.6, gap * 0.06);
    ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
    ctx.font = '600 ' + Math.max(8, gap * 0.3) + 'px "Segoe UI",system-ui,sans-serif';
    OPEN.tar.called.forEach(function (p, i) {
      var px = pad + p[0] * gap, py = pad + p[1] * gap;
      ctx.beginPath(); ctx.arc(px, py, r * 0.62, 0, Math.PI * 2); ctx.stroke();
      ctx.fillStyle = '#00bfa5';
      ctx.fillText(String(i + 1), px, py);
    });
  }

  G.missRings.forEach(function (p) {
    ctx.strokeStyle = css('--miss');
    ctx.lineWidth = Math.max(2, gap * 0.09);
    ctx.beginPath();
    ctx.arc(pad + p.x * gap, pad + p.y * gap, r * 1.25, 0, Math.PI * 2);
    ctx.stroke();
  });

  if (openActive() && aiDecorOn()) drawOpenGuide(ctx, g, r);

  var balHide = false;
  
  if (G.ana.kind === 'bal' && G.ana.marks.length) {
    var balBase = (G.ana.balBase != null) ? G.ana.balBase : 0;
    var balNew = G.moves.length - balBase;
    if (balNew < 0 || balNew >= G.ana.marks.length) balHide = true;
  } else if (G.ana.kind === 'bal1' && G.ana.marks.length) {
    var isStage2 = G.ana.marks.some(function (mk) { return String(mk.badge) === '4'; });
    if (G.moves.length >= (isStage2 ? 5 : 3)) balHide = true;
  }
  
  if (aiDecorOn() && G.ana.defCells && G.ana.defCells.length)
    drawDefendMarks(ctx, G.ana.defCells, pad, gap);
  
  if (aiDecorOn()) {
    var lm = G.ana.marks.filter(function (m) { return m && m.live; });
    if (lm.length) drawLiveMarks(ctx, lm, pad, gap);
  }
  if (G.ana.marks.length && (aiDecorOn() || G.ana.kind === 'bal' || G.ana.kind === 'bal1') && !balHide) {

    var mrBase = Math.max(6, gap * 0.40);
    ctx.textAlign = 'center'; ctx.textBaseline = 'middle'; ctx.lineJoin = 'round';
    var taken = [];
    // One mark per balance point: drop only the ones whose own colour already sits on them,
    // the rest stay until their move is played too.
    var balDraw = G.ana.marks.filter(function (m) { return !m.live; });
    if (G.ana.kind === 'bal')
      balDraw = balDraw.filter(function (m) { return !balMarkMatched(m); });
    function hits(a, b) {
      return !(a.x2 < b.x1 || b.x2 < a.x1 || a.y2 < b.y1 || b.y2 < a.y1);
    }
    balDraw.forEach(function (mk) {
      if (mk.plain) return;
      
      if (typeof mk.tier !== 'number') mk.tier = 0;
      /* balance picks get a slightly larger ring so three lines fit inside */
      
      var mr = (mk.tier < 0) ? gap * 0.47 : mrBase;
      var px = pad + mk.x * gap, py = pad + mk.y * gap;

      var pal = (mk.tier < 0) ? ANA_BAL : ANA_PAL[Math.max(0, Math.min(ANA_PAL.length - 1, mk.tier))];
      if (mk.col) pal = { badge: mk.col, ring: 'rgba(255,255,255,.94)' };

      var mt = mk.inline ? anaInlineMetrics(ctx, mk, mr) : null;
      var multi = mt ? mt.multi : (String(mk.badge).length > 1);
      var pw = mt ? mt.pw : mr * 2, ph = mt ? mt.ph : mr * 2;
      if (!mt && multi) {

        ctx.font = '700 ' + Math.max(8, mr * 0.9) + 'px "Segoe UI",system-ui,sans-serif';
        pw = ctx.measureText(mk.badge).width + mr * 0.9;
        ph = mr * 1.6;
      }
      ctx.beginPath();
      if (multi) {
        if (ctx.roundRect) ctx.roundRect(px - pw / 2, py - ph / 2, pw, ph, ph / 2);
        else ctx.rect(px - pw / 2, py - ph / 2, pw, ph);
      } else {
        ctx.arc(px, py, mr, 0, Math.PI * 2);
      }
      if (mk.tier < 0 && mk.inline) {
        
        var isW = !!mk.col;
        ctx.fillStyle = isW ? 'rgba(86,182,240,.28)' : 'rgba(148,118,246,.28)';
        ctx.fill();
        ctx.lineWidth = Math.max(1.2, gap * 0.030);
        ctx.strokeStyle = isW ? 'rgba(44,158,224,.95)' : 'rgba(126,92,246,.95)';
        ctx.stroke();
      } else {
        ctx.fillStyle = pal.badge; ctx.fill();
        ctx.lineWidth = Math.max(1.6, gap * 0.07);
        ctx.strokeStyle = pal.ring; ctx.stroke();
      }
      taken.push({ x1: px - pw / 2 - 1, y1: py - ph / 2 - 1, x2: px + pw / 2 + 1, y2: py + ph / 2 + 1 });
    });
    balDraw.forEach(function (mk) {
      var px = pad + mk.x * gap, py = pad + mk.y * gap;
      var mr = (mk.tier < 0) ? gap * 0.47 : mrBase;
      if (mk.plain) {

        var pf = Math.max(7, gap * 0.24);
        ctx.font = '600 ' + pf + 'px "Segoe UI",system-ui,sans-serif';
        var palP = (mk.tier < 0) ? ANA_BAL : ANA_PAL[Math.max(0, Math.min(ANA_PAL.length - 1, mk.tier))];
        if (mk.col) palP = { badge: mk.col };
        ctx.lineWidth = Math.max(2, gap * 0.09);
        ctx.strokeStyle = 'rgba(255,255,255,.9)';
        ctx.strokeText(mk.label, px, py);
        ctx.fillStyle = palP.badge;
        ctx.fillText(mk.label, px, py);
        return;
      }

      if (mk.inline) {
        var mt = anaInlineMetrics(ctx, mk, mr);
        if (mk.label || mk.sub) {
          
          var palT = { badge: mk.col || ANA_BAL.badge };
          var FS_FAM = '"Segoe UI",system-ui,sans-serif';
          var wOf = function (fs, txt) {
            if (!txt) return 0;
            ctx.font = '700 ' + fs + 'px ' + FS_FAM;
            return ctx.measureText(String(txt)).width;
          };
                              var capW = mr * 1.50;
          var gapV = mr * 0.10;
          var fsTop = Math.max(9, mr * 0.82);
          var fsBot = Math.max(8, mr * 0.62);
          while (fsTop > 8 && (wOf(fsTop, mk.label) > capW ||
                (fsTop + gapV + fsBot) > mr * 1.70)) {
            fsTop -= 0.4;
            fsBot = Math.max(8, fsTop * 0.72);
          }
          while (fsBot > 6 && wOf(fsBot, mk.sub) > capW) fsBot -= 0.3;
          
          ctx.strokeStyle = 'rgba(255,255,255,.82)';
          ctx.fillStyle = '#1d2430';
          
          if (mk.label) {
            ctx.font = '700 ' + fsTop + 'px ' + FS_FAM;
            ctx.lineWidth = Math.max(1.4, fsTop * 0.20);
            var yTop = py - mr * 0.28;
            ctx.strokeText(mk.label, px, yTop); ctx.fillText(mk.label, px, yTop);
          }
          if (mk.sub) {
            ctx.font = '700 ' + fsBot + 'px ' + FS_FAM;
            ctx.lineWidth = Math.max(1.3, fsBot * 0.20);
            var yBot = py + mr * 0.37;
            ctx.strokeText(mk.sub, px, yBot); ctx.fillText(mk.sub, px, yBot);
          }
          if (mk.badge != null && mk.badge !== '') {
            
            var br = Math.max(8, mr * 0.36);
            var bd = (mr + br * 0.75) * 0.7071;
            var bx = px - bd, by = py - bd;
            ctx.beginPath(); ctx.arc(bx, by, br, 0, Math.PI * 2);
            ctx.fillStyle = palT.badge; ctx.fill();
            ctx.lineWidth = Math.max(1.2, br * 0.2);
            ctx.strokeStyle = 'rgba(255,255,255,.92)'; ctx.stroke();
            ctx.fillStyle = '#fff';
            ctx.font = '700 ' + Math.max(7, br * 1.05) + 'px "Segoe UI",system-ui,sans-serif';
            ctx.fillText(String(mk.badge), bx, by + 0.5);
          }
          return;
        }
        ctx.fillStyle = css('--ink');
        if (mk.label) {
          ctx.font = '700 ' + mt.rf + 'px "Segoe UI",system-ui,sans-serif';
          ctx.fillText(mk.badge, px, py - mt.ph * 0.19);
          ctx.font = '600 ' + mt.ef + 'px "Segoe UI",system-ui,sans-serif';
          ctx.fillText(mk.label, px, py + mt.ph * 0.24);
        } else {
          ctx.font = '700 ' + Math.max(9, mr * 0.9) + 'px "Segoe UI",system-ui,sans-serif';
          ctx.fillText(mk.badge, px, py + 0.5);
        }
        return;
      }

      ctx.font = '700 ' + Math.max(8, mr * 0.9) + 'px "Segoe UI",system-ui,sans-serif';
      ctx.fillStyle = '#ffffff';
      ctx.fillText(mk.badge, px, py + 0.5);
      if (!mk.label) return;

      var fs = Math.max(8, gap * 0.28);
      ctx.font = '600 ' + fs + 'px "Segoe UI",system-ui,sans-serif';
      var tw = ctx.measureText(mk.label).width, th = fs * 1.1;
      var off = Math.max(3, gap * 0.07);
      var cands = [
        { x: px, y: py + mr + off + th * 0.5 },
        { x: px, y: py - mr - off - th * 0.5 },
        { x: px + mr + off + tw / 2, y: py },
        { x: px - mr - off - tw / 2, y: py },
      ];
      var pick = null;
      for (var i = 0; i < cands.length && !pick; i++) {
        var c = cands[i];
        var box = { x1: c.x - tw / 2 - 1, y1: c.y - th * 0.62, x2: c.x + tw / 2 + 1, y2: c.y + th * 0.62 };
        var clash = false;
        for (var j = 0; j < taken.length; j++) if (hits(box, taken[j])) { clash = true; break; }
        if (!clash) { pick = c; taken.push(box); }
      }
      if (!pick) pick = cands[0];
      ctx.lineWidth = Math.max(2.6, gap * 0.11);
      ctx.strokeStyle = 'rgba(255,255,255,.92)';
      ctx.strokeText(mk.label, pick.x, pick.y);
      ctx.fillStyle = '#241f1a';
      ctx.fillText(mk.label, pick.x, pick.y);
    });
  }

  
  var gpv = null, psd = curColor(), ghot = -1;
  // A hovered code carries the line it was hovering (PV_HOVER.line): the analysis refresh rewrites
  // PV_RENDER every tick, and remapping the hover by coordinate used to drop the preview instantly.
  // The whole route is previewed (gomocalc foreshadows the stones that follow), otherwise hovering
  // the first code - which sits under the candidate badge - would draw a single, invisible stone.
  var hline = (PV_HOVER && PV_HOVER.line && PV_HOVER.line.length) ? PV_HOVER.line : PV_RENDER;
  if (PV_HOVER && hline.length) {
    var ghi = PV_HOVER.i | 0;
    if (ghi >= 0 && ghi < hline.length) {
      gpv = hline.slice(0);
      ghot = ghi;
      psd = (PV_HOVER.side === 1 || PV_HOVER.side === 2) ? PV_HOVER.side
           : ((PV_SIDE === 1 || PV_SIDE === 2) ? PV_SIDE : curColor());
    }
  }
  if (!gpv && PV_PREVIEW && PV_PREVIEW.moves.length) {
    gpv = PV_PREVIEW.moves;
    psd = (PV_PREVIEW.side === 1 || PV_PREVIEW.side === 2) ? PV_PREVIEW.side : curColor();
  }
  if (gpv && gpv.length && pvOverlayOn()) {
    ctx.save();
    ctx.textAlign = 'center'; ctx.textBaseline = 'middle'; ctx.lineJoin = 'round';
    ctx.font = '600 ' + Math.max(7, gap * 0.36) + 'px "Segoe UI",system-ui,sans-serif';
    gpv.forEach(function (p, i) {
      if (p[0] < 0 || p[1] < 0 || p[0] >= N || p[1] >= N) return;
      if (G.board[p[1]] && G.board[p[1]][p[0]]) return;
      var col = (i % 2 === 0) ? psd : 3 - psd;
      var hot = (i === ghot);
      var cx = pad + p[0] * gap, cy = pad + p[1] * gap;
      ctx.globalAlpha = hot ? 0.92 : ((col === 1) ? 0.40 : 0.50);
      ctx.beginPath(); ctx.arc(cx, cy, hot ? r : r * 0.9, 0, Math.PI * 2);
      ctx.fillStyle = (col === 1) ? css('--blk') : css('--wht'); ctx.fill();
      ctx.globalAlpha = 1;
      ctx.lineWidth = Math.max(1.2, gap * 0.045);
      ctx.strokeStyle = (col === 1) ? 'rgba(255,255,255,.42)' : 'rgba(70,58,35,.45)';
      ctx.stroke();
      ctx.globalAlpha = hot ? 1 : 0.80;
      ctx.fillStyle = (col === 1) ? '#f4f1e8' : '#2b261c';
      ctx.fillText(String(i + 1), cx, cy);
    });
    ctx.restore();
  }

  if (PV_HOVER && pvOverlayOn()) {
    var hx = pad + PV_HOVER.x * gap, hy = pad + PV_HOVER.y * gap;
    ctx.save();
    ctx.strokeStyle = 'rgba(122,90,248,.95)';
    ctx.lineWidth = Math.max(2, gap * 0.075);
    if (ctx.setLineDash) ctx.setLineDash([gap * 0.16, gap * 0.11]);
    ctx.beginPath(); ctx.arc(hx, hy, Math.max(9, gap * 0.44), 0, Math.PI * 2); ctx.stroke();
    if (ctx.setLineDash) ctx.setLineDash([]);
    var hb = (gpv && gpv.length) ? '' : String(PV_HOVER.seq || '');
    if (hb) {
      ctx.font = '700 ' + Math.max(8.5, gap * 0.30) + 'px "Segoe UI",system-ui,sans-serif';
      ctx.textAlign = 'center'; ctx.textBaseline = 'middle'; ctx.lineJoin = 'round';
      ctx.lineWidth = Math.max(2.4, gap * 0.10);
      ctx.strokeStyle = 'rgba(255,255,255,.95)';
      ctx.strokeText(hb, hx, hy);
      ctx.fillStyle = '#7a5af8';
      ctx.fillText(hb, hx, hy);
    }
    ctx.restore();
  }

  if (G.fwd && G.fwd.on && G.fwd.line.length && aiDecorOn()) {
    var show = fwdShowIdx();

    if (G.fwd.kind && G.fwd.vcxAt >= 0) {
      ctx.save();
      ctx.setLineDash([Math.max(3, gap * 0.16), Math.max(2.5, gap * 0.12)]);
      ctx.lineWidth = Math.max(1.4, gap * 0.05);
      ctx.strokeStyle = 'rgba(96,146,248,.85)';
      ctx.lineJoin = 'round'; ctx.lineCap = 'round';
      ctx.beginPath();
      var dashStarted = false;
      var dFrom = Math.max(G.fwd.committed + 1, G.fwd.vcxAt);
      for (var di = dFrom; di <= show && di < G.fwd.line.length; di++) {
        var dm = G.fwd.line[di];
        var dxp = pad + dm.x * gap, dyp = pad + dm.y * gap;
        if (!dashStarted) { ctx.moveTo(dxp, dyp); dashStarted = true; }
        else ctx.lineTo(dxp, dyp);
      }
      if (dashStarted) ctx.stroke();
      ctx.restore();
    }

    if (G.fwd.vcxAt >= 0 && G.fwd.vcxMarks.length) {
      for (var mi = 0; mi < G.fwd.vcxMarks.length; mi++) {
        var mk0 = G.fwd.vcxMarks[mi];
        if (mk0.i < G.fwd.vcxAt || mk0.i > show || mk0.i <= G.fwd.committed) continue;
        if (mk0.t < 4) continue;
        var mpx = pad + mk0.x * gap, mpy = pad + mk0.y * gap;
        ctx.save();
        if (mk0.t >= 5) {
          ctx.setLineDash([Math.max(4, gap * 0.30), Math.max(3, gap * 0.18)]);
          ctx.lineWidth = Math.max(1.8, gap * 0.06);
          ctx.strokeStyle = 'rgba(59,108,242,.68)';
          ctx.beginPath(); ctx.arc(mpx, mpy, r * 1.72, 0, Math.PI * 2); ctx.stroke();
          ctx.beginPath(); ctx.arc(mpx, mpy, r * 1.22, 0, Math.PI * 2); ctx.stroke();
        } else {
          ctx.setLineDash([Math.max(3.5, gap * 0.22), Math.max(2.5, gap * 0.14)]);
          ctx.lineWidth = Math.max(1.5, gap * 0.052);
          ctx.strokeStyle = 'rgba(88,164,246,.60)';
          var hw = r * 1.62;
          ctx.beginPath(); ctx.rect(mpx - hw, mpy - hw, hw * 2, hw * 2); ctx.stroke();
        }
        ctx.restore();
      }
    }
    for (var fi = 0; fi <= show && fi < G.fwd.line.length; fi++) {

      if (fi <= G.fwd.committed) continue;
      var fm = G.fwd.line[fi];
      var fx = pad + fm.x * gap, fy = pad + fm.y * gap;

      ctx.globalAlpha = (G.fwd.vcxAt >= 0 && fi >= G.fwd.vcxAt) ? 0.8 : 0.52;
      ctx.beginPath(); ctx.arc(fx, fy, r, 0, Math.PI * 2);
      ctx.fillStyle = css(fm.c === 1 ? '--blk' : '--wht'); ctx.fill();
      var gr = ctx.createLinearGradient(fx - r, fy - r, fx + r, fy + r);
      if (fm.c === 1) { gr.addColorStop(0, 'rgba(140,200,255,.95)'); gr.addColorStop(1, 'rgba(190,150,255,.95)'); }
      else { gr.addColorStop(0, 'rgba(120,220,235,.95)'); gr.addColorStop(1, 'rgba(170,190,255,.95)'); }
      ctx.globalAlpha = 0.9;
      ctx.strokeStyle = gr;
      ctx.lineWidth = Math.max(1.2, gap * 0.035);
      ctx.stroke();

      ctx.globalAlpha = 0.98;
      ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
      if (S.showNum) {

        ctx.font = '600 ' + Math.max(7, gap * 0.42) + 'px "Segoe UI",system-ui,sans-serif';
        var ng2 = ctx.createLinearGradient(fx - r, fy - r, fx + r, fy + r);
        if (fm.c === 1) { ng2.addColorStop(0, '#8ec9ff'); ng2.addColorStop(1, '#d0a8ff'); }
        else { ng2.addColorStop(0, '#17b3d4'); ng2.addColorStop(1, '#7d8fe2'); }
        ctx.fillStyle = ng2;
        ctx.fillText(String(G.fwd.base + fi + 1), fx, fy + 0.5);
      } else {
        ctx.font = '700 ' + Math.max(9, Math.round(r * 0.95)) + 'px "Segoe UI",system-ui,sans-serif';
        var ng = ctx.createLinearGradient(fx - r, fy - r, fx + r, fy + r);
        if (fm.c === 1) { ng.addColorStop(0, '#8ec9ff'); ng.addColorStop(1, '#d0a8ff'); }
        else { ng.addColorStop(0, '#4fd4ea'); ng.addColorStop(1, '#9fb2ff'); }
        ctx.fillStyle = ng;
        ctx.fillText(String(fi + 1), fx, fy + 0.5);
      }
      ctx.globalAlpha = 1;
    }
  }

  
  for (var sy = 0; sy < N; sy++) for (var sx = 0; sx < N; sx++) {
    var sc = G.board[sy][sx];
    if (!sc) continue;
    stoneDraw(ctx, pad + sx * gap, pad + sy * gap, r, sc, Math.max(0.68, gap * 0.0195),
              css('--blk'), css('--blk-edge'), css('--wht'), css('--blk'));
  }

  if (numShown() && G.moves.length) {
    ctx.textAlign = 'center'; ctx.textBaseline = 'alphabetic';
    var numPx = Math.max(8, gap * NUM_SCALE * (RVA_MODE ? 0.78 : 1));
    var numShift = RVA_MODE ? -r * 0.42 : 0;
    G.moves.forEach(function (m, i) {
      if (i === G.moves.length - 1) return;
      var sx2 = pad + m.x * gap, sy2 = pad + m.y * gap;
      var txt = String(i + 1);
      fitStoneNum(ctx, txt, numPx, r, NUM_WEIGHT);
      var numDy = numGlyphDy(ctx, txt);
      ctx.fillStyle = (m.c === 1) ? '#ffffff' : '#1a1a1a';
      ctx.fillText(txt, sx2, sy2 + numDy + numShift);
    });
  }

  if (G.moves.length) {
    var lmS = G.moves[G.moves.length - 1];
    var lxS = pad + lmS.x * gap, lyS = pad + lmS.y * gap;
    if (numShown()) {
      ctx.textAlign = 'center'; ctx.textBaseline = 'alphabetic';
      var lmTxtS = String(G.moves.length);
      fitStoneNum(ctx, lmTxtS, Math.max(10, gap * NUM_SCALE * (RVA_MODE ? 0.78 : 1)), r, Math.max(700, NUM_WEIGHT));
      var lmDyS = numGlyphDy(ctx, lmTxtS);
      ctx.fillStyle = css('--winline');
      ctx.fillText(lmTxtS, lxS, lyS + lmDyS + (RVA_MODE ? -r * 0.42 : 0));
    } else {
      ctx.fillStyle = css('--winline');
      ctx.beginPath();
      ctx.arc(lxS, lyS, Math.max(2.2, r * 0.22), 0, Math.PI * 2);
      ctx.fill();
    }
  }

  
  dbDrawBoardText(ctx, pad, gap);

  
  if (G.navMark && S.undoMark !== false) {
    var nm = G.navMark;
    ctx.strokeStyle = (nm.c === 1) ? 'rgba(160,105,255,.95)' : 'rgba(70,195,255,.95)';
    ctx.lineWidth = Math.max(0.7, gap * 0.0275);
    ctx.beginPath();
    ctx.arc(pad + nm.x * gap, pad + nm.y * gap, r * 0.98, 0, Math.PI * 2);
    ctx.stroke();
  }

  if (RVA_MODE) {
    try { drawRvaStoneLabels(ctx, pad, gap, r); } catch (eRvaLab) {}
        var hm = (RVA.hover && G.moves[RVA.hover - 1]) ? G.moves[RVA.hover - 1] : null;
    if (hm) {
      var hx = pad + hm.x * gap, hy = pad + hm.y * gap, hr = gap * 0.52;
      var hcol = (hm.c === 1) ? '#8f7bff' : '#8fdcff';
      ctx.save();
      ctx.lineCap = 'round';
      ctx.setLineDash([Math.max(3, gap * 0.11), Math.max(2.5, gap * 0.075)]);
      ctx.strokeStyle = hcol;
            ctx.lineWidth = Math.max(1.6, gap * 0.024);
      ctx.shadowColor = hcol;
      ctx.shadowBlur = Math.max(5, gap * 0.26);
      ctx.beginPath();
      ctx.arc(hx, hy, hr, 0, Math.PI * 2);
      ctx.stroke();
            ctx.shadowBlur = 0;
      ctx.lineWidth = Math.max(1.3, gap * 0.018);
      ctx.stroke();
      ctx.restore();
    }
  }

    dbQuerySchedule();
}

function aiDecorOn() { return !RV_MODE && !G.review && (!RVA_MODE || !!RVA.anaOpen) && S.anaData !== false; }
// A route code that is hovered (or clicked) always previews its line: the main board boots in
// place mode (a saved profile keeps S.mode = 'place'), which used to switch the overlay off and
// made "hover a coordinate in 分析路线" look dead.
function pvOverlayOn() {
  return aiDecorOn() && (RVA_MODE || !!PV_HOVER || !!PV_PREVIEW ||
                         (S.mode !== 'place' && S.mode !== 'endgame'));
}

// ---- analysis marks: thin ring + translucent fill, rank colour, win rate / score ----
// Rank colour ramp, interpolated over however many points are on the board:
// sky blue -> cyan green -> green -> yellow green -> kraft yellow -> orange -> orange red.
var LIVE_PAL_STOPS = [
  [0, 194, 201], [0, 206, 150], [60, 196, 92], [176, 212, 72],
  [211, 188, 98], [242, 162, 52], [232, 88, 58]
];
function liveMarkPal(rank, n) {
  var last = LIVE_PAL_STOPS.length - 1;
  var t = (n > 1) ? Math.max(0, Math.min(1, rank / (n - 1))) : 0;
  var f = t * last, i = Math.min(last - 1, Math.floor(f)), u = f - i;
  var a = LIVE_PAL_STOPS[i], b = LIVE_PAL_STOPS[i + 1];
  var r = Math.round(a[0] + (b[0] - a[0]) * u);
  var g = Math.round(a[1] + (b[1] - a[1]) * u);
  var bl = Math.round(a[2] + (b[2] - a[2]) * u);
  var fa = (0.34 - 0.23 * t).toFixed(3), ra = (0.98 - 0.50 * t).toFixed(3);
  return { fill: 'rgba(' + r + ',' + g + ',' + bl + ',' + fa + ')',
           ring: 'rgba(' + r + ',' + g + ',' + bl + ',' + ra + ')' };
}
function drawRingLabels(ctx, px, py, r, topTxt, botTxt, fsScale, fitF) {
  ctx.textAlign = 'center'; ctx.textBaseline = 'middle'; ctx.lineJoin = 'round';
  var sc = fsScale || 1;
  var fit = fitF || 2.1;
  var fsT = Math.max(10, r * 0.66 * sc);
  ctx.font = '700 ' + fsT + 'px "Segoe UI",system-ui,sans-serif';
  while (fsT > 8 && ctx.measureText(topTxt).width > r * fit) {
    fsT -= 0.4;
    ctx.font = '700 ' + fsT + 'px "Segoe UI",system-ui,sans-serif';
  }
  ctx.lineWidth = Math.max(2, fsT * 0.24); ctx.strokeStyle = 'rgba(0,0,0,.55)';
  var ty = botTxt ? py - r * 0.30 : py;
  ctx.strokeText(topTxt, px, ty);
  ctx.fillStyle = '#ffffff'; ctx.fillText(topTxt, px, ty);
  if (!botTxt) return;
  var fsB = Math.max(8.5, r * 0.52 * sc);
  ctx.font = '600 ' + fsB + 'px "Segoe UI",system-ui,sans-serif';
  while (fsB > 7.5 && ctx.measureText(botTxt).width > r * fit) {
    fsB -= 0.4;
    ctx.font = '600 ' + fsB + 'px "Segoe UI",system-ui,sans-serif';
  }
  ctx.lineWidth = Math.max(1.8, fsB * 0.24); ctx.strokeStyle = 'rgba(0,0,0,.55)';
  ctx.strokeText(botTxt, px, py + r * 0.34);
  ctx.fillStyle = '#ffffff'; ctx.fillText(botTxt, px, py + r * 0.34);
}

// The analysis point count goes up to 81, but the ring keeps the size it has always had:
// shrinking with the point count made the win rate and score unreadable, and the user asked
// for a constant ring size even when dozens of points share the board.
function liveRingRadius(gap, n) {
  return Math.max(9, gap * 0.47);
}
// Same measurement the inline analysis marks use (anaInlineMetrics), so the two ring families
// shrink by one rule; the font ratio is the one the 8-point rings always had (win rate 0.66r /
// score 0.52r). If the two lines cannot be read inside the ring, it keeps the score only.
function liveRingPlan(ctx, r, topTxt, botTxt) {
  var fam = '"Segoe UI",system-ui,sans-serif';
  var mt = anaInlineMetrics(ctx, { badge: topTxt, label: botTxt }, r);
  var rf = Math.max(6.6, Math.min(r * 0.66, mt.rf * 1.35));
  var ef = Math.max(6.2, Math.min(r * 0.52, mt.ef * 1.15));
  var capW = r * 1.62;
  ctx.font = '700 ' + rf + 'px ' + fam;
  while (rf > 5.8 && ctx.measureText(topTxt).width > capW) {
    rf -= 0.4; ctx.font = '700 ' + rf + 'px ' + fam;
  }
  ctx.font = '600 ' + ef + 'px ' + fam;
  while (ef > 5.6 && botTxt && ctx.measureText(botTxt).width > capW) {
    ef -= 0.3; ctx.font = '600 ' + ef + 'px ' + fam;
  }
  var need = rf + ef * 1.10 + Math.max(1, r * 0.06);
  return { two: !!botTxt && rf >= 6.0 && ef >= 5.8 && need <= r * 1.86, rf: rf, ef: ef };
}
// Rank tag: the same rounded badge the inline marks already use for multi-digit ranks,
// pinned to the ring's upper-left corner in the ANA_PAL rank colour.
function liveRankTag(ctx, px, py, r, txt, fill) {
  var fam = '"Segoe UI",system-ui,sans-serif';
  var fs = Math.max(7, r * 0.54);
  ctx.font = '700 ' + fs + 'px ' + fam;
  var tw = ctx.measureText(txt).width;
  var h = Math.max(9.5, fs * 1.56);
  var w = Math.max(h, tw + h * 0.62);
  var cx = px - r * 0.98, cy = py - r * 0.98;
  ctx.beginPath();
  if (ctx.roundRect) ctx.roundRect(cx - w / 2, cy - h / 2, w, h, h / 2);
  else ctx.rect(cx - w / 2, cy - h / 2, w, h);
  ctx.fillStyle = fill; ctx.fill();
  // the rank badge keeps its shape but with a hairline outline (half the old thickness)
  ctx.lineWidth = Math.max(0.55, h * 0.065);
  ctx.strokeStyle = 'rgba(255,255,255,.94)'; ctx.stroke();
  ctx.fillStyle = '#fff';
  ctx.font = '700 ' + fs + 'px ' + fam;
  ctx.fillText(txt, cx, cy + 0.5);
}
function drawLiveMarks(ctx, marks, pad, gap) {
  var n = marks.length;
  if (!n) return;
  var fam = '"Segoe UI",system-ui,sans-serif';
  var rBase = liveRingRadius(gap, n);
  ctx.save();
  ctx.textAlign = 'center'; ctx.textBaseline = 'middle'; ctx.lineJoin = 'round';
  marks.forEach(function (mk) {
    if (mk.x == null || mk.y == null || mk.x < 0 || mk.y < 0) return;
    var px = pad + mk.x * gap, py = pad + mk.y * gap;
    var rank = mk.rank | 0;
    var r = rBase;
    var best = (rank === 0);
    var pal = liveMarkPal(rank, n);
    ctx.beginPath(); ctx.arc(px, py, r, 0, Math.PI * 2);
    ctx.fillStyle = pal.fill; ctx.fill();
    ctx.lineWidth = best ? Math.max(1.9, gap * 0.060) : Math.max(0.95, gap * 0.032);
    ctx.strokeStyle = pal.ring; ctx.stroke();

    var topTxt = Math.round((typeof mk.wr === 'number' ? mk.wr : 0.5) * 100) + '%';
    var botTxt = (mk.ev == null) ? '' : String(mk.ev);
    var plan = liveRingPlan(ctx, r, topTxt, botTxt);
    if (plan.two) {
      // win rate on top, score underneath - the same two-line ring the 8-point view always had,
      // just measured against the smaller radius instead of a fixed cell size
      var yT = py - r * 0.16, yB = py + r * 0.44;
      ctx.font = '700 ' + plan.rf + 'px ' + fam;
      ctx.lineWidth = Math.max(1.3, plan.rf * 0.24);
      ctx.strokeStyle = 'rgba(0,0,0,.55)';
      ctx.strokeText(topTxt, px, yT);
      ctx.fillStyle = '#ffffff'; ctx.fillText(topTxt, px, yT);
      ctx.font = '600 ' + plan.ef + 'px ' + fam;
      ctx.lineWidth = Math.max(1.2, plan.ef * 0.24);
      ctx.strokeText(botTxt, px, yB);
      ctx.fillStyle = '#ffffff'; ctx.fillText(botTxt, px, yB);
    } else {
      var txt = botTxt || topTxt;
      var fs = Math.max(7, r * 0.68);
      ctx.font = '700 ' + fs + 'px ' + fam;
      while (fs > 6.4 && ctx.measureText(txt).width > r * 1.50) {
        fs -= 0.4;
        ctx.font = '700 ' + fs + 'px ' + fam;
      }
      ctx.lineWidth = Math.max(1.6, fs * 0.26);
      ctx.strokeStyle = 'rgba(0,0,0,.52)';
      ctx.strokeText(txt, px, py + 0.5);
      ctx.fillStyle = '#ffffff';
      ctx.fillText(txt, px, py + 0.5);
    }
    var tag = String(rank + 1);
    if (!plan.two) tag += ' ' + topTxt;        // no room for two lines: win rate rides on the tag
    var tp = ANA_PAL[Math.max(0, Math.min(ANA_PAL.length - 1, anaTierOf(rank)))];
    liveRankTag(ctx, px, py, r, tag, tp.badge);
  });
  ctx.restore();
}

function drawOpenGuide(ctx, g, r) {
  var pad = g.pad, gap = g.gap, n = G.moves.length;
  var gc = (css('--guide') || '#3aa0e8');
  var zh = (S.lang !== 'en');
  ctx.save();
  ctx.strokeStyle = gc; ctx.fillStyle = gc;
  ctx.setLineDash([6, 5]);
  ctx.lineWidth = Math.max(1.3, gap * 0.045);
  ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
  ctx.font = '600 ' + Math.max(9, gap * 0.3) + 'px "Segoe UI",system-ui,sans-serif';
  if (OPEN.kind === 'tar') {
    var calling = OPEN.tar && (OPEN.tar.phase === 'call10' || OPEN.tar.phase === 'pickCall');
    var reg = calling ? 4 : tarRegion(n + 1);
    var a = pad + (7 - reg) * gap, b = pad + (7 + reg) * gap;
    ctx.strokeRect(a, a, b - a, b - a);
    ctx.setLineDash([]);
    var tick = gap * 0.24;
    [[a, a, 1, 1], [b, a, -1, 1], [a, b, 1, -1], [b, b, -1, -1]].forEach(function (c) {
      ctx.beginPath();
      ctx.moveTo(c[0], c[1] + c[3] * tick); ctx.lineTo(c[0], c[1]);
      ctx.lineTo(c[0] + c[2] * tick, c[1]);
      ctx.stroke();
    });
    ctx.fillText((reg * 2 + 1) + '×' + (reg * 2 + 1), pad + 7 * gap, Math.max(g.axis * 0.5, a - gap * 0.55));
    if (OPEN.tar && OPEN.tar.called.length) {
      ctx.globalAlpha = 0.55;
      ctx.setLineDash([3, 4]);
      OPEN.tar.called.forEach(function (p) {
        ctx.beginPath();
        ctx.moveTo(pad + 7 * gap, pad + 7 * gap);
        ctx.lineTo(pad + p[0] * gap, pad + p[1] * gap);
        ctx.stroke();
      });
      ctx.globalAlpha = 1;
    }
  } else if (OPEN.kind === 'yama') {
    var yc = OPEN.yama && OPEN.yama.called.length &&
             (OPEN.yama.phase === 'call' || OPEN.yama.phase === 'pick');
    if (yc) {

      ctx.setLineDash([]);
      ctx.globalAlpha = 0.9;
      OPEN.yama.called.forEach(function (p, i) {
        var cx = pad + p[0] * gap, cy = pad + p[1] * gap;
        ctx.beginPath();
        ctx.arc(cx, cy, gap * 0.34, 0, Math.PI * 2);
        ctx.stroke();
        ctx.fillText(String(i + 1), cx, cy);
      });
      ctx.globalAlpha = 1;
    } else {
      ctx.beginPath();
      ctx.arc(pad + 7 * gap, pad + 7 * gap, r * 1.6, 0, Math.PI * 2);
      ctx.stroke();
      ctx.fillText(zh ? T('guideYama') : T('guideYamaEn'),
                   pad + 7 * gap, Math.max(g.axis * 0.5, pad + 7 * gap - r * 1.6 - gap * 0.55));
    }
  } else if (OPEN.kind === 'tara') {

    var regT = tarRegion(n + 1);
    var aT = pad + (7 - regT) * gap, bT = pad + (7 + regT) * gap;
    ctx.strokeRect(aT, aT, bT - aT, bT - aT);
    ctx.setLineDash([]);
    ctx.fillText((regT * 2 + 1) + '×' + (regT * 2 + 1), pad + 7 * gap,
                 Math.max(g.axis * 0.5, aT - gap * 0.55));
  } else if (OPEN.kind === 'swap1' && n >= 1) {
    var f = G.moves[0];
    ctx.beginPath();
    ctx.arc(pad + f.x * gap, pad + f.y * gap, r * 1.55, 0, Math.PI * 2);
    ctx.stroke();
    ctx.fillText('\u21c4', pad + f.x * gap, pad + f.y * gap - r * 2.05);
    ctx.fillText(zh ? T('guideSwap') : T('guideSwapEn'), pad + 7 * gap, g.axis * 0.5);
  }
  ctx.restore();
}

/* Nothing on the board animates while the engine thinks, so there is no repaint loop here -
   the thinking rings are painted once when the search starts and cleared with the next board
   repaint. The review window shows its marks the same way: static. */

function ruleForRender() { return RV_MODE ? 0 : +S.rule; }

function exactFiveFor(rule, moverColor) {
  if (rule === 1) return true;
  if (rule === 2 || rule === 6 || rule === 7 || rule === 8) return moverColor === 1;
  return false;
}
function exactFiveRule(moverColor) { return exactFiveFor(ruleForRender(), moverColor); }
function winAt(b, x, y, c, exactlyFive) {
  var dirs = [[1, 0], [0, 1], [1, 1], [1, -1]], d, n, sx, sy, k;
  for (d = 0; d < 4; d++) {
    n = 1;
    for (k = 1; k < N; k++) {
      sx = x + dirs[d][0] * k; sy = y + dirs[d][1] * k;
      if (sx < 0 || sy < 0 || sx >= N || sy >= N || b[sy][sx] !== c) break;
      n++;
    }
    for (k = 1; k < N; k++) {
      sx = x - dirs[d][0] * k; sy = y - dirs[d][1] * k;
      if (sx < 0 || sy < 0 || sx >= N || sy >= N || b[sy][sx] !== c) break;
      n++;
    }

    if (exactlyFive ? (n === 5) : (n >= 5)) return true;
  }
  return false;
}

function winCheck(b, x, y, c) { return winAt(b, x, y, c, exactFiveFor(ruleForRender(), c)); }

function findWinLine(b, rule) {
  var dirs = [[1, 0], [0, 1], [1, 1], [1, -1]], d, c, x, y, k, sx, sy, cells, n;
  for (d = 0; d < 4; d++) {
    var dx = dirs[d][0], dy = dirs[d][1];
    for (c = 1; c <= 2; c++) {
      for (y = 0; y < N; y++) {
        for (x = 0; x < N; x++) {
          if (b[y][x] !== c) continue;
          sx = x - dx; sy = y - dy;
          if (sx >= 0 && sy >= 0 && sx < N && sy < N && b[sy][sx] === c) continue;
          cells = [{ x: x, y: y }];
          for (k = 1; k < N; k++) {
            sx = x + dx * k; sy = y + dy * k;
            if (sx < 0 || sy < 0 || sx >= N || sy >= N || b[sy][sx] !== c) break;
            cells.push({ x: sx, y: sy });
          }
          n = cells.length;
          if (exactFiveFor(rule, c) ? (n === 5) : (n >= 5)) return { c: c, dir: [dx, dy], cells: cells };
        }
      }
    }
  }
  return null;
}

var FB_MARKS = null, FB_KEY = '';

function renjuRule() { var r = ruleForRender(); return r === 2 || r === 6 || r === 7 || r === 8; }
function renjuRulesOn() { var r = +S.rule; return r === 2 || r === 6 || r === 7 || r === 8; }

function renjuForcedLoss(b, side) {
  if (side !== 1 || RV_MODE || !renjuRulesOn()) return null;
  var x, y, fives = [];
  for (y = 0; y < N; y++) for (x = 0; x < N; x++) {
    if (b[y][x]) continue;
    b[y][x] = 1;
    var bWin = winAt(b, x, y, 1, true);            b[y][x] = 0;
    if (bWin) return null;                         b[y][x] = 2;
    var wWin = winAt(b, x, y, 2, false);
    b[y][x] = 0;
    if (wWin) fives.push([x, y]);
  }
  if (!fives.length) return null;
  if (fives.length > 1) return { kind: 'multi', x: fives[0][0], y: fives[0][1], n: fives.length };
  var k = renjuForbidKind(b, fives[0][0], fives[0][1]);
  if (!k) return null;
  return { kind: k, x: fives[0][0], y: fives[0][1] };
}

function forbiddenMarks() {
  if (RV_MODE || !renjuRule() || G.over) return [];
  var key = S.rule + '#' + boardFp();
  if (FB_MARKS && FB_KEY === key) return FB_MARKS;
  var out = [], b = G.board;
  for (var y = 0; y < N; y++) for (var x = 0; x < N; x++) {
    if (b[y][x]) continue;
    if (!vcxNearStone(b, x, y)) continue;
    if (vcxForbidden(b, x, y)) out.push([x, y]);
  }
  FB_MARKS = out; FB_KEY = key;
  return out;
}

function forbiddenMarksInvalidate() { FB_MARKS = null; FB_KEY = ''; }

function drawCross(ctx, cx, cy, e) {
  ctx.beginPath();
  ctx.moveTo(cx - e, cy - e); ctx.lineTo(cx + e, cy + e);
  ctx.moveTo(cx + e, cy - e); ctx.lineTo(cx - e, cy + e);
  ctx.stroke();
}

function forbiddenAt(x, y) {
  var mk = forbiddenMarks();
  for (var i = 0; i < mk.length; i++) if (mk[i][0] === x && mk[i][1] === y) return true;
  return false;
}

function drawForbiddenMarks(ctx, g) {
  var mk = forbiddenMarks();
  if (!mk.length) return;
  var pad = g.pad, gap = g.gap, e = Math.max(4, gap * 0.25);
  ctx.save();
  ctx.lineCap = 'round';
  ctx.globalAlpha = (curColor() === 1) ? 1 : 0.45;
  for (var i = 0; i < mk.length; i++) {
    var cx = pad + mk[i][0] * gap, cy = pad + mk[i][1] * gap;
    ctx.strokeStyle = 'rgba(255,255,255,.82)';
    ctx.lineWidth = Math.max(3.4, gap * 0.15);
    drawCross(ctx, cx, cy, e);
    ctx.strokeStyle = '#e23b2e';
    ctx.lineWidth = Math.max(2.2, gap * 0.095);
    drawCross(ctx, cx, cy, e);
  }
  ctx.restore();
}

function coordName(x, y) { return String.fromCharCode(97 + x) + (N - y); }

function winPoints(b, c, rule) {
  var out = [], x, y, ex = exactFiveFor(rule, c);
  for (y = 0; y < N; y++) for (x = 0; x < N; x++) {
    if (b[y][x]) continue;
    if (winAt(b, x, y, c, ex)) out.push({ x: x, y: y });
  }
  return out;
}

function fourPoints(b, c, rule) {
  var out = [], x, y;
  for (y = 0; y < N; y++) for (x = 0; x < N; x++) {
    if (b[y][x] || !nearAnyStone(b, x, y)) continue;
    b[y][x] = c;
    var w = winPoints(b, c, rule);
    b[y][x] = 0;
    if (w.length) out.push({ x: x, y: y });
  }
  return out;
}

function openFourPoints(b, c, rule) {
  var out = [], x, y;
  for (y = 0; y < N; y++) for (x = 0; x < N; x++) {
    if (b[y][x] || !nearAnyStone(b, x, y)) continue;
    b[y][x] = c;
    var w = winPoints(b, c, rule);
    b[y][x] = 0;
    if (w.length >= 2) out.push({ x: x, y: y });
  }
  return out;
}

function nearAnyStone(b, x, y) {
  for (var dy = -4; dy <= 4; dy++) {
    var sy = y + dy;
    if (sy < 0 || sy >= N) continue;
    for (var dx = -4; dx <= 4; dx++) {
      var sx = x + dx;
      if (sx < 0 || sx >= N) continue;
      if (b[sy][sx]) return true;
    }
  }
  return false;
}

function mustAnswer(b, cc, cands, op, of, myFour) {

  if (findWinLine(b, engineRule())) return null;
  var i, j, w = winPoints(b, cc, engineRule());
  if (w.length) return { x: w[0].x, y: w[0].y, why: 'win' };

  if (op && op.length === 1) {
    for (i = 0; i < cands.length; i++) {
      if (cands[i].x === op[0].x && cands[i].y === op[0].y) return null;
    }
    return { x: op[0].x, y: op[0].y, why: 'block5' };
  }
  if (of && of.length && !myFour) {
    for (i = 0; i < cands.length; i++) {
      for (j = 0; j < of.length; j++) if (cands[i].x === of[j].x && cands[i].y === of[j].y) return null;
    }
    return { x: of[0].x, y: of[0].y, why: 'block4' };
  }
  return null;
}

