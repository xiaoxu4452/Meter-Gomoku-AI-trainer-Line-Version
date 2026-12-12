#!/usr/bin/env node
/* winrate-probe.js -- check the engine's EVAL/WINRATE consistency.
 *
 * Why: the UI draws a winrate gauge and also has its own eval->winrate fallback
 * (1/(1+exp(-v/200))). If the engine's reported WINRATE is not exactly that curve,
 * the same position shows two different numbers depending on which path filled it,
 * and the gauge jumps when one path replaces the other.
 *
 * For every INFO depth line we capture (eval, winrate) and print the *implied* scale
 *     scale = -eval / ln(1/wr - 1)
 * A constant scale across depths/rules means the mapping is self-consistent.
 *
 * usage: node tools/winrate-probe.js --exe <exe> [--pos 0,1,2] [--ms 3000] [--threads 1] [--rule 0]
 */
'use strict';
const path = require('path');
const cp = require('child_process');

const args = process.argv.slice(2);
const argOf = (n, d) => { const i = args.indexOf('--' + n); return i >= 0 ? args[i + 1] : d; };
const EXE = path.resolve(argOf('exe', 'rapfi-native/RapfiEngine-avx512vnni.exe'));
const MS = +argOf('ms', 3000);
const THREADS = +argOf('threads', 1);
const RULE = +argOf('rule', 0);
const POSPICK = argOf('pos', '0,1,2,3,4,5').split(',').map(Number);

const POS = [
  [[7, 7], [8, 8], [8, 7], [6, 7], [9, 6]],
  [[7, 7], [7, 8], [8, 8], [6, 7], [8, 7], [6, 8], [9, 9]],
  [[7, 7], [8, 8], [8, 7], [6, 7], [9, 6], [7, 6], [6, 6], [9, 7], [5, 8]],
  [[5, 5], [9, 9], [5, 9], [9, 5], [7, 7], [6, 6], [8, 8], [4, 4], [10, 10], [3, 3], [11, 11]],
  [[7, 7], [8, 8], [9, 9], [6, 6], [10, 10], [5, 5], [8, 7], [7, 8], [9, 7]],
  [[7, 7], [7, 6], [7, 8], [6, 7], [8, 7], [6, 6], [8, 8], [5, 5], [9, 9], [6, 8]],
];

function evalNum(s) {
  if (!s) return NaN;
  const m = /^([+-]?)M(\d+)$/.exec(s.trim());
  if (m) return (m[1] === '-' ? -1 : 1) * (30000 - (+m[2]));
  return parseFloat(s);
}

function run(pos) {
  return new Promise(resolve => {
    const p = cp.spawn(EXE, [], { cwd: path.dirname(EXE), windowsHide: true });
    const rows = [];
    let buf = '', lastWr = null, best = '', nodes = 0;
    const done = () => { try { p.kill(); } catch (e) {} resolve({ rows, best, nodes }); };
    p.stdout.on('data', d => {
      buf += d.toString();
      let i;
      while ((i = buf.indexOf('\n')) >= 0) {
        const ln = buf.slice(0, i).trim(); buf = buf.slice(i + 1);
        if (ln.startsWith('INFO EVAL ')) {
          // INFO EVAL <v> and INFO WINRATE <w> arrive as separate lines for the same round
          rows.push({ ev: ln.slice(10).trim(), wr: null, depth: null });
        } else if (ln.startsWith('INFO WINRATE ')) {
          lastWr = parseFloat(ln.slice(13)) || 0;
          // attach to the most recent eval row that has no winrate yet
          for (let k = rows.length - 1; k >= 0; k--) if (rows[k].wr === null) { rows[k].wr = lastWr; break; }
        } else if (ln.startsWith('INFO DEPTH ')) {
          const m = /^(\d+)/.exec(ln.slice(11));
          if (m) for (let k = rows.length - 1; k >= 0; k--) if (rows[k].depth === null) { rows[k].depth = +m[1]; break; }
        } else if (ln.startsWith('INFO TOTALNODES ')) {
          nodes = parseInt(ln.slice(16), 10) || nodes;
        } else if (/^[0-9]+,[0-9]+$/.test(ln)) { best = ln; done(); }
      }
    });
    p.on('error', () => done());
    setTimeout(done, MS + 30000);
    const body = pos.map((m, idx) => m[0] + ',' + m[1] + ',' + (idx % 2 === 0 ? 1 : 2)).join(' ');
    p.stdin.write(['START 15', 'INFO RULE ' + RULE, 'INFO SHOW_DETAIL 2',
      'INFO THREAD_NUM ' + THREADS, 'INFO HASH_SIZE 524288', 'INFO PONDERING 0',
      'INFO TIMEOUT_MATCH 6000000', 'INFO TIME_LEFT 6000000', 'INFO TIMEOUT_TURN ' + MS,
      'YXBOARD ' + body + ' DONE', 'YXNBEST 1'].join('\n') + '\n');
  });
}

(async () => {
  for (const pi of POSPICK) {
    const r = await run(POS[pi]);
    console.log(`\n== pos${pi} best=${r.best} nodes=${r.nodes}`);
    const seen = [];
    for (const row of r.rows) {
      if (row.wr === null) continue;
      const ev = evalNum(row.ev);
      let scale = NaN;
      if (isFinite(ev) && Math.abs(ev) < 6000 && row.wr > 0.0001 && row.wr < 0.9999) {
        scale = -ev / Math.log(1 / row.wr - 1);
      }
      seen.push({ depth: row.depth, ev: row.ev, wr: row.wr, scale: scale });
      if (row.depth !== null)
        console.log(`   d${String(row.depth).padStart(2)}  eval=${String(row.ev).padStart(7)}  wr=${row.wr.toFixed(4)}` +
          (isFinite(scale) ? `  impliedScale=${scale.toFixed(1)}` : ''));
    }
    const sc = seen.map(s => s.scale).filter(isFinite);
    if (sc.length) {
      const mn = Math.min(...sc), mx = Math.max(...sc), avg = sc.reduce((a, b) => a + b, 0) / sc.length;
      console.log(`   implied scale: min ${mn.toFixed(1)} max ${mx.toFixed(1)} mean ${avg.toFixed(1)}  (engine default 200)`);
    }
  }
})();
