// ---- evaluation curve: black / white lines, self-rescaling axis ----
function pushCurve(ply, vFromMover, moverIsBlack) {
  var b = moverIsBlack ? vFromMover : -vFromMover;
  G.curve = G.curve.filter(function (p) { return p.i !== ply; });
  G.curve.push({ i: ply, b: b, w: -b });
  G.curve.sort(function (a, c) { return a.i - c.i; });

  if (linkSessionOn()) {
    try { tellHost({ type: 'linkEval', curve: G.curve.map(function (p) {
      return { i: p.i, b: Math.max(-999, Math.min(999, Math.round(p.b))) }; }) }); } catch (e) {}
  }
}

function engineRule() {
  var r = +S.rule;
  if (r === 6 || r === 7 || r === 8) return 2;
  return (r === 0 || r === 1 || r === 2 || r === 5) ? r : 0;
}

async function analyze(turnMs, topN, lane, side, tag, opt) {

  if (linkSessionOn()) return Promise.reject(new Error('link session: main analyze paused'));
    var guardBoard = (opt && opt.board) || G.board;
  var guardSide = (side === 1 || side === 2) ? side : curColor();
  if (guardSide === 1 && renjuForcedLoss(guardBoard, 1)) {
    return { candidates: [], best: null, forbidLoss: true, side: 1 };
  }
  try { bgThinkStop(); } catch (eBG) {}
        var liveWasOn = !!(typeof LIVE_AN !== 'undefined' && LIVE_AN && LIVE_AN.on);
  if (liveWasOn && !(opt && opt.keepLive)) { try { liveAnaStopJob(); } catch (eLS) {} }
  var ply = G.moves.length;
  var effSide = (side === 1 || side === 2) ? side : curColor();
  try {
    var r = await LocalAI.analyze({

      board: (opt && opt.board) || G.board, moveList: [],
      matchMs: 600000, turnMs: turnMs, timeUsedMs: 0,
      dyn: S.dynTime !== false ? 1 : 0,
      topN: topN, rule: engineRule(), cid: 'calc-' + ply + (lane ? '-' + lane : ''),
      lane: lane || 'main', side: (side === 1 || side === 2) ? side : 0,
      liveId: LocalAI.nextLiveId(), tag: tag || '',

      exclusive: !!(opt && opt.exclusive),

      urgent: (opt && opt.user) ? 'user' : !!(opt && opt.urgent),
      noPonder: (opt && opt.noPonder !== undefined) ? !!opt.noPonder : true,
    }, Math.max(9000, turnMs + 9000));
    if (r && r.candidates) r.candidates.forEach(function (c) { if (c) c.side = effSide; });
    if (G.engineOffline) { G.engineOffline = false; G.retryLeft = null; refreshUI(); }
    return r;
  } catch (e) {

    if (!RV_MODE && !G.review) noteEngineDown();
    throw e;
  } finally {
    // engine is free again -> put the residency analysis back on duty
    try { if (liveWasOn && LIVE_AN.on) liveAnaScheduleRetry(200); } catch (eLR) {}
  }
}

var ENGINE_TURN_GAIN = 1.26;
function engineTurnMs(targetMs) {
  var t = Math.max(200, Math.round(targetMs));
  if (t < 800) return t;
  return Math.round(t * ENGINE_TURN_GAIN);
}
function aiTurnBudget() {
  return engineTurnMs(Math.max(300, S.turnMs || 2000));
}

function heatBudget() {
  var base = (S.turnMs || 2000) * 0.5;
  return Math.max(900, Math.min(4000, Math.round(base)));
}

var HEAT_PAL = [
  ['rgba(0,191,165,.66)', 'rgba(120,200,80,.50)'],
  ['rgba(0,191,165,.66)', 'rgba(120,200,80,.50)', 'rgba(255,179,193,.55)'],
  ['rgba(0,191,165,.60)', 'rgba(120,200,80,.55)', 'rgba(255,179,193,.55)', 'rgba(255,200,215,.42)'],
];

var ANA_PAL = [
  { badge: 'rgba(0,170,178,.95)',  ring: 'rgba(255,255,255,.95)' },
  { badge: 'rgba(70,168,96,.95)',   ring: 'rgba(255,255,255,.95)' },
  { badge: 'rgba(150,172,40,.95)',  ring: 'rgba(255,255,255,.95)' },
  { badge: 'rgba(150,172,40,.95)',  ring: 'rgba(255,255,255,.95)' },
  { badge: 'rgba(150,172,40,.95)',  ring: 'rgba(255,255,255,.95)' },
];
var ANA_BAL = { badge: 'rgba(124,77,255,.95)', ring: 'rgba(255,255,255,.95)' };

function anaInlineMetrics(ctx, mk, mr) {
  var multi = String(mk.badge).length > 1;

  var rf = Math.max(7, mr * 0.5);
  var ef = Math.max(7, mr * 0.58);
  var efMin = Math.max(7, mr * 0.32);

  var lim = multi ? mr * 2.2 : mr * 1.7;
  ctx.font = '600 ' + ef + 'px "Segoe UI",system-ui,sans-serif';
  while (mk.label && ef > efMin && ctx.measureText(mk.label).width > lim) {
    ef -= 0.5;
    ctx.font = '600 ' + ef + 'px "Segoe UI",system-ui,sans-serif';
  }
  var bw = 0, lw = 0;
  ctx.font = '700 ' + rf + 'px "Segoe UI",system-ui,sans-serif';
  bw = ctx.measureText(mk.badge).width;
  if (mk.label) {
    ctx.font = '600 ' + ef + 'px "Segoe UI",system-ui,sans-serif';
    lw = ctx.measureText(mk.label).width;
  }
  var pw, ph;
  if (multi) { pw = Math.min(Math.max(bw, lw) + mr * 0.9, mr * 2.35); ph = mr * 1.9; }
  else { pw = mr * 2; ph = mr * 2; }
  return { multi: multi, rf: rf, ef: ef, pw: pw, ph: ph };
}

var HEAT_FAST_MS = 260;

function clearHeat() {
  G.heatGen++;
  G.heat = [];
  G.nums = [];
  G.think = [];
}

function clearCoach() {
  G.coachGen++;
  G.coach = [];
}

async function coachPass(gen, fp, ms) {
  try {

    var r = await analyze(ms, 8, 'main', curColor(), T('tagCoach'), { exclusive: true, noPonder: true });
    var cs = (r && r.candidates) || [];
    if (gen !== G.coachGen || fp !== boardFp()) return false;
    if (!cs.length) return false;
    G.coach = cs.map(function (c, i) {
      return { x: c.x, y: c.y, tier: 1 + Math.floor(i * 4 / cs.length), ev: fmtEval(c.eval) };
    });
    return true;
  } catch (e) { return false; }
}

var COACH_MAX_MS = 8000;
async function refreshCoach() {

  if (linkSessionOn()) { clearCoach(); return; }

  var want = S.coach && !aiVsAi() && S.mode !== 'place' && S.mode !== 'endgame' &&
             !G.review && !RV_MODE && !G.over;
  if (!want) { clearCoach(); return; }
  if (isAiColor(curColor())) { clearCoach(); return; }
  if (G.busy) return;
  var gen = ++G.coachGen;
  var fp = boardFp();
  var got = await coachPass(gen, fp, HEAT_FAST_MS);
  if (gen !== G.coachGen) return;
  if (got) paint();
  if (gen !== G.coachGen || fp !== boardFp()) return;
  if (S.coach && !G.busy && !G.over && !isAiColor(curColor())) {
    var got2 = await coachPass(gen, fp, heatBudget());
    if (gen !== G.coachGen) return;
    if (got2) paint();
  }
}

var gAiGen = 0;
async function aiMove() {
  if (G.busy) return;
    var fkAI = renjuForcedLoss(G.board, curColor());
  if (fkAI) { endForcedLoss(fkAI); return; }
  if (G.moves.length === 0 && curColor() === 1) {
    // (4.47 fix) the tengen open: G.size never existed, so an empty-board AI-black used to
    // throw "reading 'NaN'" inside place() and the engine never moved at all
    var cx = Math.floor(N / 2), cy = Math.floor(N / 2);
    place(cx, cy, false, true);
    return;
  }
  var myGen = ++gAiGen;
  G.busy = true;
  G.think = G.nums.length ? G.nums.map(function (n) { return { x: n.x, y: n.y }; }) : [];
  paint();                     // static thinking rings, painted once
  setTurnPill(T('thinking'));
  try {
    var t0 = Date.now();

    var budget = aiTurnBudget();
    var wasRecon = !!G.reconBoost;
    if (wasRecon) { G.reconBoost = false; }
            var r = null, cs = [];
    for (var att = 0; att < 3; att++) {
      r = await analyze(budget, 1, null, curColor(), T('tagAiMove'),
                        { exclusive: true, urgent: true, noPonder: !S.bgThink || aiVsAi() });
      cs = (r && r.candidates) || [];
      if (cs.length) break;
      if (!(r && r.superseded)) break;
    }

    if (myGen !== gAiGen) { G.think = []; G.busy = false; refreshUI(); return; }

    if (S.paused) { G.think = []; G.busy = false; setTurnPill(T('paused')); refreshUI(); return; }
    if (!cs.length) { setStat(null, T('offline')); G.busy = false; refreshUI(); return; }
    var c0 = cs[0];
    c0.timeMs = Date.now() - t0;
    var best = r.best || [c0.x, c0.y];
    G.lastStat = c0;
    var moverIsBlack = (G.moves.length % 2 === 0);
    pushCurve(G.moves.length, evalNum(c0.eval), moverIsBlack);
    G.redo = [];
    place(best[0], best[1], false, true);

    if (linkSessionOn() && S.linkAuto && !G.over) {
      adFireAt(best[0], best[1], linkBoardFp(G.board), false, false);
    }
    setStat(c0, null);

    clearHeat();
    clearCoach();
    if (settleMove()) { G.busy = false; paint(); bgThinkKick(180); return; }
    paint();
  } catch (e) {
    setStat(null, T('offline'));
  }
  G.busy = false;
  try { LocalAI.kick(); } catch (eK) {}
  refreshUI();

  if (S.coach && !G.over) refreshCoach().then(paint);
  chainAiIfNeeded();
}

function chainAiIfNeeded() {

  if (linkSessionOn()) return;

  if (G.sideSettle) return;
  if (RV_MODE || S.mode !== 'pve' || S.paused || G.review || G.over || G.busy) return;
  if (openActive()) return;
  if (!isAiColor(curColor())) return;
  setTimeout(function () {
    if (G.sideSettle) return;
    if (RV_MODE || S.mode !== 'pve' || S.paused || G.review || G.over || G.busy) return;
    if (!isAiColor(curColor())) return;
    aiMove();
  }, 220);
}

async function aiAssistOnce() {

  if (G.busy || G.review || G.over || openActive() ||
      S.mode === 'place' || S.mode === 'endgame') return;
    var fkA = renjuForcedLoss(G.board, curColor());
  if (fkA) { endForcedLoss(fkA); return; }

  if (S.mode === 'pve' && isAiColor(curColor())) { aiMove(); return; }
  var myGen = ++gAiGen;
  G.busy = true;
  G.think = G.nums.length ? G.nums.map(function (n) { return { x: n.x, y: n.y }; }) : [];
  paint();                     // static thinking rings, painted once
  setTurnPill(T('thinking'));
  try {
    var t0 = Date.now();

    var ab = aiTurnBudget();
    var r = await analyze(ab, 1, null, curColor(), T('tagAssist'), { exclusive: true, urgent: true });
    if (myGen !== gAiGen) { G.think = []; G.busy = false; refreshUI(); return; }
    if (S.paused) { G.think = []; G.busy = false; setTurnPill(T('paused')); refreshUI(); return; }
    var cs = (r && r.candidates) || [];
    if (!cs.length) { setStat(null, T('offline')); G.busy = false; refreshUI(); return; }
    var c0 = cs[0];
    c0.timeMs = Date.now() - t0;
    var best = r.best || [c0.x, c0.y];
    G.lastStat = c0;
    var moverIsBlack = (G.moves.length % 2 === 0);
    pushCurve(G.moves.length, evalNum(c0.eval), moverIsBlack);
    G.redo = [];
    place(best[0], best[1]);
    setStat(c0, null);
    clearHeat();
    clearCoach();
    if (settleMove()) { G.busy = false; paint(); bgThinkKick(180); return; }
    paint();
  } catch (e) {
    setStat(null, T('offline'));
  }
  G.busy = false;
  refreshUI();
  if (S.coach && !G.over) refreshCoach().then(paint);
}

