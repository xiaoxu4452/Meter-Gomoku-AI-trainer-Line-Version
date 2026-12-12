// ---- engine bridge: one host engine, one in-flight ask, latest request wins ----
// Reply: {cands:[{x,y,score,nodes,winrate,line}], best, timeout, elapsed, nodeCount, superseded, error}.
var LocalAI = (function () {
  var seq = 0, liveSeq = 0;
  var pend = {};
  var capWait = {};
          var cur = null, curEv = null, wait = null;
          var ttDirty = false;
  var cfgT = 0, cfgKB = 0;
  var capsCache = null;
  function markTtDirty() { ttDirty = true; }

  function post(o) {
    if (!HOST) return false;
    try { tellHost(o); return true; } catch (e) { return false; }
  }
  function emptyRes(sup, err) {
    return { candidates: [], best: null, timeout: false, elapsed: 0, nodeCount: 0,
             superseded: !!sup, error: err || '' };
  }
  function mapRes(r, job) {
    r = r || {};
    // Side to move at the root. The engine's EVAL/WINRATE are from this side's point of
    // view, so every consumer that wants a colour-relative score needs it. The host does
    // not emit it in the ack, but the request does (`q.side`), and that is the same side
    // the position was built for.
    var qSide = (job && job.q) ? job.q.side : 0;
    var side = (r.side === 1 || r.side === 2) ? r.side : ((qSide === 1 || qSide === 2) ? qSide : 0);
    var cands = (r.candidates || []).map(function (c) {
      var wrKnown = (typeof c.winrateBp === 'number' && c.winrateBp >= 0 && c.winrateBp <= 10000);
      var wr = wrKnown ? c.winrateBp / 10000 : 0.5;
      // Feed the eval->winrate calibration only when both numbers came from the same
      // reply; that pair is the only honest sample of the engine's own value scale.
      if (wrKnown) { try { evalScaleLearn(evalNum(c.eval || ''), wr); } catch (eSL) {} }
      return { x: c.x, y: c.y, winrate: wr, wrKnown: wrKnown, eval: c.eval || '', depth: c.depth || 0,
               speed: r.speed || 0, nodes: r.nodes || 0, side: side,
               line: (c.pv || []).map(function (p) { return [p[0], p[1]]; }) };
    });
    var best = (r.bestX >= 0 && r.bestY >= 0) ? [r.bestX, r.bestY]
                                              : (cands.length ? [cands[0].x, cands[0].y] : null);
    return { candidates: cands, best: best, timeout: !r.finished && !r.bestEval,
                          side: (r.side === 1 || r.side === 2) ? r.side : 0,
             elapsed: r.timeMs || 0, nodeCount: r.nodes || 0, nodes: r.nodes || 0,
             depth: r.depth || 0, superseded: !!r.superseded, error: r.err || '' };
  }
  function liveOf(job, r) {
    r = r || {};
    var pvs = (r.candidates || []).map(function (c) {
      return { x: c.x, y: c.y, eval: c.eval || '', depth: c.depth || 0,
               speed: r.speed || 0, nodes: r.nodes || 0,
               line: (c.pv || []).map(function (p) { return [p[0], p[1]]; }) };
    });
    return { searching: true, t0: job.t0, cid: job.cid,
                                       lane: (job.lane === 'eval') ? 'eval' : 'main', tag: job.tag,
                                       side: (r.side === 1 || r.side === 2) ? r.side :
                   ((job.q && (job.q.side === 1 || job.q.side === 2)) ? job.q.side : 0),
             speed: r.speed || 0, nodes: r.nodes || 0, depth: r.depth || 0,
             eval: (pvs[0] && pvs[0].eval) || '', best: (pvs[0] ? [pvs[0].x, pvs[0].y] : null),
             pvs: pvs };
  }
  function emitLive(job, r) {
    if (job.liveId == null) return;
                if (job.lane === 'eval') return;
    try { onEngineLive(liveOf(job, r)); } catch (e) {}
  }
  function slotSet(job) {
    if (job.lane === 'eval') curEv = job; else cur = job;
  }
  function slotClear(job) {
    if (job.lane === 'eval') { if (curEv === job) curEv = null; }
    else if (cur === job) cur = null;
  }
  function startJob(job) {
    slotSet(job);
    job.t0 = Date.now();
    job.started = true;               if (job.op === 'ask' && ttDirty) { job.q.clearHash = true; ttDirty = false; }
    pend[job.id] = job;
    if (job.op !== 'live') {
      job.timer = setTimeout(function () {
        slotClear(job);
        delete pend[job.id];
        if (job.op === 'balance') { markTtDirty(); job.res({ moves: [], eval: null, swap: false, error: 'timeout' }); }
        else job.rej(new Error('timeout'));
        pump();
      }, job.timeoutMs);
    }
    if (!post({ engine: 1, op: job.op || 'ask', id: job.id, q: job.q })) {
      clearTimeout(job.timer); delete pend[job.id]; slotClear(job);
      if (job.op === 'balance') { markTtDirty(); job.res({ moves: [], eval: null, swap: false, error: 'engine unavailable' }); }
      else if (job.onEnd) { try { job.onEnd({ error: 'engine unavailable', stopped: true }); } catch (e) {} }
      else job.rej(new Error('engine unavailable'));
      pump();
    }
  }
  function endJob(job, res) {
    if (!job) return;
                if (job.started && job.op === 'balance') markTtDirty();
    if (job.onEnd) { try { job.onEnd(res || {}); } catch (e) {} return; }
    try { job.res(res); } catch (e) {}
  }
  function stopLiveJob(job) {
    if (!job) return;
    var isEv = (job.lane === 'eval');
    if (wait === job) { wait = null; endJob(job, { stopped: true }); return; }
    var running = isEv ? (curEv === job) : (cur === job);
    if (job.id != null && pend[job.id]) { delete pend[job.id]; clearTimeout(job.timer); running = true; }
    slotClear(job);
                    if (running) { try { post({ engine: 1, op: 'stop', id: ++seq, q: { lane: isEv ? 'eval' : 'main', live: 1 } }); } catch (e) {} }
    endJob(job, { stopped: true });
    pump();
  }
  function pump() {
    if (cur || !wait) return;
    // the AI move has the engine while it thinks - a queued live job must not jump ahead
    if (G.busy && wait.op === 'live') return;
    var j = wait; wait = null; startJob(j);
  }
  function makeJob(body, timeoutMs, res, rej, op) {
    var b = body || {};
        var lane = (b.lane === 'eval') ? 'eval' : 'main';
    var q = { board: b.board,
              side: (b.side === 1 || b.side === 2) ? b.side : 0,
              rule: b.rule | 0,
              budgetMs: Math.max(200, b.turnMs | 0),
                                                                      dyn: (b.dyn === 0) ? 0 : 1,
              matchMs: (b.matchMs > 0) ? (b.matchMs | 0) : 600000,
              key: b.key || 0,
              lane: lane };
    if (op === 'balance') {
      q.topN = 1; q.pondering = false;
      q.mode = (b.mode === 'two') ? 'two' : 'one';
      q.bias = b.bias | 0;
    } else {
                  q.topN = Math.max(1, Math.min(24, b.topN | 0));
      q.pondering = !b.noPonder;
      if (b.scan) q.mode = 3;
      // VCT (4) / VCF-only (5) reconnaissance: depth = attacker moves, nodes = threat-node cap.
      if (b.mode === 4 || b.mode === 5) {
        q.mode = b.mode;
        q.depth = Math.max(2, Math.min(32, b.depth | 0 || 12));
        q.nodes = Math.max(200000, b.nodes | 0 || 1200000);
        q.noTick = true;
      }
    }
    if (op === 'live' || b.live) { q.live = true; q.pondering = false; }
        if (b.clearHash) q.clearHash = true;
        if (b.noTick) q.noTick = true;
        if (b.deep) q.deep = true;
    return { id: ++seq, timer: null, res: res, rej: rej, op: op || 'ask', lane: lane,
             liveId: (b.liveId == null ? null : b.liveId), tag: b.tag || '', cid: b.cid || '',
             exclusive: !!b.exclusive, timeoutMs: timeoutMs || 20000, t0: Date.now(), q: q };
  }
  function submit(job) {
            if (job.lane === 'eval') {
      if (curEv) {
        var oldEv = curEv; curEv = null;
        delete pend[oldEv.id]; clearTimeout(oldEv.timer);
        endJob(oldEv, emptyRes(true));
      }
      startJob(job);
      return;
    }
    if (job.op === 'live') {
                        if (G.busy) {
                                if (wait) endJob(wait, wait.op === 'live' ? { busy: true, stopped: true } : emptyRes(true));
        wait = job; return;
      }
      if (cur) { endJob(job, { busy: true, stopped: true }); return; }
      startJob(job);
      return;
    }
    if (wait) { endJob(wait, emptyRes(true)); wait = null; }
    if (cur && cur.op === 'live') {
      var oldL = cur; cur = null; delete pend[oldL.id]; clearTimeout(oldL.timer);
      try { post({ engine: 1, op: 'stop', id: ++seq, q: {} }); } catch (e) {}
      endJob(oldL, emptyRes(true));
      startJob(job);
      return;
    }
    if (!cur) { startJob(job); return; }
    if (job.exclusive && !cur.exclusive) {
      var old = cur; cur = null; delete pend[old.id];
      clearTimeout(old.timer);
      try { post({ engine: 1, op: 'stop', id: ++seq, q: {} }); } catch (e) {}
      endJob(old, emptyRes(true));
      startJob(job);
      return;
    }
    wait = job;
  }
  function ask(body, timeoutMs) {
    return new Promise(function (res, rej) { submit(makeJob(body, timeoutMs, res, rej, 'ask')); });
  }
  function balance(body, timeoutMs) {
    return new Promise(function (res, rej) { submit(makeJob(body, timeoutMs, res, rej, 'balance')); });
  }
  function caps() {
    return new Promise(function (resolve) {
      var id = ++seq;
      capWait[id] = resolve;
      if (!post({ engine: 1, op: 'caps', id: id, q: {} })) { delete capWait[id]; resolve(null); return; }
      setTimeout(function () {
        if (capWait[id]) { delete capWait[id]; resolve(capsCache); }
      }, 8000);
    });
  }
  function balanceResOf(r) {
    r = r || {};
    var pts = (r.pts || []).map(function (p) { return [p[0], p[1]]; });
    var ev = r.bestEval, num = null;
    if (typeof ev === 'string' && ev) {
      if (/^[+-]?M/.test(ev)) num = (ev.charAt(0) === '-') ? -1000 : 1000;
      else { var n = parseInt(ev, 10); num = isNaN(n) ? null : n; }
    }
    return { moves: pts, eval: num, swap: !!r.swap, error: r.err || '', depth: r.depth || 0 };
  }
  function onAck(m) {
    if (!m || !m.id) return;
    if (m.op === 'caps') {
      var cw = capWait[m.id];
      if (cw) { delete capWait[m.id]; capsCache = m.res || null; cw(capsCache); }
      return;
    }
    var job = pend[m.id];
    if (!job) return;
    delete pend[m.id];
    clearTimeout(job.timer);
    slotClear(job);
    if (job.op === 'balance') {
      var br = balanceResOf(m.res);
      if (m.ok === false && m.err) br.error = String(m.err);
                        markTtDirty();
      job.res(br);
      pump();
      return;
    }
    if (job.liveId != null && job.lane !== 'eval') {
                  try { onEngineLive({ lane: 'main', tag: job.tag, searching: false }); } catch (e) {}
    }
    if (m.ok === false) {
      var er = String(m.err || 'engine error');
      if (job.op === 'live' || job.onEnd) {
        endJob(job, { superseded: (er === 'superseded'), stopped: true, error: er });
      } else if (er === 'superseded') job.res(emptyRes(true));
      else if (er === 'search timeout') {
        var tr = (m.res && (m.res.candidates || []).length) ? mapRes(m.res, job)
                                                            : emptyRes(false, 'search timeout');
        tr.timeout = true;
        job.res(tr);
      }
      else job.rej(new Error(er));
    } else if (job.op === 'live' || job.onEnd) {
      endJob(job, mapRes(m.res, job));
    } else {
      job.res(mapRes(m.res, job));
    }
    pump();
  }
  function onTickMsg(m) {
    if (!m || m.phase !== 'tick' || !m.id) return;
    var job = pend[m.id];
    if (!job) return;
    if (m.res) {
      job.last = m.res;
      if (job.onTick) { try { job.onTick(mapRes(m.res, job)); } catch (e) {} }
    }
    emitLive(job, m.res);
  }
  function failAll(err) {
    var dying = [cur, curEv];
    cur = null; curEv = null;
    for (var i = 0; i < dying.length; i++) {
      var d = dying[i];
      if (!d) continue;
      clearTimeout(d.timer); delete pend[d.id];
      if (d.onEnd) { try { d.onEnd({ stopped: true, error: String(err) }); } catch (e) {} }
      else { try { d.rej(err); } catch (e) {} }
    }
    for (var k in pend) {
      clearTimeout(pend[k].timer);
      if (pend[k].onEnd) { try { pend[k].onEnd({ stopped: true, error: String(err) }); } catch (e) {} }
      else { try { pend[k].rej(err); } catch (e) {} }
    }
    pend = {};
    if (wait) {
      var w = wait; wait = null;
      if (w.onEnd) { try { w.onEnd({ stopped: true, error: String(err) }); } catch (e) {} }
      else { try { w.rej(err); } catch (e) {} }
    }
  }
  return {
    boot: function () { caps(); return HOST; },
    isReady: function () { return !!(capsCache && capsCache.available) || HOST; },
    nextLiveId: function () { return ++liveSeq; },
    analyze: function (body, ms) {
      if (window.__GB_TEST__) return Promise.reject(new Error('stub: no engine in test'));
      if (!HOST) return Promise.reject(new Error('engine unavailable'));
      return ask(body, Math.max(9000, ms || 20000));
    },
    // VCT / VCF reconnaissance (mode 4 = VCT, 5 = VCF-only). Returns the usual mapped result;
    // candidates[0].line is the forced-win line (attacker/defender alternating).
    vct: function (body, ms) {
      if (window.__GB_TEST__ || !HOST) return Promise.reject(new Error('engine unavailable'));
      return ask(body, Math.max(9000, ms || 12000));
    },
    live: function (body, onTick, onEnd) {
      if (window.__GB_TEST__ || !HOST) {
        if (onEnd) { try { onEnd({ error: 'engine unavailable', stopped: true }); } catch (e) {} }
        return { stop: function () {} };
      }
      var job = makeJob(body, 0, function () {}, function () {}, 'live');
      job.onTick = onTick || null; job.onEnd = onEnd || null;
      submit(job);
      return { stop: function () { stopLiveJob(job); } };
    },
    // Balance search that keeps running: op=balance with q.live so the host drops the budget cap,
    // plus tick callbacks - the picks are re-read from every streamed PV block.
    balanceLive: function (body, onTick, onEnd) {
      if (window.__GB_TEST__ || !HOST) {
        if (onEnd) { try { onEnd({ error: 'engine unavailable', stopped: true }); } catch (e) {} }
        return { stop: function () {} };
      }
      var job = makeJob(body, 3700000, function () {}, function () {}, 'balance');
      job.onTick = onTick || null; job.onEnd = onEnd || null;
      submit(job);
      return { stop: function () { stopLiveJob(job); } };
    },
    balance: function (body, ms) {
      if (window.__GB_TEST__) return Promise.reject(new Error('stub: no engine in test'));
      if (!HOST) return Promise.reject(new Error('engine unavailable'));
      return balance(body, Math.max(9000, ms || 20000));
    },
    config: function (threads, hashMB, weights, extra) {
      cfgT = threads || 0; cfgKB = (hashMB || 0) * 1024;
      extra = extra || {};
      post({ engine: 1, op: 'config', id: ++seq,
             q: { threads: cfgT, hashMB: Math.round(cfgKB / 1024), weights: weights || '',
                  caution: extra.caution, maxDepth: extra.maxDepth, maxNodes: extra.maxNodes,
                  variant: extra.variant || '' } });
    },
    restart: function () {
      post({ engine: 1, op: 'stop', id: ++seq, q: { lane: 'main' } });
            markTtDirty();
      failAll(new Error('engine reconnecting'));
    },
        markDirty: function () { markTtDirty(); },
    kick: function () { try { pump(); } catch (e) {} },
    stopLane: function (lane) {
            post({ engine: 1, op: 'stop', id: ++seq, q: { lane: (lane === 'eval') ? 'eval' : 'main' } });
    },
    relay: function (m) {
      if (!m) return;
      if (m.type === 'engineAck') onAck(m);
      else if (m.type === 'engineAsk') onTickMsg(m);
    },
  };
})();

