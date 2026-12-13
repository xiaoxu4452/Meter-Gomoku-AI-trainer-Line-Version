#!/usr/bin/env node
/* framework-match.js -- fair head-to-head with per-side *framework profiles*.
 *
 * Why a second match tool: engine-match.js fixes one clock for both sides and
 * throws away the engine's own accounting. The shipping product is not "an
 * engine at a fixed clock", it is an engine wrapped in a scheduler: thread
 * count, hash size, per-move budget policy, and a time pool for the whole game.
 * This tool makes that wrapper an experimental variable, and records what each
 * move actually cost (nodes / ms / depth / eval) so strength claims can be tied
 * to work done instead of to a stopwatch.
 *
 * Profile syntax:  name=path/to/engine.exe|KEY=VAL;KEY2=VAL2
 *   THREADS=8      INFO THREAD_NUM
 *   HASHKB=524288  INFO HASH_SIZE
 *   TURN=2000      fixed ms per move (ignored when POOL>0)
 *   POOL=90000     total ms for the side's own moves in one game
 *   POLICY=uniform|phase|crit   budget allocation inside POOL
 *   RESERVE=0.10   fraction of POOL kept for the last 25% of the game
 *   EXTRA=1.0      multiplier applied to every budget (e.g. product's 1.26)
 *   PONDER=0       1 = leave TT hot / keep process thinking (informational)
 *
 * Policies (POOL mode only):
 *   uniform  every move gets pool_left / expected_moves_left
 *   phase    opening (ply<=8) 0.55x, middle 1.0x, endgame (ply>=32) 1.15x
 *   crit     phase base, then tactical override from the board:
 *              we can win now / must block a five   -> 0.30x (cheap forced move)
 *              opponent has two or more fours      -> 1.70x
 *              opponent has one four               -> 1.25x
 *              otherwise 1.0x
 *            any unused time rolls into the next move because the budget is
 *            always derived from pool_left.
 *
 * usage:
 *   node tools/framework-match.js --a "ship=rapfi-native/RapfiEngine-avx512vnni.exe|THREADS=8;TURN=2000" \
 *     --b "ref=C:/Users/harve/Desktop/document/Rapfi-YixinBoard/engine.exe|THREADS=8;TURN=2000" \
 *     --games 40 --rule 0 --openings _engine_bench/gomocup-free3.json --out _engine_bench/fw-x.json
 */
'use strict';
const path = require('path');
const cp = require('child_process');
const fs = require('fs');

const args = process.argv.slice(2);
const argOf = (n, d) => { const i = args.indexOf('--' + n); return i >= 0 ? args[i + 1] : d; };

const GAMES = +argOf('games', 20);
const RULE = +argOf('rule', 0);
const MAXPLY = +argOf('maxply', 225);
const PARALLEL = +argOf('parallel', 1);
const OUT = argOf('out', '');
const OPENINGS = argOf('openings', '');
const SIZE = 15;

function parseProfile(s) {
  const eq = s.indexOf('=');
  const name = s.slice(0, eq);
  let rest = s.slice(eq + 1);
  const env = { THREADS: 8, HASHKB: 524288, TURN: 2000, POOL: 0, POLICY: 'uniform', EXTRA: 1, RESERVE: 0.1, CAUTION: -1,
                PROTO: 'yx', WEIGHTS: '', NODES: 0, PORDER: -1, CORDER: -1, EXINFO: '' };
  const bar = rest.indexOf('|');
  if (bar >= 0) {
    rest.slice(bar + 1).split(';').forEach(kv => {
      const k = kv.slice(0, kv.indexOf('=')).trim();
      const v = kv.slice(kv.indexOf('=') + 1).trim();
      if (k) env[k] = isNaN(+v) ? v : +v;
    });
    rest = rest.slice(0, bar);
  }
  return { name, exe: path.resolve(rest), ...env };
}
const A = parseProfile(argOf('a', ''));
const B = parseProfile(argOf('b', ''));
if (!A.exe || !B.exe) { console.error('need --a name=exe|opts --b name=exe|opts'); process.exit(1); }

/* ---------- board helpers (same winners/branches the engines would see) ---------- */
const IDX = (x, y) => y * SIZE + x;
const DIRS = [[1, 0], [0, 1], [1, 1], [1, -1]];

