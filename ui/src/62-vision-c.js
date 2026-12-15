function batchIndex(id) {
  for (var i = 0; i < BATCH.items.length; i++) if (BATCH.items[i].id === id) return i;
  return -1;
}
function batchHistIndex(id) {
  for (var i = 0; i < BATCH.histItems.length; i++)
    if (BATCH.histItems[i].date + '/' + BATCH.histItems[i].name === id) return i;
  return -1;
}
function splitCodeGames(txt) {
  var s = String(txt || '').toLowerCase();
  var re = /([a-o])(1[0-5]|[1-9])/g, m;
  var games = [], cur = [], board = newBoard(), ended = false;
  while ((m = re.exec(s))) {
    var x = m[1].charCodeAt(0) - 97;
    var y = N - parseInt(m[2], 10);
    if (x < 0 || x >= N || y < 0 || y >= N) continue;
    if (cur.length && (board[y][x] || ended)) {
      games.push(cur); cur = []; board = newBoard(); ended = false;
    }
    if (board[y][x]) continue;                     var c = (cur.length % 2 === 0) ? 1 : 2;
    board[y][x] = c;
    cur.push(m[0]);
    if (winAt(board, x, y, c, exactFiveRule(c))) ended = true;
  }
  if (cur.length) games.push(cur);
  return games.map(function (g) { return g.join(''); });
}
function batchAddCode(text) {
  var codes = String(text || '').split(/\s+/).filter(Boolean);
  var add = [];
  codes.forEach(function (c0) {
        var parts = splitCodeGames(c0);
    if (!parts.length) parts = [batchSanitizeCode(c0, false)];
    parts.forEach(function (c) {
      c = batchSanitizeCode(c, false);
      if (!c) return;
      var mv = [];
      try { mv = parseCode(c) || []; } catch (e) {}
      if (!mv.length) return;
      add.push({ id: batchNewId(), name: batchLimitName(batchNowName()),
        code: c, _mv: mv, res: null, analyzed: false, ruleDefined: false,
                _fromCode: true, _file: '代码导入 ' + batchNowName(),
        rule: (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0,
        created: Date.now(), date: batchDate() });
    });
  });
  if (!add.length) { batchMsg(rvaT('bpCodeBad')); return; }
    if (add.length > 1) {
    var cg = String(add[0]._file || '');
    if (cg) {
      add.forEach(function (it) { it._grp = cg; it._group = true; });
      if (BATCH.groups.indexOf(cg) < 0) BATCH.groups.push(cg);
      BATCH.fileOpen[cg] = 1;
    }
  }
  if (batchEditRoute(add)) return;
  if (BATCH.items.length + add.length > BATCH_LIMIT) { batchMsg(rvaT('bpTooManyImport')); return; }
  add.forEach(function (it) { it.name = batchUniqueName(it.name); batchHistWrite(it); });
  BATCH.items = add.concat(BATCH.items);
  BATCH.hist = false; batchSave(); batchRender(); batchStartBtn();
  batchMsg(rvaT('bpAdded', { n: add.length }));
}
function batchCodeAddAll() {
  var codeIn = rvaEl('bpCodeIn');
  if (!codeIn) return;
  var txt = [];
  [].forEach.call(codeIn.querySelectorAll('.bp-cb'), function (b) {
    var c = batchSanitizeCode(b.textContent, false);
    if (c) txt.push(c);
  });
  if (!txt.length) { batchMsg(rvaT('bpCodeBad')); return; }
  batchAddCode(txt.join(' '));
  codeIn.innerHTML = '';
  var nb = batchNewBlock('');
  codeIn.appendChild(nb);
  batchFocusBlock(nb);
}

function rvaExportChartPng(en) {
  var W = 1600, H = 620;
  var cv = document.createElement('canvas');
  cv.width = W; cv.height = H;
  var ctx = cv.getContext('2d');
  ctx.fillStyle = '#ffffff'; ctx.fillRect(0, 0, W, H);
  var n = G.moves.length;
  var evalMode = (RVA.show === 'eval');
  var isBar = (RVA.chart === 'bar');
  var mode = RVA.mode;
  var BLACK = '#7a5af8', WHITE = '#4fb8ef';
  var INK = '#2a2f37', MUTED = '#6b7280', GRID = '#e4e8ef';
  var padL = 84, padR = 36, padT = 112, padB = 82;
  var x0 = padL, x1 = W - padR, y0 = padT, y1 = H - padB;
  var pw = x1 - x0, ph = y1 - y0;

  var vals = [];
  var maxAbs = 0;
  for (var i = 1; i <= n; i++) {
    var d = RVA.res[i] || null;
    var wr = (d && typeof d.wr === 'number' && isFinite(d.wr)) ? Math.max(0, Math.min(1, d.wr)) : null;
    var ev = (d && typeof d.ev === 'number' && isFinite(d.ev)) ? d.ev : null;
    vals.push({ i: i, m: G.moves[i - 1], wr: wr, ev: ev,
                prob: !!(d && (d.lossWr != null ? d.lossWr >= 0.12 : d.quality === 'bad')) });
    if (ev != null) maxAbs = Math.max(maxAbs, Math.abs(ev));
  }
  var mAbs = Math.max(100, Math.ceil(maxAbs / 100) * 100);
  function yWin(v) { return y1 - ph * Math.max(0, Math.min(1, v)); }
  function yEval(v) { var mid = (y0 + y1) / 2; return mid - (v / mAbs) * (ph / 2); }
  function yOf(v) { return evalMode ? yEval(v) : yWin(v); }
  function xOf(i) { return x0 + pw * ((i - 0.5) / Math.max(1, n)); }

    ctx.fillStyle = INK;
  ctx.font = '700 30px "Segoe UI",system-ui,sans-serif';
  ctx.textAlign = 'left'; ctx.textBaseline = 'alphabetic';
  ctx.fillText(en ? (isBar ? 'Bar chart' : 'Line chart') + ' · ' + (evalMode ? 'Evaluation' : 'Win rate')
                  : ((isBar ? '柱状图' : '曲线图') + ' · ' + (evalMode ? '评估' : '胜率')), padL, 54);
  ctx.font = '400 19px "Segoe UI",system-ui,sans-serif';
  ctx.fillStyle = MUTED;
  ctx.textAlign = 'right';
  ctx.fillText(en ? ((mode === 'both' ? 'Black & White' : mode === 'black' ? 'Black only' : 'White only') +
                     ' · moves 1-' + n)
                  : ((mode === 'both' ? '黑白' : mode === 'black' ? '只黑' : '只白') +
                     ' · 第 1-' + n + ' 手'), x1, 54);

    var lx = padL, ly = 82;
  function legend(color, txt, x) {
    ctx.fillStyle = color; ctx.fillRect(x, ly - 12, 16, 16);
    ctx.fillStyle = INK; ctx.font = '600 18px "Segoe UI",system-ui,sans-serif';
    ctx.textAlign = 'left'; ctx.textBaseline = 'middle';
    ctx.fillText(txt, x + 24, ly - 4);
    return x + 32 + ctx.measureText(txt).width;
  }
  lx = legend(BLACK, en ? 'Black' : '黑', lx);
  lx = legend(WHITE, en ? 'White' : '白', lx + 24);
  ctx.fillStyle = '#ff5a5a'; ctx.beginPath(); ctx.arc(lx + 30, ly - 4, 4, 0, Math.PI * 2); ctx.fill();
  ctx.fillStyle = INK; ctx.font = '600 18px "Segoe UI",system-ui,sans-serif';
  ctx.textAlign = 'left'; ctx.textBaseline = 'middle';
  ctx.fillText(en ? 'Problem move' : '问题手', lx + 42, ly - 4);

    var ticks = evalMode ? [-mAbs, -mAbs / 2, 0, mAbs / 2, mAbs] : [0, 0.25, 0.5, 0.75, 1];
  ticks.forEach(function (tv) {
    var yy = yOf(tv);
    ctx.strokeStyle = GRID; ctx.lineWidth = 1;
    ctx.beginPath(); ctx.moveTo(x0, yy + .5); ctx.lineTo(x1, yy + .5); ctx.stroke();
    ctx.fillStyle = MUTED; ctx.font = '400 16px "Segoe UI",system-ui,sans-serif';
    ctx.textAlign = 'right'; ctx.textBaseline = 'middle';
    var lab = evalMode ? ((tv > 0 ? '+' : '') + Math.round(tv)) : (Math.round(tv * 100) + '%');
    ctx.fillText(lab, x0 - 10, yy);
  });
  if (!evalMode) {
    ctx.strokeStyle = '#9aa4b2'; ctx.lineWidth = 1.4;
    ctx.beginPath(); ctx.moveTo(x0, y1 + .5); ctx.lineTo(x1, y1 + .5); ctx.stroke();
  } else {
    ctx.strokeStyle = '#9aa4b2'; ctx.lineWidth = 1.4;
    ctx.beginPath(); ctx.moveTo(x0, yOf(0) + .5); ctx.lineTo(x1, yOf(0) + .5); ctx.stroke();
  }

  var slot = pw / Math.max(1, n);
  var bw = Math.max(3, Math.min(26, slot * 0.62));

  if (isBar) {
    if (mode === 'both') {
      vals.forEach(function (v) {
        var cx = xOf(v.i);
        if (evalMode) {
          if (v.ev == null) return;
          var zy = yEval(0), yb = yEval(v.ev), yw = yEval(-v.ev);
          ctx.fillStyle = BLACK; ctx.fillRect(cx - bw / 2, Math.min(zy, yb), bw, Math.abs(yb - zy));
          ctx.fillStyle = WHITE; ctx.fillRect(cx - bw / 2, Math.min(zy, yw), bw, Math.abs(yw - zy));
        } else {
          if (v.wr == null) return;
          ctx.fillStyle = BLACK; ctx.fillRect(cx - bw / 2, y0, bw, ph * v.wr);
          ctx.fillStyle = WHITE; ctx.fillRect(cx - bw / 2, y0 + ph * v.wr, bw, ph * (1 - v.wr));
        }
      });
    } else {
      vals.forEach(function (v) {
        var want = (mode === 'black' && v.m.c === 1) || (mode === 'white' && v.m.c === 2);
        if (!want) return;
        var cx = xOf(v.i);
        if (evalMode) {
          if (v.ev == null) return;
          var mv = (mode === 'white') ? -v.ev : v.ev;
          var zy = yEval(0), yy = yEval(mv);
          ctx.fillStyle = (mode === 'white') ? WHITE : BLACK;
          ctx.fillRect(cx - bw / 2, Math.min(zy, yy), bw, Math.abs(yy - zy));
        } else {
          if (v.wr == null) return;
          var hgt = ph * ((mode === 'white') ? (1 - v.wr) : v.wr);
          ctx.fillStyle = (mode === 'white') ? WHITE : BLACK;
          ctx.fillRect(cx - bw / 2, y1 - hgt, bw, hgt);
        }
      });
    }
        var step = Math.max(1, Math.ceil(unitsStep(n, pw)));
    ctx.font = '700 17px "Segoe UI",system-ui,sans-serif';
    ctx.textAlign = 'center'; ctx.textBaseline = 'bottom';
    vals.forEach(function (v) {
      if (((v.i - 1) % step) !== 0 && v.i !== n) return;
      var txt = '';
      if (evalMode) {
        if (v.ev == null) return;
        txt = scoreTxt((mode === 'white') ? -v.ev : v.ev);
      } else {
        if (v.wr == null) return;
        txt = Math.round(((mode === 'white') ? 1 - v.wr : v.wr) * 100) + '%';
      }
      ctx.fillStyle = (v.m.c === 1) ? BLACK : WHITE;
      ctx.fillText(txt, Math.max(x0 + 14, Math.min(x1 - 14, xOf(v.i))), y0 - 8);
    });
  } else {
        function drawCurve(getVal, color) {
      ctx.beginPath();
      var started = false;
      vals.forEach(function (v) {
        var val = getVal(v);
        if (val == null) { started = false; return; }
        var px = xOf(v.i), py = yOf(val);
        if (!started) { ctx.moveTo(px, py); started = true; }
        else ctx.lineTo(px, py);
      });
      ctx.strokeStyle = color; ctx.lineWidth = 3; ctx.lineJoin = 'round'; ctx.lineCap = 'round';
      ctx.stroke();
      vals.forEach(function (v) {
        var val = getVal(v);
        if (val == null) return;
        ctx.beginPath(); ctx.arc(xOf(v.i), yOf(val), 3.2, 0, Math.PI * 2);
        ctx.fillStyle = color; ctx.fill();
      });
    }
    if (mode !== 'white') {
      drawCurve(function (v) {
        if (evalMode) return v.ev;
        return v.wr;
      }, BLACK);
    }
    if (mode !== 'black') {
      drawCurve(function (v) {
        if (evalMode) return (v.ev == null) ? null : -v.ev;
        return (v.wr == null) ? null : 1 - v.wr;
      }, WHITE);
    }
  }

    var nx = Math.max(1, Math.ceil(n / 18));
  ctx.fillStyle = MUTED; ctx.font = '400 15px "Segoe UI",system-ui,sans-serif';
  ctx.textAlign = 'center'; ctx.textBaseline = 'top';
  for (var mi = 1; mi <= n; mi++) {
    if ((mi - 1) % nx !== 0 && mi !== n) continue;
    if (xOf(mi) < x0 + 8 || xOf(mi) > x1 - 8) continue;
    ctx.fillText(String(mi), xOf(mi), y1 + 10);
  }

    if (n > 0) {
    var lastX = xOf(n);
    ctx.save();
    ctx.setLineDash([6, 4]);
    ctx.strokeStyle = '#ff5a5a'; ctx.lineWidth = 1.6;
    ctx.beginPath(); ctx.moveTo(lastX, y0 - 4); ctx.lineTo(lastX, y1); ctx.stroke();
    ctx.restore();
  }
    vals.forEach(function (v) {
    if (!v.prob) return;
    var px = xOf(v.i);
    ctx.beginPath(); ctx.arc(px, y0 + 7, 4.2, 0, Math.PI * 2);
    ctx.fillStyle = '#ff5a5a'; ctx.fill();
  });

    ctx.fillStyle = '#9aa4b2'; ctx.font = '400 15px "Segoe UI",system-ui,sans-serif';
  ctx.textAlign = 'right'; ctx.textBaseline = 'bottom';
  ctx.fillText('Meter Gomoku · ' + new Date().toISOString().slice(0, 10), W - padR, H - 20);
  return cv.toDataURL('image/png');

  function unitsStep(count, width) {
    var sl = width / Math.max(1, count);
    return Math.max(34 / sl, count / 26, 1);
  }
}

//
var RVA_REP_GRADES = [
  { key: 'great',      zh: '极佳',   en: 'Great',      color: '1E9E5A', max: 0.015 },
  { key: 'excellent',  zh: '优秀',   en: 'Excellent',  color: '2E86C1', max: 0.035 },
  { key: 'good',       zh: '良好',   en: 'Good',       color: '5B7A99', max: 0.065 },
  { key: 'inaccuracy', zh: '不精确', en: 'Inaccuracy', color: 'C9A227', max: 0.115 },
  { key: 'mistake',    zh: '失误',   en: 'Mistake',    color: 'D97706', max: 0.215 },
  { key: 'blunder',    zh: '败着',   en: 'Blunder',    color: 'C0392B', max: 1e9   }
];
var RVA_REP_QLOSS = { best: 0, good: 0.03, inacc: 0.07, mistake: 0.15,
                      blunder: 0.25, severe: 0.40, losing: 0.60 };
var RVA_REP_NOISE = 0.01;
var RVA_REP_DECIDED = 0.45;
var RVA_REP_TAIL = 0.35;
var RVA_REP_THIN = 0.025;
var RVA_REP_TEXT = {
  grade: {
    great: {
      zh: ['与引擎首选一致，是当前局面下的最优落点。',
           '这一手几乎不损失胜率，攻防转换非常干净。',
           '落点精准，既补强了自身形状，也限制了对手的反击。'],
      en: ['Matches the engine\'s top choice — the optimal move.',
           'Almost no win-rate loss; clean attacking and defensive transition.',
           'A precise move that strengthens the shape and limits counterplay.']
    },
    excellent: {
      zh: ['接近引擎首选，思路清晰，只留下很小的改进空间。',
           '质量很高的一手，基本保持了局面的主动权。'],
      en: ['Close to the engine\'s top choice with only a tiny margin left.',
           'A high-quality move that keeps the initiative.']
    },
    good: {
      zh: ['方向正确，虽然不如引擎首选精确，但没有明显损失。',
           '稳健的一手，局面仍在可控范围内。'],
      en: ['The right direction; not the top move, but no real damage.',
           'A steady move that keeps the position under control.']
    },
    inaccuracy: {
      zh: ['略有瑕疵：没有抓住更好的选择，优势被削薄。',
           '方向不算错，但细节处理不够精确。'],
      en: ['A small flaw: a better option was available.',
           'The idea is not wrong, but the details are imprecise.']
    },
    mistake: {
      zh: ['明显的失误，让对手获得了可观的胜率回报。',
           '这一手低估了对手的反击，局面开始倾斜。'],
      en: ['A clear mistake that gives the opponent a meaningful win-rate gain.',
           'Underestimates the counterattack; the position starts to tilt.']
    },
    blunder: {
      zh: ['严重的败着，胜率损失很大，局面因此急转直下。',
           '关键局面出现致命疏漏，此前的努力被大幅抵消。'],
      en: ['A severe blunder with a large win-rate loss; the game turns sharply.',
           'A critical oversight that erases much of the earlier work.']
    }
  },
  phase: {
    opening: {
      zh: ['开局阶段双方主要争夺外势与中央控制，落子相对规范。',
           '开局以定式与形状为主，双方都在试探对方的方向。'],
      en: ['The opening focuses on influence and central control.',
           'Both sides develop shapes and probe each other\'s plans.']
    },
    middle: {
      zh: ['中盘攻防转换最激烈，活三、冲四与禁手威胁交织。',
           '中盘是力量与计算的较量，任何缓手都会被放大。'],
      en: ['The middlegame is the sharpest phase, with threes, fours and forbidden-move threats.',
           'The middlegame is a contest of calculation; slow moves get punished.']
    },
    endgame: {
      zh: ['收官阶段每一步都接近强制，细节处理决定最终结果。',
           '收官以精确计算为主，次序错误会直接改变胜负。'],
      en: ['The endgame is nearly forcing; details decide the result.',
           'The endgame is about precise calculation; move order matters.']
    }
  },
  situation: {
    leading: {
      zh: ['领先时最需要的是稳住节奏，避免无谓的复杂化。',
           '优势局面下，简化与兑现比冒险更重要。'],
      en: ['When ahead, keep the rhythm and avoid unnecessary complications.',
           'With an advantage, simplifying and converting matters more than taking risks.']
    },
    balanced: {
      zh: ['均势局面下，谁先找到有效威胁，谁就能掌握主动。',
           '双方机会接近，耐心与计算深度决定走向。'],
      en: ['In a balanced position, the first effective threat takes the initiative.',
           'With chances balanced, patience and depth of calculation decide.']
    },
    trailing: {
      zh: ['落后时需要制造复杂局面，用连续威胁寻找翻盘机会。',
           '劣势下不能被动防守，必须主动寻找反击资源。'],
      en: ['When behind, create complications and look for forcing counterplay.',
           'In a worse position, passive defence is not enough; seek active resources.']
    }
  },
  opening: {
    direct: {
      zh: ['直止开局通常更强调直线方向的压制与借力，双方围绕中央形状展开。',
           '直止开局的中心在于直线连接与借力，先手往往主动塑造外势。'],
      en: ['Direct openings emphasise vertical/horizontal pressure and coordinated shapes.',
           'Direct openings focus on line connections; Black usually shapes the influence.']
    },
    indirect: {
      zh: ['斜止开局通常更强调斜线方向的连接与转换，攻防节奏更灵活。',
           '斜止开局的重心在斜线转换，局面往往更早进入中盘战斗。'],
      en: ['Indirect openings emphasise diagonal connections and flexible transitions.',
           'Indirect openings often enter middlegame fighting earlier.']
    },
    unknown: {
      zh: ['前 3 手未构成官方 26 开局，属于自由开局；报告按实际局面评估。',
           '自由开局没有固定定式，开局优劣主要看后续的形状与先手利用。'],
      en: ['The first three moves are not an official 26 opening; the report evaluates the actual position.',
           'A free opening has no fixed pattern; shape and initiative decide the early stage.']
    }
  },
  advice: {
    high: {
      zh: ['整体发挥稳定，准确率很高；下一步可以加强开局定式的广度与中盘算杀深度。',
           '局面判断与细节处理都在线，建议通过高难度 VCF/VCT 题继续打磨计算力。'],
      en: ['Very consistent and accurate; next, broaden opening knowledge and deepen tactical calculation.',
           'Good judgement and details; keep sharpening calculation with harder VCF/VCT puzzles.']
    },
    mid: {
      zh: ['整体发挥中规中矩，关键手的选择还可以更严谨；建议复盘每次失误前的候选点。',
           '准确率尚可，但波动来自少数关键手；重点训练「先算威胁、再选落点」的习惯。'],
      en: ['Solid overall, but key-move selection can be stricter; review the candidate points before each mistake.',
           'Reasonable accuracy with a few costly moves; train the habit of checking threats first.']
    },
    low: {
      zh: ['本局失误偏多，建议先把节奏放慢：每手至少检查对手的活三、冲四与禁手。',
           '准确率偏低，说明计算或局面判断出现断点；从简单杀棋题库开始重建稳定性。'],
      en: ['Too many errors this game; slow down and check the opponent\'s threes, fours and forbidden points.',
           'Low accuracy suggests gaps in calculation or judgement; rebuild consistency with basic tactics.']
    }
  }
};
function rvaRepPick(arr, seed) {
  if (!arr || !arr.length) return '';
  return arr[Math.abs(seed | 0) % arr.length];
}
function rvaRepFill(s, v) {
  return String(s == null ? '' : s).replace(/\{(\w+)\}/g, function (m, k) {
    return (v && v[k] != null) ? String(v[k]) : m;
  });
}
function rvaRepGradeMeta(key) {
  for (var i = 0; i < RVA_REP_GRADES.length; i++) if (RVA_REP_GRADES[i].key === key) return RVA_REP_GRADES[i];
  return null;
}
function rvaRepGradeName(key) {
  var g = rvaRepGradeMeta(key);
  return g ? rvaRepT(g.zh, g.en) : '—';
}
function rvaRepGradeColor(key) {
  var g = rvaRepGradeMeta(key);
  return g ? g.color : '777777';
}
function rvaRepPct(v, digits) {
  if (v == null || !isFinite(v)) return '—';
  return (v * 100).toFixed(digits == null ? 1 : digits) + '%';
}
function rvaRepPhaseOf(i, n) {
  var op = Math.min(10, Math.max(3, Math.round(n * 0.25)));
  var eg = Math.max(3, Math.round(n * 0.15));
  if (i <= op) return 'opening';
  if (i > n - eg) return 'endgame';
  return 'middle';
}
function rvaRepPhaseName(p) {
  if (p === 'opening') return rvaRepT('开局', 'Opening');
  if (p === 'endgame') return rvaRepT('收官', 'Endgame');
  return rvaRepT('中盘', 'Middlegame');
}
function rvaRepFivePts(b, c, rule) {
  var n = 0, ex = exactFiveFor(rule, c), x, y;
  for (y = 0; y < N; y++) for (x = 0; x < N; x++) {
    if (b[y][x]) continue;
    if (!nearAnyStone(b, x, y)) continue;
    if (winAt(b, x, y, c, ex)) {
      n++;
      if (n >= 2) return 2;       }
  }
  return n;
}
function rvaRepMoveFacts(m, bBefore, bAfter, rule) {
  if (!m) return null;
  var self = m.c, opp = 3 - m.c;
  return { selfBefore: rvaRepFivePts(bBefore, self, rule),
           oppBefore:  rvaRepFivePts(bBefore, opp, rule),
           selfAfter:  rvaRepFivePts(bAfter, self, rule),
           oppAfter:   rvaRepFivePts(bAfter, opp, rule),
           won:        rvaFiveOnBoardFor(bAfter, m, rule) || 0 };
}
function rvaRepMove(i, facts) {
  var m = G.moves[i - 1];
  if (!m) return null;
  var d = RVA.res[i] || null;
  var pre = RVA.pos[i - 1] || null;
  var mv = rvaMoverVal(d, m);
      var preBlack = (pre && typeof pre.wrBlack === 'number' && isFinite(pre.wrBlack)) ? pre.wrBlack
    : ((i > 1 && RVA.res[i - 1] && typeof RVA.res[i - 1].wr === 'number' && isFinite(RVA.res[i - 1].wr))
       ? RVA.res[i - 1].wr : null);
  var postBlack = (d && typeof d.wr === 'number' && isFinite(d.wr)) ? d.wr : null;
  var bestWr = (d && typeof d.bestWr === 'number' && isFinite(d.bestWr)) ? d.bestWr
    : (preBlack == null ? null : (m.c === 1 ? preBlack : 1 - preBlack));
  var playedWr = (d && typeof d.playedWr === 'number' && isFinite(d.playedWr)) ? d.playedWr : mv.wr;
  var loss = null;
  if (bestWr != null && playedWr != null) loss = Math.max(0, bestWr - playedWr);
  else if (d && d.quality && RVA_REP_QLOSS[d.quality] != null) loss = RVA_REP_QLOSS[d.quality];
    var lossEff = (loss == null) ? null : Math.max(0, loss - RVA_REP_NOISE);
  var grade = '', reason = '';
  if (d) {
    if (d.forbid) grade = 'blunder';
    else if (d.forced) grade = 'great';
    else if (d.terminal) grade = (d.terminal === m.c) ? 'great' : 'blunder';
    else if (d.ended) grade = '';
    else if (loss != null) {
      for (var gi = 0; gi < RVA_REP_GRADES.length; gi++) {
        if (loss <= RVA_REP_GRADES[gi].max) { grade = RVA_REP_GRADES[gi].key; break; }
      }
    }
  }
  var f = facts || null;
      if (f && f.won) { grade = 'great'; reason = ''; }
      else if (grade && f && d && !d.forbid && !d.forced && !d.terminal && !d.ended) {
    if (f.selfBefore >= 1) { grade = 'blunder'; reason = 'missFive'; }
    else if (f.oppBefore >= 1 && f.oppAfter >= 1) { grade = 'blunder'; reason = 'missBlock'; }
    else if (f.selfAfter >= 2 && f.oppAfter === 0 && grade !== 'great') { grade = 'great'; reason = 'madeFour'; }
    else if (f.selfAfter >= 2 && f.oppAfter === 0) { reason = 'madeFour'; }
  }
        var decided = (bestWr != null && Math.abs(bestWr - 0.5) >= RVA_REP_DECIDED);
      if (reason === 'missFive')       lossEff = Math.max(lossEff == null ? 0 : lossEff, 0.12);
  else if (reason === 'missBlock') lossEff = Math.max(lossEff == null ? 0 : lossEff, 0.25);
  var tension = (bestWr == null) ? 0.5 : (1 - Math.min(1, Math.abs(bestWr - 0.5) * 1.8));
  var crit = 0.35 + 0.65 * tension;
  if (f && (f.selfBefore >= 1 || f.oppBefore >= 1 || f.selfAfter >= 2)) crit = 1;
  if (decided && !(loss != null && loss >= 0.10)) crit = 0;
  if (reason === 'missFive' || reason === 'missBlock') crit = Math.max(crit, 0.6);
  if (!grade) crit = 0;
  var bestX = (d && d.bestX >= 0) ? d.bestX : -1;
  var bestY = (d && d.bestY >= 0) ? d.bestY : -1;
  return { i: i, m: m, d: d, loss: loss, lossEff: lossEff, grade: grade, reason: reason, facts: f,
    crit: crit, decided: decided,
    wrBlackPre: preBlack, wrBlackPost: postBlack,
    wrPre: (preBlack == null ? null : (m.c === 1 ? preBlack : 1 - preBlack)),
    wrPost: mv.wr, evPost: mv.ev,
    bestWr: bestWr, playedWr: playedWr,
    bestX: bestX, bestY: bestY,
    bestTxt: (bestX >= 0 && bestY >= 0) ? coordName(bestX, bestY).toUpperCase() : '',
        gap: (d && typeof d.gapWr === 'number' && isFinite(d.gapWr)) ? d.gapWr : null,
    line: d && d.pv ? d.pv : '',
    phase: rvaRepPhaseOf(i, G.moves.length) };
}
function rvaRepReasonTag(reason, en) {
  if (reason === 'missFive') return en ? 'missed five' : '错失成五';
  if (reason === 'missBlock') return en ? 'unblocked four' : '漏堵冲四';
  if (reason === 'madeFour') return en ? 'open four' : '做成活四';
  return '';
}
function rvaRepReasonText(reason, s, en) {
  if (!reason || !s) return '';
  var f = s.facts || {};
  if (reason === 'missFive') {
    return en ? 'There was a five-in-a-row point on the board and it was not played.'
              : '当时盘面上已经有可以直接成五的点，这一手没有走。';
  }
  if (reason === 'missBlock') {
    return en ? 'The opponent had a four on the board and this move did not block its five point.'
              : '对手当时已经形成冲四，这一手没有去堵它唯一的成五点。';
  }
  if (reason === 'madeFour') {
    return en ? 'This move creates an open four (two five points): the opponent cannot block both.'
              : '这一手做出了活四（两个成五点），对手只能堵一处，实际上已经无法防守。';
  }
  return '';
}
function rvaRepResult(rule) {
  var n = G.moves.length;
      var rl = (rule === 0 || rule === 1 || rule === 2) ? rule
    : ((+S.rule >= 0 && +S.rule <= 8) ? +S.rule : 0);
  var end = rvaGameEndAtFor(G.moves, n, rl);
  var lastD = null;
  for (var i = n; i >= 1; i--) {
    if (RVA.res[i] && typeof RVA.res[i].wr === 'number' && isFinite(RVA.res[i].wr)) {
      lastD = RVA.res[i]; break;
    }
  }
  var finalWr = lastD ? lastD.wr : null;
  var finalEv = lastD ? lastD.ev : null;
  if (end) {
    var m = G.moves[end.pos - 1] || null;
    var xy = m ? coordName(m.x, m.y).toUpperCase() : '-';
    if (end.kind === 'five') {
      return { winner: end.winner, kind: 'five', pos: end.pos, xy: xy, finalWr: finalWr, finalEv: finalEv,
        zh: '第 ' + end.pos + ' 手，' + (end.winner === 1 ? '黑方' : '白方') + ' ' + xy + ' 形成五连，' +
            (end.winner === 1 ? '黑方' : '白方') + '获胜。',
        en: 'Move ' + end.pos + ': ' + (end.winner === 1 ? 'Black' : 'White') + ' plays ' + xy +
            ' and completes five in a row; ' + (end.winner === 1 ? 'Black' : 'White') + ' wins.' };
    }
    if (end.kind === 'forbidloss') {
      var fx = (end.fx >= 0) ? coordName(end.fx, end.fy).toUpperCase() : '-';
      var fname = (end.forbid === 'multi') ? rvaRepT('多个成五点', 'multiple five points')
                                           : rvaRepForbid(end.forbid);
      return { winner: 2, kind: 'forbidloss', pos: end.pos, xy: xy, finalWr: finalWr, finalEv: finalEv,
        zh: '第 ' + end.pos + ' 手白方 ' + xy + ' 抓禁手：黑方唯一防点 ' + fx + ' 为' + fname +
            '，黑方判负，白方胜。',
        en: 'Move ' + end.pos + ': White plays ' + xy + ' and catches a forbidden move; Black\'s only block ' +
            fx + ' is a ' + fname + '; White wins.' };
    }
    return { winner: 2, kind: end.kind, pos: end.pos, xy: xy, finalWr: finalWr, finalEv: finalEv,
      zh: '第 ' + end.pos + ' 手黑方 ' + xy + ' 走出' + rvaRepForbid(end.kind) +
          '，按连珠规则判负，白方胜。',
      en: 'Move ' + end.pos + ': Black plays ' + xy + ' and makes a ' + rvaRepForbid(end.kind) +
          '; Black loses by the rule, White wins.' };
  }
  var w = (finalWr == null) ? 0 : (finalWr >= 0.5 ? 1 : 2);
  return { winner: w, kind: 'unfinished', pos: n, xy: '', finalWr: finalWr, finalEv: finalEv,
    zh: '下至第 ' + n + ' 手仍未分胜负' + (finalWr == null ? '。' : '；当前黑方胜率 ' + rvaWinTxt(finalWr) +
        '，' + (finalWr >= 0.5 ? '黑方' : '白方') + '更被看好。'),
    en: n + ' moves played without a decided result' + (finalWr == null ? '.' : '; Black win rate ' +
        rvaWinTxt(finalWr) + ', ' + (finalWr >= 0.5 ? 'Black' : 'White') + ' is favoured.') };
}
function rvaRepBuild(rule) {
  var n = G.moves.length;
  var rl = (rule === 0 || rule === 1 || rule === 2) ? rule
    : ((+S.rule >= 0 && +S.rule <= 8) ? +S.rule : 0);
  var model = { n: n, rule: rl, moves: [], analyzed: 0,
    counts: { 1: {}, 2: {} }, scored: { 1: 0, 2: 0 }, lossSum: { 1: 0, 2: 0 },
    lossSq: { 1: 0, 2: 0 }, good: { 1: 0, 2: 0 }, graded: { 1: 0, 2: 0 },
    critSum: { 1: 0, 2: 0 }, wLoss: { 1: 0, 2: 0 },
    critN: { 1: 0, 2: 0 }, critHit: { 1: 0, 2: 0 }, decided: { 1: 0, 2: 0 },
    tac: { 1: { missFive: 0, missBlock: 0, madeFour: 0 },
           2: { missFive: 0, missBlock: 0, madeFour: 0 } },
    phases: { opening: { moves: [] }, middle: { moves: [] }, endgame: { moves: [] } },
    swings: [], keyMoves: [], leadChanges: 0, minBlack: null, maxBlack: null };
  RVA_REP_GRADES.forEach(function (g) {
    model.counts[1][g.key] = 0; model.counts[2][g.key] = 0;
  });
    var b = newBoard();
  for (var i = 1; i <= n; i++) {
    var m = G.moves[i - 1];
    if (!m) continue;
    var b0 = b.map(function (row) { return row.slice(); });
    b[m.y][m.x] = m.c;
    var facts = rvaRepMoveFacts(m, b0, b, rl);
    var s = rvaRepMove(i, facts);
    if (!s) continue;
            if (s.bestX >= 0 && s.bestY >= 0 && s.loss != null && s.loss >= 0.05 && b0[s.bestY][s.bestX] === 0) {
      var bb = b0.map(function (row) { return row.slice(); });
      bb[s.bestY][s.bestX] = m.c;
      s.bestFacts = { selfAfter: rvaRepFivePts(bb, m.c, rl),
                      oppAfter:  rvaRepFivePts(bb, 3 - m.c, rl) };
    }
    model.moves.push(s);
    if (s.d) model.analyzed++;
    if (s.grade) {
      model.counts[s.m.c][s.grade]++;
      model.graded[s.m.c]++;
    }
    if (s.reason && model.tac[s.m.c]) model.tac[s.m.c][s.reason] = (model.tac[s.m.c][s.reason] || 0) + 1;
    var skip = !s.grade || !s.d || s.d.forbid || s.d.forced || s.d.terminal || s.d.ended ||
               !(s.crit > 0) || s.lossEff == null;
    if (!skip) {
      model.scored[s.m.c]++;
      model.critSum[s.m.c] += s.crit;
      model.wLoss[s.m.c] += s.crit * s.lossEff;
      model.lossSum[s.m.c] += s.lossEff;
      model.lossSq[s.m.c] += s.lossEff * s.lossEff;
      if (s.crit >= 0.8) {
        model.critN[s.m.c]++;
        if (s.lossEff <= 0.02) model.critHit[s.m.c]++;
      }
      if (s.grade === 'great' || s.grade === 'excellent' || s.grade === 'good') model.good[s.m.c]++;
    } else if (s.d && s.crit === 0 && s.grade) {
      model.decided[s.m.c]++;
    }
    if (s.wrBlackPost != null) {
      if (model.minBlack == null || s.wrBlackPost < model.minBlack) model.minBlack = s.wrBlackPost;
      if (model.maxBlack == null || s.wrBlackPost > model.maxBlack) model.maxBlack = s.wrBlackPost;
    }
        if (s.loss != null && s.loss >= 0.05 && !s.decided) model.swings.push(s);
    model.phases[s.phase].moves.push(s);
  }
  var lastLead = 0;
  model.moves.forEach(function (s) {
    if (s.wrBlackPost == null) return;
    var lead = s.wrBlackPost >= 0.5 ? 1 : 2;
    if (lastLead && lead !== lastLead) model.leadChanges++;
    lastLead = lead;
  });
  model.swings.sort(function (a, b2) { return (b2.loss || 0) - (a.loss || 0); });
  model.keyMoves = model.swings.slice(0, 6);
  return model;
}
function rvaRepSide(model, side) {
  var sc = model.scored[side];
  var avg = sc ? model.lossSum[side] / sc : null;
  var sd = null;
  if (sc) {
    var v = Math.max(0, model.lossSq[side] / sc - avg * avg);
    sd = Math.sqrt(v);
  }
    var cs = model.critSum[side] || 0;
  var wAvg = cs > 0 ? model.wLoss[side] / cs : avg;
  var acc = (wAvg == null) ? null : Math.max(0, Math.min(100, 100 * Math.exp(-2.6 * wAvg)));
  var goodRate = sc ? model.good[side] / sc : null;
  var critN = model.critN[side] || 0, critHit = model.critHit[side] || 0;
  return { side: side, scored: sc, avg: avg, wAvg: wAvg, sd: sd, acc: acc,
    goodRate: goodRate, critN: critN, critHit: critHit,
    critRate: critN ? critHit / critN : null,
    decided: model.decided[side] || 0, tac: model.tac[side] };
}
function rvaRepPhaseSummary(model, p, en) {
  var arr = model.phases[p].moves;
  if (!arr.length) return '';
  var first = arr[0], last = arr[arr.length - 1];
  var start = (first.wrBlackPre == null) ? 0.5 : first.wrBlackPre;
  var end = (last.wrBlackPost == null) ? start : last.wrBlackPost;
  var delta = end - start;
  var trend = en
    ? (delta >= 0.15 ? 'Black clearly expanded the advantage'
      : delta >= 0.05 ? 'Black gained a slight upper hand'
      : delta <= -0.15 ? 'White clearly expanded the advantage'
      : delta <= -0.05 ? 'White gained a slight upper hand'
      : 'the position stayed balanced')
    : (delta >= 0.15 ? '黑方明显扩大优势'
      : delta >= 0.05 ? '黑方略占上风'
      : delta <= -0.15 ? '白方明显扩大优势'
      : delta <= -0.05 ? '白方略占上风'
      : '双方基本均势');
  var worst = null;
  arr.forEach(function (s) {
    if (s.loss != null && (!worst || s.loss > worst.loss)) worst = s;
  });
  var worstTxt = '';
  if (worst && worst.loss >= 0.05) {
    worstTxt = en
      ? ' The biggest swing was move ' + worst.i + ' (' + (worst.m.c === 1 ? 'Black' : 'White') +
        ' ' + coordName(worst.m.x, worst.m.y).toUpperCase() + ', ' + rvaRepGradeName(worst.grade) +
        ', loss ' + rvaRepPct(worst.loss) + ').'
      : '本阶段最大波动出现在第 ' + worst.i + ' 手（' + (worst.m.c === 1 ? '黑' : '白') + ' ' +
        coordName(worst.m.x, worst.m.y).toUpperCase() + '，' + rvaRepGradeName(worst.grade) +
        '，胜率损失 ' + rvaRepPct(worst.loss) + '）。';
  }
  var range = first.i + '–' + last.i;
  var tmpl = en
    ? '{phase} (moves ' + range + '): Black win rate {a} → {b}, {trend}.{worst}'
    : '{phase}（' + range + ' 手）：黑方胜率 {a} → {b}，{trend}。{worst}';
  return rvaRepFill(tmpl, { phase: rvaRepPhaseName(p), a: rvaRepPct(start), b: rvaRepPct(end),
    trend: trend, worst: worstTxt });
}
function rvaRepMoveComment(s, en) {
  if (!s || !s.d) return en ? 'Not analyzed.' : '未分析。';
  var bits = [];
    var rt = rvaRepReasonText(s.reason, s, en);
  if (rt) bits.push(rt);
    if (s.grade) {
    var g = rvaRepPick(RVA_REP_TEXT.grade[s.grade][en ? 'en' : 'zh'], s.i * 7 + s.m.c);
    if (g) bits.push(g);
  }
  if (s.d.terminal && s.d.terminal === s.m.c) {
    bits.push(en ? 'This move completes five and ends the game.' : '这一手完成五连，直接结束对局。');
  } else if (s.d.forced) {
    bits.push(en ? 'White catches a forbidden move and wins.' : '白方抓禁手成功，黑方判负。');
  } else if (s.d.forbid) {
    bits.push(en ? 'Black makes a forbidden move and loses by the rule.' : '黑方走出禁手，按规则判负。');
  } else if (s.bestTxt && s.bestFacts) {
        var bf = s.bestFacts;
    if (bf.selfAfter >= 2) {
      bits.push(en ? 'The engine\'s ' + s.bestTxt + ' makes an open four, which cannot be blocked.'
                   : '引擎首选的 ' + s.bestTxt + ' 会直接做出活四，对手挡不住。');
    } else if (bf.selfAfter >= 1) {
      bits.push(en ? 'The engine\'s ' + s.bestTxt + ' creates a four and forces the answer.'
                   : '引擎首选的 ' + s.bestTxt + ' 能做出冲四，逼对手先应。');
    } else if (s.facts && s.facts.oppBefore >= 1 && bf.oppAfter === 0) {
      bits.push(en ? 'The engine\'s ' + s.bestTxt + ' is the point that blocks the opponent\'s five.'
                   : '引擎首选的 ' + s.bestTxt + ' 正好堵住对手的成五点。');
    }
  } else if (s.facts && s.facts.selfAfter >= 1 && !s.reason && !s.facts.won) {
    bits.push(en ? 'This move also creates a four, so the opponent must answer it.'
                 : '这一手还顺手做出了冲四，对手必须应答。');
  }
      bits.push(rvaRepPick(RVA_REP_TEXT.phase[s.phase][en ? 'en' : 'zh'], (s.i - 1)));
  bits.push(rvaRepPick(RVA_REP_TEXT.situation[rvaRepSituationOf(s)][en ? 'en' : 'zh'], (s.i - 1) + 1));
      if (s.gap != null && s.gap <= RVA_REP_THIN) {
    bits.push(en
      ? 'The second-best move is only ' + rvaRepPct(s.gap) + ' behind, so this grade is within noise.'
      : '次优着只差 ' + rvaRepPct(s.gap) + '，这一手的评级在噪声范围内。');
  }
  return bits.filter(function (t) { return !!t; }).join(' ');
}
function rvaRepSituationOf(s) {
  var wr = (s.wrBlackPost == null) ? 0.5 : s.wrBlackPost;
  var v = (s.m.c === 1) ? wr : 1 - wr;
  if (v >= 0.6) return 'leading';
  if (v <= 0.4) return 'trailing';
  return 'balanced';
}
function rvaRepOpeningNote(en) {
  if (!G.moves || G.moves.length < 3) return '';
  var o = rvaOpeningInfo(G.moves);
  var key = o ? (o.dir ? 'indirect' : 'direct') : 'unknown';
  var seed = G.moves.length ? (G.moves[0].x * 3 + G.moves[0].y) : 0;
  return rvaRepPick(RVA_REP_TEXT.opening[key][en ? 'en' : 'zh'], seed);
}

function rvaBuildDocx() {
  var en = (typeof S !== 'undefined' && S.lang === 'en');
  var n = G.moves.length;
  var nb = 0, nw = 0, analyzed = 0, depthSum = 0, depthN = 0, depthMax = 0;
  for (var i = 1; i <= n; i++) {
    if (G.moves[i - 1].c === 1) nb++; else nw++;
    if (RVA.res[i]) {
      analyzed++;
      var dpD = +RVA.res[i].depth || 0;
      if (dpD > 0) { depthSum += dpD; depthN++; if (dpD > depthMax) depthMax = dpD; }
    }
  }
  var avgDepth = depthN ? (depthSum / depthN).toFixed(1) : '—';
  var now = new Date();
  function z2(v) { return (v < 10 ? '0' : '') + v; }
  var dateTxt = now.getFullYear() + '-' + z2(now.getMonth() + 1) + '-' + z2(now.getDate()) +
                ' ' + z2(now.getHours()) + ':' + z2(now.getMinutes());
  var fileStamp = now.getFullYear() + z2(now.getMonth() + 1) + z2(now.getDate()) + '-' +
                  z2(now.getHours()) + z2(now.getMinutes());

  var BLACK_C = '6C3FA8';
  var WHITE_C = '149BD7';
  var MUTED = '666666';
    var repRule = (typeof BATCH !== 'undefined' && BATCH.cur && batchRuleVal(BATCH.cur) != null)
    ? batchRuleVal(BATCH.cur)
    : ((+S.rule >= 0 && +S.rule <= 2) ? +S.rule : 0);
  var model = rvaRepBuild(repRule);
  var result = rvaRepResult(repRule);
  var side1 = rvaRepSide(model, 1);
  var side2 = rvaRepSide(model, 2);
  var gameName = (typeof BATCH !== 'undefined' && BATCH.cur && BATCH.cur.name) ? BATCH.cur.name : '';

    var body = [];
  body.push(rvaDocxPara([rvaDocxRun('Meter Gomoku', { bold: true, size: 40, color: '1F3A5F' })],
                        { align: 'center', spaceAfter: 40 }));
  body.push(rvaDocxPara([rvaDocxRun(en ? 'Game Quality Report' : '棋局质量评估报告',
                                    { bold: true, size: 28, color: '2E5A88' })],
                        { align: 'center', spaceAfter: 60 }));
  body.push(rvaDocxPara([rvaDocxRun(dateTxt, { size: 20, color: MUTED })],
                        { align: 'center', spaceAfter: 30 }));
  body.push(rvaDocxPara([
    rvaDocxRun(rvaRepT('规则：', 'Rule: '), { bold: true, size: 20, color: '333333' }),
    rvaDocxRun(batchRuleName(repRule), { size: 20, color: '333333' }),
    rvaDocxRun('    ' + rvaRepT('结果：', 'Result: '), { bold: true, size: 20, color: '333333' }),
    rvaDocxRun(en ? result.en : result.zh, { size: 20, color: '333333' })
  ], { align: 'center', spaceAfter: 100 }));
  body.push(rvaDocxImage('rIdImg1', 4600000));
  body.push(rvaDocxPara([
    rvaDocxRun(rvaRepT('局面代码：', 'Position code: '), { bold: true, size: 20, color: '333333' }),
    rvaDocxRun(movesToCode(G.moves), { size: 20, font: 'Consolas' })
  ], { spaceBefore: 80, spaceAfter: 80 }));
  body.push(rvaDocxPara([
    rvaDocxRun(rvaRepT('手数统计：', 'Moves: '), { bold: true, size: 20, color: '333333' }),
    rvaDocxRun(rvaRepT('黑 ' + nb + ' 手 · 白 ' + nw + ' 手 · 已分析 ' + analyzed + ' 手',
                       'Black ' + nb + ' · White ' + nw + ' · analyzed ' + analyzed),
               { size: 20, color: '333333' })
  ], { spaceAfter: 40 }));
  if (gameName) {
    body.push(rvaDocxPara([
      rvaDocxRun(rvaRepT('对局：', 'Game: '), { bold: true, size: 20, color: '333333' }),
      rvaDocxRun(gameName, { size: 20, color: '333333' })
    ], { spaceAfter: 40 }));
  }
  body.push(rvaDocxPara([rvaDocxRun(rvaOpeningText(en),
                                    { size: 20, color: '333333' })], { spaceAfter: 40 }));
  var openNote = rvaRepOpeningNote(en);
  if (openNote) {
    body.push(rvaDocxPara([rvaDocxRun(openNote, { size: 19, color: MUTED })], { spaceAfter: 40 }));
  }
  var first3Txt = '';
  for (var f3 = 0; f3 < Math.min(3, n); f3++) {
    var fm3 = G.moves[f3];
    first3Txt += (f3 ? ' · ' : '') +
      (fm3.c === 1 ? rvaRepT('黑 ', 'B ') : rvaRepT('白 ', 'W ')) +
      coordName(fm3.x, fm3.y).toUpperCase();
  }
  if (first3Txt) {
    body.push(rvaDocxPara([
      rvaDocxRun(rvaRepT('前三手：', 'First three: '), { bold: true, size: 20, color: '333333' }),
      rvaDocxRun(first3Txt, { size: 20, color: '333333' })
    ], { spaceAfter: 40 }));
  }
  body.push(rvaDocxPara([rvaDocxRun(
    rvaRepT('分析引擎：Rapfi（每手 ' + RVA.secs + ' 秒，平均深度 ' + avgDepth + '，最大深度 ' +
            (depthMax || '—') + '）· 由 Meter Gomoku 自动生成',
            'Engine: Rapfi (' + RVA.secs + ' s per move, average depth ' + avgDepth + ', max depth ' +
            (depthMax || '—') + ') · generated by Meter Gomoku'),
    { size: 18, color: MUTED })], { spaceAfter: 120 }));

  var gradeBits = [];
  RVA_REP_GRADES.forEach(function (g) {
    var c = model.counts[1][g.key] + model.counts[2][g.key];
    if (c) gradeBits.push(rvaRepGradeName(g.key) + ' ' + c);
  });
  var topKey = model.keyMoves.length ? model.keyMoves[0] : null;
  var summaryTxt;
  if (en) {
    summaryTxt = result.en + ' ' + n + ' moves in total, ' + analyzed + ' analyzed.';
    if (side1.acc != null) summaryTxt += ' Black accuracy ' + side1.acc.toFixed(1) + '%, good-move rate ' +
      rvaRepPct(side1.goodRate) + '.';
    if (side2.acc != null) summaryTxt += ' White accuracy ' + side2.acc.toFixed(1) + '%, good-move rate ' +
      rvaRepPct(side2.goodRate) + '.';
    if (gradeBits.length) summaryTxt += ' Grade distribution: ' + gradeBits.join(', ') + '.';
    if (topKey) summaryTxt += ' The largest swing was move ' + topKey.i + ' (' +
      (topKey.m.c === 1 ? 'Black' : 'White') + ' ' + coordName(topKey.m.x, topKey.m.y).toUpperCase() +
      ', ' + rvaRepGradeName(topKey.grade) + ', loss ' + rvaRepPct(topKey.loss) + ').';
  } else {
    summaryTxt = result.zh + ' 全局共 ' + n + ' 手，已分析 ' + analyzed + ' 手。';
    if (side1.acc != null) summaryTxt += '黑方准确率 ' + side1.acc.toFixed(1) + '%、好手率 ' +
      rvaRepPct(side1.goodRate) + '；';
    if (side2.acc != null) summaryTxt += '白方准确率 ' + side2.acc.toFixed(1) + '%、好手率 ' +
      rvaRepPct(side2.goodRate) + '。';
    if (gradeBits.length) summaryTxt += '全局评级分布：' + gradeBits.join('、') + '。';
    if (topKey) summaryTxt += '最大转折点在第 ' + topKey.i + ' 手：' +
      (topKey.m.c === 1 ? '黑' : '白') + ' ' + coordName(topKey.m.x, topKey.m.y).toUpperCase() +
      '，评级「' + rvaRepGradeName(topKey.grade) + '」，胜率损失 ' + rvaRepPct(topKey.loss) + '。';
  }
  body.push(rvaDocxPara([rvaDocxRun(rvaRepT('本局速览', 'At a glance'),
                                    { bold: true, size: 24, color: '1F3A5F' })],
                        { spaceBefore: 100, spaceAfter: 60 }));
  body.push(rvaDocxPara([rvaDocxRun(summaryTxt, { size: 21, color: '333333' })], { spaceAfter: 120 }));
  body.push(rvaDocxPageBreak());

    body.push(rvaDocxPara([rvaDocxRun(rvaRepT('全局指标', 'Overall metrics'),
                                    { bold: true, size: 30, color: '1F3A5F' })],
                        { spaceBefore: 0, spaceAfter: 80 }));
  body.push(rvaDocxPara([rvaDocxRun(rvaRepT(
    '每手只用一把尺：相对引擎最佳着损失了多少胜率。尺上面再叠一层五子棋自己的战术事实' +
    '（成五点 / 冲四 / 活四的个数）——胜负已定时胜率会钝化，只剩这一层还看得见' +
    '「明明能成五却没走」。准确率按「这一手还剩多少悬念」加权，已经一边倒的手不计分；' +
    '本报告只评价棋，不产生任何棋手等级分或段位。',
    'Every move is measured by a single number: the win rate given up against the engine\'s best move. ' +
    'On top of that sits the tactical layer that actually decides gomoku — five points, fours and open fours — ' +
    'because once a game is settled the win rate goes flat and only that layer still shows a missed five. ' +
    'Accuracy is weighted by how much was still at stake and settled moves are not scored. ' +
    'No player rating or tier is produced anywhere in this report.'),
    { size: 20, color: '333333' })], { spaceAfter: 100 }));
  var borders = '<w:tblBorders>' + ['top', 'left', 'bottom', 'right', 'insideH', 'insideV'].map(function (sd) {
    return '<w:' + sd + ' w:val="single" w:sz="4" w:space="0" w:color="B9C2CC"/>';
  }).join('') + '</w:tblBorders>';
  var statTbl = ['<w:tbl><w:tblPr><w:tblW w:w="0" w:type="auto"/>' + borders +
                 '<w:tblLayout w:type="fixed"/></w:tblPr>',
                 '<w:tblGrid><w:gridCol w:w="3000"/><w:gridCol w:w="3300"/><w:gridCol w:w="3300"/></w:tblGrid>'];
  statTbl.push(rvaDocxRow([
    rvaDocxCell(rvaRepT('指标', 'Metric'), 3000, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('黑方', 'Black'), 3300, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('白方', 'White'), 3300, { bold: true, align: 'center', shade: 'DCEBF7' })
  ]));
  function statRow(label, v1, v2, color1, color2) {
    statTbl.push(rvaDocxRow([
      rvaDocxCell(label, 3000),
      rvaDocxCell(String(v1), 3300, { align: 'center', color: color1 || '333333' }),
      rvaDocxCell(String(v2), 3300, { align: 'center', color: color2 || '333333' })
    ]));
  }
  statRow(rvaRepT('综合准确率（按悬念加权）', 'Accuracy (stake-weighted)'),
    side1.acc == null ? '—' : side1.acc.toFixed(1) + '%',
    side2.acc == null ? '—' : side2.acc.toFixed(1) + '%', BLACK_C, WHITE_C);
  statRow(rvaRepT('好手率（极佳+优秀+良好）', 'Good-move rate'), rvaRepPct(side1.goodRate),
    rvaRepPct(side2.goodRate), BLACK_C, WHITE_C);
  statRow(rvaRepT('平均胜率损失', 'Average win-rate loss'), rvaRepPct(side1.avg),
    rvaRepPct(side2.avg), BLACK_C, WHITE_C);
  statRow(rvaRepT('关键手命中（损失 ≤2%）', 'Critical-move hits (loss ≤2%)'),
    side1.critN ? (side1.critHit + ' / ' + side1.critN) : '—',
    side2.critN ? (side2.critHit + ' / ' + side2.critN) : '—', BLACK_C, WHITE_C);
  RVA_REP_GRADES.forEach(function (g) {
    statRow(rvaRepGradeName(g.key), model.counts[1][g.key], model.counts[2][g.key],
      g.color, g.color);
  });
  statRow(rvaRepT('有效评分手 / 已定势（不计分）', 'Scored / settled (not scored)'),
    side1.scored + ' / ' + side1.decided, side2.scored + ' / ' + side2.decided);
  statTbl.push('</w:tbl>');
  body.push(statTbl.join(''));
  body.push(rvaDocxPara([rvaDocxRun(' ', { size: 12 })], { spaceAfter: 0 }));

  function sideNarrative(side) {
    var st = side === 1 ? side1 : side2;
    var name = side === 1 ? rvaRepT('黑方', 'Black') : rvaRepT('白方', 'White');
    if (st.acc == null) {
      return en ? name + ': no moves could be scored (settled positions or too few analysed).'
                : name + '：没有可评分的手（局面过早定势，或分析手数不足）。';
    }
    var level = st.acc >= 85 ? '高' : (st.acc >= 65 ? '中' : '偏低');
    var levelEn = st.acc >= 85 ? 'high' : (st.acc >= 65 ? 'moderate' : 'low');
    var txt = en
      ? name + ' accuracy ' + st.acc.toFixed(1) + '% (' + levelEn + '), good-move rate ' +
        rvaRepPct(st.goodRate) + ', average loss ' + rvaRepPct(st.avg) + ' over ' + st.scored + ' scored moves.'
      : name + '准确率 ' + st.acc.toFixed(1) + '%（' + level + '），好手率 ' + rvaRepPct(st.goodRate) +
        '，平均胜率损失 ' + rvaRepPct(st.avg) + '（共 ' + st.scored + ' 手计分）。';
    if (st.critN) {
      txt += en
        ? ' On the ' + st.critN + ' positions where only a couple of moves were good enough, ' +
          st.critHit + ' were found.'
        : '其中 ' + st.critN + ' 个局面只有少数着法不亏，抓住了 ' + st.critHit + ' 个。';
    }
    var blunders = model.counts[side].blunder || 0;
    var mistakes = model.counts[side].mistake || 0;
    var inacc = model.counts[side].inaccuracy || 0;
    if (en) {
      if (blunders) txt += ' There were ' + blunders + ' blunder(s)';
      else if (mistakes) txt += ' There were ' + mistakes + ' mistake(s)';
      else if (inacc) txt += ' There were ' + inacc + ' inaccuracy(ies)';
      else txt += ' No serious errors were found';
      txt += (mistakes || inacc) ? ', which is the main source of lost accuracy.' : '.';
    } else {
      if (blunders) txt += '本局出现 ' + blunders + ' 次败着';
      else if (mistakes) txt += '本局出现 ' + mistakes + ' 次失误';
      else if (inacc) txt += '本局出现 ' + inacc + ' 次不精确';
      else txt += '没有出现明显错误';
      txt += (mistakes || inacc) ? '，这是准确率的主要失分来源。' : '。';
    }
    var tc = st.tac || {};
    var tbits = [];
    if (tc.missFive) tbits.push(en ? tc.missFive + ' missed five' : tc.missFive + ' 次错失成五');
    if (tc.missBlock) tbits.push(en ? tc.missBlock + ' unblocked four' : tc.missBlock + ' 次漏堵冲四');
    if (tc.madeFour) tbits.push(en ? tc.madeFour + ' open four made' : tc.madeFour + ' 次做成活四');
    if (tbits.length) txt += (en ? ' Tactical: ' : '战术：') + tbits.join(en ? ', ' : '，') + (en ? '.' : '。');
    return txt;
  }
  body.push(rvaDocxPara([rvaDocxRun(sideNarrative(1), { size: 20, color: '333333' })], { spaceAfter: 40 }));
  body.push(rvaDocxPara([rvaDocxRun(sideNarrative(2), { size: 20, color: '333333' })], { spaceAfter: 100 }));

    body.push(rvaDocxPara([rvaDocxRun(rvaRepT('棋风画像', 'Style profile'),
                                    { bold: true, size: 24, color: '1F3A5F' })],
                        { spaceBefore: 80, spaceAfter: 60 }));
  function styleLine(side) {
    var st = side === 1 ? side1 : side2;
    var name = side === 1 ? rvaRepT('黑方', 'Black') : rvaRepT('白方', 'White');
    if (st.acc == null) return en ? name + ': not enough data.' : name + '：数据不足。';
    var stability = st.sd == null ? '—' : (st.sd <= 0.04 ? (en ? 'very stable' : '非常稳定')
      : st.sd <= 0.09 ? (en ? 'fairly stable' : '比较稳定') : (en ? 'volatile' : '波动较大'));
    var aggr = 0, total = 0;
    model.moves.forEach(function (s) {
      if (s.m.c !== side || s.wrPre == null || s.wrPost == null) return;
      total++;
      if (s.wrPost - s.wrPre >= 0.02) aggr++;
    });
    var ratio = total ? aggr / total : 0;
    var style = ratio >= 0.45 ? (en ? 'active attacker' : '积极进攻')
      : ratio >= 0.25 ? (en ? 'balanced' : '攻守均衡') : (en ? 'steady defender' : '稳健防守');
    return en
      ? name + ': ' + stability + ', ' + style + '; biggest single loss ' +
        rvaRepPct(maxLossOf(side)) + '.'
      : name + '：' + stability + '，棋风偏' + style + '；单步最大胜率损失 ' + rvaRepPct(maxLossOf(side)) + '。';
  }
  function maxLossOf(side) {
    var m = 0;
    model.moves.forEach(function (s) { if (s.m.c === side && s.loss != null) m = Math.max(m, s.loss); });
    return m;
  }
  body.push(rvaDocxPara([rvaDocxRun(styleLine(1), { size: 20, color: BLACK_C })], { spaceAfter: 40 }));
  body.push(rvaDocxPara([rvaDocxRun(styleLine(2), { size: 20, color: WHITE_C })], { spaceAfter: 100 }));

    body.push(rvaDocxPara([rvaDocxRun(rvaRepT('全局走势', 'Game flow'),
                                    { bold: true, size: 30, color: '1F3A5F' })],
                        { spaceBefore: 220, spaceAfter: 80 }));
  var phaseTbl = ['<w:tbl><w:tblPr><w:tblW w:w="0" w:type="auto"/>' + borders +
                  '<w:tblLayout w:type="fixed"/></w:tblPr>',
                  '<w:tblGrid><w:gridCol w:w="1500"/><w:gridCol w:w="1200"/><w:gridCol w:w="1900"/>' +
                  '<w:gridCol w:w="1900"/><w:gridCol w:w="3100"/></w:tblGrid>'];
  phaseTbl.push(rvaDocxRow([
    rvaDocxCell(rvaRepT('阶段', 'Phase'), 1500, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('手数', 'Moves'), 1200, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('阶段初胜率', 'Start'), 1900, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('阶段末胜率', 'End'), 1900, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('阶段评述', 'Summary'), 3100, { bold: true, align: 'center', shade: 'DCEBF7' })
  ]));
  ['opening', 'middle', 'endgame'].forEach(function (p) {
    var arr = model.phases[p].moves;
    if (!arr.length) return;
    var f = arr[0], l = arr[arr.length - 1];
    var a = (f.wrBlackPre == null) ? 0.5 : f.wrBlackPre;
    var b = (l.wrBlackPost == null) ? a : l.wrBlackPost;
    phaseTbl.push(rvaDocxRow([
      rvaDocxCell(rvaRepPhaseName(p), 1500),
      rvaDocxCell(f.i + '–' + l.i, 1200, { align: 'center' }),
      rvaDocxCell(rvaRepPct(a), 1900, { align: 'center', color: BLACK_C }),
      rvaDocxCell(rvaRepPct(b), 1900, { align: 'center', color: b >= 0.5 ? BLACK_C : WHITE_C }),
      rvaDocxCell(rvaRepT((b - a) >= 0.05 ? '黑方扩大优势' : (b - a) <= -0.05 ? '白方扩大优势' : '基本均势',
                          (b - a) >= 0.05 ? 'Black expanded' : (b - a) <= -0.05 ? 'White expanded' : 'Balanced'),
                  3100)
    ]));
  });
  phaseTbl.push('</w:tbl>');
  body.push(phaseTbl.join(''));
  body.push(rvaDocxPara([rvaDocxRun(' ', { size: 12 })], { spaceAfter: 0 }));
  ['opening', 'middle', 'endgame'].forEach(function (p) {
    var t = rvaRepPhaseSummary(model, p, en);
    if (t) body.push(rvaDocxPara([rvaDocxRun(t, { size: 20, color: '333333' })], { spaceAfter: 40 }));
  });
  var flow = en
    ? 'Lead changed ' + model.leadChanges + ' time(s). Black win rate ranged from ' +
      rvaRepPct(model.minBlack) + ' to ' + rvaRepPct(model.maxBlack) + '.'
    : '全局领先易手 ' + model.leadChanges + ' 次；黑方胜率在 ' + rvaRepPct(model.minBlack) + ' 至 ' +
      rvaRepPct(model.maxBlack) + ' 之间波动。';
  if (result.kind === 'five' && result.winner === 2 && model.maxBlack != null && model.maxBlack >= 0.75) {
    flow += en ? ' White came back from a clearly worse position.' : '白方在明显劣势下完成逆转。';
  } else if (result.kind === 'five' && result.winner === 1 && model.minBlack != null && model.minBlack <= 0.25) {
    flow += en ? ' Black came back from a clearly worse position.' : '黑方在明显劣势下完成逆转。';
  }
  body.push(rvaDocxPara([rvaDocxRun(flow, { size: 20, color: '333333' })], { spaceAfter: 80 }));

    body.push(rvaDocxPara([rvaDocxRun(rvaRepT('关键时刻', 'Key moments'),
                                    { bold: true, size: 24, color: '1F3A5F' })],
                        { spaceBefore: 100, spaceAfter: 60 }));
  if (!model.keyMoves.length) {
    body.push(rvaDocxPara([rvaDocxRun(rvaRepT('没有达到失误阈值的明显转折手。',
                                               'No move exceeded the inaccuracy threshold.'),
                                      { size: 20, color: MUTED })], { spaceAfter: 60 }));
  }
  model.keyMoves.forEach(function (s) {
    var sideTxt = s.m.c === 1 ? rvaRepT('黑方', 'Black') : rvaRepT('白方', 'White');
    var runs = [
      rvaDocxRun(rvaRepT('第 ' + s.i + ' 手 · ' + sideTxt + ' ' +
                         coordName(s.m.x, s.m.y).toUpperCase() + ' · ',
                         'Move ' + s.i + ' · ' + sideTxt + ' ' + coordName(s.m.x, s.m.y).toUpperCase() + ' · '),
                   { bold: true, size: 20, color: s.m.c === 1 ? BLACK_C : WHITE_C }),
      rvaDocxRun(rvaRepGradeName(s.grade), { bold: true, size: 20, color: rvaRepGradeColor(s.grade) }),
      rvaDocxRun(s.reason ? ' · ' + rvaRepReasonTag(s.reason, en) : '',
                 { bold: true, size: 20, color: 'C0392B' }),
      rvaDocxRun(rvaRepT('（胜率损失 ' + rvaRepPct(s.loss) + '）', ' (win-rate loss ' + rvaRepPct(s.loss) + ')'),
                 { size: 20, color: '333333' })
    ];
    body.push(rvaDocxPara(runs, { spaceAfter: 20 }));
    var hasBest = (s.bestWr != null && s.playedWr != null);
    var pre = hasBest ? rvaRepPct(s.bestWr) : '—';
    var post = hasBest ? rvaRepPct(s.playedWr) : '—';
    var evTxt = hasBest
      ? rvaRepT('最佳着胜率 ' + pre + ' → 实战 ' + post, 'Best move ' + pre + ' → played ' + post)
      : '';
    if (s.bestTxt) evTxt += (evTxt ? rvaRepT('；', '; ') : '') +
      rvaRepT('引擎推荐 ' + s.bestTxt, 'engine preferred ' + s.bestTxt);
    if (evTxt) body.push(rvaDocxPara([rvaDocxRun(evTxt, { size: 19, color: '555555' })], { spaceAfter: 20 }));
    body.push(rvaDocxPara([rvaDocxRun(rvaRepMoveComment(s, en), { size: 19, color: '333333' })],
                          { spaceAfter: 30 }));
    if (s.line) body.push(rvaDocxPara([rvaDocxRun(rvaRepT('引擎路线：', 'Engine line: ') + s.line,
                                                  { size: 18, color: '777777', font: 'Consolas' })],
                                      { spaceAfter: 80 }));
  });
  body.push(rvaDocxPara([rvaDocxRun(rvaRepT('逐手分析', 'Move-by-move analysis'),
                                    { bold: true, size: 30, color: '1F3A5F' })],
                        { spaceBefore: 220, spaceAfter: 100 }));
  var tbl = ['<w:tbl><w:tblPr><w:tblW w:w="0" w:type="auto"/>' + borders +
             '<w:tblLayout w:type="fixed"/></w:tblPr>',
             '<w:tblGrid><w:gridCol w:w="520"/><w:gridCol w:w="560"/><w:gridCol w:w="660"/>' +
             '<w:gridCol w:w="800"/><w:gridCol w:w="780"/><w:gridCol w:w="900"/>' +
             '<w:gridCol w:w="900"/><w:gridCol w:w="3518"/></w:tblGrid>'];
  var head = rvaDocxRow([
    rvaDocxCell(rvaRepT('手数', 'No.'), 520, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('走子', 'Side'), 560, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('坐标', 'Move'), 660, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('胜率', 'Win %'), 800, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('分数', 'Eval'), 780, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('评级', 'Grade'), 900, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('动态变化', 'Change'), 900, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('详细分析', 'Analysis'), 3518, { bold: true, align: 'center', shade: 'DCEBF7' })
  ]);
  tbl.push(head);

  for (var mi = 1; mi <= n; mi++) {
    var m = G.moves[mi - 1];
    var d = RVA.res[mi] || null;
    var fkind = (d && d.forbid) ? d.forbid : '';
    var forced = !!(d && d.forced);
    var mv = rvaMoverVal(d, m);
    var ms = model.moves[mi - 1];
    var chgTxt = (ms && ms.loss != null)
      ? rvaRepT('损失 ', 'Loss ') + rvaRepPct(ms.loss)
      : '—';
        if (ms && ms.decided && !(ms.loss != null && ms.loss >= 0.10)) {
      chgTxt = rvaRepT('已定势', 'Settled');
    }
    var anaTxt = '—';
    if (d) {
      if (forced) {
        var fxy = (d.fx >= 0) ? coordName(d.fx, d.fy).toUpperCase() : '-';
        anaTxt = (fkind === 'multi')
          ? rvaRepT('白方下一手有多个成五点（含 ' + fxy + '），黑方无法全防，白方胜',
                    'White has multiple immediate five points (incl. ' + fxy + '); Black cannot block all; White wins')
          : rvaRepT('白方抓禁手：黑方唯一防点 ' + fxy + ' 为' + rvaRepForbid(fkind) + '，黑方判负，白方胜',
                    'White catches a forbidden move: Black\'s only block ' + fxy + ' is a ' +
                    rvaRepForbid(fkind) + '; Black loses, White wins');
      } else if (fkind) {
        anaTxt = rvaRepForbid(fkind) + rvaRepT('，白方胜（黑方禁手判负）', '; White wins (Black forfeits by a forbidden move)');
      } else {
        var bits = [];
        if (d.depth) bits.push('d' + d.depth);
        if (d.nodes) bits.push(rvaFmtNodes(d.nodes));
        if (d.pv) bits.push(d.pv);
        anaTxt = bits.length ? bits.join(' · ') : (rvaRepT('已分析', 'Analyzed'));
      }
    } else {
      anaTxt = rvaRepT('未分析', 'Not analyzed');
    }
    if (d && d.kind && d.kline && d.kline.length >= 2) {
      anaTxt += (anaTxt && anaTxt !== '—' ? ' · ' : '') + d.kind + ' ' +
                rvaRepT(d.kline.length + ' 手杀', 'mate in ' + d.kline.length);
    }
    if (ms && ms.bestTxt && ms.loss != null && ms.loss >= 0.05) {
      anaTxt += rvaRepT(' · 更优 ', ' · better ') + ms.bestTxt;
    }
    if (ms && ms.reason) {
      anaTxt = rvaRepReasonTag(ms.reason, en) + (anaTxt === '—' ? '' : ' · ' + anaTxt);
    }
    var sideTxt = (m.c === 1) ? rvaRepT('黑', 'Black') : rvaRepT('白', 'White');
    var rowCol = (m.c === 1) ? BLACK_C : WHITE_C;
    var gtxt = (ms && ms.grade) ? rvaRepGradeName(ms.grade) : '—';
    var gcol = (ms && ms.grade) ? rvaRepGradeColor(ms.grade) : rowCol;
    tbl.push(rvaDocxRow([
      rvaDocxCell(String(mi), 520, { align: 'center', color: rowCol }),
      rvaDocxCell([rvaDocxRun(sideTxt, { bold: true, size: 18, color: rowCol })],
                  560, { align: 'center' }),
      rvaDocxCell(coordName(m.x, m.y).toUpperCase(), 660, { align: 'center', color: rowCol }),
      rvaDocxCell(rvaWinTxt(mv.wr), 800, { align: 'center', color: rowCol }),
      rvaDocxCell(mv.ev == null ? '-' : scoreTxt(mv.ev), 780, { align: 'center', color: rowCol }),
      rvaDocxCell([rvaDocxRun(gtxt, { bold: true, size: 17, color: gcol })],
                  900, { align: 'center' }),
      rvaDocxCell(chgTxt, 900, { align: 'left', size: 17, color: rowCol }),
      rvaDocxCell(anaTxt, 3518, { align: 'left', size: 17, color: rowCol })
    ]));
  }
  tbl.push('</w:tbl>');
  body.push(tbl.join(''));
  body.push(rvaDocxPara([rvaDocxRun(' ', { size: 12 })], { spaceAfter: 0 }));

  // Kill scan summary: positions where the engine proved a forced VCF/VCT win.
  var killRows = [];
  for (var ki = 1; ki <= n; ki++) {
    var kd = RVA.res[ki];
    if (kd && kd.kind && kd.kline && kd.kline.length >= 2) killRows.push(ki);
  }
  if (killRows.length) {
    body.push(rvaDocxPara([rvaDocxRun(rvaRepT('算杀扫描（VCF / VCT）', 'Kill scan (VCF / VCT)'),
                                      { bold: true, size: 24, color: '1F3A5F' })],
                          { spaceBefore: 200, spaceAfter: 60 }));
    body.push(rvaDocxPara([rvaDocxRun(rvaRepT(
      '只扫描一方明显占优或出现明显失误的位置：这些位置存在可执行的强制杀（VCF = 连续冲四，VCT = 冲四 + 活三）。',
      'Only positions where one side is clearly ahead or a clear blunder occurred: a forced kill exists there (VCF = continuous fours, VCT = fours plus open threes).'),
      { size: 19, color: '666666' })], { spaceAfter: 40 }));
    killRows.forEach(function (kr) {
      var kx = RVA.res[kr], kmv = G.moves[kr - 1];
      var kwho = kmv.c === 1 ? rvaRepT('黑方', 'Black') : rvaRepT('白方', 'White');
      var katk = kmv.c === 1 ? rvaRepT('黑方', 'Black') : rvaRepT('白方', 'White');
      body.push(rvaDocxPara([
        rvaDocxRun(rvaRepT('第 ' + kr + ' 手 · ' + kwho + ' · ', 'Move ' + kr + ' · ' + kwho + ' · '),
                   { bold: true, size: 19, color: kmv.c === 1 ? BLACK_C : WHITE_C }),
        rvaDocxRun(kx.kind + ' · ' + rvaRepT(kx.kline.length + ' 手杀', 'mate in ' + kx.kline.length),
                   { size: 19, color: 'C0392B' }),
        rvaDocxRun(rvaRepT('（进攻方 ' + katk + '）', ' (attacker ' + katk + ')'),
                   { size: 18, color: '555555' })
      ], { spaceAfter: 20 }));
    });
  }

    body.push(rvaDocxPara([rvaDocxRun(rvaRepT('双方表现与建议', 'Performance and advice'),
                                    { bold: true, size: 30, color: '1F3A5F' })],
                        { spaceBefore: 220, spaceAfter: 80 }));
  function sideAdvice(side) {
    var st = side === 1 ? side1 : side2;
    var name = side === 1 ? rvaRepT('黑方', 'Black') : rvaRepT('白方', 'White');
    var out = [];
    if (st.acc == null) {
      out.push(en ? name + ': not enough analyzed moves for a full evaluation.'
                  : name + '：已分析手数不足，暂不做完整评价。');
      return out;
    }
    var lvl = st.acc >= 82 ? 'high' : (st.acc >= 62 ? 'mid' : 'low');
    out.push(en
      ? name + ' accuracy ' + st.acc.toFixed(1) + '%, good-move rate ' +
        rvaRepPct(st.goodRate) + ', scored moves ' + st.scored + '.'
      : name + '准确率 ' + st.acc.toFixed(1) + '%，好手率 ' +
        rvaRepPct(st.goodRate) + '，有效评分手 ' + st.scored + ' 手。');
    var c = model.counts[side];
    var bestLossMove = null;
    model.moves.forEach(function (s) {
      if (s.m.c !== side || s.loss == null) return;
      if (!bestLossMove || s.loss > bestLossMove.loss) bestLossMove = s;
    });
    out.push(en
      ? 'Highlights: ' + (c.great + c.excellent) + ' great/excellent moves; ' +
        (bestLossMove ? 'the largest single loss was move ' + bestLossMove.i + ' (' +
          coordName(bestLossMove.m.x, bestLossMove.m.y).toUpperCase() + ', ' +
          rvaRepPct(bestLossMove.loss) + ').' : 'no significant loss was found.')
      : '亮点：极佳与优秀共 ' + (c.great + c.excellent) + ' 手；' +
        (bestLossMove ? '单步最大胜率损失出现在第 ' + bestLossMove.i + ' 手（' +
          coordName(bestLossMove.m.x, bestLossMove.m.y).toUpperCase() + '，' +
          rvaRepPct(bestLossMove.loss) + '）。' : '没有出现明显损失。'));
    out.push((en ? 'Advice: ' : '建议：') +
      rvaRepPick(RVA_REP_TEXT.advice[lvl][en ? 'en' : 'zh'], n + side * 17));
    if (c.blunder) {
      out.push(en
        ? 'There were ' + c.blunder + ' blunder(s); slow down and verify forcing replies before committing.'
        : '本局有 ' + c.blunder + ' 次败着，落子前建议先检查对手的冲四、活三与禁手反击。');
    }
    return out;
  }
  [1, 2].forEach(function (side) {
    var arr = sideAdvice(side);
    arr.forEach(function (txt, idx) {
      body.push(rvaDocxPara([rvaDocxRun(txt, {
        size: idx === 0 ? 21 : 20,
        bold: idx === 0,
        color: side === 1 ? BLACK_C : WHITE_C
      })], { spaceAfter: 40 }));
    });
    body.push(rvaDocxPara([rvaDocxRun(' ', { size: 12 })], { spaceAfter: 0 }));
  });

    body.push(rvaDocxPara([rvaDocxRun(rvaRepT('评估方法', 'Methodology'),
                                    { bold: true, size: 24, color: '1F3A5F' })],
                        { spaceBefore: 120, spaceAfter: 60 }));
  var methodLines = en
    ? [
      '1. Search: Rapfi, ' + RVA.secs + ' s per move, single-PV at full strength (no multi-PV dilution), TT carried over from the previous position. Both the best move and the played move are valued on the position after they are played, then normalised to the mover\'s view - the post-move position is exactly the next move\'s input, so consecutive moves share one search (the same convention public renju review tools use).',
      '2. Loss: win rate given up against the engine\'s best move. Bands (1 percentage point of engine repeatability is absorbed): Great ≤1.5%, Excellent ≤3.5%, Good ≤6.5%, Inaccuracy ≤11.5%, Mistake ≤21.5%, Blunder beyond that.',
      '3. Tactical layer: five-point counts are read straight off the board. A missed five, an unblocked four, or an open four made for yourself overrides the statistical grade — this is where a 99% position hides a real error.',
      '4. Accuracy: 100 × e^(−2.6 × stake-weighted mean loss). Terminal, forbidden, forced and settled moves carry no weight; settled means the mover was already at ≥95% or ≤5%.',
      '5. Budget: a settled position gets 35% of the per-move time (extra depth cannot change its grade); the time saved is spent on a second pass that re-searches the costliest moves at double budget.',
      '6. Cross-check: each key move is re-searched with two root candidates, and the gap to the runner-up is reported. A gap under 2.5 points means several moves are practically equal there, so the grade sits inside noise — the comment says so instead of pretending certainty.',
      '7. No player rating: the report grades moves, not people. Text is composed from grade / tactical fact / phase templates, so the same game always yields the same report.'
    ]
    : [
      '1. 搜索：Rapfi，每手 ' + RVA.secs + ' 秒，单 PV 满强度（不做多 PV 分摊），置换表从上一局面延续。最优着与实战着都以「落子后的局面」估值，再统一翻回走子方视角——同一局里实下点之后的局面正是下一手的输入，相邻两手续用一次搜索（公开的连珠复评工具也是这个口径）。',
      '2. 损失：相对引擎最佳着少掉的胜率；分档时已吸收 1 个百分点（引擎在固定预算下的重复性误差）——极佳 ≤1.5%、优秀 ≤3.5%、良好 ≤6.5%、不精确 ≤11.5%、失误 ≤21.5%、败着 >21.5%。',
      '3. 战术层：直接从棋盘上数「下一手能成五的点」。错失成五、漏堵冲四、给对方做出活四，都会直接改写评级——这正是 99% 的局面里还能藏住真失误的地方。',
      '4. 准确率：100 × e^(−2.6 × 按悬念加权的平均损失)。终局手、禁手手、被迫手与已定势手不计权重；「已定势」指走子方最佳着已在 ≥95% 或 ≤5%。',
      '5. 预算：已定势的局面只给每手时间的 35%（再深也改不了评级），省下的时间用于第二遍——把损失最大的几手按双倍预算重算。',
      '6. 复核：关键手再跑一次「两个根候选」的搜索，量出与次优着的差距。差距小于 2.5 个百分点说明那里几个着法价值相当，评级落在噪声里——评语会直接说明，而不是假装确定。',
      '7. 不做棋手评级：报告只评棋、不评人。文字由「评级 + 战术事实 + 阶段」模板组合生成，同一局棋永远得到同一份报告。'
    ];
  methodLines.forEach(function (t) {
    body.push(rvaDocxPara([rvaDocxRun(t, { size: 19, color: '333333' })], { spaceAfter: 40 }));
  });

    body.push(rvaDocxPara([rvaDocxRun(
    rvaRepT('注：胜率为引擎在每手限定时间内的估计值，分数为黑方视角（正数黑优、负数白优）。报告由 Meter Gomoku 自动生成。',
            'Note: win rates are engine estimates within the per-move time limit; evals are from Black\'s point of view (positive = Black better). Generated by Meter Gomoku.'),
    { size: 18, color: MUTED })], { spaceBefore: 180, spaceAfter: 0 }));

    var hasChart = (analyzed > 0 && n > 0);
  if (hasChart) {
    body.push(rvaDocxSectionPortrait());
    body.push(rvaDocxPara([rvaDocxRun(rvaRepT('走势图', 'Trend chart'),
                                      { bold: true, size: 30, color: '1F3A5F' })],
                          { align: 'center', spaceAfter: 40 }));
    var chartDesc = rvaRepT(
      (RVA.chart === 'bar' ? '柱状图' : '曲线图') + ' · ' + (RVA.show === 'eval' ? '评估' : '胜率') +
      ' · ' + (RVA.mode === 'both' ? '黑白' : RVA.mode === 'black' ? '只黑' : '只白') +
      '（第 1-' + n + ' 手，红色虚线标记当前第 ' + n + ' 手）',
      (RVA.chart === 'bar' ? 'Bar chart' : 'Line chart') + ' · ' + (RVA.show === 'eval' ? 'Evaluation' : 'Win rate') +
      ' · ' + (RVA.mode === 'both' ? 'Black & White' : RVA.mode === 'black' ? 'Black only' : 'White only') +
      ' (moves 1-' + n + ', red dashed line marks current move ' + n + ')');
    body.push(rvaDocxPara([rvaDocxRun(chartDesc, { size: 20, color: MUTED })],
                          { align: 'center', spaceAfter: 60 }));
    body.push(rvaDocxImage2('rIdImg2', 10332720, 4003929, 'chart.png', 2));
  }

  var sect = hasChart
    ? '<w:sectPr><w:pgSz w:w="16838" w:h="11906" w:orient="landscape"/>' +
      '<w:pgMar w:top="720" w:right="283" w:bottom="720" w:left="283" ' +
      'w:header="440" w:footer="440" w:gutter="0"/></w:sectPr>'
    : '<w:sectPr><w:pgSz w:w="11906" w:h="16838"/>' +
      '<w:pgMar w:top="1134" w:right="1134" w:bottom="1134" w:left="1134" ' +
      'w:header="720" w:footer="720" w:gutter="0"/></w:sectPr>';
  var doc = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>' +
    '<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main" ' +
    'xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships" ' +
    'xmlns:wp="http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing" ' +
    'xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main" ' +
    'xmlns:pic="http://schemas.openxmlformats.org/drawingml/2006/picture">' +
    '<w:body>' + body.join('') + sect + '</w:body></w:document>';

  var contentTypes = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>' +
    '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">' +
    '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>' +
    '<Default Extension="xml" ContentType="application/xml"/>' +
    '<Default Extension="png" ContentType="image/png"/>' +
    '<Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/>' +
    '</Types>';
  var rels = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>' +
    '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">' +
    '<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/>' +
    '</Relationships>';
  var docRels = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>' +
    '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">' +
    '<Relationship Id="rIdImg1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/image" Target="media/board.png"/>' +
    '<Relationship Id="rIdImg2" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/image" Target="media/chart.png"/>' +
    '</Relationships>';

  var pngUrl = rvaExportBoardPng();
  var png = rvaU8FromDataUrl(pngUrl);
  var chartPng = rvaU8FromDataUrl(rvaExportChartPng(en));
  var zip = rvaZipStore([
    { name: '[Content_Types].xml', data: new TextEncoder().encode(contentTypes) },
    { name: '_rels/.rels', data: new TextEncoder().encode(rels) },
    { name: 'word/document.xml', data: new TextEncoder().encode(doc) },
    { name: 'word/_rels/document.xml.rels', data: new TextEncoder().encode(docRels) },
    { name: 'word/media/board.png', data: png },
    { name: 'word/media/chart.png', data: chartPng }
  ]);
  var b64 = rvaB64FromU8(zip);
  return {
    name: 'Meter-analysis-' + fileStamp + '.docx',
    data: 'data:application/vnd.openxmlformats-officedocument.wordprocessingml.document;base64,' + b64,
    bytes: zip.length
  };
}

function rvaExportAnalysis() {
  if (!G.moves.length) { rvaStatus(rvaT('exportEmpty')); return; }
  var btn = rvaEl('rvaExport');
  if (btn) btn.disabled = true;
  rvaStatus(rvaT('exporting'));
  setTimeout(function () {
    try {
      var out = rvaBuildDocx();
      if (HOST) {
        tellHost({ type: 'saveDocx', name: out.name, data: out.data });
      } else {
        var a = document.createElement('a');
        a.href = out.data;
        a.download = out.name;
        document.body.appendChild(a);
        a.click();
        document.body.removeChild(a);
        rvaStatus(rvaT('exportOk', { p: out.name }));
      }
    } catch (e) {
      rvaStatus(rvaT('exportFail'));
      rvaLog(rvaRepT('导出失败：', 'Export failed: ') + (e && e.message ? e.message : e), true);
    }
    if (btn) btn.disabled = false;
  }, 20);
}

function rvaChartCss(name) {
  try { return getComputedStyle(document.body).getPropertyValue(name).trim() || '#888'; }
  catch (e) { return '#888'; }
}

function rvaTraceSmooth(ctx, pts) {
  if (!pts.length) return;
  ctx.beginPath();
  ctx.moveTo(pts[0].x, pts[0].y);
  if (pts.length === 1) { ctx.lineTo(pts[0].x + 0.1, pts[0].y); return; }
  for (var i = 0; i < pts.length - 1; i++) {
    var p0 = pts[i - 1] || pts[i], p1 = pts[i], p2 = pts[i + 1], p3 = pts[i + 2] || p2;
    ctx.bezierCurveTo(p1.x + (p2.x - p0.x) / 6, p1.y + (p2.y - p0.y) / 6,
                      p2.x - (p3.x - p1.x) / 6, p2.y - (p3.y - p1.y) / 6,
                      p2.x, p2.y);
  }
}

function rvaAxisScore(v) {
  var av = Math.abs(v);
  if (av < 0.5) return '0';
  var s = (av >= 1000) ? (Math.round(av / 100) / 10 + 'K') : String(Math.round(av));
  return (v > 0 ? '+' : '-') + s;
}

function rvaDrawChart() {
  var cv = rvaEl('rvaChart');
  if (!cv) return;
  var vw = (cv.parentElement ? cv.parentElement.clientWidth : 0) || cv.clientWidth || 0;
  if (vw < 20) vw = 320;
  var n = rvaAllMoves().length;
  var MV = rvaAllMoves();
  rvaRangeEnsure();
  var lo = n ? RVA.vA : 0, hi = n ? RVA.vB : 0;
  var units = n ? (hi - lo + 1) : 0;
  var barBoth = (RVA.chart === 'bar' && RVA.mode === 'both');
    var W = Math.round(vw);
    var vh = window.innerHeight || 800;
  var H;
  if (RVC_MODE) H = Math.max(180, (cv.parentElement ? cv.parentElement.clientHeight : 0) || (vh - 150));
  else H = (vh < 700) ? 196 : (vh < 800 ? 236 : 276);
  cv.style.width = W + 'px';
  cv.style.height = H + 'px';
  var dpr = Math.max(2, window.devicePixelRatio || 1);
  var pixW = Math.round(W * dpr), pixH = Math.round(H * dpr);
  if (cv.width !== pixW) cv.width = pixW;
  if (cv.height !== pixH) cv.height = pixH;
  var ctx = cv.getContext('2d');
  if (!ctx) return;
  ctx.setTransform(1, 0, 0, 1, 0, 0);
  ctx.clearRect(0, 0, cv.width, cv.height);
  ctx.scale(dpr, dpr);

  var evalMode = (RVA.show === 'eval');
  var barEvalOnly = (RVA.chart === 'bar' && evalMode && !barBoth);
  var padL = (barBoth && !evalMode) ? 10 : (evalMode ? 46 : 36);
  var padR = 12;
  var padT = (RVA.chart === 'bar') ? (barBoth ? 24 : (evalMode ? 22 : 20)) : 26;
  var padB = barBoth ? 46 : 44;
  var x0 = padL, x1 = W - padR, y0 = padT, y1 = H - padB;
  var pw = Math.max(20, x1 - x0), ph = Math.max(20, y1 - y0);
  var sub = rvaChartCss('--sub'), border = rvaChartCss('--border');

  function yPct(v) { return y1 - ph * Math.max(0, Math.min(1, v)); }

      var evRange = 100, evStep = 20;
  if (evalMode) {
    var mxE = 0;
    for (var mi = lo; mi <= hi; mi++) {
      var md = RVA.res[mi];
      if (!md || typeof md.ev !== 'number' || !isFinite(md.ev)) continue;
      if (Math.abs(md.ev) > RAPFI_EVAL_MAX) continue;
      mxE = Math.max(mxE, Math.abs(md.ev));
    }
    var ns = niceCurveScale(mxE || 100);
    evRange = ns.range; evStep = ns.step;
  }
  function yEval(v) {
    if (!isFinite(v)) v = 0;
    if (Math.abs(v) > RAPFI_EVAL_MAX) {
      var d = Math.max(0, Math.min(1,
        (Math.abs(v) - RAPFI_EVAL_MAX) / (RAPFI_MATE - RAPFI_EVAL_MAX)));
      var band = 0.08 * (1 - d);
      return y0 + ph * ((v > 0) ? band : (1 - band));
    }
    var t = (evRange - v) / (2 * evRange);
    return y0 + ph * Math.max(0, Math.min(1, t));
  }
  function yAxisVal(v) { return evalMode ? yEval(v) : yPct(v); }
  function yZero() { return evalMode ? yEval(0) : y1; }

    ctx.font = '9px sans-serif';
  ctx.textBaseline = 'middle';
  var zeroLineDrawn = false;
  if (!evalMode) {
    for (var gi = 0; gi <= 4; gi++) {
      var gv = 1 - gi / 4, gy = yPct(gv);
      var isZero = (gi === 4);
      if (isZero) zeroLineDrawn = true;
      ctx.strokeStyle = isZero ? sub : border;
      ctx.globalAlpha = isZero ? 0.72 : 1;
      ctx.lineWidth = isZero ? 1.7 : 1;
      ctx.beginPath(); ctx.moveTo(x0, gy); ctx.lineTo(x1, gy); ctx.stroke();
      ctx.globalAlpha = 1;
      if (!barBoth) {
        ctx.fillStyle = sub;
        ctx.textAlign = 'right';
        ctx.fillText(Math.round(gv * 100) + '%', x0 - 6, gy);
      }
    }
  } else {
    var nt = Math.max(1, Math.round(evRange / evStep));
    for (var gk = -nt; gk <= nt; gk++) {
      var ge = gk * evStep;
      if (Math.abs(ge) < 1e-9) ge = 0;
      var gey = yEval(ge);
      var isZ = (ge === 0);
      if (isZ) zeroLineDrawn = true;
      ctx.strokeStyle = isZ ? sub : border;
      ctx.globalAlpha = isZ ? 0.72 : 1;
      ctx.lineWidth = isZ ? 1.7 : 1;
      ctx.beginPath(); ctx.moveTo(x0, gey); ctx.lineTo(x1, gey); ctx.stroke();
      ctx.globalAlpha = 1;
      ctx.fillStyle = sub;
      ctx.textAlign = 'right';
      ctx.fillText(rvaAxisScore(ge), x0 - 6, gey);
    }
  }

  if (!n) {
    ctx.fillStyle = sub;
    ctx.font = '11px sans-serif';
    ctx.textAlign = 'center';
    ctx.textBaseline = 'middle';
    ctx.fillText(rvaT('chartEmpty'), (x0 + x1) / 2, (y0 + y1) / 2);
    RVA.geo = null;
    rvaRangeSyncUI();
    return;
  }

  function xBarAt(i) { return x0 + (pw / Math.max(1, units)) * (i - lo + 0.5); }
  function xLineAt(i) { return units <= 1 ? x0 + pw / 2 : x0 + pw * ((i - lo) / (units - 1)); }
  var step = 1;
  [1, 2, 4, 5, 10, 20].some(function (s) { step = s; return units / s <= 10; });
  var problems = {};
  for (var qi = lo; qi <= hi; qi++) {
    var qd = RVA.res[qi];
    if (qd && qd.quality && qd.quality !== 'best' && qd.quality !== 'good') problems[qi] = 1;
  }

  ctx.font = '9px sans-serif';
  ctx.textAlign = 'center';
  ctx.textBaseline = 'top';
    var perBarNum = barBoth && units <= 20;
  if (!perBarNum) {
    var usedX = [];
        for (var pi = lo; pi <= hi; pi++) {
      if ((pi - lo) % step !== 0 && pi !== hi) continue;
      var tx = (RVA.chart === 'bar') ? xBarAt(pi) : xLineAt(pi);
      usedX.push(tx);
      ctx.fillStyle = problems[pi] ? '#ff5a5a' : sub;
      ctx.fillText(String(pi), tx, y1 + 7);
      if (problems[pi]) {
        ctx.beginPath();
        ctx.moveTo(tx - 3, y1 + 3);
        ctx.lineTo(tx + 3, y1 + 3);
        ctx.lineTo(tx, y1 - 1);
        ctx.closePath();
        ctx.fill();
      }
    }
        for (var pj = lo; pj <= hi; pj++) {
      if (!problems[pj] || ((pj - lo) % step === 0) || pj === hi) continue;
      var px = (RVA.chart === 'bar') ? xBarAt(pj) : xLineAt(pj);
      var clash = false;
      for (var ux = 0; ux < usedX.length; ux++) if (Math.abs(px - usedX[ux]) < 13) { clash = true; break; }
      if (clash) continue;
      usedX.push(px);
      ctx.fillStyle = '#ff5a5a';
      ctx.fillText(String(pj), px, y1 + 7);
      ctx.beginPath();
      ctx.moveTo(px - 3, y1 + 3);
      ctx.lineTo(px + 3, y1 + 3);
      ctx.lineTo(px, y1 - 1);
      ctx.closePath();
      ctx.fill();
    }
  }
  RVA.geo = { x0: x0, x1: x1, y0: y0, y1: y1, n: n, lo: lo, hi: hi, units: units,
              pw: pw, ph: ph, pts: [], step: step };

  rvaRangeSyncUI();

        var trackH = 8.75;
  var sy = RVC_MODE ? (H - trackH * 1.5) : (H - 9);
  var sx0 = x0 + 2, sx1 = x1 - 2;
  function sPos(i) {
    return n <= 1 ? (sx0 + sx1) / 2 : sx0 + (sx1 - sx0) * ((i - 1) / (n - 1));
  }
  function rrect(x, y, w, h, r) {
    if (w < 1) w = 1;
    r = Math.min(r, h / 2, w / 2);
    ctx.beginPath();
    ctx.moveTo(x + r, y);
    ctx.arcTo(x + w, y, x + w, y + h, r);
    ctx.arcTo(x + w, y + h, x, y + h, r);
    ctx.arcTo(x, y + h, x, y, r);
    ctx.arcTo(x, y, x + w, y, r);
    ctx.closePath();
  }
  ctx.save();
  rrect(sx0, sy - trackH / 2, sx1 - sx0, trackH, trackH / 2);
  ctx.fillStyle = 'rgba(127,127,127,.42)';
  ctx.fill();
  var hxA = sPos(lo), hxB = sPos(hi);
  if (hxB > hxA + 1) {
    rrect(hxA, sy - trackH / 2, hxB - hxA, trackH, trackH / 2);
    ctx.fillStyle = 'rgba(63,179,240,.52)';
    ctx.fill();
  }
  [hxA, hxB].forEach(function (hx) {
    ctx.beginPath();
    ctx.arc(hx, sy, 5.2, 0, Math.PI * 2);
    ctx.fillStyle = '#3fb3f0';
    ctx.fill();
    ctx.lineWidth = 1;
    ctx.strokeStyle = 'rgba(255,255,255,.92)';
    ctx.stroke();
  });
  ctx.restore();
  RVA.geo.slider = { y: sy, x0: sx0, x1: sx1, h: trackH, r: 6.3 };

  if (RVA.chart === 'line') {
    var BLK = '#7a5af8', WHT = '#7fd0f7';
    var ptsB = [], ptsW = [], pts = [];
    for (var i2 = lo; i2 <= hi; i2++) {
      var d2 = RVA.res[i2];
      if (!d2) continue;
      var xx = xLineAt(i2);
      var yyB, yyW;
      if (evalMode) {
        if (typeof d2.ev !== 'number' || !isFinite(d2.ev)) continue;
        yyB = yEval(d2.ev); yyW = yEval(-d2.ev);
      } else {
        if (typeof d2.wr !== 'number' || !isFinite(d2.wr)) continue;
        yyB = yPct(d2.wr); yyW = yPct(1 - d2.wr);
      }
      ptsB.push({ x: xx, y: yyB });
      ptsW.push({ x: xx, y: yyW });
      pts.push({ i: i2, x: xx, yB: yyB, yW: yyW });
    }
    RVA.geo.pts = pts;
    var baseY = evalMode ? yEval(0) : yPct(0.5);
    function areaFill(pts, color, alpha) {
      if (pts.length < 2) return;
      ctx.save();
      rvaTraceSmooth(ctx, pts);
      ctx.lineTo(pts[pts.length - 1].x, baseY);
      ctx.lineTo(pts[0].x, baseY);
      ctx.closePath();
      ctx.fillStyle = color;
      ctx.globalAlpha = alpha;
      ctx.fill();
      ctx.restore();
    }
    if (RVA.mode !== 'white') areaFill(ptsB, 'rgba(122,90,248,.16)', 1);
    if (RVA.mode !== 'black') areaFill(ptsW, 'rgba(127,208,247,.20)', 1);
    function strokeLine(pts, color) {
      if (!pts.length) return;
      ctx.save();
      rvaTraceSmooth(ctx, pts);
      ctx.strokeStyle = color;
      ctx.lineWidth = 2;
      ctx.lineJoin = 'round'; ctx.lineCap = 'round';
      ctx.stroke();
      ctx.restore();
    }
    if (RVA.mode !== 'white') strokeLine(ptsB, BLK);
    if (RVA.mode !== 'black') strokeLine(ptsW, WHT);

        function linePointLabel(p, ser, hot) {
      var d = RVA.res[p.i];
      if (!d) return;
      var wr = (typeof d.wr === 'number' && isFinite(d.wr)) ? d.wr : null;
      var ev = (typeof d.ev === 'number' && isFinite(d.ev)) ? d.ev : NaN;
      var wrTxt = (wr == null) ? '-' : (Math.round((ser === 'w' ? 1 - wr : wr) * 100) + '%');
      var evTxt = isFinite(ev) ? scoreTxt(ser === 'w' ? -ev : ev) : '-';
      var color = (ser === 'b') ? '#a08bff' : '#7fd0f7';
      var fs = hot ? 9.0 : 7.4;
      var y = (ser === 'b') ? p.yB : p.yW;
      var above = (ser === 'b');
      if (ser === 'b' && y < y0 + 24) above = false;
      if (ser === 'w' && y + (hot ? 26 : 18) > y1 - 2) above = true;
            if (units > 22 && !hot) {
        ctx.beginPath();
        ctx.arc(p.x, y, 1.6, 0, Math.PI * 2);
        ctx.fillStyle = color;
        ctx.fill();
        return;
      }
      ctx.font = '700 ' + fs.toFixed(1) + 'px "Segoe UI",system-ui,sans-serif';
      ctx.textAlign = 'center';
      ctx.textBaseline = above ? 'bottom' : 'top';
      ctx.fillStyle = color;
            var halo = rvaChartCss('--chip');
      function putLineTxt(txt, ty) {
        ctx.strokeStyle = halo;
        ctx.lineWidth = hot ? 3.2 : 2.6;
        ctx.lineJoin = 'round';
        ctx.strokeText(txt, p.x, ty);
        ctx.fillText(txt, p.x, ty);
      }
      if (hot) {
                if (above) {
          putLineTxt(evTxt, y - 19);
          putLineTxt(wrTxt, y - 9);
        } else {
          putLineTxt(wrTxt, y + 9);
          putLineTxt(evTxt, y + 19);
        }
      } else {
                putLineTxt(evalMode ? evTxt : wrTxt, above ? (y - 8) : (y + 8));
      }
      ctx.beginPath();
      ctx.arc(p.x, y, hot ? 4.2 : 1.9, 0, Math.PI * 2);
      ctx.fillStyle = color;
      ctx.fill();
      if (hot) {
        ctx.strokeStyle = 'rgba(255,255,255,.85)';
        ctx.lineWidth = 1;
        ctx.stroke();
      }
    }
    var hotI = RVA.hover, hotSer = RVA.hoverSeries;
    if (RVA.mode !== 'white') {
      pts.forEach(function (p) { linePointLabel(p, 'b', hotI === p.i && hotSer === 'b'); });
    }
    if (RVA.mode !== 'black') {
      pts.forEach(function (p) { linePointLabel(p, 'w', hotI === p.i && hotSer === 'w'); });
    }
    return;
  }

            var BW = '#7a5af8', WW = '#7fd0f7';
  var BWH = '#5a3ed8', WWH = '#4f9fd0';
  var slot = pw / Math.max(1, units);
  var bw = Math.max(2, Math.min(26, slot * 0.58));
  var hovI = RVA.hover;

  function barSetFont(fs) {
    ctx.font = '800 ' + fs.toFixed(1) + 'px "Segoe UI",system-ui,sans-serif';
  }
  function barFit(txts, maxW, maxFs) {
    var fs = maxFs || 8;
    barSetFont(fs);
    var w = 0;
    for (var t = 0; t < txts.length; t++) w = Math.max(w, ctx.measureText(txts[t]).width);
    while (fs > 5.6 && w > maxW) {
      fs -= 0.25;
      barSetFont(fs);
      w = 0;
      for (var t2 = 0; t2 < txts.length; t2++) w = Math.max(w, ctx.measureText(txts[t2]).width);
    }
    return fs;
  }
  function barPut(txt, cx, ty, color, baseline, fs) {
    if (fs) barSetFont(fs);
    ctx.fillStyle = color;
    ctx.textAlign = 'center';
    ctx.textBaseline = baseline || 'bottom';
    ctx.fillText(txt, cx, ty);
  }
  function barVal(d, wr, white) {
    if (!d) return '-';
    if (evalMode) {
      return (typeof d.ev === 'number' && isFinite(d.ev)) ? scoreTxt(white ? -d.ev : d.ev) : '-';
    }
    return (typeof wr === 'number' && isFinite(wr)) ? (Math.round(wr * 100) + '%') : '-';
  }
        // 160+ moves made the old 30px label spacing unreadable.
        var valStep = Math.max(1, Math.ceil(40 / Math.max(1, slot)));
  function barValShown(i, hot) {
    // One hovered bar replaces every other top label instead of piling up.
    if (hovI) return !!hot;
    return hot || (((i - lo) % valStep) === 0) || i === hi;
  }
  function barTopChip(txt, cx, color, hot) {
    if (!txt || txt === '-') return;
    var maxW = hot ? 66 : Math.max(20, Math.min(48, slot * valStep - 2));
    var fs = barFit([txt], maxW, hot ? 11.6 : 9.2);
    barSetFont(fs);
    var tw = ctx.measureText(txt).width;
    var tx = Math.max(2 + tw / 2, Math.min(W - 2 - tw / 2, cx));
    var cy = y0 - 10;
    if (hot) {
      var cw = tw + 8, chh = 13.8;
      var bx = Math.max(1, Math.min(W - cw - 1, cx - cw / 2));
      var by = cy - chh / 2;
      ctx.save();
      rrect(bx, by, cw, chh, 3.2);
      ctx.fillStyle = rvaChartCss('--card');
      ctx.fill();
      ctx.strokeStyle = color;
      ctx.globalAlpha = 0.98;
      ctx.lineWidth = 1.2;
      ctx.stroke();
      ctx.restore();
    }
    ctx.fillStyle = color;
    ctx.textAlign = 'center';
    ctx.textBaseline = 'middle';
    ctx.fillText(txt, tx, cy + 0.3);
  }

  if (barBoth) {
        var maxLW = Math.max(18, slot - 3);
    var gap = 2;
    for (var i4 = lo; i4 <= hi; i4++) {
      var m4 = MV[i4 - 1];
      var d4 = RVA.res[i4] || null;
      var white4 = (m4.c === 2);
      var col4 = white4 ? WW : BW;
      var cx4 = xBarAt(i4);
      var hot4 = (hovI === i4);
      var wrB4 = (d4 && typeof d4.wr === 'number' && isFinite(d4.wr))
        ? Math.max(0, Math.min(1, d4.wr)) : null;
            var wrM4 = (wrB4 == null) ? null : (white4 ? 1 - wrB4 : wrB4);
      var evB4 = (d4 && typeof d4.ev === 'number' && isFinite(d4.ev)) ? d4.ev : null;

      if (evalMode) {
                if (evB4 == null) {
          ctx.fillStyle = 'rgba(127,127,127,.08)';
          ctx.fillRect(cx4 - bw / 2, y0, bw, ph);
        } else {
          var zy4 = yEval(0);
          var yb4 = yEval(evB4), yw4 = yEval(-evB4);
          ctx.fillStyle = hot4 ? BWH : BW;
          ctx.fillRect(cx4 - bw / 2, Math.min(zy4, yb4), bw, Math.abs(yb4 - zy4));
          ctx.fillStyle = hot4 ? WWH : WW;
          ctx.fillRect(cx4 - bw / 2, Math.min(zy4, yw4), bw, Math.abs(yw4 - zy4));
        }
      } else if (wrB4 == null) {
        ctx.fillStyle = 'rgba(127,127,127,.08)';
        ctx.fillRect(cx4 - bw / 2, y0, bw, ph);
      } else {
        ctx.fillStyle = hot4 ? BWH : BW;
        ctx.fillRect(cx4 - bw / 2, y0, bw, ph * wrB4);
        ctx.fillStyle = hot4 ? WWH : WW;
        ctx.fillRect(cx4 - bw / 2, y0 + ph * wrB4, bw, ph * (1 - wrB4));
      }

            ctx.save();
      ctx.strokeStyle = col4;
      ctx.lineWidth = hot4 ? 1.1 : 0.8;
      if (hot4) { ctx.shadowColor = col4; ctx.shadowBlur = 3; }
      ctx.strokeRect(cx4 - bw / 2 - gap, y0 - gap, bw + gap * 2, ph + gap * 2);
      ctx.restore();

            var vTxt4 = '';
      if (d4) {
        if (evalMode) {
          if (evB4 != null) vTxt4 = scoreTxt(white4 ? -evB4 : evB4);
        } else if (wrM4 != null) {
          vTxt4 = barVal(d4, wrM4, white4);
        }
      }
      if (vTxt4 && barValShown(i4, hot4)) barTopChip(vTxt4, cx4, col4, hot4);

            if (perBarNum || hot4) {
        var fsN4 = barFit([String(i4)], maxLW, hot4 ? 11.4 : 10.2);
        barPut(String(i4), cx4, y1 + gap + 3, col4, 'top', fsN4);
      }
            if (problems[i4]) {
        ctx.beginPath();
        ctx.arc(cx4, y0 + 4, hot4 ? 2.8 : 2.2, 0, Math.PI * 2);
        ctx.fillStyle = '#ff5a5a';
        ctx.fill();
      }
    }
  } else {
        for (var i3 = lo; i3 <= hi; i3++) {
      var m3 = MV[i3 - 1];
      var d3 = RVA.res[i3];
      var cx3 = xBarAt(i3);
      var wanted = (RVA.mode === 'black' && m3.c === 1) ||
                   (RVA.mode === 'white' && m3.c === 2);
      if (!wanted) continue;
      var col3 = (RVA.mode === 'white') ? WW : BW;
      var hov3 = (hovI === i3);
            if (hov3) {
        ctx.save();
        ctx.strokeStyle = col3;
        ctx.lineWidth = 1;
        ctx.shadowColor = col3;
        ctx.shadowBlur = 3;
        ctx.strokeRect(cx3 - bw / 2 - 2, y0 - 2, bw + 4, ph + 4);
        ctx.restore();
      }
      if (!d3) continue;

      if (evalMode) {
        var ev3 = (typeof d3.ev === 'number' && isFinite(d3.ev)) ? d3.ev : null;
        if (ev3 == null) continue;
        var mv3 = (RVA.mode === 'white') ? -ev3 : ev3;
        var ze3 = yEval(0), ye3 = yEval(mv3);
        ctx.fillStyle = hov3 ? (RVA.mode === 'white' ? WWH : BWH) : col3;
        ctx.fillRect(cx3 - bw / 2, Math.min(ze3, ye3), bw, Math.abs(ye3 - ze3));
        if (barValShown(i3, hov3)) barTopChip(scoreTxt(mv3), cx3, col3, hov3);
        continue;
      }

      if (typeof d3.wr !== 'number' || !isFinite(d3.wr)) continue;
      var wr = Math.max(0, Math.min(1, d3.wr));

      if (RVA.mode === 'black') {
        var h1 = ph * wr;
        ctx.fillStyle = hov3 ? BWH : BW;
        ctx.fillRect(cx3 - bw / 2, y1 - h1, bw, h1);
        if (barValShown(i3, hov3)) barTopChip(barVal(d3, wr, false), cx3, col3, hov3);
      } else {
        var h2 = ph * (1 - wr);
        ctx.fillStyle = hov3 ? WWH : WW;
        ctx.fillRect(cx3 - bw / 2, y1 - h2, bw, h2);
        if (barValShown(i3, hov3)) barTopChip(barVal(d3, 1 - wr, true), cx3, col3, hov3);
      }
    }
  }
}

function rvaSetHover(i, part, series) {
  i = i | 0; part = part || ''; series = series || '';
  var key = i + '|' + part + '|' + series;
  if (RVA._hoverKey === key) return;
  RVA._hoverKey = key;
  RVA.hover = i; RVA.hoverPart = part; RVA.hoverSeries = series;
    RVA.hoverText = i ? rvaInfoTextFor(i) : '';
  rvaStatusRender();
    try { paint(); } catch (eP) {}
  rvaDrawChart();
}

function rvaHoverFromEvent(ev) {
  var cv = rvaEl('rvaChart'), g = RVA.geo;
  RVA.hoverPart = ''; RVA.hoverSeries = '';
  if (!cv || !g || g.n <= 0 || RVA._chartDrag) return 0;
  var r = cv.getBoundingClientRect();
  var mx = ev.clientX - r.left, my = ev.clientY - r.top;
  if (mx < g.x0 - 8 || mx > g.x1 + 8 || my < 0 || my > cv.clientHeight) return 0;
  if (g.slider && my > g.slider.y - 10) return 0;

  if (RVA.chart === 'bar') {
    var units = g.units || g.n;
    var lo = g.lo || 1;
    var slot = g.pw / Math.max(1, units);
    var u = Math.floor((mx - g.x0) / slot);
    if (u < 0) u = 0;
    if (u > units - 1) u = units - 1;
    var i = lo + u;
    var d = RVA.res[i];
    if (!d || !rvaWanted(rvaAllMoves()[i - 1])) return 0;
    RVA.hoverPart = (rvaAllMoves()[i - 1].c === 1) ? 'b' : 'w';
    RVA.hoverSeries = RVA.hoverPart;
    return i;
  }

    var pts = g.pts || [];
  var bestD = 1e9, bestI = 0, bestSer = '';
  for (var k = 0; k < pts.length; k++) {
    var p = pts[k];
    if (RVA.mode !== 'white') {
      var db = Math.sqrt((mx - p.x) * (mx - p.x) + (my - p.yB) * (my - p.yB));
      if (db < bestD) { bestD = db; bestI = p.i; bestSer = 'b'; }
    }
    if (RVA.mode !== 'black') {
      var dw = Math.sqrt((mx - p.x) * (mx - p.x) + (my - p.yW) * (my - p.yW));
      if (dw < bestD) { bestD = dw; bestI = p.i; bestSer = 'w'; }
    }
  }
  if (bestI && bestD <= 14) {
    RVA.hoverPart = bestSer;
    RVA.hoverSeries = bestSer;
    return bestI;
  }
  return 0;
}

function rvaFindCand(cands, x, y) {
  for (var i = 0; cands && i < cands.length; i++) {
    if (cands[i].x === x && cands[i].y === y) return cands[i];
  }
  return null;
}
function rvaCandWr(c) {
  if (!c) return null;
  if (c.wrKnown && typeof c.winrate === 'number' && isFinite(c.winrate)) return c.winrate;
  var e = evalNum(c.eval);
  if (isFinite(e)) return scoreWin(e);
  if (typeof c.winrate === 'number' && isFinite(c.winrate)) return c.winrate;
  return null;
}
function rvaFiveOnBoardFor(b, m, rule) {
  if (!m) return 0;
  var dirs = [[1, 0], [0, 1], [1, 1], [1, -1]], best = 0;
  for (var d = 0; d < 4; d++) {
    var cnt = 1;
    for (var s = -1; s <= 1; s += 2) {
      var x = m.x + dirs[d][0] * s, y = m.y + dirs[d][1] * s;
      while (x >= 0 && x < N && y >= 0 && y < N && b[y][x] === m.c) {
        cnt++; x += dirs[d][0] * s; y += dirs[d][1] * s;
      }
    }
    if (cnt > best) best = cnt;
  }
  if (best < 5) return 0;
  if (exactFiveFor(+rule, m.c) && best > 5) return 0;
  return m.c;
}
function rvaTerminalMoveFor(b, m, rule) {
  if (!m) return null;
  var w = rvaFiveOnBoardFor(b, m, rule);
  if (w) return { winner: w, kind: 'five' };
  if (m.c === 1 && (rule === 2 || rule === 6 || rule === 7 || rule === 8)) {
    b[m.y][m.x] = 0;
    var fk = renjuForbidKind(b, m.x, m.y);
    b[m.y][m.x] = m.c;
    if (fk) return { winner: 2, kind: fk };
  }
  return null;
}
function rvaTerminalMove(b, m) { return rvaTerminalMoveFor(b, m, S.rule); }
function rvaGameEndAtFor(moves, n, rule) {
  var b = newBoard();
  for (var i = 1; i <= n; i++) {
    var m = moves[i - 1];
    if (!m) continue;
    b[m.y][m.x] = m.c;
    var t = rvaTerminalMoveFor(b, m, rule);
    if (t) {
      t.pos = i; t.forced = false;
      if (t.kind !== 'five') { t.forbid = t.kind; t.fx = m.x; t.fy = m.y; }
      return t;
    }
                var fk = renjuForcedLoss(b, 3 - m.c);
    if (fk) {
      return { winner: 2, kind: 'forbidloss', forbid: fk.kind, fx: fk.x, fy: fk.y,
               n: fk.n || 1, forced: true, pos: i };
    }
  }
  return null;
}
function rvaSanitizeResFor(res, moves, rule) {
  var end = rvaGameEndAtFor(moves, moves.length, rule);
  if (!end) return false;
  var changed = false;
  for (var k in res) {
    var i = +k, d = res[k];
    if (!(i >= end.pos)) continue;
    var ok;
    if (i === end.pos) {
      if (end.kind === 'five') ok = !!(d && d.terminal === end.winner && !d.forbid);
      else if (end.kind === 'forbidloss') ok = !!(d && d.forced && d.forbid === end.forbid);
      else ok = !!(d && d.forbid === end.kind && !d.forced);
    } else {
      ok = !!(d && d.ended);
    }
    if (!ok) { delete res[k]; changed = true; }
  }
  return changed;
}
function rvaSanitizeRes() { return rvaSanitizeResFor(RVA.res, G.moves, S.rule); }
function rvaQualityOf(bestEv, playedEv, lossWr) {
  var M = RAPFI_MATE - 1000;
  if (isFinite(bestEv) && isFinite(playedEv)) {
        if (bestEv >= M && playedEv < M) return 'losing';
    if (playedEv <= -M && bestEv > -M) return 'losing';
        if (bestEv >= M && playedEv >= M) {
      var dBest = RAPFI_MATE - bestEv, dPlay = RAPFI_MATE - playedEv;
      if (dPlay > dBest + 5 && (lossWr == null || lossWr < 0.10)) return 'inacc';
    }
        if (bestEv <= -M && playedEv <= -M) {
      var lBest = RAPFI_MATE - Math.abs(bestEv), lPlay = RAPFI_MATE - Math.abs(playedEv);
      if (lPlay < lBest - 5 && (lossWr == null || lossWr < 0.10)) return 'inacc';
    }
  }
  if (lossWr == null) return '';
  if (lossWr >= 0.90) return 'losing';
  if (lossWr >= 0.30) return 'severe';
  if (lossWr >= 0.20) return 'blunder';
  if (lossWr >= 0.10) return 'mistake';
  if (lossWr >= 0.05) return 'inacc';
  if (lossWr >= 0.02) return 'good';
  return 'best';
}
function rvaQualityText(q) { return q ? rvaT('q_' + q) : ''; }

function rvaMakePos(k, r, terminal, termKind, termInfo) {
  var side = (k % 2 === 0) ? 1 : 2;
  if (terminal) {
    var win = (+terminal === 1) ? 1 : 2;
    var kind = termKind || 'five';
    var ti = (kind === 'ended') ? {} : (termInfo || {});
    var forced = !!ti.forced;
    var fb = ti.forbid || ((kind === '33' || kind === '44' || kind === 'overline') ? kind : '');
    return { k: k, side: (win === 1) ? 2 : 1, cands: [], best: null, terminal: win, termKind: kind,
             forbid: fb, forced: forced,
             fx: (ti.fx != null) ? ti.fx : -1, fy: (ti.fy != null) ? ti.fy : -1, fn: ti.n || 1,
             wrBlack: (win === 1) ? 1 : 0,
             evBlack: (win === 1) ? RAPFI_MATE : -RAPFI_MATE };
  }
  var cands = (r && r.candidates) ? r.candidates : [];
      if (!cands.length && r && r.best && r.best.length === 2 &&
      r.best[0] >= 0 && r.best[1] >= 0) {
    cands = [{ x: r.best[0], y: r.best[1], winrate: null, wrKnown: false, eval: '',
               depth: r.depth || 0, nodes: r.nodeCount || 0, line: [] }];
  }
  if (!cands.length) return null;
  cands.forEach(function (c) { if (!c.wrKnown) c.winrate = rvaCandWr(c); });
  var best = cands[0];
  var sideUsed = (r && (r.side === 1 || r.side === 2)) ? r.side : side;
  var bw = rvaCandWr(best);
  var be = evalNum(best.eval);
  return { k: k, side: sideUsed, cands: cands, best: best, terminal: 0,
           wrBlack: (sideUsed === 1) ? bw : (1 - bw),
           evBlack: (sideUsed === 1) ? be : -be };
}

function rvaBuildMoveResCtx(i, moves, pos, rule) {
  var pre = pos[i - 1], post = pos[i];
  var m = moves[i - 1];
  if (!pre || !post || !m) return null;
  if (post.termKind === 'ended') {
    var ge = rvaGameEndAtFor(moves, i, rule);
    return {
      i: i, wr: post.wrBlack, ev: post.evBlack,
      evTxt: isFinite(post.evBlack) ? scoreTxt(post.evBlack) : '-',
      depth: 0, nodes: 0, pv: '', playedPv: '', playedDepth: 0, playedNodes: 0,
      bestX: -1, bestY: -1, bestWr: null, bestEv: NaN, playedWr: null, playedEv: NaN,
      lossWr: null, lossEv: null, quality: '', ended: true,
      endedAt: ge ? ge.pos : 0, endedWinner: ge ? ge.winner : 0, endedKind: ge ? ge.kind : ''
    };
  }
  var bc = rvaFindCand(pre.cands, m.x, m.y);
  var playedWr = null, playedEv = NaN, playedPv = '', playedDepth = 0, playedNodes = 0;
  if (bc) {
    playedWr = rvaCandWr(bc);
    playedEv = evalNum(bc.eval);
    playedPv = (bc.line && bc.line.length) ? pvText(bc.line) : '';
    playedDepth = bc.depth || 0;
    playedNodes = bc.nodes || 0;
  } else if (post.terminal) {
    playedWr = (post.terminal === m.c) ? 1 : 0;
    playedEv = (post.terminal === m.c) ? RAPFI_MATE : -RAPFI_MATE;
  } else if (post.best) {
                        var mvPost = rvaMoverVal({ wr: post.wrBlack, ev: post.evBlack }, m);
    playedWr = mvPost.wr;
    playedEv = (mvPost.ev == null) ? NaN : mvPost.ev;
    playedPv = (post.best.line && post.best.line.length) ? pvText(post.best.line) : '';
    playedDepth = post.best.depth || 0;
    playedNodes = post.best.nodes || 0;
  }
  if (post.forbid && !post.forced) {
        playedWr = 0;
    playedEv = -RAPFI_MATE;
    playedPv = ''; playedDepth = 0; playedNodes = 0;
  }
  var bestWr = pre.best ? rvaCandWr(pre.best) : null;
  var bestEv = pre.best ? evalNum(pre.best.eval) : NaN;
  var lossWr = (bestWr != null && playedWr != null) ? Math.max(0, bestWr - playedWr) : null;
  var lossEv = (isFinite(bestEv) && isFinite(playedEv)) ? Math.max(0, bestEv - playedEv) : null;
  var q = rvaQualityOf(bestEv, playedEv, lossWr);
  return {
    i: i, wr: post.wrBlack, ev: post.evBlack,
    evTxt: isFinite(post.evBlack) ? scoreTxt(post.evBlack) : '-',
    depth: pre.best ? (pre.best.depth || 0) : 0,
    nodes: pre.best ? (pre.best.nodes || 0) : 0,
    pv: (pre.best && pre.best.line && pre.best.line.length) ? pvText(pre.best.line) : '',
    playedPv: playedPv, playedDepth: playedDepth, playedNodes: playedNodes,
    bestX: pre.best ? pre.best.x : -1, bestY: pre.best ? pre.best.y : -1,
    bestWr: bestWr, bestEv: bestEv, playedWr: playedWr, playedEv: playedEv,
    lossWr: lossWr, lossEv: lossEv, quality: q,
    forbid: post.forbid || '', forced: !!post.forced,
    fx: (post.fx != null) ? post.fx : -1, fy: (post.fy != null) ? post.fy : -1, fn: post.fn || 1,
    terminal: post.terminal || 0
  };
}
function rvaCheckProblem(i, m, d) {
  if (!d || !d.quality || d.forbid || d.ended) return;
  if (d.quality === 'best' || d.quality === 'good') return;
  rvaLog(rvaT('logQuality', {
    i: i, c: rvaT(m.c === 1 ? 'blackWord' : 'whiteWord'),
    q: rvaQualityText(d.quality),
    loss: (d.lossWr == null) ? '-' : (d.lossWr * 100).toFixed(1),
    bx: (d.bestX >= 0) ? coordName(d.bestX, d.bestY).toUpperCase() : '-'
  }), true);
}
function rvaForbidName(kind) {
  if (kind === 'overline') return rvaT('forbidOverline');
  if (kind === '44') return rvaT('forbid44');
  if (kind === '33') return rvaT('forbid33');
  if (kind === 'multi') return rvaT('forbidMulti');
  return '';
}
function rvaResultWord(winner) {
  return (winner === 1) ? rvaT('blackWin') : ((winner === 2) ? rvaT('whiteWin') : '-');
}
function rvaLogResult(i, m, d, c) {
  var sideTxt = rvaT(m.c === 1 ? 'blackWord' : 'whiteWord');
  if (d && d.ended) {
    rvaLog(rvaT('logEnded', {
      i: i, c: sideTxt, e: d.endedAt || '-', r: rvaResultWord(d.endedWinner)
    }));
    return;
  }
  var wrTxt = (typeof d.wr === 'number' && isFinite(d.wr))
    ? (Math.round(d.wr * 1000) / 10 + '%') : '-';
  if (d && d.forced) {
    var fxTxt = (d.fx >= 0) ? coordName(d.fx, d.fy).toUpperCase() : '-';
    if (d.forbid === 'multi' || d.fn > 1) {
      rvaLog(rvaT('logCaughtMulti', {
        i: i, c: sideTxt, xy: coordName(m.x, m.y).toUpperCase(),
        fx: fxTxt, n: d.fn || 2, wr: wrTxt, ev: d.evTxt || '-'
      }), true);
    } else {
      rvaLog(rvaT('logCaught', {
        i: i, c: sideTxt, xy: coordName(m.x, m.y).toUpperCase(),
        k: rvaForbidName(d.forbid), fx: fxTxt, wr: wrTxt, ev: d.evTxt || '-'
      }), true);
    }
    return;
  }
  if (d && d.forbid) {
    rvaLog(rvaT('logForbidden', {
      i: i, c: sideTxt, xy: coordName(m.x, m.y).toUpperCase(),
      k: rvaForbidName(d.forbid), wr: wrTxt, ev: d.evTxt || '-'
    }), true);
    return;
  }
  var depth = (c && c.depth) || 0;
  var nodes = (c && c.nodes) || 0;
  var pv = (c && c.line && c.line.length) ? pvText(c.line) : '';
  rvaLog(rvaT('logResult', {
    i: i, c: sideTxt, depth: depth,
    nodes: rvaFmtNodes(nodes), wr: wrTxt, ev: d.evTxt, pv: pv ? ' · ' + pv : ''
  }));
}

function rvaRecordAnalysisDone() {
  try { batchSyncSelected(); } catch (e0) {}
  try { batchBoardHistory(true); } catch (e1) {}
  try { rvaSaveGameSoon(); } catch (e2) {}
}

var RVA_JOB = null;
var RVA_JOB_Q = [];
var RVA_JOB_SEQ = 0;

function rvaJobEngineRule(rule) {
  var r = +rule;
  if (r === 6 || r === 7 || r === 8) return 2;
  return (r === 0 || r === 1 || r === 2 || r === 5) ? r : 0;
}
function rvaJobCode(mv) {
  try { return movesToCode(mv) || ''; } catch (e) { return ''; }
}
// The rule in a job key must be normalised to 0/1/2; it is the sole criterion
// for identifying which job belongs to the current board. Some callers passed
// a normalised value (rvaJobSpecFromCurrent) while others passed raw S.rule
// (rvaJobForCurrent / rvaJobDisplayed with +S.rule||0, possibly 5/6/7/8 for
// swap openings). The same position could produce two different keys, leaving
// job.ui false at completion so the result was never committed and history was
// not saved. Normalising here keeps every call site consistent.
function rvaJobKeyOf(mv, rule) {
  var r = +rule;
  if (!(r === 0 || r === 1 || r === 2)) r = 0;
  return rvaJobCode(mv) + '|' + r;
}
function rvaJobSameBoard(job, spec) {
  return !!(job && !job.discard && !job.stop && !job.finished && spec && job.key === spec.key);
}
function rvaJobForCurrent() {
  var j = RVA_JOB;
  if (!j || j.discard || j.stop || j.finished) return null;
  return (rvaJobKeyOf(G.moves, +S.rule || 0) === j.key) ? j : null;
}
function rvaJobAnyForItem(it) {
  if (!it) return null;
  var j = RVA_JOB;
  if (!j || j.discard || j.finished) return null;
  if (j.item === it) return j;
  var mv = batchMoves(it);
  var rule = batchRuleVal(it);
  if (rule == null) rule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
  if (rvaJobKeyOf(mv, rule) === j.key) return j;
  if (j.hist && it._histFile && j.hist.name === it._histFile &&
      (!j.hist.date || !it._histDate || j.hist.date === it._histDate)) return j;
  return null;
}
function rvaJobForItem(it) {
  var j = rvaJobAnyForItem(it);
  return (j && !j.stop) ? j : null;
}
function rvaJobDisplayed(job) {
  if (!job || job.discard) return false;
  return rvaJobKeyOf(G.moves, +S.rule || 0) === job.key;
}
function rvaJobRenderLists() {
  try {
    if (BATCH.open) {
      if (BATCH.hist) batchRenderHist(); else batchRender();
    }
    batchStartBtn();
  } catch (e) {}
}
function rvaJobPersist(job, complete) {
  var it = job.item;
  if (!it) return;
  it.res = job.res;
  it.running = false;
  it.analyzed = !!complete;
  if (complete) {
    it.ruleDefined = true;
    it.rule = job.rule;
    it.date = it.date || batchDate();
    try { batchMarkGameAnalyzed(it); } catch (e0) {}
  }
  try { batchSave(); } catch (e1) {}
  if (complete) { try { batchHistWrite(it); } catch (e2) {} }
    var date = it._histDate || it.date;
  var fname = it._histFile ? String(it._histFile).replace(/\.(tsv|sgf)$/i, '') : '';
  for (var i = 0; i < BATCH.histItems.length; i++) {
    var h = BATCH.histItems[i];
    if (h === it) continue;
    var sameFile = !!fname && h.date === date &&
      String(h.name || '').replace(/\.(tsv|sgf)$/i, '') === fname;
    var sameGame = false;
    try { sameGame = batchSameEval(h, it); } catch (e3) {}
    if (!sameFile && !sameGame) continue;
    h.running = false;
    h.analyzed = !!complete;
    if (complete) {
      h.rule = job.rule;
      h.ruleDefined = true;
      h.res = job.res;
      h.code = it.code;
      h._mv = it._mv;
    }
  }
  if (BATCH.open) {
    if (BATCH.hist) batchRenderHist(); else batchRender();
  }
}
function rvaJobQueueFind(spec) {
  for (var i = 0; i < RVA_JOB_Q.length; i++) {
    var q = RVA_JOB_Q[i];
    if (q && q.spec && q.spec.key === spec.key) return q;
  }
  return null;
}
function rvaJobQueue(spec) {
  var old = rvaJobQueueFind(spec);
  if (old) return old.promise;
  var q = { spec: spec, job: null };
  q.promise = new Promise(function (res) { q.resolve = res; });
  RVA_JOB_Q.push(q);
  return q.promise;
}
function rvaJobCancelQueuedFor(key, item) {
  if (!key && !item) return;
  var keep = [];
  RVA_JOB_Q.forEach(function (q) {
    var hit = !!(q && q.spec && ((key && q.spec.key === key) || (item && q.spec.item === item)));
    if (!hit) { keep.push(q); return; }
    q.canceled = true;
    try { q.resolve(null); } catch (e) {}
  });
  RVA_JOB_Q = keep;
}
function rvaJobCancelQueueOnly() {
  var qs = RVA_JOB_Q;
  RVA_JOB_Q = [];
  qs.forEach(function (q) {
    if (!q) return;
    q.canceled = true;
    if (!q.job) { try { q.resolve(null); } catch (e) {} }
  });
}
function rvaJobCancelQueuedItem(it) {
  if (!it) return;
  var key = '';
  try {
    var rule = batchRuleVal(it);
    if (rule == null) rule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
    key = rvaJobKeyOf(batchMoves(it), rule);
  } catch (e) {}
  rvaJobCancelQueuedFor(key, it);
}
function rvaJobFinish(job) {
  if (!job || job.finished) return;
  job.finished = true;
  job.run = false;
  job.stop = false;
  if (job.runStart) { job.anaMs = (+job.anaMs || 0) + (Date.now() - job.runStart); job.runStart = 0; }
  if (RVA_JOB === job) RVA_JOB = null;
  // Completion must not rely only on job.ui: that is a one-time snapshot of
  // whether this board was shown when the job started. Pasting new code,
  // switching batch items, or inconsistent rule keys (fixed in rvaJobKeyOf)
  // can make that snapshot diverge from the currently displayed board, leaving
  // RVA.run set after the final move, RVA.lastCompleted unset and history never
  // saved. Use a live key check as a fallback: commit whenever the job's board
  // is the current board, regardless of where the analysis started. Background
  // batch jobs (different boards) still use the batchMsg branch.
  var curShown = false;
  try { curShown = rvaJobDisplayed(job); } catch (eD) {}
  var disp = !job.discard && (!!job.ui || curShown);
  job.ui = false;
  if (!job.discard) {
    try { rvaJobPersist(job, !!job.completed); } catch (e0) {}
  }
  try {
  if (disp) {
    RVA.run = false; RVA.stop = false;
    RVA.runStart = 0;
    RVA.anaMs = (+RVA.anaMs || 0) + (+job.anaMs || 0);
    RVA.lastCompleted = !!job.completed;
    RVA.doneN = job.completed ? job.moves.length : 0;
    RVA.everRan = true;
    rvaSyncPane();
    rvaStatusRender();
    rvaSetHover(0);
    if (job.completed) {
      var shortTxt = rvaT('statusDoneShort');
      if (job.failCount) shortTxt += ' · ' + rvaT('failPart', { n: job.failCount });
      var left = 0;
      try { left = rvaMissingIndex(); } catch (e1) {}
      if (left) shortTxt += ' · ' + rvaT('leftPart', { n: left });
      rvaStatus(shortTxt);
      rvaLog(rvaT('logDone', { n: job.doneCount,
        fail: job.failCount ? rvaT('failPart', { n: job.failCount }) : '' }));
      try { rvaRecordAnalysisDone(); } catch (e2) {}
    } else if (!job.discard) {
      rvaStatus(rvaT('statusStoppedShort') + ' · ' + rvaT('logStopped', { n: job.doneCount }));
      rvaLog(rvaT('logStopped', { n: job.doneCount }));
      try { rvaSaveGameSoon(); } catch (e3) {}
    }
  } else if (job.item && !job.discard) {
    try {
      batchMsg(rvaT(job.completed ? 'bpBgDone' : 'bpBgStopped', { name: job.item.name || '' }));
    } catch (e4) {}
  }
  } catch (eFinish) {}
  if (job.resolve) { try { job.resolve(job); } catch (e5) {} }
  try { rvaJobRenderLists(); } catch (e6) {}
  rvaJobPump();
}
function rvaJobPump() {
  while (!RVA_JOB && RVA_JOB_Q.length) {
    var q = RVA_JOB_Q.shift();
    if (!q) continue;
    if (q.canceled) { try { q.resolve(null); } catch (e0) {} continue; }
    var job = rvaJobStart(q.spec);
    if (!job) { try { q.resolve(null); } catch (e1) {} continue; }
    q.job = job;
    (function (qq, jj) {
      jj.promise.then(function (r) { try { qq.resolve(r); } catch (e) {} });
    })(q, job);
  }
}
function rvaJobDetachUI(job) {
  if (!job || !job.ui) return;
  job.ui = false;
  RVA.run = false; RVA.stop = false; RVA.runStart = 0;
  try { rvaSyncPane(); rvaStatusRender(); } catch (e) {}
}
function rvaJobStop(job, discard) {
  if (!job) return;
  if (discard) job.discard = true;
  if (job.stop) return;
  job.stop = true;
  if (job === RVA_JOB) {
    try { LocalAI.stopLane('main'); } catch (e0) {}
  }
  if (job.ui && !job.discard) {
        job.ui = false;
    if (job.runStart) { job.anaMs = (+job.anaMs || 0) + (Date.now() - job.runStart); job.runStart = 0; }
    RVA.run = false; RVA.stop = false; RVA.runStart = 0;
    RVA.anaMs = (+RVA.anaMs || 0) + (+job.anaMs || 0);
    RVA.lastCompleted = false; RVA.doneN = 0;
    try { rvaSyncPane(); rvaStatusRender(); rvaSetHover(0); } catch (eU) {}
    rvaStatus(rvaT('statusStoppedShort') + ' · ' + rvaT('logStopped', { n: job.doneCount }));
    rvaLog(rvaT('logStopped', { n: job.doneCount }));
    try { rvaSaveGameSoon(); } catch (eS) {}
  }
    if (!job.discard) { try { rvaJobRenderLists(); } catch (eRL) {} }
}
function rvaJobStopCurrent() {
  var j = rvaJobForCurrent();
  if (j && j.run) rvaJobStop(j, false);
  return j;
}
function rvaJobStopAll() {
  var qs = RVA_JOB_Q;
  RVA_JOB_Q = [];
  qs.forEach(function (q) {
    if (!q) return;
    q.canceled = true;
    if (!q.job) { try { q.resolve(null); } catch (e) {} }
  });
  if (RVA_JOB) rvaJobStop(RVA_JOB, false);
}
function rvaJobSpecFromCurrent(auto) {
  var mv = [];
  for (var i = 0; i < G.moves.length; i++) {
    var m = G.moves[i];
    mv.push({ x: m.x, y: m.y, c: m.c });
  }
  var rule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
  var secs = rvaClampSecs(rvaEl('rvaSecs') ? rvaEl('rvaSecs').value : RVA.secs);
  RVA.secs = secs;
  var from = rvaClampFrom(rvaEl('rvaFrom') ? rvaEl('rvaFrom').value : RVA.from);
  RVA.from = from;
  rvaSavePrefs();
  var item = (BATCH.cur && batchCurMatches()) ? BATCH.cur : null;
  var hist = null;
  if (item && item._histFile) {
    hist = { date: item._histDate || item.date, name: item._histFile };
  }
  return { key: rvaJobKeyOf(mv, rule), moves: mv, res: RVA.res || {}, pos: RVA.pos || {},
           from: from, secs: secs, rule: rule, item: item, hist: hist, auto: !!auto };
}
function rvaJobStart(spec) {
  if (!spec || !spec.moves || !spec.moves.length) return null;
  var job = {
    id: ++RVA_JOB_SEQ, key: spec.key, moves: spec.moves, res: spec.res || {}, pos: spec.pos || {},
    from: spec.from, secs: spec.secs, rule: spec.rule, item: spec.item || null, hist: spec.hist || null,
    auto: !!spec.auto, run: true, stop: false, discard: false, finished: false, completed: false,
    doneCount: 0, failCount: 0, total: 0, k: 0, curPos: 0, ui: false,
    runStart: Date.now(), anaMs: 0, promise: null, resolve: null
  };
  job.promise = new Promise(function (res) { job.resolve = res; });
  job.ui = rvaJobDisplayed(job);
  RVA_JOB = job;
  if (job.item) {
    job.item.res = job.res;
    job.item.running = true;
    if (!job.item.date) job.item.date = batchDate();
    try { batchSave(); } catch (e0) {}
  }
  if (job.ui) {
    RVA.res = job.res;
    RVA.pos = job.pos;
    RVA.run = true; RVA.stop = false;
    RVA.runStart = job.runStart;
    RVA.lastCompleted = false;
    RVA.everRan = true;
    rvaCancelAuto();
    rvaStatusTickStart();
    rvaSyncPane();
    var st = rvaT(spec.auto ? 'logContinue' : 'logStart');
    rvaStatus(st);
    rvaLog(st);
  }
  rvaJobRenderLists();
  setTimeout(function () { rvaJobRun(job); }, 0);
  return job;
}
function rvaJobBudget(job, pos, secs) {
  var base = Math.max(300, Math.round(secs * 1000));
  var wrB = null;
  var prev = job.pos[pos - 1];
  if (prev && typeof prev.wrBlack === 'number' && isFinite(prev.wrBlack)) wrB = prev.wrBlack;
  var decided = (wrB != null && Math.abs(wrB - 0.5) >= RVA_REP_DECIDED);
  if (!decided) return { ms: base, decided: false };
  var ms = Math.max(300, Math.round(base * RVA_REP_TAIL));
  job.savedMs = (job.savedMs || 0) + Math.max(0, base - ms);
  return { ms: ms, decided: true };
}
// VCT / VCF reconnaissance for one reviewed position. VCF (fours only) is tried first: it is
// cheap and unambiguous, so a hit is labelled VCF; otherwise the VCT superset (fours + open
// threes) runs. Returns { kind: 'VCF'|'VCT', line: [[x,y],...] } or null.
async function rvaKillScan(b, side, rule, nodes) {
  if (!HOST || !LocalAI || !LocalAI.vct) return null;
  var atk = (side === 1 || side === 2) ? side : 1;
  function ask(mode) {
    return LocalAI.vct({
      board: b, side: atk, rule: rule, turnMs: 3000, key: 0,
      mode: mode, depth: mode === 5 ? 18 : 10,
      nodes: nodes || 500000, noPonder: true, noTick: true, exclusive: true
    }, 9000);
  }
  function lineOf(r) {
    if (!r || !r.candidates || !r.candidates.length) return null;
    var ln = r.candidates[0].line;
    return (ln && ln.length >= 2) ? ln : null;
  }
  try {
    var ln = lineOf(await ask(5));
    if (ln) return { kind: 'VCF', line: ln };
    ln = lineOf(await ask(4));
    if (ln) return { kind: 'VCT', line: ln };
  } catch (e) { /* engine unavailable: review continues without the kill scan */ }
  return null;
}

async function rvaJobRun(job) {
  if (!job) return;
  var moves = job.moves, n = moves.length, from = job.from, secs = job.secs;
  function ui() { return rvaJobDisplayed(job); }
  var gameEnd = rvaGameEndAtFor(moves, n, job.rule);
      var needPos = {};
  for (var ti = from; ti <= n; ti++) {
    if (job.res[ti]) continue;
    if (!job.pos[ti - 1]) needPos[ti - 1] = 1;
    if (!job.pos[ti]) needPos[ti] = 1;
  }
  var todo = Object.keys(needPos).map(Number).sort(function (a, b) { return a - b; });
  function buildMissing() {
    var built = 0;
    for (var bi = from; bi <= n; bi++) {
      if (job.res[bi] || !moves[bi - 1]) continue;
      var rr = rvaBuildMoveResCtx(bi, moves, job.pos, job.rule);
      if (!rr) continue;
      job.res[bi] = rr;
      built++;
      if (ui()) {
        try {
          rvaLogResult(bi, moves[bi - 1], rr, (job.pos[bi - 1] && job.pos[bi - 1].best) || null);
          rvaCheckProblem(bi, moves[bi - 1], rr);
        } catch (eL) {}
      }
    }
    return built;
  }
  if (!todo.length) {
    var built0 = buildMissing();
    job.completed = true;
    if (ui() && built0) { try { paint(); rvaDrawChart(); } catch (eP) {} }
    rvaJobFinish(job);
    return;
  }
  job.total = todo.length;
  if (ui()) {
    rvaLog(rvaT(job.auto ? 'logContinue' : 'logStart') +
           rvaT('logTodo', { n: todo.length, s: secs }));
  }
  try {
    for (var k = 0; k < todo.length; k++) {
      if (job.stop) break;
      var pos = todo[k];
      job.k = k + 1;
      job.curPos = pos;
      var b = newBoard();
      for (var q = 1; q <= pos; q++) {
        var mm = moves[q - 1];
        if (mm) b[mm.y][mm.x] = mm.c;
      }
      var terminal = 0, termKind = '';
      if (gameEnd && pos >= gameEnd.pos) {
        terminal = gameEnd.winner;
        termKind = (pos === gameEnd.pos) ? gameEnd.kind : 'ended';
      }
      var bud = rvaJobBudget(job, pos, secs);
      if (ui()) {
        rvaStatus(rvaT('statusProgress', {
          i: Math.max(1, pos), n: n, k: k + 1, t: todo.length,
          s: Math.round(bud.ms / 100) / 10
        }));
      }
      var pr = null, failed = false;
      if (!terminal) {
                                        try {
                                                                                          pr = await LocalAI.analyze({
            board: b, moveList: [], matchMs: 600000, turnMs: bud.ms, timeUsedMs: 0,
            dyn: 0, topN: 1, deep: 1, rule: rvaJobEngineRule(job.rule), cid: 'rvap-' + job.id + '-' + pos,
            lane: 'main', side: (pos % 2 === 0) ? 1 : 2, liveId: LocalAI.nextLiveId(), tag: 'rva',
            exclusive: true, noPonder: true, clearHash: false, noTick: true
          }, Math.max(9000, bud.ms + 9000));
        } catch (e) {
          failed = true;
          job.failCount++;
          if (ui()) rvaLog(rvaT('logMoveFail', { i: Math.max(1, pos) }));
        }
        if (job.stop) break;
        if (failed) continue;
      }
      var pobj = rvaMakePos(pos, pr, terminal, termKind, gameEnd);
      if (!pobj) {
        job.failCount++;
        if (ui()) {
          rvaLog(rvaT('logMoveFail', { i: Math.max(1, pos) }));
          rvaStatus(rvaT('statusMoveFail', { i: Math.max(1, pos) }));
        }
        continue;
      }
      job.pos[pos] = pobj;
            if (pos >= from && pos >= 1 && !job.res[pos]) {
        var rr = rvaBuildMoveResCtx(pos, moves, job.pos, job.rule);
        if (rr) {
          job.res[pos] = rr;
          // Kill scan: only where one side is clearly winning or the move itself was a
          // blunder -- a VCF/VCT line in a dead-equal position is not informative, and the
          // engine call is not free.
          var evAbs = isFinite(+rr.ev) ? Math.abs(+rr.ev) : 0;
          var bigLoss = (rr.lossWr != null && rr.lossWr >= 0.10);
          if (!job.stop && (evAbs >= 300 || bigLoss)) {
            // Scan the position *before* the move: the kill belongs to the player who moved,
            // so a hit means he either executed or missed a forced win.
            var bpre = newBoard();
            for (var qp = 1; qp < pos; qp++) {
              var mp = moves[qp - 1];
              if (mp) bpre[mp.y][mp.x] = mp.c;
            }
            var vs = await rvaKillScan(bpre, moves[pos - 1] ? moves[pos - 1].c : 1,
                                       rvaJobEngineRule(job.rule), 500000);
            if (vs) { rr.kind = vs.kind; rr.kline = vs.line; }
          }
          job.doneCount++;
          if (ui()) {
            try {
              paint();
              rvaDrawChart();
              rvaLogResult(pos, moves[pos - 1], rr, (job.pos[pos - 1] && job.pos[pos - 1].best) || null);
              rvaCheckProblem(pos, moves[pos - 1], rr);
              var wrTxt = (rr.wr == null) ? '-' : (Math.round(rr.wr * 100) + '%');
              rvaStatus(rvaT('statusMoveDone', { i: pos, wr: wrTxt, ev: rr.evTxt }));
              rvaSaveGameSoon();
            } catch (eUi) {}
          }
                    if (job.item && job.doneCount % 5 === 0) {
            try { batchSave(); } catch (eS) {}
          }
        }
      }
    }
                    if (!job.stop && !job.discard && (n - from + 1) >= 8 && secs >= 1) {
            try { await rvaJobRefine(job, ui, gameEnd); } catch (eRef) {
        if (ui()) { try { rvaLog(rvaT('logRefineFail')); } catch (eLf) {} }
      }
    }
  } finally {
    job.completed = !job.stop && !job.discard;
    rvaJobFinish(job);
  }
}
async function rvaJobRefine(job, ui, gameEnd) {
  if (!job || !job.res || !job.pos) return;
  var moves = job.moves, n = moves.length;
  var end = gameEnd || rvaGameEndAtFor(moves, n, job.rule);
  var cand = [];
  for (var i = Math.max(2, job.from); i <= n; i++) {
    var r = job.res[i];
    if (!r || r.lossWr == null || !isFinite(r.lossWr)) continue;
    if (r.forbid || r.forced || r.terminal || r.ended) continue;
        if (r.bestWr != null && Math.abs(r.bestWr - 0.5) >= RVA_REP_DECIDED && r.lossWr < 0.10) continue;
    if (r.lossWr >= 0.06) cand.push({ i: i, loss: r.lossWr });
  }
  if (!cand.length) return;
  cand.sort(function (a, b) { return b.loss - a.loss; });
  var extraMs = Math.max(1500, Math.round(job.secs * 1000 * 2));
    var bonus = Math.floor((job.savedMs || 0) / (extraMs * 2));
  var picksMax = Math.max(2, Math.min(4, 2 + bonus));
  var picks = cand.slice(0, picksMax);
  var cap = extraMs * picks.length * 2;     var spent = 0;
  for (var c = 0; c < picks.length; c++) {
    if (job.stop || job.discard || spent >= cap) break;
    var ps = [picks[c].i - 1, picks[c].i];       for (var t = 0; t < ps.length; t++) {
      var pos = ps[t];
      if (pos < 0 || pos > n) continue;
      if (job.stop || job.discard || spent >= cap) break;
      if (end && pos >= end.pos) continue;
      var b = newBoard();
      for (var q = 1; q <= pos; q++) { var mm = moves[q - 1]; if (mm) b[mm.y][mm.x] = mm.c; }
      if (ui()) rvaStatus(rvaT('statusRefine', { i: pos, s: Math.round(extraMs / 1000) }));
      var pr = null;
      try {
        pr = await LocalAI.analyze({
          board: b, moveList: [], matchMs: 600000, turnMs: extraMs, timeUsedMs: 0,
          dyn: 0, topN: 1, deep: 1, rule: rvaJobEngineRule(job.rule),
          cid: 'rvar-' + job.id + '-' + pos,
          lane: 'main', side: (pos % 2 === 0) ? 1 : 2, liveId: LocalAI.nextLiveId(), tag: 'rva',
          exclusive: true, noPonder: true, clearHash: false, noTick: true
        }, Math.max(9000, extraMs + 9000));
      } catch (e) { pr = null; }
      spent += extraMs;
      if (!pr) continue;
      var pobj = rvaMakePos(pos, pr, 0, '', null);
      if (!pobj) continue;
      job.pos[pos] = pobj;
      rvaJobRebuildRes(job);
    }
  }
  if (spent > 0 && ui()) {
    try { paint(); rvaDrawChart(); } catch (eP) {}
    rvaLog(rvaT('logRefined', { n: Math.round(spent / 1000) }));
  }
  await rvaJobSpot(job, picks, ui, end);
}
async function rvaJobSpot(job, picks, ui, end) {
  if (!job || !picks || !picks.length) return;
  var moves = job.moves, n = moves.length;
  var ms = Math.max(1200, Math.round(job.secs * 1000 * 0.6));
  var cap = ms * picks.length;
  var spent = 0;
  job.gap = job.gap || {};
  for (var c = 0; c < picks.length; c++) {
    if (job.stop || job.discard || spent >= cap) break;
    var i = picks[c].i, pos = i - 1;
    if (pos < 1 || pos > n) continue;
    if (end && pos >= end.pos) continue;
    var b = newBoard();
    for (var q = 1; q <= pos; q++) { var mm = moves[q - 1]; if (mm) b[mm.y][mm.x] = mm.c; }
    var pr = null;
    try {
      pr = await LocalAI.analyze({
        board: b, moveList: [], matchMs: 600000, turnMs: ms, timeUsedMs: 0,
        dyn: 0, topN: 2, deep: 1, rule: rvaJobEngineRule(job.rule),
        cid: 'rvas-' + job.id + '-' + pos,
        lane: 'main', side: (pos % 2 === 0) ? 1 : 2, liveId: LocalAI.nextLiveId(), tag: 'rva',
        exclusive: true, noPonder: true, clearHash: false, noTick: true
      }, Math.max(9000, ms + 9000));
    } catch (e) { pr = null; }
    spent += ms;
    if (!pr || !pr.candidates || pr.candidates.length < 2) continue;
    var w0 = rvaCandWr(pr.candidates[0]), w1 = rvaCandWr(pr.candidates[1]);
    if (w0 == null || w1 == null || !isFinite(w0) || !isFinite(w1)) continue;
    job.gap[i] = Math.max(0, w0 - w1);
  }
  rvaJobApplyGaps(job);
}
function rvaJobApplyGaps(job) {
  if (!job || !job.gap || !job.res) return;
  Object.keys(job.gap).forEach(function (k) {
    var r = job.res[k];
    if (r) r.gapWr = job.gap[k];
  });
}
function rvaJobRebuildRes(job) {
  if (!job || !job.res || !job.pos) return;
  for (var i = Math.max(1, job.from); i <= job.moves.length; i++) {
    var rr = rvaBuildMoveResCtx(i, job.moves, job.pos, job.rule);
    if (rr) {
      // A kill scan survives the refine/spot rebuild: the flag is about the position,
      // not about the search that produced the win rates.
      var old = job.res[i];
      if (old && old.kind) { rr.kind = old.kind; rr.kline = old.kline; }
      job.res[i] = rr;
    }
  }
  rvaJobApplyGaps(job);
}
async function rvaAnalyzeAll(auto) {
      if (BATCH.running && !auto && !BATCH.pause) batchPauseForManual();
  var curJob = rvaJobForCurrent();
  if (curJob && curJob.run && !auto) {
    rvaJobStop(curJob, false);
    rvaSyncPane();
    return curJob.promise;
  }
  if (RVA.anaOpen) {
    rvaStatus(rvaT('statusAnaOpenPause'));
    return null;
  }
  if (!auto) {
        if (RVA_JOB && !rvaJobForCurrent()) rvaJobStop(RVA_JOB, false);
    rvaJobCancelQueueOnly();
  }
    if (!auto && RVA.lastCompleted && G.moves.length <= (RVA.doneN || 0)) {
    var curIt = (BATCH.cur && batchCurMatches()) ? BATCH.cur : null;
    if (curIt) batchClearAnalysis(curIt, null);
    else batchClearBoardAnalysis();
  }
  rvaStopLiveAna();
  var n = G.moves.length;
  if (!n) { rvaStatus(rvaT('statusBoardEmpty')); return null; }
    if (rvaSanitizeRes()) {
    RVA.lastCompleted = false; RVA.everRan = false; RVA.doneN = 0;
    try { paint(); rvaDrawChart(); } catch (eP0) {}
  }
  var spec = rvaJobSpecFromCurrent(auto);
  if (RVA_JOB && !rvaJobSameBoard(RVA_JOB, spec)) {
        var qp = rvaJobQueue(spec);
    if (!auto) {
      var nm = (RVA_JOB.item && RVA_JOB.item.name) ? RVA_JOB.item.name : rvaT('statusRunLine');
      rvaStatus(rvaT('statusQueued', { name: nm }));
    }
    return qp;
  }
  if (RVA_JOB) return RVA_JOB.promise;
  var job = rvaJobStart(spec);
  return job ? job.promise : null;
}

function rvaStopLiveAna() {
  try {
    if (typeof LIVE_AN !== 'undefined' && LIVE_AN && LIVE_AN.on) {
      LIVE_AN.on = false;
      if (typeof liveAnaClear === 'function') liveAnaClear();
      if (typeof liveAnaUI === 'function') liveAnaUI();
    }
  } catch (e) {}
      try {
    if (typeof BAL !== 'undefined' && BAL && BAL.on) balAbort();
    if (G.ana && G.ana.kind === 'bal') {
      G.ana.gen++;
      G.ana.busy = false; G.ana.kind = '';
      G.ana.marks = []; G.ana.rows = []; G.ana.balBase = null;
      try { if (typeof rtClear === 'function') rtClear(); } catch (eRt) {}
      try { paint(); } catch (ePt) {}
    }
  } catch (eBal) {}
}

function rvaToggleAna(force) {
  var host = rvaEl('rvaAnaHost');
  var card = document.querySelector('.card[data-id="analysis"]');
  var btn = rvaEl('rvaAnaBtn');
  if (!host || !card) return;
  var open = (typeof force === 'boolean') ? force : !RVA.anaOpen;
    if (open && RVA_JOB && !rvaJobDisplayed(RVA_JOB)) {
    try { rvaStatus(rvaT('statusAnaBgBusy')); } catch (eBg) {}
    return;
  }
  RVA.anaOpen = open;
  if (open) {
    rvaCancelAuto();
            if (BATCH.running && !BATCH.pause) batchPauseForManual();
    if (RVA.run) {
      var jAna = rvaJobForCurrent();
      if (jAna) rvaJobStop(jAna, false);
      else { RVA.stop = true; try { LocalAI.stopLane('main'); } catch (e) {} }
    }
    card.hidden = false;
    card.style.display = '';
    card.classList.remove('collapsed');
    host.appendChild(card);
    var axOld = host.querySelector('.rva-ana-close');
    if (axOld) axOld.parentNode.removeChild(axOld);
    host.style.display = 'block';
    if (btn) { btn.textContent = rvaT('calcClose'); btn.classList.add('on'); }
    try { if (typeof rtRender === 'function') rtRender(); } catch (e) {}
    try { paint(); } catch (eP2) {}
    rvaSyncPane();
    rvaStatus(rvaT('statusAnaOpen'));
  } else {
    rvaStopLiveAna();
    host.style.display = 'none';
    if (btn) { btn.textContent = rvaT('calc'); btn.classList.remove('on'); }
    try { paint(); } catch (eP3) {}
    rvaSyncPane();
    rvaStatus(rvaT('statusAnaClosed'));
  }
}

function rvaClearAnalysis() {
  var it = (BATCH.cur && batchCurMatches()) ? BATCH.cur : null;
  var code = rvaJobCode(G.moves);
  var rule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
  if (!it && code) {
    var sameCode = null;
    for (var i = 0; i < BATCH.items.length; i++) {
      var x = BATCH.items[i];
      var xc = '';
      try { xc = movesToCode(batchMoves(x)) || ''; } catch (e0) {}
      if (xc !== code) continue;
      var xr = batchRuleVal(x);
      if (xr == null) xr = rule;
      if (xr === rule) { sameCode = x; break; }
      if (!sameCode) sameCode = x;
    }
    it = sameCode;
  }
  var hasJob = !!(RVA_JOB && !RVA_JOB.discard && RVA_JOB.key === rvaJobKeyOf(G.moves, rule));
  var hasRes = !!(RVA.res && Object.keys(RVA.res).length);
  if (!it && !hasJob && !hasRes && !RVA.lastCompleted && !RVA.everRan) {
    rvaStatus(rvaT('statusNoClear'));
    return;
  }
  if (it) batchClearAnalysis(it, null);
  else batchClearBoardAnalysis();
  rvaStatus(rvaT('statusAnaCleared'));
}

function rvaClearAll() {
  rvaJobStopCurrent();
  rvaCancelAuto();
  RVA.res = {};
  RVA.pos = {};
  RVA.everRan = false;
  RVA.lastCompleted = false; RVA.doneN = 0;
  RVA.anaMs = 0; RVA.runStart = 0;
  RVA.vA = 0; RVA.vB = 0;
  RVA.scrollN = 0;
  RVA._hoverKey = ''; RVA.hover = 0; RVA.hoverPart = ''; RVA.hoverSeries = '';
  G.board = newBoard();
  G.moves = []; G.redo = []; G.curve = []; G.heat = []; G.nums = [];
  G.over = false; G.review = null; G.missRings = []; G.navMark = null;
  try { localStorage.removeItem(RVA_GAME_KEY); } catch (eG) {}
  try { BATCH.sessName = ''; BATCH.sessDate = ''; BATCH.cur = null; BATCH.curHist = null; } catch (eB) {}
  RVA._openKey = '';
  rvaLogClear();
  rvaLog(rvaT('logCleared'));
  rvaSyncCode();
  paint();
  rvaDrawChart();
  rvaSyncPane();
  rvaStatus(rvaT('statusCleared'));
}

function rvaNewGame() {
  rvaJobStopCurrent();
  rvaCancelAuto();
  var had = !!(G.moves && G.moves.length);
  if (had) {
    var code = '';
    try { code = movesToCode(G.moves) || ''; } catch (e1) {}
    if (code) {
      var analyzed = !!(RVA.lastCompleted && RVA.res && Object.keys(RVA.res).length);
      var res = analyzed ? JSON.parse(JSON.stringify(RVA.res)) : null;
      if (BATCH.cur && batchCurMatches()) {
                if (analyzed) { try { batchSyncSelected(); } catch (eS) {} }
        else {
          BATCH.cur.res = null; BATCH.cur.analyzed = false;
          try { batchSave(); batchRender(); } catch (eR2) {}
        }
      } else {
        var it = { id: batchNewId(), name: batchAutoName(), code: code,
          _mv: G.moves.map(function (m) { return [m.x, m.y, m.c]; }),
          res: res, analyzed: analyzed,
          rule: (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0,
          created: Date.now(), date: batchDate(), running: false };
        if (!batchEditRoute([it])) {
          BATCH.items.unshift(it);
          try { batchHistWrite(it); } catch (eHW) {}
        }
        try {
          batchSave(); batchRender();
          batchMsg(rvaT('bpSavedPrev', { name: it.name }) + ' · ' + rvaT(analyzed ? 'bpAnalyzedTag' : 'bpPendingTag'));
        } catch (eB2) {}
      }
    }
  }
  rvaClearAll();
  BATCH.cur = null; BATCH.curHist = null;
  try { batchRender(); batchStartBtn(); } catch (eB3) {}
  if (had) rvaStatus(rvaT('statusCleared'));
}

function rvaNavBackBy(n) {
  if (RVA.run) { rvaStatus(rvaT('statusRunEdit')); return; }
  if (!G.moves.length) return;
  rvaCancelAuto();
  var before = G.moves.length;
  for (var i = 0; i < n && G.moves.length; i++) undoOne();
  if (G.moves.length === before) return;
  rvaSyncCode(); rvaDrawChart(); rvaSyncPane();
  rvaSaveGameSoon();
  rvaStatus(rvaT('statusPlaced', { n: G.moves.length }));
}
function rvaNavBack() { rvaNavBackBy(1); }
function rvaNavNextBy(n) {
  if (RVA.run) { rvaStatus(rvaT('statusRunEdit')); return; }
  if (!G.redo.length) return;
  rvaCancelAuto();
  var before = G.moves.length;
  for (var i = 0; i < n && G.redo.length; i++) redoOne();
  if (G.moves.length === before) return;
      var nx = G.redo.length ? G.redo[G.redo.length - 1][0] : null;
  G.navMark = nx ? { x: nx.x, y: nx.y, c: nx.c } : null;
  RVA.hover = 0; RVA._hoverKey = ''; RVA.hoverText = ''; RVA.hoverPart = ''; RVA.hoverSeries = '';
  rvaSyncCode(); rvaDrawChart(); rvaSyncPane();
  paint();
  rvaSaveGameSoon();
  rvaStatusPlaced();
}
function rvaNavNext() { rvaNavNextBy(1); }
function rvaJumpFirst() {
  if (RVA.run) { rvaStatus(rvaT('statusRunEdit')); return; }
  if (!G.moves.length) return;
  rvaCancelAuto();
  var earliest = bulkUndoAll(false);
  G.over = false;
  G.curve = []; G.heat = []; G.nums = [];
  recomputeOver(); persistGame();
  anaResetKeepBal();
  liveAnaBoardChanged();
  G.navMark = earliest ? { x: earliest.x, y: earliest.y, c: earliest.c } : null;
  RVA.hover = 0; RVA._hoverKey = ''; RVA.hoverText = ''; RVA.hoverPart = ''; RVA.hoverSeries = '';
  rvaSyncCode(); rvaDrawChart(); rvaSyncPane();
  paint();
  rvaSaveGameSoon();
  rvaStatusPlaced();
}
function rvaJumpLast() {
  if (RVA.run) { rvaStatus(rvaT('statusRunEdit')); return; }
  if (!G.redo.length) return;
  rvaCancelAuto();
  var last = bulkRedoAll();
  G.heat = []; G.nums = [];
  G.curve = G.curve.filter(function (p) { return p.i < G.moves.length; });
  recomputeOver(); persistGame();
  anaResetKeepBal();
  liveAnaBoardChanged();
  G.navMark = last ? { x: last.x, y: last.y, c: last.c } : null;
  RVA.hover = 0; RVA._hoverKey = ''; RVA.hoverText = ''; RVA.hoverPart = ''; RVA.hoverSeries = '';
  rvaSyncCode(); rvaDrawChart(); rvaSyncPane();
  paint();
  rvaSaveGameSoon();
  rvaStatusPlaced();
  bgThinkKick(140);
}
function rvaLayout(map) {
  if (RVA.run) { rvaStatus(rvaT('statusRunEdit')); return; }
  if (!G.moves.length) return;
    if (layoutApply(map)) {
    rvaSyncCode(); rvaDrawChart(); rvaSyncPane(); rvaSaveGameSoon();
  }
}

function rvaOnBoardClick(ev) {
  var rect = els.board.getBoundingClientRect();
  var hit = cellAt(ev.clientX - rect.left, ev.clientY - rect.top);
  if (!hit) return;
  if (G.board[hit.y][hit.x]) return;
    if (RVA.run) {
    if (!rvaJobStopCurrent()) {
      RVA.stop = true;
      try { LocalAI.stopLane('main'); } catch (eStop) {}
    }
  }
  rvaCancelAuto();
  if (!place(hit.x, hit.y)) return;
      var placedN = G.moves.length;
  setTimeout(function () {
    rvaInvalidateFrom(placedN);
    rvaSyncCode();
    rvaDrawChart();
    rvaSyncPane();
    rvaSaveGameSoon();
        rvaStatusPlaced();
  }, 0);
}

function rvcSendCmd(cmd) {
  if (!HOST || !cmd) return;
  try { tellHost({ type: 'chartCmd', cmd: cmd }); } catch (e) {}
}
function rvcApplySnap(sn) {
  if (!sn || typeof sn !== 'object') return;
  RVA._applyingSnap = true;
  G.moves = [];
  (sn.moves || []).forEach(function (a) {
    if (a && a.length >= 3) G.moves.push({ x: a[0] | 0, y: a[1] | 0, c: a[2] | 0 });
  });
  RVA.res = sn.res && typeof sn.res === 'object' ? sn.res : {};
  if (sn.mode === 'both' || sn.mode === 'black' || sn.mode === 'white') RVA.mode = sn.mode;
  if (sn.chart === 'bar' || sn.chart === 'line') RVA.chart = sn.chart;
  if (sn.show === 'win' || sn.show === 'eval') RVA.show = sn.show;
  if (typeof sn.label === 'boolean') RVA.label = sn.label;
  if (typeof sn.showNum === 'boolean') RVA.showNum = sn.showNum;
  RVA.run = !!sn.run;
  RVA.lastCompleted = !!sn.done;
  RVA.doneN = RVA.lastCompleted ? G.moves.length : 0;
  RVA.secs = +sn.secs || RVA.secs;
  RVA.from = +sn.from || 1;
  RVA.vA = +sn.a || 0; RVA.vB = +sn.b || 0;
  RVA.rvcSt1 = sn.st1 || '';
  RVA.rvcSt2 = sn.st2 || '';
  RVA.rvcSt3 = sn.st3 || '';
  RVA.rvcLang = (sn.lang === 'en') ? 'en' : 'zh';
  if (sn.lang === 'en' || sn.lang === 'zh') {
    S.lang = sn.lang;
    document.body.setAttribute('data-lang', S.lang);
  }
  document.title = 'Chart · Meter Gomoku 4.58';
  RVA.statusText = RVA.rvcSt1;
  var lb = rvaEl('rvaLog');
  if (lb) {
    lb.innerHTML = '';
    (sn.log || []).forEach(function (t) {
      var div = document.createElement('div');
      div.className = 'rva-log-line';
      div.textContent = t;
      lb.appendChild(div);
    });
    lb.scrollTop = lb.scrollHeight;
  }
  rvaStatusRender();
  rvaRangeEnsure();
  rvaRangeClamp();
  rvaDrawChart();
  RVA._applyingSnap = false;
}
function bootRvc() {
  var st = {};
  try { st = JSON.parse(localStorage.getItem('gbcalc.settings.v1') || '{}') || {}; } catch (e0) {}
  if (st.theme) S.theme = st.theme;
  if (st.customBase) S.customBase = st.customBase;
  if (st.cssVars) { S.cssVars = st.cssVars; applyColorVars(st.cssVars); }
  if (st.lang === 'zh' || st.lang === 'en') S.lang = st.lang;
  applyFontVars();
  try { applyColors(); } catch (e1) {}
  document.body.setAttribute('data-theme', themeKey());
  document.body.setAttribute('data-lang', S.lang || 'zh');
  document.body.classList.add('rvc');
  document.title = 'Chart · Meter Gomoku 4.58';

    document.body.innerHTML =
    '<div class="rvc-only"><div class="rvc-head">' +
    '<div class="rvc-info" id="rvcInfo"></div>' +
    '<button type="button" class="rvc-pin" id="rvcPin" title="固定在最前">固定</button>' +
    '</div><div class="rvc-canvas"><canvas id="rvaChart"></canvas></div></div>';
  var rvcPin = rvaEl('rvcPin');
  if (rvcPin) rvcPin.addEventListener('click', function () {
    var on = !rvcPin.classList.contains('on');
    rvcPin.classList.toggle('on', on);
    rvcPin.title = on ? '取消固定（当前浮在最前）' : '固定在最前';
    if (HOST) {
      try { window.chrome.webview.postMessage({ type: 'chartPin', on: on }); } catch (eP) {}
    }
  });
  rvaBindChart();
  window.addEventListener('resize', function () { rvaDrawChart(); });
  if (HOST) {
    window.chrome.webview.addEventListener('message', function (ev) {
      var m = ev.data; if (!m) return;
      if (m.type === 'chartSync') rvcApplySnap(m.snap);
    });
    window.chrome.webview.postMessage({ type: 'ready', theme: themeKey(), bg: pageBgHex(), lang: S.lang });
  }
  bootDone();
}

function bootReviewAnalyze() {
  try {
    var st = JSON.parse(localStorage.getItem('gbcalc.settings.v1') || '{}');
    if (st && (st.theme === 'light' || st.theme === 'dark' || st.theme === 'custom')) S.theme = st.theme;
    if (st && (st.customBase === 'light' || st.customBase === 'dark')) S.customBase = st.customBase;
    if (st && st.boardColor) S.boardColor = st.boardColor;
    if (st && st.pageBgColor) S.pageBgColor = st.pageBgColor;
    if (st && st.customColors) S.customColors = st.customColors;
    if (st && st.cssVars) { S.cssVars = st.cssVars; applyColorVars(st.cssVars); }
    if (st && st.uiFont) S.uiFont = st.uiFont;
    if (st && (st.lang === 'zh' || st.lang === 'en')) S.lang = st.lang;
    if (st && (st.rule === 0 || st.rule === 1 || st.rule === 2)) S.rule = st.rule;
    else { var rg = loadRuleGlobal(); if (rg !== null) S.rule = rg; }
    if (st && typeof st.showNum === 'boolean') RVA.showNum = st.showNum;
    if (st && typeof st.previewOn === 'boolean') S.previewOn = st.previewOn;
    if (st && typeof st.undoMark === 'boolean') S.undoMark = st.undoMark;
    if (st && typeof st.coordOn === 'boolean') RVA.coordOn = st.coordOn;
  } catch (e) {}
  applyFontVars();
  try { applyColors(); } catch (eC) {}
  document.body.setAttribute('data-theme', themeKey());
  document.body.classList.add('rva');
  document.title = 'Review and analyze · Meter Gomoku Review';

  S.mode = 'place';
  S.aiB = false; S.aiW = false;
  S.rvNum = true;
  S.showNum = true;
  S.paused = false;

  grab();
  if (!G.board) G.board = newBoard();
  G.moves = []; G.redo = []; G.curve = []; G.heat = []; G.nums = [];
  G.review = null; G.missRings = []; G.over = false;

  if (els.dockL) {
    els.dockL.classList.add('has');
    els.dockL.style.setProperty('--dock-w', '324px');
    els.dockL.innerHTML = RVA_PANE_HTML;
  }
  rvaLoadPrefs();
  try { applyLang(); } catch (eL) {}
  rvaApplyLang();
    try { if (rvaRestoreGame()) rvaSyncCode(); } catch (eRg) {}
  rvaSyncCode();
  layoutBoard();
  paint();
  els.board.addEventListener('click', rvaOnBoardClick);
  wireBoardFileDrop();
  wireSaveShortcut();
  rvaApplyShowOptions();
    try { rvaLayoutRestore(); } catch (eLo) {}
  rvaBindChart();
  var bsR = document.getElementById('btn_settings');
  if (bsR) bsR.onclick = function (e) { e.stopPropagation(); openSettingsWindow(); };
  var bsetR = document.getElementById('btn_set');
  if (bsetR && !bsetR.onclick) bsetR.onclick = function (e) { e.stopPropagation(); openSettingsWindow(); };

  LocalAI.boot();
  enginePrefEnsure();
  enginePrefApplyToS();
  applyEngineConfig();
    try { wireAnalysis(); } catch (eWireAna) {}

  [].forEach.call(document.querySelectorAll('#rvaMode button'), function (b) {
    b.onclick = function () {
      RVA.mode = b.getAttribute('data-rvam') || 'both';
      RVA._hoverKey = ''; RVA.hover = 0; RVA.hoverPart = ''; RVA.hoverSeries = '';
      rvaSavePrefs(); rvaSyncPane(); paint(); rvaDrawChart(); rvaBroadcastSoon();
    };
  });
  [].forEach.call(document.querySelectorAll('#rvaChartMode button'), function (b) {
    b.onclick = function () {
      RVA.chart = b.getAttribute('data-rvac') === 'line' ? 'line' : 'bar';
      RVA._hoverKey = ''; RVA.hover = 0; RVA.hoverPart = ''; RVA.hoverSeries = '';
      rvaSavePrefs(); rvaSyncPane(); paint(); rvaDrawChart(); rvaBroadcastSoon();
    };
  });
  [].forEach.call(document.querySelectorAll('#rvaShow button'), function (b) {
    b.onclick = function () {
      RVA.show = b.getAttribute('data-rvas') === 'eval' ? 'eval' : 'win';
      rvaSavePrefs(); rvaSyncPane(); paint(); rvaDrawChart(); rvaBroadcastSoon();
    };
  });
  [].forEach.call(document.querySelectorAll('#rvaRule button'), function (b) {
    b.onclick = function () {
      var r = +b.getAttribute('data-rvar');
      if (r !== 0 && r !== 1 && r !== 2) r = 0;
      if (r === +S.rule) return;
      if (RVA.run) {
        if (!rvaJobStopCurrent()) {
          RVA.stop = true;
          try { LocalAI.stopLane('main'); } catch (eR) {}
        }
      }
      if (BATCH.running) { BATCH.pause = true; BATCH.paused = true; try { batchStartBtn(); } catch (eBP) {} }
      rvaCancelAuto();
      S.rule = r;
      markRuleManual();
      rvaSaveRuleSetting(r);
            RVA.pos = {}; RVA.res = {};
      RVA.anaMs = 0; RVA.runStart = 0;
      RVA.lastCompleted = false; RVA.everRan = false;
      RVA._hoverKey = ''; RVA.hover = 0; RVA.hoverPart = ''; RVA.hoverSeries = '';
      RVA.hoverText = '';
      rvaSyncPane(); paint(); rvaDrawChart();
      rvaStatus(rvaT('ruleChanged'));
    };
  });
  var detB = rvaEl('rvaDetach');
  if (detB) detB.onclick = function () { rvaOpenDetached(); };
  try { rvaBatchInit(); } catch (eBI) {}
  var numSw = rvaEl('rvaShowNum');
  if (numSw) numSw.onclick = function () {
    RVA.showNum = !RVA.showNum;
    rvaSavePrefs(); rvaSyncPane(); paint();
  };
  var labSw = rvaEl('rvaLabelSw');
  if (labSw) labSw.onclick = function () {
    RVA.label = !RVA.label;
    rvaSavePrefs(); rvaSyncPane(); paint();
  };
  var moreB = rvaEl('rvaMore');
  if (moreB) moreB.onclick = function () {
        if (HOST) { try { tellHost({ type: 'openSettings' }); } catch (eM) {} }
    else { try { window.open('calc.html?set=1&rva=1', '_blank', 'width=512,height=900'); } catch (eM2) {} }
  };
  var cpB = rvaEl('rvaCopy');
  if (cpB) cpB.onclick = rvaCopyCode;
  var psB = rvaEl('rvaPaste');
  if (psB) psB.onclick = rvaPasteCode;
  var imB = rvaEl('rvaImport'), imF = rvaEl('rvaCodeFile');
  if (imB && imF) {
    imB.onclick = function () { imF.value = ''; imF.click(); };
    imF.onchange = function () {
      var f = imF.files && imF.files[0];
      if (!f) return;
      if (f.size > 50 * 1024) { try { toast(rvaT('importBad')); } catch (e0) {} return; }
      f.text().then(function (txt) {
        var code = '';
        if (/\.sgf$/i.test(f.name)) {
          var sg = sgfParse(txt);
          if (sg && sg.moves.length) code = movesToCode(sg.moves);
        } else {
          var arr = batchCodesFromTxt(txt);                if (arr.length) code = arr[0];
        }
        if (!code) { try { toast(rvaT('importBad')); } catch (e1) {} return; }
        rvaApplyCodeText(code);
        try { toast(rvaT('importDone')); } catch (e2) {}
      }).catch(function () { try { toast(rvaT('importBad')); } catch (e3) {} });
      imF.value = '';
    };
  }
  var codeTa = rvaEl('rvaCode');
  if (codeTa) {
    codeTa.addEventListener('keydown', function (e) {
      if (e.key === 'Enter') {
        e.preventDefault();
        rvaApplyCodeText(codeTa.value);
      }
    });
        codeTa.addEventListener('paste', function () {
      setTimeout(function () { rvaApplyCodeText(codeTa.value); }, 0);
    });
  }
  var secEl = rvaEl('rvaSecs'), fromEl = rvaEl('rvaFrom');
  if (secEl) {
    secEl.onchange = function () {
      RVA.secs = rvaClampSecs(secEl.value);
      secEl.value = String(RVA.secs);
      rvaSavePrefs();
    };
  }
  if (fromEl) {
    fromEl.onchange = function () {
      RVA.from = rvaClampFrom(fromEl.value);
      fromEl.value = String(RVA.from);
      rvaSavePrefs();
    };
  }
  var runB = rvaEl('rvaRun');
  if (runB) runB.onclick = function () { rvaAnalyzeAll(); };
  var anaB = rvaEl('rvaAnaBtn');
  if (anaB) anaB.onclick = function () { rvaToggleAna(); };
  var clrB = rvaEl('rvaClear');
  if (clrB) clrB.onclick = rvaClearAnalysis;

    var rfoot = rvaEl('rvaFoot');
  if (rfoot) rfoot.hidden = false;
  var rRun = rvaEl('rvaBoardRun');
  if (rRun) rRun.onclick = function () { rvaAnalyzeAll(); };
  var rPrev = rvaEl('rvaPrev');
  if (rPrev) rPrev.onclick = rvaNavBack;
  var rNext = rvaEl('rvaNext');
  if (rNext) rNext.onclick = rvaNavNext;
  var rPrev5 = rvaEl('rvaPrev5');
  if (rPrev5) rPrev5.onclick = function () { rvaNavBackBy(5); };
  var rNext5 = rvaEl('rvaNext5');
  if (rNext5) rNext5.onclick = function () { rvaNavNextBy(5); };
  var rFirst = rvaEl('rvaFirst');
  if (rFirst) rFirst.onclick = rvaJumpFirst;
  var rLast = rvaEl('rvaLast');
  if (rLast) rLast.onclick = rvaJumpLast;
  var rRst = rvaEl('rvaRestart');
  if (rRst) rRst.onclick = rvaNewGame;
  var rExp = rvaEl('rvaExport');
  if (rExp) rExp.onclick = rvaExportAnalysis;
  var rRot = rvaEl('rvaRot');
  if (rRot) rRot.onclick = function () { rvaLayout(ROT_CW); };
  var rMir = rvaEl('rvaMirror'), rShf = rvaEl('rvaShift');
  var mirPop = rvaEl('rvaMirrorPop'), shfPop = rvaEl('rvaShiftPop');
  if (rMir) rMir.onclick = function (e) {
    e.stopPropagation();
    if (shfPop) shfPop.hidden = true;
    if (mirPop) mirPop.hidden = !mirPop.hidden;
  };
  if (rShf) rShf.onclick = function (e) {
    e.stopPropagation();
    if (mirPop) mirPop.hidden = true;
    if (shfPop) shfPop.hidden = !shfPop.hidden;
  };
  var rvaMv = { rvaMvFv: FLIP_H, rvaMvFh: FLIP_V, rvaMvD1: DIAG_1, rvaMvD2: DIAG_2,
                rvaMvLeft: SHIFT_L, rvaMvUp: SHIFT_U, rvaMvDown: SHIFT_D, rvaMvRight: SHIFT_R };
  [].forEach.call(Object.keys(rvaMv), function (id) {
    var b = rvaEl(id);
    if (b) b.onclick = function () { rvaLayout(rvaMv[id]); };
  });
  var mvCl = rvaEl('rvaMvClose');
  if (mvCl) mvCl.onclick = function () { if (mirPop) mirPop.hidden = true; };
  var shCl = rvaEl('rvaShiftClose');
  if (shCl) shCl.onclick = function () { if (shfPop) shfPop.hidden = true; };
  document.addEventListener('click', function (e) {
    if (mirPop && !mirPop.hidden && !mirPop.contains(e.target) && e.target !== rMir) mirPop.hidden = true;
    if (shfPop && !shfPop.hidden && !shfPop.contains(e.target) && e.target !== rShf) shfPop.hidden = true;
  });
    rvaSyncPane();

  els.board.addEventListener('contextmenu', function (ev) {
    ev.preventDefault();
    if (RVA.run) { rvaStatus(rvaT('statusRunUndo')); return; }
    if (!G.moves.length) return;
    rvaCancelAuto();
    undoOne();
    rvaSyncCode();
    rvaDrawChart();
    rvaSyncPane();
    rvaSaveGameSoon();
    rvaStatus(rvaT('statusPlaced', { n: G.moves.length }));
  });
  bindBoardHover();
  window.addEventListener('beforeunload', function () { if (RVA_MODE) { try { rvaSaveGameNow(); } catch (eBU) {} } });
  document.addEventListener('visibilitychange', function () {
    if (RVA_MODE && document.visibilityState === 'hidden') { try { rvaSaveGameNow(); } catch (eVI) {} }
  });
  onLayout(function () {
    fitFont(); layoutBoard(); rvaDrawChart();
    try { if (RVA.indep) { rvaIndepAutoFit(); rvaIndepLayout(); } } catch (eIL) {}
  });
  bindLayoutLoop();
  window.addEventListener('keydown', function (e) {
    if (!RVA_MODE) return;
    var t = e.target;
    var inField = !!(t && t.tagName && /^(INPUT|SELECT|TEXTAREA)$/.test(t.tagName));
    var k = String(e.key).toLowerCase();
        if (!inField && e.ctrlKey && !e.altKey && !e.metaKey) {
      if (k === 'c') { e.preventDefault(); rvaCopyCode(); return; }
      if (k === 'v') { e.preventDefault(); rvaPasteCode(); return; }
    }
    if (inField || e.ctrlKey || e.altKey || e.metaKey) return;
    if (e.code === 'Space' || e.key === ' ') {
      e.preventDefault();
      rvaAnalyzeAll();
      return;
    }
    if (RVA.run) return;
    if (e.key === 'ArrowLeft' || k === 'a') { e.preventDefault(); rvaNavBack(); return; }
    if (e.key === 'ArrowRight' || k === 'd') { e.preventDefault(); rvaNavNext(); return; }
    if (e.key === 'ArrowUp' || k === 'w') {
      e.preventDefault();
      for (var w5 = 0; w5 < 5 && G.redo.length; w5++) rvaNavNext();
      return;
    }
    if (e.key === 'ArrowDown' || k === 's') {
      e.preventDefault();
      for (var s5 = 0; s5 < 5 && G.moves.length; s5++) rvaNavBack();
      return;
    }
    if (k === 'n') { e.preventDefault(); rvaClearAll(); return; }
    if (k === 'q') { e.preventDefault(); rvaLayout(ROT_CCW); return; }
    if (k === 'e') { e.preventDefault(); rvaLayout(ROT_CW); return; }
    if (k === 'z') {
      e.preventDefault();
      RVA.showNum = !RVA.showNum;
      rvaPersistShow(); rvaSavePrefs(); rvaSyncPane(); paint();
      return;
    }
    if (k === 'x') {
      e.preventDefault();
      RVA.coordOn = RVA.coordOn === false;
      rvaPersistShow(); paint();
      return;
    }
    if (k === 'c') {
      e.preventDefault();
      RVA.label = !RVA.label;
      rvaSavePrefs(); rvaSyncPane(); paint();
      return;
    }
  });

  if (HOST) {
    window.chrome.webview.addEventListener('message', function (ev) {
      var m = ev.data; if (!m) return;
      if (m.type === 'engineOut' || m.type === 'engineAck' || m.type === 'engineAsk') {
        try { LocalAI.relay(m); } catch (eRly) {}
        return;
      }
      if (m.type === 'host') {
        G.host = { cpu: m.cpu || 4, threadsDefault: m.threadsDefault || 2, threadsMax: m.threadsMax || 3,
          memMB: m.memMB || 0, native: !!m.native, userThreads: m.userThreads | 0,
          userHashMB: m.userHashMB | 0, physCores: m.physCores || 0, memAvailMB: m.memAvailMB || 0,
          cpuName: m.cpuName || '', variant: m.variant || '' };
        return;
      }
      if (m.type === 'clip') {
        rvaApplyCodeText(m.text || '');
        return;
      }
      if (m.type === 'openFile') {
        var ofCode = codeFromFileText(m.name || '', m.text || '');
        if (ofCode) rvaApplyCodeText(ofCode); else rvaStatus(rvaT('importBad'));
        return;
      }
      if (m.type === 'chartCmd') {
        rvaChartCmdApply(m.cmd);
        return;
      }
      if (m.type === 'chartReady') {
        if (RVA.detachTimer) { clearTimeout(RVA.detachTimer); RVA.detachTimer = 0; }
        rvaSetChartWin(true);
        return;
      }
      if (m.type === 'chartClosed') {
        if (RVA.detachTimer) { clearTimeout(RVA.detachTimer); RVA.detachTimer = 0; }
        rvaSetChartWin(false);
        return;
      }
      if (m.type === 'docxSaved') {
        if (m.ok) {
          rvaStatus(rvaT('exportOk', { p: m.path || '' }));
          rvaLog(rvaT('exportOk', { p: m.path || '' }));
        } else {
          rvaStatus(rvaT('exportFail'));
        }
        return;
      }
      if (m.type === 'uiTheme') {
        S.theme = (m.theme === 'light') ? 'light' : 'dark';
        document.body.setAttribute('data-theme', S.theme);
        if (m.cssVars !== undefined) { S.cssVars = m.cssVars || null; applyColorVars(S.cssVars); }
        if (m.lang === 'zh' || m.lang === 'en') S.lang = m.lang;
        if (RVA.uiLang !== S.lang) {
          try { applyLang(); } catch (eL) {}
          try { rvaApplyLang(); } catch (eL2) {}
        }
        paint(); rvaDrawChart();
      } else if (m.type === 'setSync') {
        try { setPatchApply(m.patch || null); } catch (eS) {}
                if (typeof S.showNum === 'boolean' && !!RVA.showNum !== !!S.showNum) {
          RVA.showNum = !!S.showNum;
          rvaSyncPane();
        }
        if (typeof S.coordOn === 'boolean') RVA.coordOn = S.coordOn;
        try { rvaApplyShowOptions(); } catch (eSO) {}
        try { paint(); } catch (eSP) {}
        try { rvaDrawChart(); } catch (eSD) {}
                if (RVA.uiLang !== S.lang) {
          try { rvaApplyLang(); } catch (eL) {}
          try { paint(); } catch (eP) {}
          try { rvaDrawChart(); } catch (eC) {}
        }
      }
    });
    window.chrome.webview.postMessage({ type: 'ready', theme: themeKey(), bg: pageBgHex(), lang: S.lang });
  } else {
    rvaStatus(rvaT('statusBrowser'));
  }
  layoutBoard();
  rvaDrawChart();
  rvaSyncCode();
  rvaStatus(rvaT('statusHint'));
    try {
    if (localStorage.getItem(RVA_CHART_KEY) === '1' && HOST) {
      setTimeout(function () { try { tellHost({ type: 'openChart' }); } catch (eCw) {} }, 260);
    }
  } catch (eCw2) {}
  bootDone();
}

try {
  window.__rvaProbe = {
    snap: function () {
      return { moves: G.moves.length, run: RVA.run, stop: RVA.stop,
               mode: RVA.mode, chart: RVA.chart, show: RVA.show, secs: RVA.secs,
               from: RVA.from, results: Object.keys(RVA.res).length };
    },
    drop: function (x, y) { return place(x, y, false); },
    analyze: function () { return rvaAnalyzeAll(); },
    stop: function () {
      if (RVA.run) {
        if (!rvaJobStopCurrent()) {
          RVA.stop = true;
          try { LocalAI.stopLane('main'); } catch (e) {}
        }
      }
      return true;
    },
    clear: function () { rvaClearAll(); return true; },
    state: RVA
  };
} catch (e) {}