/* 落子音取自成熟围棋软件 Sabaki 的 5 段 pachi 音效（MIT License）。
   Copyright (c) 2015 Yizhou Shen. 随机不重复播放，避免连下同一声音。
   Permission is hereby granted, free of charge, to any person obtaining a copy
   of this software and associated documentation files (the "Software"), to deal
   in the Software without restriction, including without limitation the rights
   to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
   copies of the Software, and to permit persons to whom the Software is
   furnished to do so, subject to the following conditions:
   The above copyright notice and this permission notice shall be included in
   all copies or substantial portions of the Software.
   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND. */
var SFX = { ctx:null, noise:null, pachi:null, lastPachi:-1 };
var SFX_PACHI_URI = [
  "data:audio/mpeg;base64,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",
  "data:audio/mpeg;base64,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",
  "data:audio/mpeg;base64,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",
  "data:audio/mpeg;base64,//uQxAAAAAAAAAAAAAAAAAAAAAAASW5mbwAAAA8AAAAGAAALbAAqKioqKioqKioqKioqKioqVVVVVVVVVVVVVVVVVVVVVVWAgICAgICAgICAgICAgICAqqqqqqqqqqqqqqqqqqqqqqrV1dXV1dXV1dXV1dXV1dXV1f////////////////////8AAAA5TEFNRTMuOTlyAc0AAAAAAAAAABSAJALvQgAAgAAAC2xw56c0AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA//uQxAAAE8lRHhT2AANjr+33M4ADAOBMFaJOCnBVhqxNxDwVASAhB0MjxgThoATA+T42DAwPOpp2SxLEszjWCWTz9+97r154sWUpSjCwzMzMzM169/F78sLDhYsWL73vOzNG169evvjCxevXrzMzX+wZma9+69feh2fr75Rhyl7r169e/iwSyeZn69+/zN73vecovX3vMzNL3v+UWLFi9evXr14fEYPxACAPg//6wcBAEAQ83j9fb0Nh7LQiCIaNaEMa1l7qqBZAwk0aB412RoVW1PVCW0NTIABMRJQEcnMJjMNL1KeZffnUI2IF94OlL6z7r4bZUpQkOwBkETgeu3zTIHicBLwaS26p3CgGC1a30yw1u3I6SKSZnboOc1/KbqyuRyjdentxeUUjuRGFuw15lklr3ovVtUtixXtz+HLG7bW5XNRre4vLZVUpJV3/q0sti9SxLN27eH56btIH3h1pcKmJ93L81T4VaaK9vVcrPxSES/DDHPv////wK/scryOKfr////610CFqKiiQaAA4gOQsE7MRVy11gLeGWCkp//uSxAoA151dUp2HgAr/LCmRh6a56u19+beCX4twsYRBrri7mMWEnILehqFo8mQ3jysZTYXRIxiQqE8SiSlgTQsyyKSUyqP5ySagfIIJEni+qLI9JSKVPkKLaTlBGaXUISP3p6ikTKrJ6QVOoaZCHtCdVJynAsnQzKpB7bTRWpFRRLIUi0JkV+WZbfq9oW/iAmj9OlOwtvXOaPeWVjZzlJSeJ4vYL9wfuD7E82IlvCpWSLeBbG90pi3+HwkKIBTBsAAgMsxwVBbrDVSSxrRdFXrvSfcRWjKGYv9BrUItP1LtPPVoNg5/g5mJPD5Qs5kmTknJcXjnBimcE8cqlK0+WFRWP5iOzL0uzShsy5cX7maQ0XFzWVArIbdc+UJOZFqZhYzmhD0g5RaVIT5sfEpElLzkgqhbIhfy2pVyVDxCV9prFYmdhQ5pfJtyQ5BrkupoqsmT57HkqqXBiXJ+thpGNVSwaCEBTBpUQkrCSHkSIEiI4s0yzGNxi74s9JZqNQDASAAAvGgK4W3dZkzqM7h0eED8i4dUboWAkPNBBA+avFFOXv/7ksQSAdllY0CMMekC4KlnoYezUGCj0iT0iUQbwnAGmhKgWEUC/NJoVpusa6FrMAWA41GUIyDpVyFnsTpUJ1Pk5kdoYJ7MS0kzAr4wdFicow0kg7K43jdUxwnkOEIMa4gEUtqYcVsxVwoU4bqGjkHUjAfwhwDcdKEn4oVxAhpBJKo54iZPuCVS8hx0mAm3ri50jQC/1lTR+HFDYXiPfM06y9gXkgsTK1Mb1uj2gSvHz63xbwrZ1aE//9oMg9GA5EZ+kLmlRiFOc1F9oDdx3Y1akbYV52pqefmKyC3EGBS1pMJZSyl0Ysrc80klcXdhMGK2ZdafFwKd5Q5kWSFhFI+C4O1NSpU6WksMp7t6uSBAiHDiMVDjANNoTzkyrRzoomyH0U44kAZrAoXvSTETVVMRsNSYsgIIJNJ49B0GBGZgeYXmiWI6u8WhURizI5ASgfTF0xoVlDuI4kVC+WaNRb25W7S568P/9oaxEg+CAZ//yISJgVUKAAHcR5GBSgIQkdYFOV5l2QlecNteaZeirePdFo/Em4NPgR2Xtjd+HEnmgo//+5LEFoDaMaMyrDy7Qwo0ZgGGH9iOOwV+03LUCuq4iukvmdT0YzaEpaKjTCkcESGwxCQl6pL6lEemjxfmSF6MxRCKEPiqg3TTJ2uTKOUojLH83oWsGkmQ4CDH2T0+zrPgvRmCxo5ePJWsJUH8McO8DRTymZmxodw1CfrSpkYgFCzunj9XsV0duejEu4KmWTGYExBiOLai25Vu4M0Fw3EhNbhEfwIdsxa43X11EY1P23//P4cCIsIILkMS0rwR8KJKCp7qBLddt1WGS6Xu1dsPy+cPQ+n65MMuYyZxp+vDztvY9bpN3TbiMGbgB3m6z8LgiYvPIw2Vv5OOC1yGXLZVHadpMJlF+dpKGEReQWI480SblDjF3fdWvF665SOgJHC2TAbANBUGqU4IvqiSZD0yOw9A2JJ0VTUsB5o8sHLq/T5Y4cH56ZEmiG8SSaYrYD5O0ioV2B5RKeiZPqR1ZS0s6xeNp71yacyLKy3UqjIbmuqt//umylQjE4wLzwBCQAARwTBAzMsA7U8CTS8hAALirwLNw0tJc7LIs46KjmxJuLtx//uSxBMA2NmhLQ0w+0MJNGVitPAAGBmJy6NSiHGlMmUCbPfaIyZzHuhTrsqpKW9jHmSUDJ10QVWpI1ApCA8TDdUYk649MkoejZULgNDsCsRXNR3XDldBIJUEIR0hkcH4nkVGeiSefJk0o4eDMleP5lZyInLiusTn6k5MH5LB8c8sLrbXTMqXkkUKyJlbG4h6yuXJXJzXLZ7y1v2OvFLzbMoXaXzjj1b//puLg2XAkSLnf//29iglEALZkVYwOEeTl5kI0HoaRoSoZQ+cQW1SNfgRUok0jUXUzzSEzcCwFtNEkRb3FGLpcMMyPsMEB5MidAUTxhCBwxXeTFuRU6gSLbdPLS5hKdVORXNyI2xpB+4q9PJpEnRc4pZV2oNkFY1e97W9ZGCzRFcHTC4RXOR7nscmIDFiSzrUFfiNyncn+HbFLrGs7nrEVkWBljhtrBvfxb471vz/81tiXwbYrmTdptVga+IH////////xjyxYCiO19I+///9rgACNkS5CU7SRRZQANSGTCAANDLzF2kAac5QuoIu6GQuiFgkAguszlTEWf/7ksQVABrKDTWZloAKRbSfK55gAIXIWYnZsJKJiHOECAZADjATgwq1GAnB0gjAjKJEvnzIcQwwXgpjiKRKgSYtQsCgPQdomJqsxIBWXTEdxdHYPMc5QGOPMkUlmKSRLGSBuQzAzErNhhiUmhasxLqlomI9y+fSdA+TjsoF1ZdMFl2pJKpJdTJGpPKRLFlOboLLpqXTq3ZTrRRMjZ6SS0UUDJlv/Ukk3Qf9EkOipJ/rmR9////8pEoh7///5JcYX8mAACAAguKNEiShqRDTJgF+FuFydF+HqLk5QVa905pGKpzSOmkZatkjsmozlEiSJxKnmfU9qqnIkdNIy1bJHZmZ9HEsOJJbM+s/qu5pHZRxq2Z15mcYkSyq8z6JY1VXmUdecau808zOUSJYcSp5yjsaqryRI6852///mf6rGqt7zNa8kZYGASjqDqwVWGvwanvxKkxBTUUzLjk5LjOqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqo=",
  "data:audio/mpeg;base64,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kjMLDVra4kB8wKWKuHzc2SuMWz9mhPHkSKyZta1pK53SJGllza9nqPyu3///lDgY8RASAAgESgwkMYOGKTAV6TNSpQraWyJRRhDaQ4+y5XMR7mGivApWqJHqESUmJolsRp4G+8kSigGK0qhaOMeoRhcmYcgKlrFnb0qsl7RxBHI5lguRpEWDmL+TohJioQwsiAMs0CbE6VLCwnyqsngLalYpuP1S2MjKjzbfISfKr1wZQkokAUkIlGBQKDIgAkBW2VERcOliJUWjEmZbRCU1U9JRQ8WQ46c7vF4MGCIzc1Em9UIl+lK6YjaOrmq/rPnUP5/+r//+f3XhCxySatUCAApasSS5FUL1DnpXKqpaO0suVMTeF9oacllaPac4KHSq//uSxBECmKmdMqww/ssyM+YCsPAA3OQtZ94pRzjutAfuXSyhqww7VdyHmjCpYQ4MKXhJ22XcwFlb6sUk7OlYWdNxeprLsvm4T8PY9TruI3CStegJbT9yKCI7A8OyugUDuBE2Tocac8NTcfUw+n9lxOSKyybDg6Vax5G8PjdGapnz+yVEiQzr57sXIbDjDRLcWn6rFilCjSsnVziz7Js53HXoS/V0RiTnYikNRcLHNJN0/o//Xc4A9VQ9Gwvskg7qakJHttyL0KLqOMSYg98Uhx+xwCRklch/MalGoUbNFXD5yO8uBEDVL6nDhBukYO5Dg5CxIhCDzKYbp6F6LAXxVi6FiJGxHgqzxMoGwWwtouK4bjREDOE50PJomziUkR072X56drpVIQhrHR9RRwNnQlFhLnQnzwWNpOGcScPp+qlXEm1eAk2eZduKxeBDgPGS8F42x307k9rdwZLmLMnW1y3ncm7QGbtLWx1muywKwYsODD22OWa6zv///////////62qH60AABEAAAAAxLA4b7eP+atQtWarf6Bxem7U/wCDIP/7ksQOgBi1uSCZqgAAAAA0g4AABGoLrVg0BA3mBuctSXDlwMKUAxYwDNkiiioo+BhzgLFhCEAUQCYWox/goFAXCARAgAAAAgoZGpLJomk/w4oQkAYFCGg2DQxsDeUsGSyOSWc/h8IC4AIgxCYYQYlBtEOEJktFS0TL/8yFBDmigRyiUBvKH1IeXxnFomVata//xBwjoehQweiMwRM3KhPm5cL5ZF0vVrXWvX//4nIiyk1qWikiikjTMATOeLpMQU1FMy45OS4zqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqo="
];
function sfxContext() {
  if (SFX.ctx) return SFX.ctx;
  try {
    var AC = window.AudioContext || window.webkitAudioContext;
    if (!AC) return null;
    SFX.ctx = new AC();
  } catch (e) { SFX.ctx = null; }
  return SFX.ctx;
}
function sfxNoiseBuf(ac) {
  if (SFX.noise) return SFX.noise;
  var n = Math.round(ac.sampleRate * 0.06);
  var buf = ac.createBuffer(1, n, ac.sampleRate);
  var d = buf.getChannelData(0);
  for (var i = 0; i < n; i++) d[i] = (Math.random() * 2 - 1) * (1 - i / n);
  SFX.noise = buf;
  return buf;
}
function sfxWarm() {
  if ((S.stoneSound || 'place') === 'off') return;
  try { var pl0 = sfxPachiInit(); for (var pi = 0; pi < pl0.length; pi++) if (pl0[pi].load) pl0[pi].load(); } catch (eL) {}
  var ac = sfxContext();
  if (!ac) return;
  sfxNoiseBuf(ac);
  try {
    if (ac.state === 'suspended') {
      var p = ac.resume();
      if (p && p.catch) p.catch(function () {});       }
  } catch (e) {}
}
function sfxWarmSoon() {
      setTimeout(function () { try { sfxWarm(); } catch (e) {} }, 80);
}
function sfxPachiInit() {
  if (SFX.pachi) return SFX.pachi;
  try {
    SFX.pachi = SFX_PACHI_URI.map(function (u) {
      var a = new Audio(u);
      a.preload = 'auto';
      return a;
    });
  } catch (e) { SFX.pachi = []; }
  return SFX.pachi;
}
function sfxSynthPlace() { sfxStone('synth'); }
function sfxClick(ac, at, freq, gain, dur) {
  var o = ac.createOscillator(), g = ac.createGain();
  o.type = 'sine';
  o.frequency.setValueAtTime(freq, at);
  o.frequency.exponentialRampToValueAtTime(Math.max(120, freq * 0.55), at + dur);
  g.gain.setValueAtTime(0.0001, at);
  g.gain.exponentialRampToValueAtTime(gain, at + 0.004);
  g.gain.exponentialRampToValueAtTime(0.0001, at + dur);
  o.connect(g); g.connect(ac.destination);
  o.start(at); o.stop(at + dur + 0.01);
}
function sfxStone(kind) {
  var k = kind || 'place';
  if (k !== 'place' && k !== 'undo' && k !== 'synth') return;
  var mode = S.stoneSound || 'place';
  if (mode === 'off') return;
  if (k === 'place') {
    var list = sfxPachiInit();
    if (list && list.length) {
      var idx = list.length === 1 ? 0 : Math.floor(Math.random() * list.length);
      if (idx === SFX.lastPachi) idx = (idx + 1) % list.length;
      SFX.lastPachi = idx;
      var au = list[idx];
      try {
        au.currentTime = 0; au.volume = 0.82;
        var pr = au.play();
        if (pr && pr.catch) pr.catch(function () { sfxSynthPlace(); });
        return;
      } catch (eP) { sfxSynthPlace(); return; }
    }
    k = 'synth';
  }
  var ac = sfxContext();
  if (!ac) return;
  try { if (ac.state === 'suspended') ac.resume(); } catch (e0) {}
  var t = ac.currentTime + 0.002;
  var src = ac.createBufferSource(), bp = ac.createBiquadFilter(), g = ac.createGain();
  src.buffer = sfxNoiseBuf(ac);
  if (k === 'undo') {
        bp.type = 'bandpass'; bp.frequency.setValueAtTime(3200, t);
    bp.frequency.exponentialRampToValueAtTime(5600, t + 0.055); bp.Q.value = 2.4;
    g.gain.setValueAtTime(0.0001, t);
    g.gain.exponentialRampToValueAtTime(0.20, t + 0.006);
    g.gain.exponentialRampToValueAtTime(0.0001, t + 0.075);
  } else {
        bp.type = 'bandpass'; bp.frequency.value = 4200; bp.Q.value = 1.7;
    g.gain.setValueAtTime(0.42, t);
    g.gain.exponentialRampToValueAtTime(0.0001, t + 0.022);
  }
  src.connect(bp); bp.connect(g); g.connect(ac.destination);
  src.start(t); src.stop(t + (k === 'undo' ? 0.09 : 0.035));
  if (k === 'place' || k === 'synth') {
    sfxClick(ac, t, 3200, 0.26, 0.026);           sfxClick(ac, t + 0.002, 2300, 0.16, 0.020);
    sfxClick(ac, t + 0.004, 1300, 0.09, 0.016);   }
}
function sfxApplySelect() {
  var cb = document.getElementById('chk_stoneSound');
  var wasOn = cb ? !!cb.checked : false;
    if (S.stoneSound !== 'off') S.stoneSound = 'place';
  if (cb) cb.checked = S.stoneSound !== 'off';
  if (cb && cb.checked && !wasOn) sfxWarmSoon();   }