try { setInterval(function () { LocalAI.kick(); }, 600); } catch (e) {}

function apiBalance(body, ms) {
  if (window.__GB_TEST__) return Promise.reject(new Error('stub: no engine in test'));
  return LocalAI.balance(body, ms);
}
var RAPFI_MATE = 30000;
var RAPFI_MATE_MAX_PLY = 500;
var RAPFI_EVAL_MAX = 6000;
var RAPFI_MATE_FMT_MAX = 225;
function fmtMatePly(sign, ply) {
  var p = Math.round(+ply);
  if (!isFinite(p) || p < 0) p = 0;
  if (p > RAPFI_MATE_FMT_MAX) return sign + 'M';
  return sign + 'M' + p;
}

var RIF_OPENINGS = [

  { w: [8, 7], b: [6, 7] }, { w: [8, 7], b: [7, 9] }, { w: [8, 7], b: [6, 6] },
  { w: [8, 7], b: [6, 8] }, { w: [8, 7], b: [9, 5] }, { w: [8, 7], b: [7, 6] },
  { w: [8, 7], b: [8, 6] }, { w: [8, 7], b: [6, 9] }, { w: [8, 7], b: [5, 8] },
  { w: [8, 7], b: [9, 8] }, { w: [8, 7], b: [5, 7] }, { w: [8, 7], b: [8, 9] },
  { w: [8, 7], b: [5, 5] },

  { w: [8, 8], b: [6, 7] }, { w: [8, 8], b: [6, 8] }, { w: [8, 8], b: [9, 6] },
  { w: [8, 8], b: [6, 6] }, { w: [8, 8], b: [9, 9] }, { w: [8, 8], b: [10, 7] },
  { w: [8, 8], b: [7, 6] }, { w: [8, 8], b: [8, 5] }, { w: [8, 8], b: [10, 10] },
  { w: [8, 8], b: [5, 8] }, { w: [8, 8], b: [6, 9] }, { w: [8, 8], b: [8, 9] },
  { w: [8, 8], b: [5, 6] }
];
function evalNum(ev) {
  if (ev === null || ev === undefined) return NaN;
  var s = String(ev).trim();
  if (!s || /^(VAL_NONE|VAL_INF|-VAL_INF)$/i.test(s)) return NaN;
  var m = /^([+-]?)M(\d+|\*)$/i.exec(s);
  if (m) {
    var ply = (m[2] === '*') ? RAPFI_MATE_MAX_PLY
                             : Math.max(1, Math.min(RAPFI_MATE_MAX_PLY, parseInt(m[2], 10)));
    var mv = RAPFI_MATE - ply;
    return (m[1] === '-') ? -mv : mv;
  }
  var v = parseFloat(s.replace('+', ''));
  if (isNaN(v)) return NaN;
  return Math.max(-RAPFI_EVAL_MAX, Math.min(RAPFI_EVAL_MAX, v));
}

