#!/usr/bin/env node
/* engine-accuracy.js -- per-root-move winrate probe (YXSEARCHDEFEND).
 *
 * Why: "accuracy" here means agreement with a much deeper search, so the unit of
 * data is every root move's winrate, not just the best move. YXSEARCHDEFEND makes
 * the engine emit one INFO PV block per legal root move, each with WINRATE.
 *
 * Rounds: every iteration re-emits PV 0..k-1, so a new PV 0 means a new round.
 * The deepest round with the most contiguous points is kept; a partially printed
 * final round is archived too, and the analyser picks the best one.
 *
 * usage:
 *   node tools/engine-accuracy.js --exe <path> --positions pos.json --ms 12000 \
 *        --threads 8 --rule 2 --out oracle.json
 */
'use strict';
const path = require('path');
const cp = require('child_process');
const fs = require('fs');

const args = process.argv.slice(2);
const argOf = (n, d) => { const i = args.indexOf('--' + n); return i >= 0 ? args[i + 1] : d; };

const EXE = path.resolve(argOf('exe', ''));
const POSFILE = argOf('positions', '');
const MS = +argOf('ms', 12000);
const THREADS = +argOf('threads', 8);
const HASHKB = +argOf('hashkb', 1048576);
const RULE = +argOf('rule', 2);
const OUT = argOf('out', '');
const MAXDEPTH = +argOf('maxdepth', 0);  // >0: deterministic fixed-depth probe (1 thread)
const NODES = +argOf('nodes', 0);        // >0: deterministic fixed-node probe (1 thread)
const VCT = argOf('vct', '');            // non-empty: enable INFO VCT_RECON at the root
const INFO = argOf('info', '');          // extra protocol lines, "a|b|c" -> one INFO line each
const VCTDEPTH = +argOf('vctdepth', 10);
const VCTNODES = +argOf('vctnodes', 2000000);
const NBEST = +argOf('nbest', 0);        // >0: YXNBEST N instead of the YXSEARCHDEFEND full scan

if (!EXE || !POSFILE) { console.error('need --exe and --positions'); process.exit(1); }
const POS = JSON.parse(fs.readFileSync(POSFILE, 'utf8'));

function probe(pos) {
  return new Promise((resolve) => {
    const p = cp.spawn(EXE, [], { cwd: path.dirname(EXE), stdio: ['pipe', 'pipe', 'ignore'], windowsHide: true });
    let buf = '', rounds = [], cur = null, best = null, depth = 0, totalNodes = 0;
    let done = false;
    const t0 = Date.now();
    const finish = () => {
      if (done) return; done = true;
      if (cur && cur.size) rounds.push(cur);
      try { p.kill(); } catch (e) {}
      // Deepest COMPLETE round: the last round whose size equals the maximum size.
      // (Picking the first max-size round would return the shallowest iteration instead.)
      const maxSize = rounds.reduce((m, r) => Math.max(m, r.size), 0);
      let bestRound = null;
      for (const r of rounds) if (r.size === maxSize) bestRound = r;
      const points = [];
      if (bestRound) for (const [idx, v] of bestRound) points.push({ idx, ...v });
      resolve({ name: pos.name, stones: pos.moves.length, best, depth, points, nodes: totalNodes, wall: Date.now() - t0 });
    };
    p.on('error', finish);
    p.on('exit', () => setTimeout(finish, 30));
    p.stdout.on('data', (ch) => {
      buf += ch.toString();
      let i;
      while ((i = buf.indexOf('\n')) >= 0) {
        const ln = buf.slice(0, i).replace(/\r$/, '');
        buf = buf.slice(i + 1);
        if (!ln) continue;
        let m;
        if ((m = /^INFO PV (\d+)$/.exec(ln))) {
          const idx = +m[1];
          if (idx === 0) { if (cur && cur.size) rounds.push(cur); cur = new Map(); }
          if (!cur) cur = new Map();
          cur.set(idx, cur.get(idx) || {});
        } else if ((m = /^INFO WINRATE ([\d.eE+-]+)$/.exec(ln))) {
          if (cur) { const k = cur.size ? Math.max(...cur.keys()) : 0; if (cur.has(k)) cur.get(k).wr = +m[1]; }
        } else if ((m = /^INFO EVAL (.+)$/.exec(ln))) {
          if (cur) { const k = cur.size ? Math.max(...cur.keys()) : 0; if (cur.has(k)) cur.get(k).ev = m[1].trim(); }
        } else if ((m = /^INFO BESTLINE (\d+,\d+)/.exec(ln))) {
          if (cur) { const k = cur.size ? Math.max(...cur.keys()) : 0; if (cur.has(k)) cur.get(k).move = m[1]; }
        } else if ((m = /^INFO DEPTH (\d+)/.exec(ln))) {
          depth = Math.max(depth, +m[1]);
        } else if ((m = /^INFO TOTALNODES (\d+)/.exec(ln))) {
          // Node count is what matters for node-efficiency work: at a fixed depth it is
          // deterministic single-threaded, so a 5 % saving shows up as a 5 % smaller number.
          totalNodes = Math.max(totalNodes, +m[1]);
        } else if (/^\d+,\d+$/.test(ln.trim())) {
          best = ln.trim(); finish();
        }
      }
    });
    const body = pos.moves.map(([x, y, c]) => `${x},${y},${c}`).join(' ');
    p.stdin.write([
      'START 15', 'INFO RULE ' + RULE, 'INFO SHOW_DETAIL 2',
      'INFO THREAD_NUM ' + THREADS, 'INFO HASH_SIZE ' + HASHKB,
      'INFO PONDERING 0', 'INFO TIME_LEFT 6000000', 'INFO TIMEOUT_MATCH 6000000',
      'INFO TIMEOUT_TURN ' + MS,
      ...(MAXDEPTH > 0 ? ['INFO MAX_DEPTH ' + MAXDEPTH] : []),
      ...(NODES > 0 ? ['INFO MAX_NODE ' + NODES] : []),
      ...(VCT ? ['INFO VCT_RECON ' + VCT, 'INFO VCT_RECON_DEPTH ' + VCTDEPTH, 'INFO VCT_RECON_NODES ' + VCTNODES] : []),
      ...(INFO ? INFO.split('|').map(t => 'INFO ' + t) : []),
      'YXBOARD ' + body + ' DONE',
      (NBEST > 0 ? 'YXNBEST ' + NBEST : 'YXSEARCHDEFEND'),
    ].join('\n') + '\n');
    setTimeout(finish, (MAXDEPTH > 0 || NODES > 0 ? MS : MS + 30000));
  });
}

(async () => {
  const out = [];
  for (const pos of POS) {
    const r = await probe(pos);
    out.push(r);
    console.log(`${pos.name.padEnd(12)} stones=${String(pos.moves.length).padStart(2)} depth=${String(r.depth).padStart(2)} points=${String(r.points.length).padStart(3)} best=${r.best} wall=${r.wall}ms`);
  }
  if (OUT) {
    fs.mkdirSync(path.dirname(OUT), { recursive: true });
    fs.writeFileSync(OUT, JSON.stringify({ exe: EXE, ms: MS, maxdepth: MAXDEPTH, nodes: NODES, threads: THREADS, hashKB: HASHKB, rule: RULE, positions: out }, null, 1));
    console.log('wrote ' + OUT);
  }
  process.exit(0);
})();