function winner(bd) {
  for (let y = 0; y < SIZE; y++) for (let x = 0; x < SIZE; x++) {
    const v = bd[IDX(x, y)];
    if (!v) continue;
    for (const [dx, dy] of DIRS) {
      let n = 1;
      for (let k = 1; k < 5; k++) {
        const nx = x + dx * k, ny = y + dy * k;
        if (nx < 0 || ny < 0 || nx >= SIZE || ny >= SIZE || bd[IDX(nx, ny)] !== v) break;
        n++;
      }
      if (n >= 5) return v;
    }
  }
  return 0;
}

/* longest run created by putting `c` on an empty point, both directions summed */
function runIf(bd, x, y, c) {
  let best = 0;
  for (const [dx, dy] of DIRS) {
    let n = 1;
    for (const s of [1, -1]) {
      for (let k = 1; k < 5; k++) {
        const nx = x + dx * k * s, ny = y + dy * k * s;
        if (nx < 0 || ny < 0 || nx >= SIZE || ny >= SIZE || bd[IDX(nx, ny)] !== c) break;
        n++;
      }
    }
    if (n > best) best = n;
  }
  return best;
}

/* Tactical scan on the *current* position for the side about to move. */
function threats(bd, side) {
  const opp = 3 - side;
  let winNow = false, blockFive = false, oppFours = 0, oppOpenThrees = 0;
  for (let y = 0; y < SIZE; y++) for (let x = 0; x < SIZE; x++) {
    if (bd[IDX(x, y)]) continue;
    if (!winNow && runIf(bd, x, y, side) >= 5) winNow = true;
    const ro = runIf(bd, x, y, opp);
    if (ro >= 5) { blockFive = true; oppFours++; }
    else if (ro === 4) oppFours++;
    else if (ro === 3) oppOpenThrees++;
  }
  return { winNow, blockFive, oppFours, oppOpenThrees };
}

/* expected own moves left, from Rapfi's own match_space idea (21 moves + slack) */
function movesLeft(ply) { return Math.max(4, Math.min(40, 40 - Math.floor(ply / 2))); }

function budgetFor(prof, ctx) {
  if (!prof.POOL) return Math.round(prof.TURN * prof.EXTRA);
  const poolLeft = Math.max(0, prof.POOL - ctx.usedMs);
  const base = poolLeft / movesLeft(ctx.ply);
  let k = 1;
  if (prof.POLICY === 'phase') {
    if (ctx.ply <= 8) k = 0.55;
    else if (ctx.ply >= 32) k = 1.15;
  } else if (prof.POLICY === 'crit') {
    if (ctx.ply <= 8) k = 0.55;
    else if (ctx.ply >= 32) k = 1.15;
    const t = threats(ctx.bd, ctx.side);
    if (t.winNow || t.blockFive) k = 0.30;
    else if (t.oppFours >= 2) k = 1.70;
    else if (t.oppFours === 1) k = 1.25;
  }
  // never spend more than 35% of what is left on one move, never less than 120 ms
  let ms = Math.round(base * k * prof.EXTRA);
  ms = Math.min(ms, Math.max(200, Math.round(poolLeft * 0.35)));
  ms = Math.max(120, ms);
  return ms;
}