function place(x, y, fromRedo, byAI) {
  if (x < 0 || y < 0 || x >= N || y >= N) return false;
  if (G.board[y][x]) return false;
  
  var wasScan = !byAI && !fromRedo && G.ana.busy && G.ana.kind === 'defend';

  if (!fromRedo) G.redo = [];

  var c = (S.mode === 'endgame' && !S.egSeq) ? (S.egColor || 1) : curColor();
  G.board[y][x] = c;
  G.moves.push({ x: x, y: y, c: c });
  G.navMark = null;
  PV_PREVIEW = null;
  LIVE_AN.t0 = 0;

  G.heat = G.heat.filter(function (h) { return !G.board[h.y][h.x]; });

  G.ana.gen++;
  if (G.ana.defTimer) { clearTimeout(G.ana.defTimer); G.ana.defTimer = null; }
  G.ana.defWinUntil = 0; G.ana.defRefining = false;
  if (G.ana.kind === 'bal' && G.ana.marks.length) {
    
    var hitBal = false;
    for (var bi = 0; bi < G.ana.marks.length; bi++) {
      var bm = G.ana.marks[bi];
      if (bm.x === x && bm.y === y && balMarkMatched(bm)) { hitBal = true; break; }
    }
    G.ana.busy = false;
    if (hitBal && !balMarksLeft()) renderAna(T('balAllDone'), true);
  } else {
    G.ana.busy = false; G.ana.kind = '';
    anaReset();
  }
  liveAnaBoardChanged();
  balBoardChanged();
  bgThinkKick(140);
  paint();
    try { setTimeout(function () { try { sfxStone('place'); } catch (e) {} }, 0); } catch (eSFX) {}

  if (G.fwd && G.fwd.on && !G.fwd.hold) fwdQueue();
  if (wasScan && !G.over) setTimeout(function () {
    if (S.mode === 'place' || S.mode === 'endgame') return;
    try { anaDefend(true); } catch (e) {}
  }, 0);
  return true;
}

function hoverFromEvent(ev) {
  var rect = els.board.getBoundingClientRect();

  return cellAt(ev.clientX - rect.left, ev.clientY - rect.top);
}
var __paintRaf = 0;
function paintSoon() {
  if (__paintRaf) return;
  __paintRaf = (window.requestAnimationFrame || function (f) { return setTimeout(f, 16); })(function () {
    __paintRaf = 0;
    try { paint(); } catch (ePS) {}
  });
}
function bindBoardHover() {
  els.board.addEventListener('mousemove', function (ev) {
    var h = hoverFromEvent(ev), c = G.hover;
    if (!h && !c) return;
    if (h && c && h.x === c.x && h.y === c.y) return;
    G.hover = h; paintSoon();
  });
  els.board.addEventListener('mouseleave', function () {
    if (!G.hover) return;
    G.hover = null; paintSoon();
  });
}

function onBoardClick(ev) {
  var rect = els.board.getBoundingClientRect();
  var g = geom();
  var px = ev.clientX - rect.left, py = ev.clientY - rect.top;
  var hit = cellAt(px, py);
  if (!hit) return;
  var x = hit.x, y = hit.y;
  liveAnaTouch();

  if (G.review && G.review.kind === 'recite') { reciteStep(x, y); return; }
  if (G.review) return;
  if (G.busy) return;
  if (G.over) return;

  if (S.mode === 'pve' && aiVsAi()) { setStat(null, T('sideHintBoth')); return; }

  if (openActive()) {
    var cp = openCallPhase();
    if (cp) {
      if (cp.mode === 'call') openToggleCall(cp.set, cp.cap, x, y);
      else pickCallAt(cp.set, x, y);
      return;
    }
    if (openForbid(x, y)) { setStat(null, T('ofRegion')); paint(); return; }
  }

  if (S.mode === 'pve' && curColor() === 1 && renjuRule() && forbiddenAt(x, y)) {
    setStat(null, T('fbBlocked')); paint(); return;
  }
    if (S.mode !== 'place' && S.mode !== 'endgame') {
    var fkNow = renjuForcedLoss(G.board, curColor());
    if (fkNow) { endForcedLoss(fkNow); paint(); return; }
  }
  if (!place(x, y)) return;
  G.redo = [];
  afterMove();
}

function forbidKindName(kind) {
  if (kind === '33') return T('fbKind33');
  if (kind === '44') return T('fbKind44');
  return T('fbKindOL');
}
function forbidPlayedText(kind, x, y) {
  var xy = coordName(x, y).toUpperCase();
  return T('fbPlayed').replace(/\{xy\}/g, xy).replace('{k}', forbidKindName(kind));
}
function forbidLossText(fk) {
  if (!fk) return T('fbBlocked');
  if (fk.kind === 'multi') return T('fbCaughtMulti').replace('{n}', String(fk.n || 2));
  var xy = (fk.x >= 0 && fk.y >= 0) ? coordName(fk.x, fk.y).toUpperCase() : '-';
  return T('fbCaught').replace(/\{xy\}/g, xy).replace('{k}', forbidKindName(fk.kind));
}
function endForcedLoss(fk) {
  if (!fk) return false;
  G.over = true;
  G.overWinner = 2;
  G.overKind = 'forbidloss';
  G.overForbid = fk.kind;
  G.think = [];
  clearHeat();
  setStat(G.lastStat, T('over') + ' · ' + forbidLossText(fk));
  persistGame();
  refreshUI();
  return true;
}

function settleMove() {
  var last = G.moves[G.moves.length - 1];
  var term = last ? rvaTerminalMove(G.board, last) : null;
  var editMode = (S.mode === 'place' || S.mode === 'endgame');
    if (term && (term.kind === 'five' || !editMode)) {
    G.over = true;
    G.overWinner = term.winner;
    G.overKind = term.kind;
    G.overForbid = (term.kind === 'five') ? '' : term.kind;
    G.think = [];
    clearHeat();
    setStat(G.lastStat, T('over') + ' · ' +
      ((term.kind === 'five') ? winTextFor(term.winner) : forbidPlayedText(term.kind, last.x, last.y)));
    persistGame();
    refreshUI();
    return true;
  }
    if (S.mode !== 'place' && S.mode !== 'endgame') {
    var fk = renjuForcedLoss(G.board, curColor());
    if (fk) return endForcedLoss(fk);
  }
  persistGame();
  return false;
}

function winTextFor(winColor) {
  var my = myColor();
  if (my === 1 || my === 2) return (winColor === my) ? T('youWin') : T('youLose');
  return (winColor === 1 ? T('fwdBlack') : T('fwdWhite')) + ' ' + T('youWin');
}

function afterMove() {
  clearCoach();
  if (settleMove()) { paint(); return; }
  refreshUI();
  G.retryLeft = null;
  if (openActive() && openStep()) { paint(); return; }
  if (S.paused) return;

  if (boardDecided() && (G.ana.marks.length || G.ana.defCells)) {
    if (G.ana.kind === 'bal' && G.ana.marks.length) {
      // Balance picks persist like the Link overlay. Only the user's own
      // stones count them down (place() with byAI=false); AI auto-moves
      // never clear the marks.
      G.ana.busy = false;
      anaMark(null);
    } else {
      G.ana.gen++; G.ana.busy = false;
      if (G.ana.defTimer) { clearTimeout(G.ana.defTimer); G.ana.defTimer = null; }
      G.ana.autoDefend = false;
      G.ana.marks = []; G.ana.rows = []; G.ana.defCells = null;
      anaMark(null); renderAna(T('anIdle'), true);
    }
  }
  if (S.mode === 'place' || S.mode === 'endgame') {
    paint(); return;
  }

  if (G.ana.autoDefend && !G.ana.busy && !G.over && !boardDecided() &&
      !isAiColor(curColor())) { try { anaDefend(true); } catch (e) {} }
  if (isAiColor(curColor())) aiMove();
}

var GAME_TS = 0;
var __stateTmr = null, __stateLast = 0, __statePending = null;

