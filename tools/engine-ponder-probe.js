#!/usr/bin/env node
/* engine-ponder-probe.js -- what is a warm transposition table worth?
 *
 * Why: the desktop host forces INFO PONDERING 0 in live mode (the vision pipeline
 * needs the CPU), so the question is not "may we ponder" but "how much does a warm
 * TT buy". This simulates pondering without the protocol feature: it searches the
 * PARENT position (the one the opponent was facing) for the same budget, then the
 * current position. The TT survives, exactly as after a real ponder.
 *
 * Numbers are read from the per-search summary line the engine prints:
 *   MESSAGE Speed 1414K | Depth 21-40 | Eval 31 | Node 2743K | Time 1939ms
 * That line is per search (unlike INFO TOTALNODES, which is cumulative per process).
 *
 * usage:
 *   node tools/engine-ponder-probe.js --exe <path> --positions corpus-50.json \
 *        --ms 2000 --limit 8 --rule 0 --out _engine_bench/ponder.json
 */
'use strict';
const path = require('path');
const cp = require('child_process');
const fs = require('fs');

const args = process.argv.slice(2);
const argOf = (n, d) => { const i = args.indexOf('--' + n); return i >= 0 ? args[i + 1] : d; };

const EXE = path.resolve(argOf('exe', ''));
const POSFILE = argOf('positions', '');
const MS = +argOf('ms', 2000);
const LIMIT = +argOf('limit', 8);
const RULE = +argOf('rule', 0);
const THREADS = +argOf('threads', 8);
const HASHKB = +argOf('hashkb', 1572864);
const OUT = argOf('out', '');
const LONG = +argOf('long', 1.6);

if (!EXE || !POSFILE) { console.error('need --exe and --positions'); process.exit(1); }
const POS = JSON.parse(fs.readFileSync(POSFILE, 'utf8'))
  .filter((p) => p.moves.length >= 8)
  .slice(0, LIMIT);

function kNum(s) {
  if (!s) return 0;
  const m = /^([\d.]+)([KM]?)$/i.exec(s.trim());
  if (!m) return +s || 0;
  const v = parseFloat(m[1]);
  return m[2].toUpperCase() === 'M' ? v * 1e6 : m[2].toUpperCase() === 'K' ? v * 1e3 : v;
}

// One process, several searches. Returns one summary per search.
function run(searches) {
  return new Promise((resolve) => {
    const p = cp.spawn(EXE, [], { cwd: path.dirname(EXE), stdio: ['pipe', 'pipe', 'ignore'], windowsHide: true });
    let buf = '';
    const out = [];
    let idx = -1;
    let pending = null;
    let settle = false;
    const finish = () => { if (!settle) { settle = true; try { p.kill(); } catch (e) {} resolve(out); } };
    const startNext = () => {
      idx++;
      if (idx >= searches.length) return finish();
      const s = searches[idx];
      pending = { depth: 0, sel: 0, nodes: 0, evalv: null, ms: s.ms, best: null, moves: s.moves.length };
      p.stdin.write(['INFO TIMEOUT_TURN ' + s.ms, 'YXBOARD ' + s.moves.map(([x, y, c]) => `${x},${y},${c}`).join(' ') + ' DONE', 'YXNBEST 1'].join('\n') + '\n');
    };
    p.on('error', finish);
    p.stdout.on('data', (ch) => {
      buf += ch.toString();
      let i;
      while ((i = buf.indexOf('\n')) >= 0) {
        const line = buf.slice(0, i).replace(/\r$/, '');
        buf = buf.slice(i + 1);
        if (!line) continue;
        let m;
        if ((m = /MESSAGE Speed\s+\S+\s*\|\s*Depth\s+(\d+)-(\d+)\s*\|\s*Eval\s+(\S+)\s*\|\s*Node\s+(\S+)\s*\|\s*Time\s+(\d+)ms/.exec(line)) && pending) {
          pending.depth = +m[1]; pending.sel = +m[2]; pending.evalv = +m[3];
          pending.nodes = kNum(m[4]); pending.wall = +m[5];
        } else if (/^\s*\d{1,2},\d{1,2}\s*$/.test(line) && pending) {
          pending.best = line.trim();
          out.push(pending);
          pending = null;
          startNext();
        }
      }
    });
    p.stdin.write(['START 15', 'INFO RULE ' + RULE, 'INFO SHOW_DETAIL 2',
      'INFO THREAD_NUM ' + THREADS, 'INFO HASH_SIZE ' + HASHKB,
      'INFO PONDERING 0', 'INFO TIME_LEFT 6000000', 'INFO TIMEOUT_MATCH 6000000'].join('\n') + '\n');
    setTimeout(startNext, 600);
    setTimeout(finish, searches.reduce((a, s) => a + s.ms * 8 + 20000, 0));
  });
}

