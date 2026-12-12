#!/usr/bin/env node
/* fixed-depth-probe.js -- exact node/eval/bestmove comparison at a fixed depth.
 *
 * Why: a fixed-time A/B cannot tell "same engine, faster" from "different search".
 * At a fixed depth the search tree is deterministic on one thread, so TOTALNODES,
 * EVAL and BESTMOVE are a fingerprint of the engine's pruning policy. Any variant
 * that reports a different node count at the same depth is a different engine, not
 * a different build of the same engine.
 *
 * usage:
 *   node tools/fixed-depth-probe.js --depth 12 --variants "a=<exe>,b=<exe>" \
 *        [--pos 0,1,2] [--hashkb 524288] [--rule 0] [--info "VCT_RECON 0"]
 */
'use strict';
const path = require('path');
const cp = require('child_process');

const args = process.argv.slice(2);
const argOf = (n, d) => { const i = args.indexOf('--' + n); return i >= 0 ? args[i + 1] : d; };
const DEPTH = +argOf('depth', 12);
const HASHKB = +argOf('hashkb', 524288);
const RULE = +argOf('rule', 0);
const EXTRA = argOf('info', '');           // semicolon-separated `INFO ...` lines sent before the search
const POSPICK = argOf('pos', '0,1,2,3,4,5').split(',').map(Number);
const VARIANTS = (argOf('variants', '') || '').split(',').map(s => s.trim()).filter(Boolean).map(s => {
  const eq = s.indexOf('=');
  return { name: s.slice(0, eq), exe: path.resolve(s.slice(eq + 1)) };
});

const POS = [
  [[7, 7], [8, 8], [8, 7], [6, 7], [9, 6]],
  [[7, 7], [7, 8], [8, 8], [6, 7], [8, 7], [6, 8], [9, 9]],
  [[7, 7], [8, 8], [8, 7], [6, 7], [9, 6], [7, 6], [6, 6], [9, 7], [5, 8]],
  [[5, 5], [9, 9], [5, 9], [9, 5], [7, 7], [6, 6], [8, 8], [4, 4], [10, 10], [3, 3], [11, 11]],
  [[7, 7], [8, 8], [9, 9], [6, 6], [10, 10], [5, 5], [8, 7], [7, 8], [9, 7]],
  [[7, 7], [7, 6], [7, 8], [6, 7], [8, 7], [6, 6], [8, 8], [5, 5], [9, 9], [6, 8]],
];

function run(one, v, pos) {
  return new Promise(resolve => {
    process.stderr.write(`[probe] spawn ${v.name} ${v.exe}\n`);
    const p = cp.spawn(v.exe, [], { cwd: path.dirname(v.exe), windowsHide: true });
    let buf = '', nodes = 0, ev = '', seldepth = 0, best = '';
    const t0 = Date.now();
    const done = (why) => { try { p.kill(); } catch (e) {} resolve({ why, nodes, ev, seldepth, best, ms: Date.now() - t0 }); };
    p.stdout.on('data', d => {
      buf += d.toString();
      let i;
      while ((i = buf.indexOf('\n')) >= 0) {
        const ln = buf.slice(0, i).trim(); buf = buf.slice(i + 1);
        if (ln.startsWith('INFO TOTALNODES ')) nodes = parseInt(ln.slice(16), 10) || nodes;
        else if (ln.startsWith('INFO EVAL ')) ev = ln.slice(10).trim() || ev;
        else if (ln.startsWith('INFO SELDEPTH ')) seldepth = parseInt(ln.slice(14), 10) || seldepth;
        // The terminal move comes back as a bare coordinate line ("10,8"), not as a YX token.
        else if (/^[0-9]+,[0-9]+$/.test(ln)) { best = ln; done('end'); }
      }
    });
    p.on('error', () => done('spawn-error'));
    setTimeout(() => done('timeout'), 120000);
    const body = pos.map((m, i) => m[0] + ',' + m[1] + ',' + (i % 2 === 0 ? 1 : 2)).join(' ');
    const cmds = [
      'START 15', 'INFO RULE ' + RULE, 'INFO SHOW_DETAIL 2', 'INFO THREAD_NUM 1',
      'INFO HASH_SIZE ' + HASHKB, 'INFO PONDERING 0',
      'INFO TIMEOUT_MATCH 6000000', 'INFO TIME_LEFT 6000000', 'INFO TIMEOUT_TURN 600000',
    ];
    if (EXTRA) EXTRA.split(';').forEach(x => cmds.push(x.trim()));
    cmds.push('INFO MAX_DEPTH ' + DEPTH, 'YXBOARD ' + body + ' DONE', 'YXNBEST 1');
    p.stdin.write(cmds.join('\n') + '\n');
  });
}

(async () => {
  const rows = [];
  for (const pi of POSPICK) {
    for (const v of VARIANTS) {
      const r = await run(null, v, POS[pi]);
      rows.push({ pos: pi, name: v.name, ...r });
      console.log(`pos${pi} ${v.name.padEnd(10)} nodes=${String(r.nodes).padStart(9)} eval=${String(r.ev).padStart(6)} seldepth=${String(r.seldepth).padStart(3)} best=${r.best} ${r.ms}ms`);
    }
  }
  console.log('\n== signature per variant (nodes/eval/best by position) ==');
  for (const v of VARIANTS) {
    const sig = POSPICK.map(pi => {
      const r = rows.find(x => x.pos === pi && x.name === v.name);
      return `${r.nodes}/${r.ev}/${r.best}`;
    });
    console.log(`  ${v.name.padEnd(10)} ${sig.join('  ')}`);
  }
  const uniq = new Set(VARIANTS.map(v => POSPICK.map(pi => {
    const r = rows.find(x => x.pos === pi && x.name === v.name);
    return `${r.nodes}|${r.ev}|${r.best}`;
  }).join(',')));
  console.log(`\n  distinct signatures: ${uniq.size} / ${VARIANTS.length}` + (uniq.size === 1 ? '  -> BIT-IDENTICAL SEARCH' : '  -> SEARCH DIFFERS'));
})();