function gameStateObj() {
  return {
    v: 2, ts: Date.now(),
    moves: G.moves.map(function (m) { return [m.x, m.y, m.c]; }),
    rule: S.rule, side: S.side, aiB: !!S.aiB, aiW: !!S.aiW, mode: S.mode,
    sett: { nbest: anaIp(), turnMs: S.turnMs, matchMs: S.matchMs, dyn: !!S.dyn }
  };
}
function stateSaveSoon(o) {
  __statePending = o;
  if (!HOST) return;
  var now = Date.now(), wait = 150 - (now - __stateLast);
  if (wait <= 0) { stateFlush(); return; }
  if (!__stateTmr) __stateTmr = setTimeout(stateFlush, wait);
}
function stateFlush() {
  if (__stateTmr) { clearTimeout(__stateTmr); __stateTmr = null; }
  if (!__statePending) return;
  var o = __statePending; __statePending = null; __stateLast = Date.now();
  try { tellHost({ type: 'stateSave', data: o }); } catch (e) {}
}
function stateValid(o) {
  if (!o || typeof o !== 'object') return false;
  if (o.v !== undefined && (typeof o.v !== 'number' || o.v > 2)) return false;
  if (!Array.isArray(o.moves) || o.moves.length > 225) return false;
  for (var i = 0; i < o.moves.length; i++) {
    var a = o.moves[i];
    if (!Array.isArray(a) || a.length < 2) return false;
    var x = +a[0], y = +a[1];
    if (!(x >= 0 && x < N && y >= 0 && y < N) || Math.floor(x) !== x || Math.floor(y) !== y) return false;
  }
  return true;
}
function applyGameState(o) {
  if (!stateValid(o)) return false;
  G.board = newBoard(); G.moves = []; G.curve = []; G.heat = []; G.nums = []; G.coach = [];
  o.moves.forEach(function (a) {
    var c = a[2] || ((G.moves.length % 2 === 0) ? 1 : 2);
    var x = +a[0], y = +a[1];
    if (G.board[y][x]) return;
    G.board[y][x] = c;
    G.moves.push({ x: x, y: y, c: c });
  });
    if (o.rule === 0 || o.rule === 1 || o.rule === 2 || o.rule === 5) S.rule = o.rule;
  if (o.side === 1 || o.side === 2) S.side = o.side;
  if (typeof o.aiB === 'boolean') S.aiB = o.aiB;
  if (typeof o.aiW === 'boolean') S.aiW = o.aiW;
  if (!LINK_MODE && typeof o.mode === 'string' &&
      (o.mode === 'play' || o.mode === 'place' || o.mode === 'endgame')) S.mode = o.mode;
  var st = o.sett || {};
  var nb = Math.round(+st.nbest || 0);
  if (nb >= 1 && nb <= 8) S.nbest = nb;
  var tm = +st.turnMs || 0;
  if (tm >= 200 && tm <= 300000) S.turnMs = tm;
  GAME_TS = +o.ts || 0;
  try { if (els.sel_rule) els.sel_rule.value = String(S.rule); } catch (e) {}
  try { if (els.num_nbest) els.num_nbest.value = String(anaIp()); } catch (e) {}
  try { if (els.num_turn) els.num_turn.value = turnSecs(); } catch (e) {}
  try { syncSideUI(); } catch (e) {}
  recomputeOver();
    if (!RVA_MODE && G.over && G.overKind === 'forbidloss') {
    var fkLoad = renjuForcedLoss(G.board, (G.moves.length % 2 === 0) ? 1 : 2);
    if (fkLoad) setStat(null, T('over') + ' · ' + forbidLossText(fkLoad));
  }
  paint();
  refreshCoach();
  return !!G.moves.length;
}

function persistGame() {
    if (RVA_MODE) return;
  var o = gameStateObj();
  GAME_TS = o.ts;
  try { localStorage.setItem('gbcalc.game.v1', JSON.stringify(o)); } catch (e) {}
  try { stateSaveSoon(o); } catch (e) {}
      try { batchHistEditPersist(false); } catch (eHE) {}
}

function restoreGame() {
  var o = null;
  try { o = JSON.parse(localStorage.getItem('gbcalc.game.v1') || 'null'); } catch (e) { o = null; }
  if (!o || !o.moves || !o.moves.length) return false;
  return applyGameState(o);
}
window.__gbApplyState = function (o) {
  if (!stateValid(o)) return false;
  if ((+o.ts || 0) < GAME_TS) return false;     return applyGameState(o);
};
try {
  window.addEventListener('pagehide', function () { if (__statePending) stateFlush(); });
  window.addEventListener('beforeunload', function () { if (__statePending) stateFlush(); });
  document.addEventListener('visibilitychange', function () {
    if (document.visibilityState === 'hidden' && __statePending) stateFlush();
  });
} catch (e) {}

function recomputeOver() {
  var over = false, winner = 0;
  for (var i = G.moves.length - 1; i >= 0 && !over; i--) {
    var m = G.moves[i];
    if (winCheck(G.board, m.x, m.y, m.c)) { over = true; winner = m.c; }
  }
  if (!over) {
        var lm = G.moves[G.moves.length - 1];
    var tm = lm ? rvaTerminalMove(G.board, lm) : null;
    if (tm && tm.kind !== 'five') {
      over = true; winner = 2;
      G.overKind = tm.kind; G.overForbid = tm.kind;
    }
  }
  if (!over) {
    var fk = renjuForcedLoss(G.board, (G.moves.length % 2 === 0) ? 1 : 2);
    if (fk) {
      over = true; winner = 2;
      G.overKind = 'forbidloss'; G.overForbid = fk.kind;
    }
  }
  G.over = over;
  if (over) G.overWinner = winner;
  else { G.overKind = ''; G.overForbid = ''; }
  return over;
}

var OPEN = null;

function cheb(x, y) { return Math.max(Math.abs(x - 7), Math.abs(y - 7)); }

function tarRegion(n) { return [0, 1, 2, 3, 4][n - 1]; }
function symTransforms(x, y) {
  var cx = x - 7, cy = y - 7;
  return [[cx, cy], [-cx, cy], [cx, -cy], [-cx, -cy],
          [cy, cx], [-cy, cx], [cy, -cx], [-cy, -cx]].map(function (p) {
    return [p[0] + 7, p[1] + 7];
  });
}
function symEquivInSet(p, set) {
  var tr = symTransforms(p[0], p[1]);
  for (var i = 0; i < set.length; i++) {
    for (var j = 0; j < tr.length; j++) {
      if (tr[j][0] === set[i][0] && tr[j][1] === set[i][1]) return true;
    }
  }
  return false;
}
function openActive() { return !!OPEN && !OPEN.finished; }

function openStart() {
  OPEN = null;
  els.btn_ten.hidden = true;
  if (els.btn_balcall) els.btn_balcall.hidden = true;
  els.openBar.hidden = true;
  if (els.swapPop) els.swapPop.hidden = true;

  if (S.mode === 'endgame') return;
  if (S.egLocked) return;

  if (S.rule === 5) OPEN = { kind: 'swap1' };
  else if (S.rule === 6) OPEN = { kind: 'yama', yama: null };
  else if (S.rule === 7) OPEN = { kind: 'tar', tar: null };
  else if (S.rule === 8) OPEN = { kind: 'tara' };
  if (OPEN && OPEN.kind === 'tar' && !G.moves.length) {
    place(7, 7);
    afterMove();
  } else {
    openHint();
  }
}
function openHint() {
  if (!openActive() || RV_MODE) {
    els.openBar.hidden = true;
    if (els.yamaDecl) els.yamaDecl.hidden = true;
    if (els.taraSwap) els.taraSwap.hidden = true;
    return;
  }

  if (OPEN.choice) {
    els.openBar.hidden = true; els.btn_ten.hidden = true;
    if (els.yamaDecl) els.yamaDecl.hidden = true;
    if (els.taraSwap) els.taraSwap.hidden = true;
    return;
  }
  var n = G.moves.length, t = '', en = (S.lang === 'en');
  if (OPEN.kind === 'swap1') {
    t = en ? 'Swap1: waiting for the reply side to decide' : '一手交换：等待对方决定是否换色';
  } else if (OPEN.kind === 'yama') {
    var y = OPEN.yama;
    if (!y || y.phase === 'declare') {
      t = en ? 'Yamaguchi: black declares the number of 5th-move picks (1–10)'
             : '山口：黑方声明第5手打点数（点右侧数字）';
    } else if (y.phase === 'swap') {
      t = en ? 'Yamaguchi: waiting for the swap decision' : '山口：等待换色决定';
    } else if (n === 3) {
      t = en ? 'Yamaguchi: white plays the 4th move anywhere'
             : '山口：白第4手（任意位置，官方无区域限制）';
    } else if (y.phase === 'call' && n >= 4) {
      t = en ? ('Yamaguchi: black names ' + (y.n - y.called.length) + ' more 5th-move pick(s) (' + y.called.length + '/' + y.n + ')')
             : ('山口：黑方叫第5手候选（已叫 ' + y.called.length + '/' + y.n + '，对称点不可重复）');
    } else if (y.phase === 'pick') {
      t = en ? 'Yamaguchi: white picks one of the offered 5th moves'
             : '山口：白方从候选中挑一个作为第5手';
    } else {
      t = en ? 'Yamaguchi: play on' : '山口：正常对局';
    }
  } else if (OPEN.kind === 'tar') {
    if (OPEN.tar && OPEN.tar.phase === 'call10') {
      t = en ? ('Ten-call: pick ' + (10 - OPEN.tar.called.length) + ' more candidate(s)')
             : ('十打：还需叫 ' + (10 - OPEN.tar.called.length) + ' 个候选点（对称点不可重复）');
    } else if (OPEN.tar && OPEN.tar.phase === 'pickCall') {
      t = en ? 'Ten-call: white picks one of the offered 5th moves' : '十打：白方正在挑点';
    } else if (n < 4) {
      var r = tarRegion(n + 1);
      t = en ? ('Taraguchi: move ' + (n + 1) + ' within ' + (r * 2 + 1) + '×' + (r * 2 + 1) + ' of centre')
             : ('塔拉山口：第 ' + (n + 1) + ' 手限天元周围 ' + (r * 2 + 1) + '×' + (r * 2 + 1));
    } else if (n === 4) {
      t = en ? 'Taraguchi: play the 5th stone, or use Ten-call'
             : '塔拉山口：直接下第 5 手（9×9 内），或点「十打」';
    }
  } else if (OPEN.kind === 'tara') {
    if (OPEN.phase === 'swapask') {
      t = en ? 'Tarannikov: swap sides now?' : '塔拉尼科夫：是否换手？（每手后均有此权）';
    } else if (n < 5) {
      var r2 = tarRegion(n + 1);
      t = en ? ('Tarannikov: move ' + (n + 1) + ' within ' + (r2 * 2 + 1) + '×' + (r2 * 2 + 1) + ' of centre')
             : ('塔拉尼科夫：第 ' + (n + 1) + ' 手限天元周围 ' + (r2 * 2 + 1) + '×' + (r2 * 2 + 1));
    } else if (n === 5) {
      t = en ? 'Tarannikov: white plays the 5th move, last swap option follows'
             : '塔拉尼科夫：白下第 5 手（9×9 内），之后仍有最后一次换手机会';
    }
  }

  var declOn = !!(OPEN.kind === 'yama' && OPEN.yama && OPEN.yama.phase === 'declare');

  var swapOn = !!(OPEN.kind === 'tara' && OPEN.phase === 'swapask' && S.mode === 'pve' &&
                  ((curColor() === 1) ? !S.aiB : !S.aiW));
  if (els.yamaDecl) els.yamaDecl.hidden = !declOn;
  if (els.taraSwap) els.taraSwap.hidden = !swapOn;

  var cp = openCallPhase();
  var balOk = !!(cp && cp.mode === 'call' && cp.cap - cp.set.called.length > 0);
  if (els.btn_balcall) els.btn_balcall.hidden = !balOk;
  if (cp && cp.set.balBusy) t = T('balCallBusy');
  els.openHint.textContent = t;
  els.openBar.hidden = !t;
  els.btn_ten.hidden = !(OPEN.kind === 'tar' && n === 4 && !(OPEN.tar && OPEN.tar.phase));
}

function openStep() {
  if (!openActive()) return false;
  var n = G.moves.length;
  if (OPEN.kind === 'swap1') {
    if (n === 1 && !OPEN.done) { showSwapChoice(); return true; }
    OPEN.finished = true; openHint(); return false;
  }

  if (OPEN.kind === 'yama') {
    var y = OPEN.yama;
    if (n < 3) { openHint(); return true; }
    if (!y) { OPEN.yama = { phase: 'declare', n: 0, called: [] }; openHint(); return true; }
    if (y.phase === 'declare') { openHint(); return true; }
    if (y.phase === 'swap') { openHint(); return true; }
    if (!OPEN.done) { showSwapChoice(); return true; }
    if (n === 3) { y.phase = 'call'; openHint(); return true; }
    if (n === 4) {
      if (y.phase === 'pick' && !OPEN.picked && aiShouldPickCall()) { aiPickCall(); return true; }
      openHint(); return true;
    }
    if (n >= 5) { y.phase = 'done'; OPEN.finished = true; openHint(); return false; }
    openHint(); return true;
  }
  if (OPEN.kind === 'tar') {
    if (OPEN.tar && OPEN.tar.phase === 'call10') { openHint(); return true; }
    if (n >= 6) { OPEN.finished = true; openHint(); return false; }

    if (n === 4 && OPEN.tar && OPEN.tar.phase === 'pickCall') {
      if (aiShouldPickCall()) { aiPickCall(); return true; }
      openHint(); return true;
    }
    if (n === 5 && !OPEN.done) { showSwapChoice(); return true; }
    if (n === 5 && OPEN.done) { OPEN.finished = true; openHint(); return false; }
    openHint(); return true;
  }

  if (OPEN.kind === 'tara') {
    if (n >= 6) { OPEN.finished = true; openHint(); return false; }
    if (n <= 5 && OPEN.askedN !== n) {
      OPEN.askedN = n; OPEN.phase = 'swapask';
      askTaraSwap(); return true;
    }
    openHint(); return true;
  }
  return false;
}

