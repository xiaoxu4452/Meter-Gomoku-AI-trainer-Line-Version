#!/usr/bin/env node
/* engine-match.js -- head-to-head matches between two Rapfi builds.
 *
 * Why: NPS/depth are proxies. A match answers "which engine actually wins more
 * games at the same clock", which is the only claim that matters for shipping.
 *
 * Protocol per move: one long-lived engine process per side; each turn replays
 * the game with YXBOARD ... DONE and asks for one move (YXNBEST 1). Coordinates
 * are used exactly as the engine prints them, matching tools/engine-ab.js.
 *
 * usage:
 *   node tools/engine-match.js --a cur=pathA.exe --b ref=pathB.exe \
 *        --games 20 --turn 1000 --threads 4 --hashkb 524288 --out _engine_bench/match.json
 */
'use strict';
const path = require('path');
const cp = require('child_process');
const fs = require('fs');

const args = process.argv.slice(2);
const argOf = (n, d) => { const i = args.indexOf('--' + n); return i >= 0 ? args[i + 1] : d; };

const TURN = +argOf('turn', 1000);
const THREADS = +argOf('threads', 4);
const HASHKB = +argOf('hashkb', 524288);
const GAMES = +argOf('games', 20);
const RULE = +argOf('rule', 0);
const NODES = +argOf('nodes', 0);   // >0: fixed nodes per move (removes clock noise and speed advantage)
const DEPTH = +argOf('depth', 0);   // >0: fixed search depth per move (removes clock AND node-count advantage)
const OUT = argOf('out', '');
const OPENINGS = argOf('openings', '');
const MAXPLY = +argOf('maxply', 225);
const PARALLEL = +argOf('parallel', 1);

function spec(s) {
  const eq = s.indexOf('=');
  return { name: s.slice(0, eq), exe: path.resolve(s.slice(eq + 1)) };
}
const A = spec(argOf('a', ''));
const B = spec(argOf('b', ''));
if (!A.exe || !B.exe) { console.error('need --a name=exe --b name=exe'); process.exit(1); }

const SIZE = 15;

