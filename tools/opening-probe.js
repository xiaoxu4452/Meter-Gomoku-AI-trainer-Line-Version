#!/usr/bin/env node
/* opening-probe.js -- does a much longer search actually change the opening move?
 *
 * Book value scales with this answer: if 5 s and 300 ms pick the same move in
 * most Gomocup balanced openings, an offline opening book can only save clock,
 * not improve moves. If they disagree often, the book changes what is played
 * and is worth building.
 *
 * usage:
 *   node tools/opening-probe.js --exe rapfi-native/RapfiEngine-avx512vnni.exe \
 *     --openings _engine_bench/gomocup2026-freestyle-15.json --rule 0 \
 *     --turns 300,5000 --threads 8 --hashkb 524288 --plies 4
 */
'use strict';
const path = require('path');
const cp = require('child_process');
const fs = require('fs');

const args = process.argv.slice(2);
const argOf = (n, d) => { const i = args.indexOf('--' + n); return i >= 0 ? args[i + 1] : d; };
const EXE = path.resolve(argOf('exe', ''));
const OPEN = argOf('openings', '');   // flat list OR list of lists
const RULE = +argOf('rule', 0);
const TURNS = argOf('turns', '300,5000').split(',').map(Number);
const THREADS = +argOf('threads', 8);
const HASHKB = +argOf('hashkb', 524288);
const PLIES = +argOf('plies', 4);
const OUT = argOf('out', '');

class Engine {
  constructor() {
    this.buf = ''; this.lines = []; this.waiter = null;
    this.p = cp.spawn(EXE, [], { cwd: path.dirname(EXE), stdio: ['pipe', 'pipe', 'ignore'], windowsHide: true });
    this.p.stdout.on('data', (c) => {
      this.buf += c.toString();
      let i;
      while ((i = this.buf.indexOf('\n')) >= 0) {
        const ln = this.buf.slice(0, i).replace(/\r$/, '');
        this.buf = this.buf.slice(i + 1);
        if (!ln) continue;
        if (this.waiter) { const w = this.waiter; this.waiter = null; w(ln); } else this.lines.push(ln);
      }
    });
    this.p.on('error', () => {});
  }
  send(s) { try { this.p.stdin.write(s + '\n'); } catch (e) {} }
  next(ms) {
    if (this.lines.length) return Promise.resolve(this.lines.shift());
    return new Promise((res) => {
      const t = setTimeout(() => { if (this.waiter) this.waiter = null; res(null); }, ms);
      this.waiter = (ln) => { clearTimeout(t); res(ln); };
    });
  }
  async ready() {
    this.send('START 15'); this.send('INFO RULE ' + RULE); this.send('INFO SHOW_DETAIL 1');
    this.send('INFO THREAD_NUM ' + THREADS); this.send('INFO HASH_SIZE ' + HASHKB);
    this.send('INFO PONDERING 0'); this.send('INFO TIME_LEFT 6000000');
    this.send('INFO TIMEOUT_MATCH 6000000'); this.send('INFO MAX_NODE 0');
    for (let i = 0; i < 300; i++) { const ln = await this.next(3000); if (ln === null || ln.trim() === 'OK') break; }
  }
  async move(ms, turns) {
    const body = ms.map((m, i) => m[0] + ',' + m[1] + ',' + (i % 2 === 0 ? 1 : 2)).join(' ');
    this.send('INFO TIMEOUT_TURN ' + turns);
    this.send('YXBOARD ' + body + ' DONE');
    this.send('YXNBEST 1');
    let nodes = 0, depth = 0;
    const t0 = Date.now();
    for (;;) {
      const ln = await this.next(turns + 60000);
      if (ln === null) return null;
      if (ln.startsWith('MESSAGE Speed ')) {
        const n = /Node(?:s)?\s+(\d+)K/.exec(ln); if (n) nodes = +n[1] * 1000;
        const d = /Depth\s+(\d+)/.exec(ln); if (d) depth = Math.max(depth, +d[1]);
        continue;
      }
      if (ln.startsWith('INFO TOTALNODES ')) { nodes = parseInt(ln.slice(16), 10) || nodes; continue; }
      const m = /^\s*(\d{1,2}),(\d{1,2})\s*$/.exec(ln);
      if (m) return { move: [+m[1], +m[2]], nodes, depth, ms: Date.now() - t0 };
    }
  }
  kill() { try { this.send('END'); } catch (e) {} setTimeout(() => { try { this.p.kill(); } catch (e) {} }, 50); }
}

(async () => {
  let opens = JSON.parse(fs.readFileSync(OPEN, 'utf8'));
  if (opens.length && typeof opens[0][0] === 'number') opens = [opens];   // flat file = one position
  const rows = [];
  for (let oi = 0; oi < opens.length; oi++) {
    const base = opens[oi];
    const row = { opening: oi + 1, stones: base.length, byTurn: {} };
    for (const turn of TURNS) {
      const e = new Engine(); await e.ready();
      const bd = new Set(base.map(p => p[0] + ',' + p[1]));
      const moves = base.slice();
      const line = [];
      for (let k = 0; k < PLIES; k++) {
        const r = await e.move(moves, turn);
        if (!r || !r.move) break;
        const key = r.move[0] + ',' + r.move[1];
        if (bd.has(key)) break;                 // engine returned a stone already on the board
        bd.add(key); moves.push(r.move);
        line.push({ move: r.move, depth: r.depth });
      }
      e.kill();
      row.byTurn[turn] = line;
    }
    // first divergence between the two budgets
    const a = row.byTurn[TURNS[0]], b = row.byTurn[TURNS[1]];
    let div = -1;
    for (let k = 0; k < Math.min(a.length, b.length); k++) {
      if (a[k].move[0] !== b[k].move[0] || a[k].move[1] !== b[k].move[1]) { div = k; break; }
    }
    row.divergeAt = div;
    rows.push(row);
    console.log(`opening #${row.opening} (${row.stones} stones) div@${div < 0 ? 'same' : 'ply' + div}  ` +
      TURNS.map(t => `${t}ms:d${(row.byTurn[t][0] || {}).depth}`).join(' '));
  }
  const diff = rows.filter(r => r.divergeAt >= 0).length;
  console.log(`\n== ${diff}/${rows.length} openings change their reply between ${TURNS.join('ms and ')}ms`);
  if (OUT) { fs.mkdirSync(path.dirname(OUT), { recursive: true }); fs.writeFileSync(OUT, JSON.stringify({ exe: EXE, turns: TURNS, plies: PLIES, rows }, null, 1)); console.log('wrote ' + OUT); }
  process.exit(0);
})();