function openForbid(x, y) {
  if (!openActive()) return false;
  var n = G.moves.length + 1;
  if (OPEN.kind === 'tar' || OPEN.kind === 'tara') {
    if (n > 5) return false;
    return cheb(x, y) > tarRegion(n);
  }
  if (OPEN.kind === 'yama') {
    if (n > 3) return false;
    return cheb(x, y) > tarRegion(n);
  }
  return false;
}

function showSwapChoice() {
  OPEN.choice = true;
  if (RV_MODE || S.mode !== 'pve') {
    chooseSwapSide((curColor() === 1) ? 'b' : 'w', true);
    return;
  }
  els.swapPop.hidden = false;
  openHint(); paint();
}

function chooseSwapSide(side, silent) {

  setAiSides(side !== 'b', side !== 'w');
  syncSideUI(); save();
  if (els.swapPop) els.swapPop.hidden = true;
  OPEN.choice = false;
  OPEN.done = true;
  openStep();
  refreshUI();
  if (!silent) paint();
  refreshCoach();
  maybeAi();
}

function aiShouldPickCall() {
  return S.mode === 'pve' && !!S.aiW;
}
async function aiPickCall() {
  var set = (OPEN.kind === 'tar') ? OPEN.tar : OPEN.yama;
  var pts = set.called.slice();
  if (!pts.length) { OPEN.finished = true; return; }
  var pick = pts[0], bestV = null;
  for (var i = 0; i < pts.length; i++) {

    var b2 = G.board.map(function (row) { return row.slice(); });
    b2[pts[i][1]][pts[i][0]] = curColor();
    var r = null;

    try { r = await analyze(Math.max(400, Math.min(900, S.turnMs)), 1, 'sub', 3 - curColor(), T('tagTen'), { board: b2 }); } catch (e) {}
    var cs = (r && r.candidates) || [];
    var v = cs.length ? evalNum(cs[0].eval) : 0;

    if (bestV === null || v > bestV) { bestV = v; pick = pts[i]; }
  }
  OPEN.picked = true;
  set.phase = 'done';
  place(pick[0], pick[1]);
  afterMove();
}
function startTenCall() {
  OPEN.tar = { phase: 'call10', called: [] };
  openHint(); paint();
}

function openToggleCall(set, cap, x, y) {
  var i, found = -1;
  for (i = 0; i < set.called.length; i++) {
    if (set.called[i][0] === x && set.called[i][1] === y) { found = i; break; }
  }
  if (found >= 0) { set.called.splice(found, 1); }
  else if (set.called.length >= cap) { return; }
  else if (symEquivInSet([x, y], set.called)) { return; }
  else if (renjuRule() && curColor() === 1 && forbiddenAt(x, y)) { return; }
  else { set.called.push([x, y]); }
  if (set.called.length >= cap) { set.phase = 'pick'; openStep(); }
  openHint(); paint();
}

function pickCallAt(set, x, y) {
  for (var i = 0; i < set.called.length; i++) {
    if (set.called[i][0] === x && set.called[i][1] === y) {
      set.phase = 'done'; OPEN.picked = true;
      place(x, y);
      afterMove();
      return;
    }
  }
}

function openCallPhase() {
  if (!openActive()) return null;
  if (OPEN.kind === 'tar' && OPEN.tar) {
    if (OPEN.tar.phase === 'call10') return { set: OPEN.tar, cap: 10, mode: 'call' };
    if (OPEN.tar.phase === 'pickCall') return { set: OPEN.tar, mode: 'pick' };
  }
  if (OPEN.kind === 'yama' && OPEN.yama) {
    if (OPEN.yama.phase === 'call' && G.moves.length >= 4)
      return { set: OPEN.yama, cap: OPEN.yama.n, mode: 'call' };
    if (OPEN.yama.phase === 'pick') return { set: OPEN.yama, mode: 'pick' };
  }
  return null;
}

function declareYamaN(k) {
  if (!openActive() || OPEN.kind !== 'yama' || !OPEN.yama || OPEN.yama.phase !== 'declare') return;
  OPEN.yama.n = Math.max(1, Math.min(10, k));
  OPEN.yama.phase = 'swap';
  openHint();
  showSwapChoice();
}

function askTaraSwap() {
  if (S.mode !== 'pve' || (!S.aiB && !S.aiW)) { OPEN.phase = null; openHint(); return; }
  var turn = curColor();
  var aiTurn = (turn === 1) ? !!S.aiB : !!S.aiW;
  openHint(); paint();
  if (!aiTurn) return;
  analyze(800, 1, 'sub', turn, T('tagTara')).then(function (r) {
    if (!openActive() || OPEN.phase !== 'swapask') return;
    var cs = (r && r.candidates) || [];
    var v = cs.length ? evalNum(cs[0].eval) : 0;
    if (v < -200) { doTaraSwap(true); return; }
    OPEN.phase = null; openHint(); refreshUI(); maybeAi();
  }).catch(function () {
    if (!openActive() || OPEN.phase !== 'swapask') return;
    OPEN.phase = null; openHint(); refreshUI(); maybeAi();
  });
}

function doTaraSwap(byAi) {
  if (S.mode === 'pve') { setAiSides(!S.aiB, !S.aiW); syncSideUI(); save(); }
  OPEN.phase = null;
  toast(byAi ? T('taraSwapAi') : T('taraSwapped'));
  refreshUI(); openHint(); paint();
  maybeAi();
}

async function balCallTen() {
  if (!openActive()) return;
  var cp = openCallPhase();
  if (!cp || cp.mode !== 'call' || cp.set.balBusy) return;
  var need = cp.cap - cp.set.called.length;
  if (need <= 0) return;
  var t = cp.set, turnMs = engineTurnMs(Math.max(2000, S.turnMs || 2000));
  t.balBusy = true;
  openHint(); paint();
  try {
    var balBoard = G.board.map(function (r) { return r.slice(); });
    var balSide = curColor();
    if (!G.moves.length) {
      var c0 = (N - 1) >> 1;
      if (!balBoard[c0][c0]) { balBoard[c0][c0] = 1; balSide = 2; }
    }
    var j = await apiBalance({
      board: balBoard, moveList: [], n: Math.max(1, Math.ceil(need / 2)),
      mode: 'two', rule: engineRule(),
      turnMs: turnMs, lane: 'main', cid: 'calc-baltar-' + G.moves.length, side: balSide,
    }, need * turnMs + 30000);
    if (!openActive() || openCallPhase() === null || openCallPhase().set !== t) return;
    if (j && j.swap) { toast(T('balSwapNow')); return; }
    var pts = (j && j.moves) || [];
    var added = 0, names = [];
    for (var i = 0; i < pts.length && t.called.length < cp.cap; i++) {
      var p = pts[i];
      if (!G.board[p[1]] || G.board[p[1]][p[0]]) continue;
      if (symEquivInSet(p, t.called)) continue;
      if (renjuRule() && curColor() === 1 && forbiddenAt(p[0], p[1])) continue;
      t.called.push([p[0], p[1]]);
      names.push(coordName(p[0], p[1]));
      added++;
    }
    if (t.called.length >= cp.cap) { t.phase = 'pick'; openStep(); }
    toast(T('balCallDone').replace('{n}', String(added))
          .replace('{list}', names.join(', ') || '—'));
  } catch (e) {
    if (openActive() && openCallPhase() && openCallPhase().set === t)
      toast(T('balCallFail') + (e && e.message ? e.message : 'unknown'));
  } finally {
    if (OPEN && t) { t.balBusy = false; openHint(); paint(); }
  }
}

function syncSideUI() {
  var map = { b: !!S.aiB, w: !!S.aiW };
  [].forEach.call(els.seg_side.querySelectorAll('button'), function (b) {
    var key = b.getAttribute('data-ai');
    b.classList.toggle('on', !!map[key]);
    b.setAttribute('aria-pressed', map[key] ? 'true' : 'false');
  });
}

var LIVE_LANES = {};
function onEngineLive(d) {
  if (!d || !d.lane) return;
      if (d.searching !== false && d.lane === 'main' && LIVE_AN.on && LIVE_AN.cid && d.cid && d.cid !== LIVE_AN.cid)
    return;
  if (d.searching === false) {

    if (!(LIVE_AN.on && d.lane === 'main')) delete LIVE_LANES[d.lane];
    paintLiveDash(); return;
  }
  LIVE_LANES[d.lane] = {
    t0: d.t0 || Date.now(), speed: +d.speed || 0, nodes: +d.nodes || 0,
    depth: +d.depth || 0, eval: d.eval || '', tag: d.tag || '', best: d.best || null,
    side: +d.side || 0, cid: d.cid || '',
  };

  if (!RV_MODE && G.ana.busy && G.ana.kind === 'calc' && d.lane === 'main' &&
      d.pvs && d.pvs.length && d.pvs[0] && d.pvs[0].x != null) {
    var ap0 = d.pvs[0];
    G.ana.marks = [{ x: ap0.x, y: ap0.y, badge: '1', label: fmtEval(ap0.eval), tier: 0 }];
    G.ana.rows = [{ i: 0, badge: '1', coord: coordName(ap0.x, ap0.y), eval: fmtEval(ap0.eval), pv: pvText(ap0.line) }];
    paintSoon();     // several INFO lines can land in one frame; one repaint is enough
  }
  paintLiveDash();
}
function liveAgg() {
  var keys = Object.keys(LIVE_LANES);
  if (!keys.length) return null;
  var a = { speed: 0, nodes: 0, depth: 0, t0: Infinity, tag: '', n: 0 };
  for (var i = 0; i < keys.length; i++) {
    var L = LIVE_LANES[keys[i]];
    a.speed += L.speed || 0; a.nodes += L.nodes || 0; a.n++;
    if ((L.depth || 0) > a.depth) a.depth = L.depth || 0;
    if ((L.t0 || Infinity) < a.t0) a.t0 = L.t0;
    if (!a.tag && L.tag) a.tag = L.tag;
  }
  return a;
}

function fmtSpeed(nps) {
  if (!nps || nps < 0) return '-';
  if (nps >= 1e7) return (nps / 1e6).toFixed(3) + ' M';
  return String(Math.round(nps));
}
function fmtNodes(n) { return fmtSpeed(n); }

var LIVE_DASH_TMR = 0;
var LIVE_DASH_MS = 400;

function liveDashReset() {
  if (RV_MODE) return;
  delete LIVE_LANES.main;
  if (els.st_depth) els.st_depth.textContent = '-';
  if (els.st_speed) els.st_speed.textContent = '-';
  if (els.st_nodes) els.st_nodes.textContent = '-';
  if (els.st_time) els.st_time.textContent = '0.0 s';
  if (els.st_eval) els.st_eval.textContent = '-';
  if (els.st_best) els.st_best.textContent = '-';
}

function liveDashClockStart() {
  if (LIVE_DASH_TMR) return;
  LIVE_DASH_TMR = setInterval(liveDashClockTick, LIVE_DASH_MS);
}
function liveDashClockStop() {
  if (LIVE_DASH_TMR) { clearInterval(LIVE_DASH_TMR); LIVE_DASH_TMR = 0; }
}
function liveDashClockTick() {
  if (!LIVE_AN.on) { liveDashClockStop(); return; }
  if (RV_MODE) return;
  var L = LIVE_LANES.main;
  var t0 = LIVE_AN.t0 || (L && L.t0) || 0;
    if (LIVE_AN.handle && t0 && els.st_time)
    els.st_time.textContent = ((Date.now() - t0) / 1000).toFixed(1) + ' s';
    if (!LIVE_AN.handle && !LIVE_AN.timer && !LIVE_AN.frozen && !LIVE_AN.mate &&
      !G.busy && !(G.ana.busy && G.ana.kind !== 'live') && liveAnaWanted())
    liveAnaStart();
}

function paintLiveDash() {
  if (RV_MODE) return;
  var a = liveAgg();
  if (!a) {
        if (LIVE_AN.on) liveDashReset();
    return;
  }
  if (a.depth) els.st_depth.textContent = String(a.depth);
  els.st_speed.textContent = fmtSpeed(a.speed);
  els.st_nodes.textContent = fmtNodes(a.nodes);

    var L = LIVE_LANES.main;
  if (L) {
    if (els.st_best) els.st_best.textContent = L.best ? coordName(L.best[0], L.best[1]) : '-';
    dashEvalSet(L.eval, L.side || 0);
  }

    var tShow = (LIVE_AN.on && LIVE_AN.t0) ? LIVE_AN.t0 : (a.t0 || 0);
  if (!tShow) tShow = Date.now();
  els.st_time.textContent = ((Date.now() - tShow) / 1000).toFixed(1) + ' s';

  if (linkSessionOn()) {
    tellHost({ type: 'linkStats',
      depth: els.st_depth.textContent, speed: els.st_speed.textContent,
      nodes: els.st_nodes.textContent, time: els.st_time.textContent,
      eval: els.st_eval.textContent, best: els.st_best.textContent });
  }
}