function boardFp() {
  var n = G.moves.length, l = n ? G.moves[n - 1] : null;
  return n + ':' + (l ? l.x + ',' + l.y : '-');
}

function fmtEval(ev) {
  var s = String(ev == null ? '' : ev).trim();
  if (!s) return '';
  var m = /^([+-]?)M(\d+|\*)$/i.exec(s);
  if (m) {
    var sg = (m[1] === '-') ? '-' : '+';
    return (m[2] === '*') ? (sg + 'M') : fmtMatePly(sg, parseInt(m[2], 10));
  }
  var n = parseFloat(s.replace('+', ''));
  if (isNaN(n)) return s.slice(0, 5);
  if (n > RAPFI_EVAL_MAX) n = RAPFI_EVAL_MAX;
  else if (n < -RAPFI_EVAL_MAX) n = -RAPFI_EVAL_MAX;
  return (n > 0 ? '+' : '') + Math.round(n);
}

function flipEvalText(ev) {
  var s = String(ev == null ? '' : ev).trim();
  if (!s) return '';
  var m = /^([+-]?)M(\d+|\*)$/i.exec(s);
  if (m) return fmtEval((m[1] === '-') ? ('M' + m[2]) : ('-M' + m[2]));
  var n = parseFloat(s.replace('+', ''));
  if (isNaN(n)) return s;
  return fmtEval(-n);
}