/* ---------- engine wrapper ---------- */
class Engine {
  constructor(prof) {
    this.prof = prof;
    this.buf = '';
    this.lines = [];
    this.waiter = null;
    this.p = cp.spawn(prof.exe, [], {
      cwd: path.dirname(prof.exe), stdio: ['pipe', 'pipe', 'ignore'], windowsHide: true,
    });
    this.p.stdout.on('data', (c) => {
      this.buf += c.toString();
      let i;
      while ((i = this.buf.indexOf('\n')) >= 0) {
        const ln = this.buf.slice(0, i).replace(/\r$/, '');
        this.buf = this.buf.slice(i + 1);
        if (!ln) continue;
        if (this.waiter) { const w = this.waiter; this.waiter = null; w(ln); }
        else this.lines.push(ln);
      }
    });
    this.p.on('error', () => {});
  }
  send(s) { try { this.p.stdin.write(s + '\n'); } catch (e) {} }
  next(timeoutMs) {
    if (this.lines.length) return Promise.resolve(this.lines.shift());
    return new Promise((res) => {
      const timer = setTimeout(() => { if (this.waiter) this.waiter = null; res(null); }, timeoutMs);
      this.waiter = (ln) => { clearTimeout(timer); res(ln); };
    });
  }
  async ready() {
    if (this.prof.PROTO === 'uci') return this.readyUci();
    this.send('START ' + SIZE);
    this.send('INFO RULE ' + RULE);
    this.send('INFO SHOW_DETAIL 1');
    this.send('INFO THREAD_NUM ' + this.prof.THREADS);
    this.send('INFO HASH_SIZE ' + this.prof.HASHKB);
    if (this.prof.CAUTION >= 0) this.send('INFO CAUTION_FACTOR ' + this.prof.CAUTION);
    this.send('INFO PONDERING ' + (this.prof.PONDER ? 1 : 0));
    this.send('INFO TIME_LEFT 6000000');
    this.send('INFO TIMEOUT_MATCH 6000000');
    this.send('INFO MAX_NODE ' + (this.prof.NODES || 0));
    this.send('INFO MAX_DEPTH 99');
    if (this.prof.PORDER >= 0) this.send('INFO POLICY_ORDER ' + this.prof.PORDER);
    if (this.prof.CORDER >= 0) this.send('INFO CLASSICAL_ORDER ' + this.prof.CORDER);
    // EXINFO: extra protocol INFO lines, semicolon-free but "+"-joined, e.g. "TUNE lmr 120".
    for (const line of String(this.prof.EXINFO || '').split('+'))
      if (line.trim()) this.send('INFO ' + line.trim());
    for (let i = 0; i < 300; i++) { const ln = await this.next(3000); if (ln === null || ln.trim() === 'OK') break; }
  }
  /* UCI (momoku and other Stockfish-style engines): no per-move board push, the whole game
     state is re-sent with `position`, and the clock is the only budget. */
  async readyUci() {
    this.send('uci');
    for (let i = 0; i < 400; i++) { const ln = await this.next(5000); if (ln === null || ln.trim() === 'uciok') break; }
    this.send('setoption name Threads value ' + this.prof.THREADS);
    this.send('setoption name Hash value ' + Math.max(1, Math.round(this.prof.HASHKB / 1024)));
    if (this.prof.WEIGHTS) this.send('setoption name NNUEFile value ' + path.resolve(this.prof.WEIGHTS));
    this.send('ucinewgame');
    this.send('isready');
    for (let i = 0; i < 400; i++) { const ln = await this.next(5000); if (ln === null || ln.trim() === 'readyok') break; }
  }
  async moveUci(moves, budgetMs) {
    const seq = moves.map((m) => m[0] + ',' + m[1]).join(' ');
    this.send('position startpos' + (seq ? ' moves ' + seq : ''));
    const t0 = Date.now();
    this.send(this.prof.NODES ? ('go nodes ' + this.prof.NODES) : ('go movetime ' + budgetMs));
    let nodes = 0, depth = 0, ev = '';
    const deadline = budgetMs + 120000;
    for (;;) {
      if (Date.now() - t0 > deadline)
        return { move: null, ms: Date.now() - t0, nodes, depth, eval: ev, timeout: true };
      const ln = await this.next(deadline);
      if (ln === null) return { move: null, ms: Date.now() - t0, nodes, depth, eval: ev };
      if (ln.startsWith('info ')) {
        const d = /\bdepth (\d+)/.exec(ln); if (d) depth = Math.max(depth, +d[1]);
        const n = /\bnodes (\d+)/.exec(ln); if (n) nodes = +n[1];
        const s = /\bscore cp (-?\d+)/.exec(ln); if (s) ev = s[1];
        const mt = /\bscore mate (-?\d+)/.exec(ln); if (mt) ev = (mt[1][0] === '-' ? '-' : '+') + 'M' + Math.abs(+mt[1]);
        continue;
      }
      if (/^bestmove\b/.test(ln)) {
        const tok = ln.split(/\s+/)[1] || '';
        const mm = /^(\d{1,2}),(\d{1,2})$/.exec(tok);
        return { move: mm ? [+mm[1], +mm[2]] : null, ms: Date.now() - t0, wall: Date.now() - t0,
                 nodes, depth, seldepth: depth, eval: ev };
      }
      if (/^ERROR/i.test(ln)) return { move: null, ms: Date.now() - t0, nodes, depth, eval: ev };
    }
  }
  /* one move: returns {move, ms, nodes, depth, eval} */
  async move(moves, budgetMs) {
    if (this.prof.PROTO === 'uci') return this.moveUci(moves, budgetMs);
    const body = moves.map((m, i) => m[0] + ',' + m[1] + ',' + (i % 2 === 0 ? 1 : 2)).join(' ');
    this.send('INFO TIMEOUT_TURN ' + (this.prof.NODES ? Math.max(budgetMs, 300000) : budgetMs));
    this.send('YXBOARD ' + body + ' DONE');
    this.send('YXNBEST 1');
    let nodes = 0, depth = 0, seldepth = 0, ev = '', ttime = 0;
    const deadline = budgetMs + 60000;
    const t0 = Date.now();
    for (;;) {
      if (Date.now() - t0 > deadline)
        return { move: null, ms: Date.now() - t0, nodes, depth, eval: ev, timeout: true };
      const ln = await this.next(deadline);
      if (ln === null) return { move: null, ms: Date.now() - t0, nodes, depth, eval: ev };
      if (ln.startsWith('MESSAGE Speed ')) {
        const n = /Node(?:s)?\s+(\d+)K/.exec(ln); if (n) nodes = +n[1] * 1000;
        const d = /Depth\s+(\d+)(?:-(\d+))?/.exec(ln); if (d) { depth = +d[1]; seldepth = +(d[2] || d[1]); }
        const e = /Eval\s+([^|]+)/.exec(ln); if (e) ev = e[1].trim();
        const t = /Time\s+(\d+)ms/.exec(ln); if (t) ttime = +t[1];
        continue;
      }
      if (ln.startsWith('INFO TOTALNODES ')) { nodes = parseInt(ln.slice(16), 10) || nodes; continue; }
      if (ln.startsWith('INFO DEPTH ')) { const d = /(\d+)/.exec(ln.slice(11)); if (d) depth = Math.max(depth, +d[1]); continue; }
      if (ln.startsWith('INFO TOTALTIME ')) { ttime = parseInt(ln.slice(16), 10) || ttime; continue; }
      const m = /^\s*(\d{1,2}),(\d{1,2})\s*$/.exec(ln);
      if (m) return { move: [+m[1], +m[2]], ms: ttime || (Date.now() - t0), wall: Date.now() - t0, nodes, depth, seldepth, eval: ev };
      if (/^ERROR/i.test(ln)) return { move: null, ms: Date.now() - t0, nodes, depth, eval: ev };
    }
  }
  kill() { try { this.send(this.prof.PROTO === 'uci' ? 'quit' : 'END'); } catch (e) {} setTimeout(() => { try { this.p.kill(); } catch (e) {} }, 60); }
}

