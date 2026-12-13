#!/usr/bin/env node
/* nps-ab.js -- speed A/B on the built-in `bench` workload.
 *
 * `bench` searches a fixed set of positions to a fixed depth and prints
 *   Total Time (ms): ..., Nodes: ..., Nodes/s: ..., Hash: ...
 * The node count and hash are a behavioural fingerprint: identical numbers mean the two
 * binaries search exactly the same tree, so any time difference is pure speed. That makes
 * bench the right gate for "same quality, less time" changes -- unlike a match, it has no
 * seat/noise component and it finishes in seconds.
 *
 * usage:
 *   node tools/nps-ab.js --a rapfi-native/RapfiEngine-avx512vnni.exe \
 *                        --b _engine_bench/build/opt/rapfi-opt.exe --reps 5
 *
 * The two binaries are run alternately (A B A B ...) so a slow drift of the machine hits
 * both equally. Printed at the end: median ms, median nodes/s and the speed ratio B/A.
 */
'use strict';
const path = require('path');
const cp = require('child_process');

const argv = process.argv.slice(2);
const argOf = (n, d) => { const i = argv.indexOf('--' + n); return i >= 0 ? (argv[i + 1] || '') : d; };

const EXE_A = path.resolve(argOf('a', 'rapfi-native/RapfiEngine-avx512vnni.exe'));
const EXE_B = path.resolve(argOf('b', ''));
const REPS = +argOf('reps', 5);
const CMD = argOf('cmd', 'bench');
if (!argOf('b', '')) { console.error('need --b <exe>'); process.exit(2); }

const median = (a) => { const s = [...a].sort((x, y) => x - y); const m = s.length >> 1; return s.length % 2 ? s[m] : (s[m - 1] + s[m]) / 2; };

function runBench(exe) {
  return new Promise((resolve) => {
    const p = cp.spawn(exe, [CMD], { cwd: path.dirname(exe), windowsHide: true });
    let out = '';
    p.stdout.on('data', c => { out += c.toString(); });
    p.stderr.on('data', c => { out += c.toString(); });
    p.on('close', () => {
      const num = (re) => { const m = out.match(re); return m ? +m[1] : null; };
      resolve({
        ms: num(/Total Time \(ms\):\s*(\d+)/),
        nodes: num(/Nodes:\s*(\d+)/),
        nps: num(/Nodes\/s:\s*(\d+)/),
        hash: (out.match(/Hash:\s*([0-9a-fA-F]+)/) || [])[1] || null,
      });
    });
    p.on('error', err => resolve({ error: String(err) }));
  });
}

(async () => {
  const rows = { a: [], b: [] };
  for (let i = 0; i < REPS; i++) {
    for (const [tag, exe] of [['a', EXE_A], ['b', EXE_B]]) {
      const r = await runBench(exe);
      rows[tag].push(r);
      console.log(`${tag} run${i + 1}: ${r.nodes} nodes  ${r.ms} ms  ${r.nps} n/s  hash ${r.hash}`);
    }
  }
  for (const tag of ['a', 'b']) {
    const ms = rows[tag].map(r => r.ms).filter(Number.isFinite);
    const nodes = new Set(rows[tag].map(r => r.nodes));
    const hashes = new Set(rows[tag].map(r => r.hash));
    console.log(`\n${tag}: median ${median(ms)} ms | distinct node counts ${[...nodes].join(',')} | hashes ${[...hashes].join(',')}`);
  }
  const a = median(rows.a.map(r => r.ms)), b = median(rows.b.map(r => r.ms));
  const ratio = a / b;
  console.log(`speed B vs A: ${ratio.toFixed(4)}x  (${((ratio - 1) * 100).toFixed(1)}%)`);
  const sameNodes = rows.a.every(r => r.nodes === rows.b[0].nodes) && rows.b.every(r => r.nodes === rows.b[0].nodes);
  const sameHash = rows.a.every(r => r.hash === rows.a[0].hash) && rows.b.every(r => r.hash === rows.a[0].hash);
  console.log(`bit-identical: ${sameNodes && sameHash ? 'YES (same nodes and same hash)' : 'NO'}`);
})();
