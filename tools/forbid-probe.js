#!/usr/bin/env node
/* forbid-probe.js -- dump the forbidden-point set of many Renju positions.
 *
 * Why: the forbidden check is the piece of Renju-specific code that costs the most and the
 * piece most likely to be broken by a "make it lazy / incremental" change. Root-move equality
 * at fixed depth is too coarse a gate for that -- a wrong forbidden set can still produce the
 * same best move for a while -- so this records the exact answer (the full YXSHOWFORBID list)
 * for every position, and two builds are compared position by position.
 *
 * usage:
 *   node tools/forbid-probe.js --exe <engine> --positions <file.json> --out <out.json> [--threads 1]
 *
 * The positions file is the same format engine-accuracy.js uses: {positions: [{name, moves}]}
 * where moves are [x, y, color] triples. A position whose side to move is not black is still
 * queried (the protocol answers for black regardless), so mixed corpora are fine.
 */
'use strict';
const path = require('path');
const cp = require('child_process');
const fs = require('fs');

const argv = process.argv.slice(2);
const argOf = (n, d) => {
  const i = argv.indexOf('--' + n);
  return i >= 0 ? (argv[i + 1] || '') : d;
};

const EXE = path.resolve(argOf('exe', 'rapfi-native/RapfiEngine-avx512vnni.exe'));
const POS = path.resolve(argOf('positions', '_engine_bench/renju-forbid-corpus.json'));
const OUT = path.resolve(argOf('out', '_engine_bench/forbid-out.json'));
const RULE = +argOf('rule', 2);

const data = JSON.parse(fs.readFileSync(POS, 'utf8'));
const positions = data.positions || data;

class Engine {
  constructor() {
    this.p = cp.spawn(EXE, [], {
      cwd: path.dirname(EXE),
      stdio: ['pipe', 'pipe', 'inherit'],
      windowsHide: true,
    });
    this.buf = '';
    this.lines = [];
    this.p.stdout.on('data', (c) => {
      this.buf += c.toString();
      let i;
      while ((i = this.buf.indexOf('\n')) >= 0) {
        const l = this.buf.slice(0, i).trim();
        this.buf = this.buf.slice(i + 1);
        if (l) this.lines.push(l);
      }
    });
  }
  send(s) { this.p.stdin.write(s + '\n'); }
  async waitFor(pred, tmo) {
    const t0 = Date.now();
    for (;;) {
      while (this.lines.length) {
        const l = this.lines.shift();
        if (pred(l)) return l;
      }
      if (Date.now() - t0 > tmo) return null;
      await new Promise((r) => setTimeout(r, 10));
    }
  }
  async start() {
    this.send('START 15');
    this.send('INFO RULE ' + RULE);
    this.send('INFO THREAD_NUM 1');
    this.send('INFO HASH_SIZE 65536');
    await this.waitFor((l) => l.trim() === 'OK', 15000);
  }
  async forbid(stones) {
    const board = stones.map(([x, y, c]) => `${x},${y},${c}`).join(' ');
    this.send(`YXBOARD ${board} DONE`);
    this.send('YXSHOWFORBID');
    const line = await this.waitFor((l) => l.startsWith('FORBID'), 10000);
    const body = line ? line.slice(6).trim() : 'TIMEOUT';
    return body
      .split(/\s+/)
      .filter((t) => /^\d+,\d+$/.test(t))
      .map((t) => t.split(',').map(Number))
      .sort((a, b) => a[1] - b[1] || a[0] - b[0]);
  }
}

(async () => {
  const e = new Engine();
  await e.start();
  const results = [];
  for (const p of positions) {
    const pts = await e.forbid(p.moves);
    results.push({ name: p.name, count: pts.length, points: pts });
  }
  e.send('END');
  setTimeout(() => { try { e.p.kill(); } catch (_) {} }, 150);

  fs.writeFileSync(
    OUT,
    JSON.stringify({ exe: EXE, rule: RULE, positions: results }, null, 1)
  );
  const total = results.reduce((s, r) => s + r.count, 0);
  console.log(`wrote ${OUT}: ${results.length} positions, ${total} forbidden points total`);
  const dist = {};
  for (const r of results) dist[r.count] = (dist[r.count] || 0) + 1;
  console.log('points per position:', JSON.stringify(dist));
  process.exit(0);
})();