(async () => {
  const rows = [];
  for (const pos of POS) {
    const cur = pos.moves;
    const parent = cur.slice(0, -1);
    const cold = await run([{ moves: cur, ms: MS }]);
    const warm = await run([{ moves: parent, ms: MS }, { moves: cur, ms: MS }]);
    const long = await run([{ moves: cur, ms: Math.round(MS * LONG) }]);
    const g = (a, i) => (a[i] ? a[i] : { depth: 0, sel: 0, nodes: 0, best: null });
    const c = g(cold, 0), w = g(warm, 1), pr = g(warm, 0), l = g(long, 0);
    const r = {
      name: pos.name, stones: cur.length,
      coldDepth: c.depth, coldSel: c.sel, coldNodes: c.nodes, coldBest: c.best, coldWall: c.wall,
      ponderDepth: pr.depth, ponderNodes: pr.nodes,
      warmDepth: w.depth, warmSel: w.sel, warmNodes: w.nodes, warmBest: w.best, warmWall: w.wall,
      longDepth: l.depth, longSel: l.sel, longNodes: l.nodes, longBest: l.best,
    };
    rows.push(r);
    console.log(`${r.name.padEnd(14)} st=${String(r.stones).padStart(2)} cold d${r.coldDepth}/${r.coldSel} ${Math.round(r.coldNodes / 1000)}k  warm d${r.warmDepth}/${r.warmSel} ${Math.round(r.warmNodes / 1000)}k  cold@${LONG}x d${r.longDepth}/${r.longSel} ${Math.round(r.longNodes / 1000)}k  sameMove=${r.warmBest === r.coldBest}`);
  }
  const mean = (k) => rows.reduce((a, r) => a + r[k], 0) / rows.length;
  const m = (k) => mean(k).toFixed(2);
  console.log(`\nmean depth   cold ${m('coldDepth')}  warm ${m('warmDepth')}  cold@${LONG}x ${m('longDepth')}`);
  console.log(`mean seldepth cold ${m('coldSel')}  warm ${m('warmSel')}  cold@${LONG}x ${m('longSel')}`);
  console.log(`mean nodes   cold ${Math.round(mean('coldNodes'))}  warm ${Math.round(mean('warmNodes'))}  cold@${LONG}x ${Math.round(mean('longNodes'))}`);
  const eq = (a, b) => rows.filter((r) => r[a] && r[b] && r[a] === r[b]).length;
  console.log(`same move: warm==cold ${eq('warmBest', 'coldBest')}/${rows.length}  warm==cold@${LONG}x ${eq('warmBest', 'longBest')}/${rows.length}`);
  if (OUT) {
    fs.mkdirSync(path.dirname(OUT), { recursive: true });
    fs.writeFileSync(OUT, JSON.stringify({ exe: EXE, ms: MS, rule: RULE, threads: THREADS, long: LONG, rows }, null, 1));
    console.log('wrote ' + OUT);
  }
  process.exit(0);
})();