const OPEN = OPENINGS && fs.existsSync(OPENINGS)
  ? JSON.parse(fs.readFileSync(OPENINGS, 'utf8'))
  : [[], [[7, 7]], [[7, 7], [8, 8]], [[7, 7], [8, 8], [8, 7]]];

async function playGame(gi, aIsBlack, opening) {
  const prof = { 1: aIsBlack ? A : B, 2: aIsBlack ? B : A };
  const e = { 1: new Engine(prof[1]), 2: new Engine(prof[2]) };
  await e[1].ready(); await e[2].ready();
  const used = { 1: 0, 2: 0 };
  const bd = new Int8Array(SIZE * SIZE);
  const moves = [], trace = [];
  let result = null;
  for (const m of opening) {
    if (bd[IDX(m[0], m[1])]) { result = { winner: 0, reason: 'bad opening' }; break; }
    bd[IDX(m[0], m[1])] = moves.length % 2 === 0 ? 1 : 2;
    moves.push(m);
  }
  while (!result) {
    if (moves.length >= MAXPLY) { result = { winner: 0, reason: 'maxply' }; break; }
    const side = moves.length % 2 === 0 ? 1 : 2;
    const p = prof[side];
    const budget = budgetFor(p, { ply: moves.length, usedMs: used[side], bd, side });
    const r = await e[side].move(moves, budget);
    if (!r.move) { result = { winner: 3 - side, reason: 'no move' }; trace.push({ side, ...r, budget }); break; }
    used[side] += Math.max(0, r.ms);
    const [x, y] = r.move;
    if (x < 0 || y < 0 || x >= SIZE || y >= SIZE || bd[IDX(x, y)]) {
      result = { winner: 3 - side, reason: 'illegal ' + x + ',' + y };
      trace.push({ side, ...r, budget });
      break;
    }
    bd[IDX(x, y)] = side;
    moves.push([x, y]);
    trace.push({ side, ...r, budget, poolLeft: p.POOL ? p.POOL - used[side] : null });
    if (winner(bd)) result = { winner: side, reason: 'five' };
  }
  e[1].kill(); e[2].kill();
  const winName = result.winner === 0 ? 'draw' : prof[result.winner].name;
  return { gi, aIsBlack, opening, plies: moves.length, result, winName, trace, moves, used };
}