var ENG_MSG_MAX = 60;
function engMsgAdd(msg) {
  var box = els.st_line;
  if (!box || msg == null) return;
  msg = String(msg);
  if (!msg) return;
  var last = box.lastElementChild;
  if (last && last.textContent === msg) return;
  var wrap = box.parentNode;
  var atBottom = true;
  if (wrap) atBottom = (wrap.scrollHeight - wrap.scrollTop - wrap.clientHeight < 28);
  var d = document.createElement('div');
  d.className = 'em-line';
  d.textContent = msg;
  box.appendChild(d);
  while (box.children.length > ENG_MSG_MAX) box.removeChild(box.firstElementChild);
  if (wrap && wrap.classList && wrap.classList.contains('eng-msg') && atBottom)
    wrap.scrollTop = wrap.scrollHeight;
}
function engMsgClear() { if (els.st_line) els.st_line.innerHTML = ''; }

var PV_HOVER = null, PV_SIDE = 0, PV_PREVIEW = null;
var PV_RENDER = [], PV_KEY = '', PV_TMR = 0, PV_LAST = 0, PV_PENDING = null;
var PV_MIN_MS = 260;

function pvPreviewClear() { PV_PREVIEW = null; }

function pvMarkSel(box) {
  var kids = box.querySelectorAll('.pv-mv');
  for (var i = 0; i < kids.length; i++) kids[i].classList.remove('sel');
  if (!PV_PREVIEW || !PV_PREVIEW.moves.length) return;
  var k = PV_PREVIEW.moves.length - 1;
  var last = PV_PREVIEW.moves[k], el = kids[k];
  if (el && +el.getAttribute('data-x') === last[0] && +el.getAttribute('data-y') === last[1])
    el.classList.add('sel');
}

function pvDrawNow() {
  var box = els.pvBox;
  if (!box) return;
  PV_RENDER = PV_PENDING || [];
  PV_KEY = PV_RENDER.map(function (p) { return p[0] + ',' + p[1]; }).join(' ');
  if (!PV_RENDER.length) {
    box.hidden = true; box.innerHTML = ''; PV_RENDER = [];
    return;
  }
  box.hidden = false;
  box.innerHTML = PV_RENDER.map(function (p, i) {
    return '<span class="pv-mv' + (i === 0 ? ' best' : '') + '" data-x="' + p[0] + '" data-y="' + p[1] +
           '" data-i="' + i + '" data-seq="' + (i + 1) + '">' + escHtml(coordName(p[0], p[1])) + '</span>';
  }).join('');
  pvMarkSel(box);
  bindPvBox(box);
  if (PV_HOVER) {
    var hj = -1;
    for (var hk = 0; hk < PV_RENDER.length; hk++)
      if (PV_RENDER[hk][0] === PV_HOVER.x && PV_RENDER[hk][1] === PV_HOVER.y) { hj = hk; break; }
    if (hj < 0) { PV_HOVER = null; paint(); }
    else if (hj !== PV_HOVER.i) { PV_HOVER.i = hj; PV_HOVER.seq = hj + 1; paint(); }
  }
  var wrap = box.parentNode;
  if (wrap && wrap.classList && wrap.classList.contains('eng-msg') &&
      wrap.scrollHeight - wrap.scrollTop - wrap.clientHeight < 28)
    wrap.scrollTop = wrap.scrollHeight;
}

function bindPvBox(box) {
  if (box.__pvBound) return;
  box.__pvBound = 1;
  box.addEventListener('mouseover', function (e) {
    var t = e.target && e.target.closest ? e.target.closest('.pv-mv') : null;
    if (!t) return;
    PV_HOVER = { i: +t.getAttribute('data-i'), x: +t.getAttribute('data-x'), y: +t.getAttribute('data-y'), seq: +t.getAttribute('data-seq') };
    paint();
  });
  box.addEventListener('mouseout', function (e) {
    var t = e.target && e.target.closest ? e.target.closest('.pv-mv') : null;
    if (!t) return;
    PV_HOVER = null;
    paint();
  });
  box.addEventListener('click', function (e) {
    var t = e.target && e.target.closest ? e.target.closest('.pv-mv') : null;
    if (!t) return;
    var i = +t.getAttribute('data-i');
    var p = PV_RENDER[i];
    if (!p) return;
    var same = PV_PREVIEW && PV_PREVIEW.moves.length === i + 1 &&
               PV_PREVIEW.moves[i][0] === p[0] && PV_PREVIEW.moves[i][1] === p[1];
    if (same) {
      PV_PREVIEW = null;
    } else {
      PV_PREVIEW = {
        moves: PV_RENDER.slice(0, i + 1).map(function (q) { return [q[0], q[1]]; }),
        side: (PV_SIDE === 1 || PV_SIDE === 2) ? PV_SIDE : curColor(),
      };
    }
    pvMarkSel(box);
    paint();
  });
}

function setPvLine(line, side) {
  if (side === 1 || side === 2) PV_SIDE = side;
  var arr = (line || []).slice(0, 30).map(function (p) { return [p[0] | 0, p[1] | 0]; });
  PV_PENDING = arr;
  var box = els.pvBox;
  if (!box) return;
  if (!arr.length) {
    if (PV_TMR) { clearTimeout(PV_TMR); PV_TMR = 0; }
    PV_LAST = Date.now();
    var hadPv = !!PV_PREVIEW, hadHover = !!PV_HOVER;
    PV_HOVER = null;
    pvPreviewClear();
    pvDrawNow();
    if (hadPv || hadHover) paint();
    return;
  }
  var key = arr.map(function (p) { return p[0] + ',' + p[1]; }).join(' ');
  if (key === PV_KEY && !box.hidden) return;
  var wait = PV_MIN_MS - (Date.now() - PV_LAST);
  if (wait <= 0) {
    PV_LAST = Date.now();
    pvDrawNow();
  } else if (!PV_TMR) {
    PV_TMR = setTimeout(function () { PV_TMR = 0; PV_LAST = Date.now(); pvDrawNow(); }, wait);
  }
}

function evalBlack(c0) {
  var v = evalNum(c0 && c0.eval);
  if (!isFinite(v)) return null;
  return (c0.side === 2) ? -v : v;
}
function scoreTxt(v) {
  if (v == null || !isFinite(v)) return '-';
  if (Math.abs(v) > RAPFI_EVAL_MAX)
    return fmtMatePly(v > 0 ? '+' : '-', RAPFI_MATE - Math.abs(v));
  return (v > 0 ? '+' : '') + Math.round(v);
}
// ---------------------------------------------------------------- eval scale
// The engine reports WINRATE = sigmoid(eval / ScalingFactor). That factor is NOT the
// classical default 200: the NNUE weights carry their own value and the loader
// overrides it (config.cpp readEvaluator -> setScalingFactor). Measured on the shipped
// mix9svq weights (2026-12-12): the implied factor is exactly 116.4 at every depth and
// on every position. Deriving winrate with 200 instead made the numbers we compute
// disagree with the engine's own WINRATE by up to 11 points (eval -310: engine 6.5%,
// ours 17.4%), so the gauge jumped whenever one of the two sources replaced the other.
// The factor below is learned from replies that carry both eval and winrate, which also
// keeps it correct if the weights change (e.g. a future mix10).
var RAPFI_EVAL_SCALE_DEF = 116.4;
var RAPFI_EVAL_SCALE = (function () {
  try {
    var v = +(localStorage.getItem('gb_evalScale') || 0);
    if (v >= 40 && v <= 400) return v;
  } catch (e) {}
  return RAPFI_EVAL_SCALE_DEF;
})();
function evalScaleSet(v) {
  if (!(v >= 40 && v <= 400)) return;
  RAPFI_EVAL_SCALE = v;
  try { localStorage.setItem('gb_evalScale', v.toFixed(2)); } catch (e) {}
}
// Slow EMA: one reply must not swing the factor, but a genuinely different weight set
// converges within a few dozen samples. Samples far from the middle of the curve carry
// little information (winrate saturates), so they are skipped.
function evalScaleLearn(ev, wr) {
  if (typeof ev !== 'number' || !isFinite(ev)) return;
  if (typeof wr !== 'number' || !isFinite(wr) || wr <= 0.02 || wr >= 0.98) return;
  var a = Math.abs(ev);
  if (a < 60 || a > 2500) return;
  var s = -ev / Math.log(1 / wr - 1);
  if (!(s >= 40 && s <= 400)) return;
  evalScaleSet(RAPFI_EVAL_SCALE * 0.85 + s * 0.15);
}
function scoreWin(v) {
  if (v == null || !isFinite(v)) return null;
  if (Math.abs(v) > RAPFI_EVAL_MAX) return v > 0 ? 1 : 0;
  return 1 / (1 + Math.exp(-v / RAPFI_EVAL_SCALE));
}

function evalViewColor(sideMove) {
  if (aiVsAi()) return (sideMove === 1 || sideMove === 2) ? sideMove : curColor();
  if (!!S.aiB === !!S.aiW) return 0;
  return S.aiB ? 1 : 2;
}
function evalToView(ev, sideMove, c) {
  var b = evalBlack({ eval: ev, side: sideMove });
  if (b == null || !isFinite(b)) return null;
  return (c === 2) ? -b : b;
}
// One score convention for every panel: the number is shown from the view colour's side
// (the AI's colour, or Black when neither side is the AI), which is what the "·黑 / ·白"
// label and the black/white curve already promise. The analysis badges and the PV list
// used to print the raw engine value instead, i.e. from the side to move - so the same
// position could read +300 on the board and -300 in the gauge, and on White's turn every
// badge flipped sign.
function viewEval(ev, side) {
  var v = evalToView(ev, side, evalViewColor(side));
  return (v == null || !isFinite(v)) ? null : v;
}
function viewEvalText(ev, side) {
  var v = viewEval(ev, side);
  return (v == null) ? fmtEval(ev) : scoreTxt(v);
}
// Display dead band for the eval readout.
// Lazy SMP is not deterministic: within one search the eval walks from the first
// iteration to the last (-3 -> -45 -> -28 measured on one position) and the dashboard is
// repainted on every tick, which makes the number look unstable even though the search is
// refining normally. The readout therefore only moves when the value changes by a
// meaningful amount (8% of its magnitude, at least 5 points), when its sign flips, when it
// crosses into/out of a mate score, or when the best move changes (a different move is a
// different position, so the gate resets). Nothing is hidden: the next accepted value
// still carries the real number.
var EV_DISP = { key: '', ev: null };
function evalDisplayGate(raw) {
  if (raw == null || !isFinite(raw)) { EV_DISP.key = ''; EV_DISP.ev = null; return raw; }
  var st = G.lastStat;
  var key = (st && st.x != null && st.y != null) ? (st.x + ',' + st.y) : '';
  var prev = EV_DISP.ev;
  if (key !== EV_DISP.key || prev == null) { EV_DISP.key = key; EV_DISP.ev = raw; return raw; }
  var matePrev = Math.abs(prev) > RAPFI_EVAL_MAX, mateNow = Math.abs(raw) > RAPFI_EVAL_MAX;
  var signFlip = (prev > 0) !== (raw > 0);
  var eps = Math.max(5, Math.abs(prev) * 0.08);
  if (matePrev !== mateNow || signFlip || Math.abs(raw - prev) >= eps) {
    EV_DISP.ev = raw;
    return raw;
  }
  return prev;
}

function dashEvalSet(ev, sideMove) {
  if (!els.st_eval) return;
  var c = evalViewColor(sideMove);
  var v = evalDisplayGate(evalToView(ev, sideMove, c));
  els.st_eval.textContent = (v == null) ? '-' : scoreTxt(v);
  if (els.t_eval) {
    var suf = (c === 1) ? '·黑' : (c === 2 ? '·白' : '');
    if (S.lang === 'en') suf = (c === 1) ? ' ·B' : (c === 2 ? ' ·W' : '');
    els.t_eval.textContent = T('eval') + suf;
    var who = aiVsAi() ? '行棋方' : 'AI';
    els.t_eval.title = (c === 0) ? '' : (who + '执' + (c === 1 ? '黑' : '白') + '（正值 = 该方有利）');
  }
}
function dashEvalRefresh() {
  var st = G.lastStat;
  if (st && st.eval != null) dashEvalSet(st.eval, st.side);
  else dashEvalSet(null, 0);
}

