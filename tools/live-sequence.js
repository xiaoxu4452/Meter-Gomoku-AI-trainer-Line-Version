#!/usr/bin/env node
/* live-sequence.js -- how fast does a continuous analysis notice a new stone?
 *
 * Compares, on the real engine process and the exact command frames the host sends:
 *   full  : STOP -> YXBOARD (newGame + replay) -> YXNBEST <topN>
 *   incr  : STOP -> YXTURN x,y <topN>          (INFO ANALYSIS 1 keeps the board put)
 * For each step it records wall time from writing the command to the first INFO line
 * and to the first complete PV0 block, plus the depth / nodes reached after T ms.
 *
 * usage: node tools/live-sequence.js --exe <rapfi.exe> [--topn 4] [--ms 500] [--rule 0]
 */
'use strict';
const cp = require('child_process');
const path = require('path');

const args = process.argv.slice(2);
const argOf = (n, d) => { const i = args.indexOf('--' + n); return i >= 0 ? args[i + 1] : d; };
const EXE = path.resolve(argOf('exe', 'rapfi-native/RapfiEngine-avx512vnni.exe'));
const CWD = path.resolve(argOf('cwd', 'rapfi-native'));
const TOPN = +argOf('topn', 4);
const MS = +argOf('ms', 500);
const RULE = +argOf('rule', 0);
const THREADS = +argOf('threads', 8);
const REPEAT = +argOf('repeat', 1);

// A real freestyle game (ship self-play), first 22 plies: [x,y] from the trace.
const GAME = [
  [6,9],[6,7],[5,7],[7,9],[5,8],[7,8],[7,10],[4,7],[5,6],[5,9],
  [7,5],[6,6],[8,8],[9,6],[8,7],[9,8],[9,7],[8,6],[10,6],[10,7],
  [11,5],[12,4],[10,4],[11,8],
];

class Eng {
  constructor(exe) {
    this.p = cp.spawn(exe, [], { cwd: CWD, stdio: ['pipe', 'pipe', 'ignore'], windowsHide: true });
    this.buf = '';
    this.lines = [];
    this.waiters = [];
    this.p.stdout.on('data', (c) => {
      this.buf += c.toString();
      let i;
      while ((i = this.buf.indexOf('\n')) >= 0) {
        const ln = this.buf.slice(0, i).trim(); this.buf = this.buf.slice(i + 1);
        if (ln) { this.t = Date.now(); this.onLine(ln); }
      }
    });
  }
  onLine(ln) {
    this.lines.push(ln);
    for (const w of this.waiters.slice()) {
      if (w.pred(ln)) { this.waiters.splice(this.waiters.indexOf(w), 1); w.res(ln); }
    }
  }
  send(s) { this.p.stdin.write(s); }
  waitFor(pred, ms, what) {
    return new Promise((res) => {
      const w = { pred, res: (ln) => { clearTimeout(tm); res(ln); } };
      const tm = setTimeout(() => {
        const k = this.waiters.indexOf(w); if (k >= 0) this.waiters.splice(k, 1);
        res(null);
      }, ms);
      this.waiters.push(w);
    });
  }
  async stop() {
    this.send('STOP\n');
    const got = await this.waitFor((l) => /^\d+,\d+$/.test(l) || l === 'SWAP', 2000);
    return got;
  }
  kill() { try { this.send('END\n'); } catch (e) {} try { this.p.kill(); } catch (e) {} }
}

function boardCmd(stones) {
  let s = 'YXBOARD';
  for (const [x, y, c] of stones) s += ` ${x},${y},${c}`;
  return s + ' DONE\n';
}
function stonesOf(moves) {
  // moves: [[x,y]...] alternating black first (1), white (2)
  return moves.map((m, i) => [m[0], m[1], (i % 2 === 0) ? 1 : 2]);
}
const INFO_SETUP = (threads) =>
  `INFO THREAD_NUM ${threads}\nINFO HASH_SIZE 524288\n`;