(async () => {
  const all = [];
  const t0 = Date.now();
  let done = 0;
  const queue = [];
  for (let g = 0; g < GAMES; g++) queue.push({ g, aIsBlack: g % 2 === 0, opening: OPEN[(g >> 1) % OPEN.length] });
  const workers = Array.from({ length: Math.min(PARALLEL, GAMES) }, async () => {
    for (;;) {
      const job = queue.shift();
      if (!job) return;
      const r = await playGame(job.g, job.aIsBlack, job.opening);
      all.push(r); done++;
      console.log(`game ${done}/${GAMES} #${r.gi} A=${r.aIsBlack ? 'black' : 'white'} plies=${r.plies} -> ${r.winName} (${r.result.reason})`);
    }
  });
  await Promise.all(workers);

  const aWins = all.filter(r => r.result.winner !== 0 && r.winName === A.name).length;
  const bWins = all.filter(r => r.result.winner !== 0 && r.winName === B.name).length;
  const draws = all.length - aWins - bWins;
  const stat = (name) => {
    const ms = [], nodes = [], depth = [], t = [];
    for (const r of all) {
      const aBlack = r.aIsBlack;
      for (const tr of r.trace) {
        const who = tr.side === 1 ? (aBlack ? A.name : B.name) : (aBlack ? B.name : A.name);
        if (who !== name) continue;
        if (tr.ms) ms.push(tr.ms);
        if (tr.nodes) nodes.push(tr.nodes);
        if (tr.depth) depth.push(tr.depth);
        if (tr.ms && tr.nodes) t.push(tr.nodes / Math.max(1, tr.ms));
      }
    }
    const med = a => { const b = a.slice().sort((x, y) => x - y); return b.length ? b[(b.length - 1) >> 1] : 0; };
    const avg = a => a.length ? a.reduce((s, v) => s + v, 0) / a.length : 0;
    return { moves: ms.length, avgMs: Math.round(avg(ms)), medMs: Math.round(med(ms)), avgNodes: Math.round(avg(nodes)), medDepth: med(depth), nps: Math.round(avg(t)) };
  };
  const sa = stat(A.name), sb = stat(B.name);
  const score = (aWins + draws / 2) / Math.max(1, all.length);
  console.log(`\n== ${A.name} ${aWins} : ${bWins} ${B.name}  draws ${draws}  score ${score.toFixed(3)}  (${all.length} games)`);
  console.log(`   ${A.name}: avg ${sa.avgMs}ms med ${sa.medMs}ms nodes ${(sa.avgNodes / 1e6).toFixed(2)}M depth ${sa.medDepth} nps ${sa.nps}kn/s`);
  console.log(`   ${B.name}: avg ${sb.avgMs}ms med ${sb.medMs}ms nodes ${(sb.avgNodes / 1e6).toFixed(2)}M depth ${sb.medDepth} nps ${sb.nps}kn/s`);
  console.log(`   node ratio ${(sa.avgNodes / Math.max(1, sb.avgNodes)).toFixed(3)}  wall ${((Date.now() - t0) / 1000).toFixed(0)}s`);
  if (OUT) {
    fs.mkdirSync(path.dirname(OUT), { recursive: true });
    fs.writeFileSync(OUT, JSON.stringify({ rule: RULE, games: all.length, a: A, b: B, aWins, bWins, draws, score, statA: sa, statB: sb, games: all }, null, 1));
    console.log('wrote ' + OUT);
  }
  process.exit(0);
})();