function setStat(c0, msg) {
  if (c0) {
    els.st_depth.textContent = c0.depth != null ? c0.depth : '-';

    els.st_speed.textContent = c0.speed != null ? fmtSpeed(+c0.speed) : '-';
    els.st_nodes.textContent = c0.nodes != null ? fmtNodes(+c0.nodes) : '-';

    els.st_time.textContent = (c0.timeMs != null)
      ? (c0.timeMs / 1000).toFixed(3) + ' s' : '-';
    dashEvalSet(c0.eval, c0.side);
    els.st_best.textContent = (c0.x != null) ? coordName(c0.x, c0.y) : '-';
    setPvLine(c0.line || [], (c0.side === 1 || c0.side === 2) ? c0.side : 0);

    if (linkSessionOn()) {
      tellHost({ type: 'linkStats',
        depth: els.st_depth.textContent, speed: els.st_speed.textContent,
        nodes: els.st_nodes.textContent, time: els.st_time.textContent,
        eval: els.st_eval.textContent, best: els.st_best.textContent });
    }
  } else {
    engMsgAdd(msg);
  }
}

function setTurnPill(txt) { if (els.turnPill) els.turnPill.textContent = txt || ''; }

function refreshUI() {

  if (els.btn_link) els.btn_link.textContent = (S.lang === 'en') ? 'Link' : '连线';
  if (els.btn_vis) els.btn_vis.textContent = (S.lang === 'en') ? 'Image' : '识图';
  setLangBtn();
  try { bgThinkHintSync(); } catch (eBH) {}

  if (RV_MODE) { refreshRvUI(); return; }
  // keep the setup card in step with S even when the mode was changed from another window
    try { syncSetSetup(); } catch (eSU) {}
  var c = curColor();
  if (G.review) {
    setTurnPill(G.review.kind === 'recite' ? T('recite') : T('replay'));
  } else if (S.paused) {
    setTurnPill(T('paused'));
  } else if (G.over) {
    setTurnPill(T('over'));
  } else if (S.mode === 'place') {
    setTurnPill((c === 1 ? T('turnBlack') : T('turnWhite')) + ' · ' + T('modePlace'));
  } else if (S.mode === 'endgame') {

    var egTxt = S.egSeq ? T('egSeq')
      : T('egFreeOn').replace('{c}', S.egColor === 1 ? T('egB') : T('egW'));
    setTurnPill((c === 1 ? T('turnBlack') : T('turnWhite')) + ' · ' + T('modeEndgame') +
                ' · ' + egTxt);
  } else {

    var colorName = (c === 1 ? T('fwdBlack') : T('fwdWhite'));
    if (aiVsAi()) setTurnPill(T('turnAiBoth').replace('{c}', colorName));
    else if (humanBoth()) setTurnPill(T('turnYouBoth').replace('{c}', colorName));
    else setTurnPill(isAiColor(c) ? (G.engineOffline ? T('offlinePill') : T('thinking')) : T('turnYou'));
  }

  var aiRunning = G.busy || (!S.paused && !G.over && !G.review &&
                             S.mode === 'pve' && isAiColor(curColor()));
  els.btn_pause.textContent = (S.paused || !aiRunning) ? '▶' : '❚❚';

  els.btn_pause.title = S.paused
    ? (aiVsAi() ? T('spResume') : T('resume'))
    : (aiVsAi() ? T('spPause') : (aiRunning ? T('pause') : T('assistHint')));

  els.btn_pause.disabled = (S.mode === 'place' || S.mode === 'endgame');

  if (els.btn_live) liveAnaUI();

  if (els.sideHint) {
    els.sideHint.textContent = aiVsAi()
      ? (S.mode === 'pve' ? T('sideHintBoth') : T('sideHintBothPlace'))
      : humanBoth() ? T('sideHintNone')
      : (S.aiB ? T('sideHintB') : T('sideHintW'));
  }

  if (els.egBar) {
    var egOn = (S.mode === 'endgame');
    els.egBar.hidden = !egOn;
    if (egOn) {

      els.btn_eg_ok.textContent = S.egLocked ? T('egOkOn') : T('egOk');
      els.btn_eg_ok.classList.toggle('eg-ok', !!S.egLocked);
      els.btn_eg_seq.classList.toggle('eg-on', !!S.egSeq);
      els.btn_eg_free.classList.toggle('eg-on', !S.egSeq);
      if (els.egKeys) els.egKeys.hidden = !!S.egSeq;
      els.btn_eg_b.classList.toggle('sel-b', !S.egSeq && S.egColor === 1);
      els.btn_eg_w.classList.toggle('sel-w', !S.egSeq && S.egColor === 2);
    }
  }

  els.btn_reset.textContent = T('reset');

  if (els.chk_coach) els.chk_coach.disabled = aiVsAi();
  if (els.heatLegend) els.heatLegend.hidden = !(S.coach && !aiVsAi() && S.mode !== 'place' && S.mode !== 'endgame');

  if (els.sel_rule) {
    [].forEach.call(els.sel_rule.querySelectorAll('option'), function (o) {
      if (o.value === '5' || o.value === '6' || o.value === '7') o.disabled = (S.mode === 'endgame');
    });
  }
  els.btn_prev.disabled = openActive() || G.moves.length === 0;
  els.btn_next.disabled = openActive() || !G.redo.length;
  if (els.btn_first) els.btn_first.disabled = openActive() || G.moves.length === 0;
  if (els.btn_last) els.btn_last.disabled = openActive() || !G.redo.length;

  syncCodeUI();
  drawCurve();
  bgThinkKick(200);
}

var CURVE_RANGE_LAST = null;
function niceCurveScale(peak) {
  if (!isFinite(peak) || peak <= 0) return { range: 10, step: 2 };
  var target = peak / 6;
  var p10 = Math.pow(10, Math.floor(Math.log(target) / Math.LN10));
  var m = target / p10;
  var base = m <= 1 ? 1 : m <= 2 ? 2 : m <= 2.5 ? 2.5 : m <= 5 ? 5 : 10;
  var step = base * p10;
  if (step < 1) step = 1;
  step = Math.round(step * 100) / 100;
  var range = Math.ceil(peak / step) * step;
  if (range < 10) { range = 10; step = 2; }
  return { range: range, step: step };
}