class Engine {
  constructor(cfg) {
    this.name = cfg.name;
    this.exe = cfg.exe;
    this.buf = '';
    this.lines = [];
    this.waiter = null;
    this.p = cp.spawn(cfg.exe, [], {
      cwd: path.dirname(cfg.exe),
      stdio: ['pipe', 'pipe', 'ignore'],
      windowsHide: true,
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
    this.send('START ' + SIZE);
    this.send('INFO RULE ' + RULE);
    this.send('INFO SHOW_DETAIL 1');
    this.send('INFO THREAD_NUM ' + THREADS);
    this.send('INFO HASH_SIZE ' + HASHKB);
    this.send('INFO PONDERING 0');
    this.send('INFO TIME_LEFT 6000000');
    this.send('INFO TIMEOUT_MATCH 6000000');
    this.send('INFO TIMEOUT_TURN ' + TURN);
    if (NODES > 0) this.send('INFO MAX_NODE ' + NODES);
    else this.send('INFO MAX_NODE 0');
    // Fixed depth: MAX_DEPTH is the binding constraint, so TURN must be generous.
    if (DEPTH > 0) this.send('INFO MAX_DEPTH ' + DEPTH);
    else this.send('INFO MAX_DEPTH 99');
    // drain the startup banner until OK
    for (let i = 0; i < 200; i++) {
      const ln = await this.next(3000);
      if (ln === null) break;
      if (ln.trim() === 'OK') break;
    }
  }
  async move(moves) {
    const body = moves.map((m, i) => m[0] + ',' + m[1] + ',' + (i % 2 === 0 ? 1 : 2)).join(' ');
    this.send('YXBOARD ' + body + ' DONE');
    this.send('YXNBEST 1');
    const deadline = (NODES > 0 || DEPTH > 0 ? 300000 : TURN * 4 + 20000);
    const t0 = Date.now();
    for (;;) {
      const ln = await this.next(deadline);
      if (ln === null) return { move: null, ms: Date.now() - t0 };
      const m = /^\s*(\d{1,2}),(\d{1,2})\s*$/.exec(ln);
      if (m) return { move: [+m[1], +m[2]], ms: Date.now() - t0 };
      if (/^ERROR/i.test(ln)) return { move: null, ms: Date.now() - t0 };
    }
  }
  kill() { try { this.send('END'); } catch (e) {} setTimeout(() => { try { this.p.kill(); } catch (e) {} }, 50); }
}

function winner(bd) {
  const dirs = [[1, 0], [0, 1], [1, 1], [1, -1]];
  for (let y = 0; y < SIZE; y++) for (let x = 0; x < SIZE; x++) {
    const v = bd[y * SIZE + x];
    if (!v) continue;
    for (const [dx, dy] of dirs) {
      let n = 1;
      for (let k = 1; k < 5; k++) {
        const nx = x + dx * k, ny = y + dy * k;
        if (nx < 0 || ny < 0 || nx >= SIZE || ny >= SIZE || bd[ny * SIZE + nx] !== v) break;
        n++;
      }
      if (n >= 5) return v;  // 1 = black, 2 = white
    }
  }
  return 0;
}

const OPEN = OPENINGS && fs.existsSync(OPENINGS)
  ? JSON.parse(fs.readFileSync(OPENINGS, 'utf8'))
  : [[], [[7, 7]], [[7, 7], [8, 8]], [[7, 7], [8, 8], [8, 7]], [[7, 7], [8, 8], [8, 7], [6, 7]]];

async function playGame(gi, aIsBlack, opening) {
  const eng = {};
  eng[1] = aIsBlack ? A : B;
  eng[2] = aIsBlack ? B : A;
  const e1 = new Engine(eng[1]);  // black
  const e2 = new Engine(eng[2]);  // white
  await e1.ready(); await e2.ready();

  const bd = new Int8Array(SIZE * SIZE);
  const moves = [];
  const trace = [];
  let result = null;

  for (const m of opening) {
    if (bd[m[1] * SIZE + m[0]]) { result = { winner: 0, reason: 'bad opening' }; break; }
    bd[m[1] * SIZE + m[0]] = moves.length % 2 === 0 ? 1 : 2;
    moves.push(m);
  }

  while (!result) {
    if (moves.length >= MAXPLY) { result = { winner: 0, reason: 'maxply' }; break; }
    const side = moves.length % 2 === 0 ? 1 : 2;
    const e = side === 1 ? e1 : e2;
    const r = await e.move(moves);
    if (!r.move) { result = { winner: side === 1 ? 2 : 1, reason: 'no move' }; trace.push({ side, ms: r.ms, move: null }); break; }
    const [x, y] = r.move;
    if (x < 0 || y < 0 || x >= SIZE || y >= SIZE || bd[y * SIZE + x]) {
      result = { winner: side === 1 ? 2 : 1, reason: 'illegal ' + x + ',' + y };
      trace.push({ side, ms: r.ms, move: r.move });
      break;
    }
    bd[y * SIZE + x] = side;
    moves.push([x, y]);
    trace.push({ side, ms: r.ms, move: [x, y] });
    const w = winner(bd);
    if (w) result = { winner: w, reason: 'five' };
  }
  e1.kill(); e2.kill();
  const winName = result.winner === 0 ? 'draw' : (result.winner === 1 ? eng[1].name : eng[2].name);
  return { gi, aIsBlack, opening, plies: moves.length, result, winName, trace, moves };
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
      all.push(r);
      done++;
      console.log(`game ${done}/${GAMES} #${r.gi} A=${r.aIsBlack ? 'black' : 'white'} plies=${r.plies} -> ${r.winName} (${r.result.reason})`);
    }
  });
  await Promise.all(workers);

  const aWins = all.filter(r => r.result.winner !== 0 && r.winName === A.name).length;
  const bWins = all.filter(r => r.result.winner !== 0 && r.winName === B.name).length;
  const draws = all.length - aWins - bWins;
  const avgMs = (name) => {
    const xs = [];
    for (const r of all) for (const t of r.trace) {
      const who = t.side === 1 ? (r.aIsBlack ? A.name : B.name) : (r.aIsBlack ? B.name : A.name);
      if (who === name && t.ms) xs.push(t.ms);
    }
    return xs.length ? Math.round(xs.reduce((s, v) => s + v, 0) / xs.length) : 0;
  };
  console.log(`\n== ${A.name} ${aWins} : ${bWins} ${B.name}  draws ${draws}  (${GAMES} games)`);
  console.log(`   avg ms/move: ${A.name} ${avgMs(A.name)}  ${B.name} ${avgMs(B.name)}   wall ${((Date.now() - t0) / 1000).toFixed(0)}s`);
  if (OUT) {
    fs.mkdirSync(path.dirname(OUT), { recursive: true });
    fs.writeFileSync(OUT, JSON.stringify({ turn: TURN, nodes: NODES, depth: DEPTH, threads: THREADS, hashKB: HASHKB, rule: RULE, a: A, b: B, aWins, bWins, draws, games: all }, null, 1));
    console.log('wrote ' + OUT);
  }
  process.exit(0);
})();
