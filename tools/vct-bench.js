#!/usr/bin/env node
/* vct-bench.js -- YXVCT reconnaissance over a position corpus: solved count, time, depth.
 * usage: node tools/vct-bench.js --exe <exe> --corpus _engine_bench/corpus-50.json [--depth 12] [--nodes 2000000] [--rule 0]
 */
'use strict';
const cp = require('child_process');
const path = require('path');
const fs = require('fs');
const args = process.argv.slice(2);
const argOf = (n, d) => { const i = args.indexOf('--' + n); return i >= 0 ? args[i + 1] : d; };
const EXE = path.resolve(argOf('exe', ''));
const CORPUS = argOf('corpus', '_engine_bench/corpus-50.json');
const DEPTH = +argOf('depth', 12);
const NODES = +argOf('nodes', 2000000);
const RULE = +argOf('rule', 0);
const CWD = path.resolve(argOf('cwd', 'rapfi-native'));

const pos = JSON.parse(fs.readFileSync(CORPUS, 'utf8'));
const p = cp.spawn(EXE, [], { cwd: CWD, stdio: ['pipe', 'pipe', 'ignore'], windowsHide: true });
let buf = '';
const lines = [];
let waiter = null;
p.stdout.on('data', (c) => {
  buf += c.toString();
  let i;
  while ((i = buf.indexOf('\n')) >= 0) {
    const ln = buf.slice(0, i).trim(); buf = buf.slice(i + 1);
    if (!ln) continue;
    lines.push(ln);
    if (waiter && waiter.pred(ln)) { const w = waiter; waiter = null; w.res(ln); }
  }
});
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const waitVct = (ms) => new Promise((res) => {
  waiter = { pred: (l) => /^YXVCT(LINE|NONE)/.test(l), res };
  setTimeout(() => { if (waiter) { const w = waiter; waiter = null; w.res(null); } }, ms);
});
(async () => {
  const rows = [];
  p.stdin.write(`START 15\nINFO RULE ${RULE}\nINFO SHOW_DETAIL 2\nINFO CAUTION_FACTOR 3\nINFO VCT_RECON_NODES ${NODES}\n`);
  await sleep(400);
  for (const item of pos) {
    let s = 'YXBOARD';
    for (const m of item.moves) s += ` ${m[0]},${m[1]},${m[2]}`;
    s += ' DONE\n';
    const t0 = Date.now();
    const w = waitVct(60000);
    p.stdin.write(s + `INFO VCT_RECON_NODES ${NODES}\nYXVCT ${DEPTH}\n`);
    const ln = await w;
    const ms = Date.now() - t0;
    let win = false, depth = 0, len = 0, aborted = false;
    if (ln && ln.startsWith('YXVCTLINE')) {
      win = true;
      const parts = ln.split(/\s+/);
      depth = +parts[1]; len = parts.length - 2;
    } else if (ln && ln.startsWith('YXVCTNONE')) {
      const parts = ln.split(/\s+/);
      depth = +parts[1]; aborted = parts[2] === '1';
    } else { aborted = true; }
    rows.push({ name: item.name, win, depth, len, aborted, ms });
    await sleep(30);
  }
  p.kill();
  const wins = rows.filter((r) => r.win);
  const total = rows.reduce((a, r) => a + r.ms, 0);
  console.log(JSON.stringify({
    exe: path.basename(EXE), corpus: path.basename(CORPUS), n: rows.length,
    solved: wins.length, aborted: rows.filter((r) => r.aborted).length,
    totalMs: total, avgMs: Math.round(total / rows.length),
    maxDepth: wins.length ? Math.max(...wins.map((r) => r.depth)) : 0,
    wins: wins.map((r) => `${r.name}:d${r.depth}/p${r.len}/${r.ms}ms`),
  }));
  if (argOf('out', '')) fs.writeFileSync(argOf('out', ''), JSON.stringify(rows, null, 1));
})().catch((e) => { console.error('ERR', e.message); process.exit(1); });