function drawCurveNow() {
  var cv = els.curve, scroll = els.curveScroll, ax = els.curveAxis;
  if (!cv || !scroll || !ax) return;
  var dpr = window.devicePixelRatio || 1;

  var rootFs = parseFloat(getComputedStyle(document.documentElement).fontSize) || 16;
  var H = Math.round(16 * rootFs);
  // Geometry first, then a cheap content signature: when the chart would look exactly the same
  // (repeated layout ticks, hover repaints) the whole bezier/area pass is skipped and the
  // existing pixels stay on screen.
  var availW0 = Math.max(160, scroll.clientWidth - 2);
  var maxPly0 = 0, chk0 = 0;
  G.curve.forEach(function (p) {
    maxPly0 = Math.max(maxPly0, p.i || 0);
    chk0 = (chk0 * 31 + ((p.i || 0) * 7 + Math.round((p.b || 0) * 100) + Math.round((p.w || 0) * 100))) | 0;
  });
  var w0 = Math.max(availW0, 16 + Math.max(0, maxPly0) * 18 + 16);
  var sig = w0 + '|' + H + '|' + dpr + '|' + G.curve.length + '|' + chk0;
  if (sig === CURVE_SIG && cv.width === Math.round(w0 * dpr) && cv.height === Math.round(H * dpr)) return;
  CURVE_SIG = sig;
  var padT = 10, padB = 18;
  var y0 = padT, y1 = H - padB;

  var peak = 0;
  G.curve.forEach(function (p) {
    var vb = Math.abs(p.b || 0), vw = Math.abs(p.w || 0);
    if (vb > RAPFI_EVAL_MAX || vw > RAPFI_EVAL_MAX) return;
    peak = Math.max(peak, vb, vw);
  });
  var nr = niceCurveScale(peak);
  if (CURVE_RANGE_LAST && peak <= CURVE_RANGE_LAST.range && peak >= CURVE_RANGE_LAST.range * 0.5)
    nr = CURVE_RANGE_LAST;
  CURVE_RANGE_LAST = nr;
  var RANGE = nr.range, STEP = nr.step;
  var NTICKS = Math.max(1, Math.round(RANGE / STEP));
  function yOf(v) {

    if (Math.abs(v) > RAPFI_EVAL_MAX) {
      var d = Math.max(0, Math.min(1,
        (Math.abs(v) - RAPFI_EVAL_MAX) / (RAPFI_MATE - RAPFI_EVAL_MAX)));
      var band = 0.08 * (1 - d);
      return y0 + (y1 - y0) * ((v > 0) ? band : (1 - band));
    }
    var t = (RANGE - v) / (2 * RANGE);
    return y0 + (y1 - y0) * Math.max(0, Math.min(1, t));
  }

  var AXW = (RANGE >= 1000) ? 36 : 30;

  ax.style.width = AXW + 'px';
  ax.style.height = H + 'px';
  ax.width = Math.round(AXW * dpr);
  ax.height = Math.round(H * dpr);
  var ac = ax.getContext('2d');
  ac.setTransform(1, 0, 0, 1, 0, 0);
  ac.clearRect(0, 0, ax.width, ax.height);
  ac.scale(dpr, dpr);
  ac.font = '9px sans-serif';
  ac.textBaseline = 'middle';
  ac.textAlign = 'right';
  for (var gi = -NTICKS; gi <= NTICKS; gi++) {
    var g = gi * STEP;
    if (Math.abs(g) < 1e-9) g = 0;
    var gy = yOf(g);
    ac.strokeStyle = (g === 0) ? css('--sub') : css('--border');
    ac.lineWidth = (g === 0) ? 1.4 : 1;
    ac.beginPath(); ac.moveTo(AXW - 6, gy); ac.lineTo(AXW, gy); ac.stroke();
    ac.fillStyle = css('--sub');
    ac.fillText((g > 0 ? '+' : '') + Math.round(g * 100) / 100, AXW - 8, gy);
  }

  var availW = Math.max(160, scroll.clientWidth - 2);
  var step = 18;

  var maxPly = 0;
  G.curve.forEach(function (p) { maxPly = Math.max(maxPly, p.i || 0); });
  var need = 16 + Math.max(0, maxPly) * step + 16;
  var w = Math.max(availW, need);
  var padL = 6, padR = 14;
  var x0 = padL, x1 = w - padR;
  cv.style.width = w + 'px';
  cv.style.height = H + 'px';
  cv.width = Math.round(w * dpr);
  cv.height = Math.round(H * dpr);
  var ctx = cv.getContext('2d');
  ctx.setTransform(1, 0, 0, 1, 0, 0);
  ctx.clearRect(0, 0, cv.width, cv.height);
  ctx.scale(dpr, dpr);

  ctx.lineWidth = 1;
  for (var gi2 = -NTICKS; gi2 <= NTICKS; gi2++) {
    var g2 = gi2 * STEP;
    if (Math.abs(g2) < 1e-9) g2 = 0;
    var gy2 = yOf(g2);
    ctx.strokeStyle = (g2 === 0) ? css('--sub') : css('--border');
    ctx.lineWidth = (g2 === 0) ? 1.4 : 1;
    ctx.beginPath(); ctx.moveTo(x0, gy2); ctx.lineTo(x1, gy2); ctx.stroke();
  }

  CURVE_GEO = { x0: x0, x1: x1, maxPly: maxPly, H: H, w: w };
  if (G.curve.length < 1) {
    ctx.fillStyle = css('--sub');
    ctx.font = '9px sans-serif';
    ctx.textAlign = 'left';
    ctx.textBaseline = 'middle';
    ctx.fillText(T('curve'), x0 + 8, (y0 + y1) / 2);
    drawCurveInfo(true);
    return;
  }

  (function drawPlyAxis() {
    if (maxPly <= 0 || x1 <= x0) return;
    var pxPerPly = (x1 - x0) / maxPly;
    var plyStep = 1;
    [1, 2, 5, 10, 20, 25, 50].some(function (s) { plyStep = s; return pxPerPly * s >= 22; });
    ctx.font = '9px sans-serif';
    ctx.textAlign = 'center';
    ctx.textBaseline = 'top';
    function plyTick(p) {
      var tx = x0 + (x1 - x0) * (p / maxPly);
      ctx.strokeStyle = css('--border');
      ctx.lineWidth = 1;
      ctx.beginPath(); ctx.moveTo(tx, y1); ctx.lineTo(tx, y1 + 3); ctx.stroke();
      var s = String(p);
      var tw = ctx.measureText(s).width;
      var cx = Math.max(tw / 2 + 1, Math.min(w - tw / 2 - 1, tx));
      ctx.fillStyle = css('--sub');
      ctx.fillText(s, cx, y1 + 4);
    }
    var lastP = 0;
    for (var pp = 1; pp <= maxPly; pp += plyStep) { plyTick(pp); lastP = pp; }
    if (maxPly !== lastP && (maxPly - lastP) * pxPerPly >= 12) plyTick(maxPly);
  })();

  function plot(key, color) {
    var pts = [];
    G.curve.forEach(function (p) {
      var v = p[key];
      if (typeof v !== 'number' || !isFinite(v)) return;
      pts.push({
        x: x0 + (x1 - x0) * (maxPly <= 1 ? 0 : (p.i / maxPly)),
        y: yOf(Math.max(-RANGE, Math.min(RANGE, v))),
      });
    });
    if (!pts.length) return;
    var yz = yOf(0);
    function trace() {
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

    function rgba(hex, a) {
      return 'rgba(' + parseInt(hex.slice(1, 3), 16) + ',' + parseInt(hex.slice(3, 5), 16) + ',' +
             parseInt(hex.slice(5, 7), 16) + ',' + a + ')';
    }
    var flat = [];
    for (var s = 0; s < pts.length - 1; s++) {
      var p0 = pts[s - 1] || pts[s], p1 = pts[s], p2 = pts[s + 1], p3 = pts[s + 2] || p2;
      var c1x = p1.x + (p2.x - p0.x) / 6, c1y = p1.y + (p2.y - p0.y) / 6;
      var c2x = p2.x - (p3.x - p1.x) / 6, c2y = p2.y - (p3.y - p1.y) / 6;
      for (var t2 = 0; t2 < 28; t2++) {
        var u = t2 / 28, v = 1 - u;

        var w1 = v * v * v, w2 = 3 * v * v * u, w3 = 3 * v * u * u, w4 = u * u * u;
        flat.push({ x: w1 * p1.x + w2 * c1x + w3 * c2x + w4 * p2.x,
                    y: w1 * p1.y + w2 * c1y + w3 * c2y + w4 * p2.y });
      }
    }
    flat.push(pts[pts.length - 1]);

    function scaledY(q, s) { return yz + (q.y - yz) * s; }
    function areaPath() {
      ctx.beginPath();
      ctx.moveTo(flat[0].x, yz);
      for (var f2 = 0; f2 < flat.length; f2++) ctx.lineTo(flat[f2].x, flat[f2].y);
      ctx.lineTo(flat[flat.length - 1].x, yz);
      ctx.closePath();
    }

    areaPath();
    ctx.fillStyle = rgba(color, 0.05);
    ctx.fill();

    var AREA_LAYERS = 24, AREA_STEP = 0.010;
    for (var li = 0; li < AREA_LAYERS; li++) {
      var sIn = li / AREA_LAYERS;
      ctx.beginPath();
      ctx.moveTo(flat[0].x, flat[0].y);
      for (var f4 = 1; f4 < flat.length; f4++) ctx.lineTo(flat[f4].x, flat[f4].y);
      for (var f5 = flat.length - 1; f5 >= 0; f5--) ctx.lineTo(flat[f5].x, scaledY(flat[f5], sIn));
      ctx.closePath();
      ctx.fillStyle = rgba(color, AREA_STEP);
      ctx.fill();
    }
    ctx.strokeStyle = color;
    ctx.lineWidth = 2;
    ctx.lineJoin = 'round'; ctx.lineCap = 'round';
    trace();
    ctx.stroke();
    ctx.fillStyle = color;
    pts.forEach(function (p) {
      ctx.beginPath(); ctx.arc(p.x, p.y, 1.8, 0, Math.PI * 2); ctx.fill();
    });
  }
  plot('b', '#7a5af8');

  plot('w', '#a4d7f5');

  if (w > availW) scroll.scrollLeft = w;
  drawCurveInfo();
}

var CURVE_AN_RAF = 0;
function curveViewCopy(src) {
  return (src || []).filter(function (p) {
    return p && typeof p.b === 'number' && isFinite(p.b);
  }).map(function (p) {
    return { i: p.i || 0, b: p.b, w: (typeof p.w === 'number' && isFinite(p.w)) ? p.w : -(p.b || 0) };
  }).sort(function (a, b) { return a.i - b.i; });
}
function drawCurveView(view) {
  var real = G.curve;
  G.curve = view;
  try { drawCurveNow(); } finally { G.curve = real; }
}
function drawCurve() {
  // Drawn straight to the final values, the way the review window paints its chart. The old
  // 340 ms morph made the curve slide between states on every analysis - decoration on top of
  // data that is already final.
  if (CURVE_AN_RAF) { cancelAnimationFrame(CURVE_AN_RAF); CURVE_AN_RAF = 0; }
  drawCurveView(curveViewCopy(G.curve));
}

var CURVE_GEO = null, CURVE_HOVER = null;
var CURVE_SIG = '';              // content+geometry stamp of the last rendered chart

function curveLastPoint() {
  var out = null;
  G.curve.forEach(function (p) {
    if (typeof p.b !== 'number' || !isFinite(p.b)) return;
    if (!out || (p.i || 0) >= (out.i || 0)) out = p;
  });
  return out;
}
function curvePointAt(ply) {
  var out = null, best = Infinity;
  G.curve.forEach(function (p) {
    if (typeof p.b !== 'number' || !isFinite(p.b)) return;
    var d = Math.abs((p.i || 0) - ply);
    if (d < best) { best = d; out = p; }
  });
  return out;
}
function curvePlyX(ply) {
  if (!CURVE_GEO) return 0;
  var g = CURVE_GEO, n = g.maxPly || 0;
  return g.x0 + ((n <= 1) ? 0 : (g.x1 - g.x0) * (ply / n));
}
function curveHoverLine(p) {
  var ln = els.curveHover;
  if (!ln) return;
  if (!p || !CURVE_GEO) { ln.style.display = 'none'; return; }
  ln.style.left = curvePlyX(p.i || 0) + 'px';
  ln.style.height = CURVE_GEO.H + 'px';
  ln.style.display = 'block';
}
var CI_NUM_MS = 333, ciNumT = 0, ciNumTimer = 0;
var ciLastTxt = { bs: null, bw: null, ws: null, ww: null };
var ciLastBar = { b: null, w: null };
function ciText(node, key, txt) {
  if (!node || ciLastTxt[key] === txt) return;
  ciLastTxt[key] = txt;
  node.textContent = txt;
}
function ciBar(node, key, ratio) {
  var r = (typeof ratio === 'number' && isFinite(ratio)) ? ratio : 0;
  if (ciLastBar[key] === r) return;
  ciLastBar[key] = r;
  paintCiBar(node, r);
}
function drawCurveInfo(force) {
  var hover = (CURVE_HOVER != null);
  var p = hover ? curvePointAt(CURVE_HOVER) : curveLastPoint();
  var b = p ? p.b : null;
  curveHoverLine(hover ? p : null);
  var now = Date.now();
  if (!force && !hover && now - ciNumT < CI_NUM_MS) {
    if (!ciNumTimer) {
      ciNumTimer = setTimeout(function () {
        ciNumTimer = 0;
        drawCurveInfo(true);             }, Math.max(0, CI_NUM_MS - (now - ciNumT)));
    }
    return;
  }
  if (ciNumTimer) { clearTimeout(ciNumTimer); ciNumTimer = 0; }
  ciNumT = now;
  if (b == null) {
    ciText(els.ci_b_score, 'bs', '-');
    ciText(els.ci_b_win, 'bw', '-');
    ciText(els.ci_w_score, 'ws', '-');
    ciText(els.ci_w_win, 'ww', '-');
    ciBar(els.ci_b_win, 'b', 0); ciBar(els.ci_w_win, 'w', 0);
    return;
  }
  var wb = scoreWin(b);
  ciText(els.ci_b_score, 'bs', scoreTxt(b));
  ciText(els.ci_b_win, 'bw', Math.round(wb * 100) + '%');
  ciText(els.ci_w_score, 'ws', scoreTxt(-b));
  ciText(els.ci_w_win, 'ww', Math.round((1 - wb) * 100) + '%');
  ciBar(els.ci_b_win, 'b', wb); ciBar(els.ci_w_win, 'w', 1 - wb);
}
function paintCiBar(node, ratio) {
  if (!node || !node.parentNode || !node.parentNode.parentNode) return;
  var row = node.parentNode.parentNode;      // .v → .cir → .ci
  if (!row || !row.classList || !row.classList.contains('ci')) return;
  var r = (typeof ratio === 'number' && isFinite(ratio)) ? ratio : 0;
  if (r < 0) r = 0; if (r > 1) r = 1;
  row.style.setProperty('--wr', (r * 100).toFixed(2) + '%');
}

function wireCurveHover() {
  var cv = els.curve;
  if (!cv || cv.__gbHover) return;
  cv.__gbHover = true;
  cv.addEventListener('mousemove', function (e) {
    if (!CURVE_GEO || !G.curve.length) return;
    var r = cv.getBoundingClientRect();
    var g = CURVE_GEO, n = g.maxPly || 0;
    if (n <= 0) return;
    var mx = Math.max(g.x0, Math.min(g.x1, e.clientX - r.left));
    var ply = Math.round((mx - g.x0) / (g.x1 - g.x0) * n);
    var p = curvePointAt(ply);
    if (!p) return;
    CURVE_HOVER = p.i || 0;
    drawCurveInfo(true);
  });
  cv.addEventListener('mouseleave', function () {
    CURVE_HOVER = null;
    drawCurveInfo(true);
  });
}

var HIST_KEY = 'gbcalc.history.v1';
// Older profiles left an empty "History & Batch" card switched on. Hide that ghost at boot,
// then reveal the card as soon as real history / batch data exists.
var SAVED_KEY = 'gbcalc.saved.v1';
var HIST_MAX = 150;

function loadHist() {
  try { return JSON.parse(localStorage.getItem(HIST_KEY) || '[]'); } catch (e) { return []; }
}
function saveHist(list) {
  try { localStorage.setItem(HIST_KEY, JSON.stringify(list.slice(0, HIST_MAX))); } catch (e) {}
}
var HIST_GHOST_FIXED = false;
// The trainer card's visible list is BATCH.items only. Counting BATCH.histItems (saved
// SGF files synced from the host) made an empty "History & Batch" card reappear as soon
// as any old history file existed, even though the card showed "no records yet".
// Saved files stay reachable from the bottom drawer's History tab; they never re-open
// the card by themselves.
function histCardDataCount() {
  try { return (BATCH.items && BATCH.items.length) || 0; } catch (eI) { return 0; }
}
function histCardRevealIfData() {
  if (!HIST_GHOST_FIXED) return;
  if (!histCardDataCount()) return;
  HIST_GHOST_FIXED = false;
  var cv = cardVis(); cv.hist = 1;
  try { save(); } catch (eS) {}
  try { applyCardVis(); layoutBoard(); } catch (eA) {}
}
// Always enforce at boot (not just as a one-time migration): the trainer's empty History &
// Batch card must never greet the user, and the engine dashboard must be the one card that
// is present. This also repairs stale profiles where cards.engine=0 / cards.hist=1 disagree
// with the Settings window (which already shows engine ON / history OFF).
function enforceNoGhostHistCard() {
  if (RVA_MODE || LINK_MODE || VIS_MODE || SET_MODE) return false;
  var optedIn = !!prefGet('histOptIn', false), hasData = histCardDataCount() > 0;
  if (optedIn && hasData) {
    try { document.body.classList.remove('trainerNoHist'); } catch (eC) {}
    return false;
  }
  // Hard lock: even if a later host message sets hidden=false, CSS keeps the card gone
  // until the user explicitly enables "History & Batch" in Settings.
  try { document.body.classList.add('trainerNoHist'); } catch (eC2) {}
  var cv = cardVis(), changed = false;
  if (!cv.engine) { cv.engine = 1; changed = true; }
  if (cv.hist) { cv.hist = 0; HIST_GHOST_FIXED = true; changed = true; }
  if (!changed) return false;
  try { save(); } catch (eS) {}
  return true;
}
function loadSaved() {
  try { return JSON.parse(localStorage.getItem(SAVED_KEY) || '[]'); } catch (e) { return []; }
}
function saveSaved(list) {
  try { localStorage.setItem(SAVED_KEY, JSON.stringify(list)); } catch (e) {}
}
function addRecord(rec) {
  var list = loadHist();
  list.push(rec);
  while (list.length > HIST_MAX) list.shift();
  saveHist(list);
  histCardRevealIfData();
}

var DR = { tab: 'hist', sel: {}, kb: -1 };
function openDrawer(tab) {
  DR.tab = tab || DR.tab;
  DR.sel = {};
  DR.kb = -1;
  if (els.dr_all) els.dr_all.textContent = T('selAll');
  els.drawer.hidden = false;
  [].forEach.call(els.drawer.querySelectorAll('.tab'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-tab') === DR.tab);
  });

  els.dr_save.classList.toggle('ghost-slot', DR.tab !== 'hist');
  renderDrawer();
}
function closeDrawer() { els.drawer.hidden = true; closeCtx(); }

function listOfTab() { return (DR.tab === 'hist') ? loadHist() : loadSaved(); }