async function run(mode) {
  const e = new Eng(EXE);
  e.send('START 15\n');
  const ok = await e.waitFor((l) => l === 'OK', 8000);
  if (!ok) throw new Error('engine did not answer START');
  e.send(`INFO RULE ${RULE}\nINFO SHOW_DETAIL 2\nINFO CAUTION_FACTOR 3\nINFO PONDERING 0\n` +
         `INFO SWAPABLE 0\nINFO TIMEOUT_TURN 3600000\nINFO TIMEOUT_MATCH 6000000\nINFO TIME_LEFT 6000000\n` +
         `INFO MAX_NODE 0\n` + (mode === 'incr' ? 'INFO ANALYSIS 1\n' : '') + INFO_SETUP(THREADS));
  // wait a beat so setup INFO lines are consumed before the first ask
  await new Promise(r => setTimeout(r, 120));

  const rows = [];
  const startPly = 9;
  const stones = stonesOf(GAME.slice(0, startPly));
  let firstAsk = true, prevBest = null;
  for (let ply = startPly + 1; ply <= GAME.length; ply++) {
    const st = stonesOf(GAME.slice(0, ply));
    const t0 = Date.now();
    let cmd;
    if (mode === 'full' || firstAsk) {
      cmd = `INFO RULE ${RULE}\nINFO CAUTION_FACTOR 3\nINFO MAX_NODE 0\nINFO TIMEOUT_TURN 3600000\n` +
            `INFO TIMEOUT_MATCH 6000000\nINFO TIME_LEFT 6000000\n` +
            boardCmd(st) + `YXNBEST ${TOPN}\n`;
      firstAsk = false;
    } else {
      const last = GAME[ply - 1];
      cmd = `YXTURN ${last[0]},${last[1]} ${TOPN}\n`;
    }
    // count from right before write
    let tInfo = null, tPV0 = null, seenPV0 = false, depth = 0, nodes = 0;
    const onL = (ln) => {
      if (ln.startsWith('INFO ')) {
        if (tInfo == null) tInfo = Date.now() - t0;
        if (ln.startsWith('INFO PV 0')) seenPV0 = true;
        if (ln.startsWith('INFO PV DONE') && seenPV0 && tPV0 == null) tPV0 = Date.now() - t0;
        const m = ln.match(/^INFO DEPTH (\d+)/); if (m) depth = Math.max(depth, +m[1]);
        const n = ln.match(/^INFO TOTALNODES (\d+)/); if (n) nodes = Math.max(nodes, +n[1]);
      }
    };
    const origOn = e.onLine.bind(e);
    e.onLine = (ln) => { onL(ln); origOn(ln); };
    depth = 0; nodes = 0;
    e.send(cmd);
    await new Promise(r => setTimeout(r, MS));
    const term = await e.stop();
    e.onLine = origOn;
    rows.push({ ply, tInfo, tPV0, depth, nodes, term: term || '' });
  }
  e.kill();
  return rows;
}

(async () => {
  const out = {};
  for (let rep = 0; rep < REPEAT; rep++) {
    for (const mode of ['full', 'incr']) {
      const rows = await run(mode);
      out[mode] = out[mode] || [];
      out[mode].push(rows);
    }
  }
  const agg = (arr, k) => {
    const v = arr.map(r => r[k]).filter(x => x != null);
    return v.length ? (v.reduce((a, b) => a + b, 0) / v.length).toFixed(1) : '-';
  };
  for (const mode of ['full', 'incr']) {
    const rows = out[mode].flat();
    const depths = rows.map(r => r.depth), nds = rows.map(r => r.nodes);
    const avg = a => (a.reduce((x, y) => x + y, 0) / a.length).toFixed(1);
    console.log(`${mode.padEnd(4)} n=${rows.length}  firstINFO ${agg(rows, 'tInfo')} ms  firstPV0 ${agg(rows, 'tPV0')} ms  ` +
                `depth@${MS}ms ${avg(depths)}  nodes@${MS}ms ${(avg(nds) / 1000).toFixed(0)}k  ` +
                `perPly depth [${depths.join(',')}]`);
  }
  require('fs').writeFileSync(path.join(__dirname, '..', '_engine_bench', 'live-sequence.json'), JSON.stringify(out, null, 1));
})().catch((e) => { console.error('ERR', e.message); process.exit(1); });
