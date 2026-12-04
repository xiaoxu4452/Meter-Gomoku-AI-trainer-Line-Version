#!/usr/bin/env node
/* ipc-probe.js -- what the host<->engine channel actually costs.
 *
 * The host drives the engine over an anonymous pipe with the text protocol:
 *   BOOT:  START 15 / INFO ... (rule, threads, hash, ponder, time)
 *   TURN:  YXBOARD x,y,c ... DONE + YXNBEST n     (full board replay)
 *      or  TURN x,y                                (one more stone, engine thinks itself)
 *
 * Nothing here changes the engine. It measures the three costs a "stronger link"
 * could in principle remove, so the ceiling of that idea is a number instead of a hunch:
 *
 *   1. replay   - full-board YXBOARD + YXNBEST vs an incremental TURN on the same position.
 *   2. framing  - how many lines/bytes one turn produces at SHOW_DETAIL 2 vs 3.
 *   3. throttle - what happens to depth/nodes when the *consumer* reads slowly, i.e. when
 *                 the pipe backs up and the engine blocks on write. This is the only path
 *                 by which a transport can cost strength, since the search itself is
 *                 CPU-bound and never waits on the host.
 *
 * usage:
 *   node tools/ipc-probe.js --exe rapfi-native/RapfiEngine-avx512vnni.exe --mode all --ms 2000
 *   node tools/ipc-probe.js --exe <exe> --mode throttle --lag 60 --detail 3 --ms 2000
 */
'use strict';
const path = require('path');
const cp = require('child_process');
const fs = require('fs');

const args = process.argv.slice(2);
const argOf = (n, d) => { const i = args.indexOf('--' + n); return i >= 0 ? args[i + 1] : d; };

const EXE = path.resolve(argOf('exe', ''));
const MODE = argOf('mode', 'all');          // replay | throttle | framing | all
const MS = +argOf('ms', 2000);
const THREADS = +argOf('threads', 8);
const RULE = +argOf('rule', 2);
const HASHKB = +argOf('hashkb', 1048576);
const DETAIL = +argOf('detail', 3);
const LAG = +argOf('lag', 60);
const REPS = +argOf('reps', 3);

if (!EXE) { console.error('need --exe'); process.exit(1); }

// A 30-stone middle-game position (Black to move), the same shape the app asks about.
// Override with --posfile corpus.json --posindex N to probe a real corpus position instead.
const MOVES_DEFAULT = [
  [7, 7, 1], [8, 8, 2], [6, 6, 1], [8, 6, 2], [6, 8, 1], [9, 7, 2], [7, 9, 1], [5, 7, 2],
  [9, 9, 1], [8, 10, 2], [10, 8, 1], [6, 9, 2], [9, 5, 1], [5, 9, 2], [7, 10, 1], [10, 7, 2],
].map(a => a.join(','));

const POSFILE = argOf('posfile', '');
const POSINDEX = +argOf('posindex', '0');
const MOVES = POSFILE
  ? JSON.parse(fs.readFileSync(POSFILE, 'utf8'))[POSINDEX].moves.map(a => a.join(','))
  : MOVES_DEFAULT;

const boot = () => [
  'START 15',
  'INFO RULE ' + RULE,
  'INFO SHOW_DETAIL ' + DETAIL,
  'INFO THREAD_NUM ' + THREADS,
  'INFO HASH_SIZE ' + HASHKB,
  'INFO PONDERING 0',
  'INFO TIMEOUT_MATCH 6000000',
  'INFO TIME_LEFT 6000000',
].join('\n') + '\n';

function spawnEngine() {
  const p = cp.spawn(EXE, [], { cwd: path.dirname(EXE), stdio: ['pipe', 'pipe', 'ignore'], windowsHide: true });
  p.stdout.setEncoding('utf8');
  return p;
}

/* One turn: returns timing + the engine's own account of the search. */
function turn(p, cmd, opts = {}) {
  return new Promise((resolve) => {
    const t0 = process.hrtime.bigint();
    let tFirst = null, tWrite = null;
    let depth = 0, nodes = 0, best = null, lines = 0, bytes = 0;
    let buf = '';
    const done = (why) => {
      if (finished) return; finished = true;
      p.stdout.removeListener('data', onData);
      resolve({
        why, depth, nodes, best, lines, bytes,
        tWrite: tWrite == null ? null : Number(tWrite - t0) / 1e6,
        tFirst: tFirst == null ? null : Number(tFirst - t0) / 1e6,
        tBest: Number(process.hrtime.bigint() - t0) / 1e6,
      });
    };
    let finished = false;

    const onData = (chunk) => {
      bytes += Buffer.byteLength(chunk);
      if (tFirst == null) tFirst = process.hrtime.bigint();
      buf += chunk;
      let i;
      while ((i = buf.indexOf('\n')) >= 0) {
        const ln = buf.slice(0, i).replace(/\r$/, '');
        buf = buf.slice(i + 1);
        if (!ln) continue;
        lines++;
        let m;
        if ((m = /^INFO DEPTH (\d+)/.exec(ln))) depth = Math.max(depth, +m[1]);
        else if ((m = /^INFO TOTALNODES (\d+)/.exec(ln))) nodes = Math.max(nodes, +m[1]);
        else if (/^\d+,\d+$/.test(ln.trim())) { best = ln.trim(); done('best'); }
      }
      if (opts.lagMs) {                 // simulate a consumer that is busy elsewhere
        p.stdout.pause();
        setTimeout(() => p.stdout.resume(), opts.lagMs);
      }
    };
    p.stdout.on('data', onData);

    p.stdin.write(cmd, () => { tWrite = process.hrtime.bigint(); });
    // The host kills the turn with STOP; here the engine's own TIMEOUT_TURN ends it, and a
    // bare move line closes the turn. Watchdog just in case.
    setTimeout(() => done('timeout'), MS + 4000);
  });
}

async function bootEngine() {
  const p = spawnEngine();
  p.stdin.write(boot());
  await new Promise(r => setTimeout(r, 250));   // let it apply START/INFO before the first turn
  return p;
}

const pad = (s, n) => String(s).padEnd(n);

(async () => {
  const rows = [];

  if (MODE === 'replay' || MODE === 'all') {
    for (let rep = 0; rep < REPS; rep++) {
      // Phase 1: what the host really does -- ask at the current position, then the engine
      // has already played its own answer internally, so the next turn only carries the
      // opponent's reply. Both legs are measured at the same stone count.
      let p = await bootEngine();
      const head = MOVES.slice(0, -2);
      const ask1 = await turn(p, 'YXBOARD ' + head.join(' ') + ' DONE\nINFO TIMEOUT_TURN ' + MS + '\nYXNBEST 1\n');
      const mine = ask1.best || '7,7';
      const [mx, my] = mine.split(',').map(Number);
      const occupied = new Set(head);
      occupied.add(mine);
      const neigh = [[1, 0], [-1, 0], [0, 1], [0, -1], [1, 1], [-1, -1]];
      let opp = null;
      for (const [dx, dy] of neigh) {
        const c = (mx + dx) + ',' + (my + dy);
        if (!occupied.has(c) && mx + dx > 0 && mx + dx < 15 && my + dy > 0 && my + dy < 15) { opp = c; break; }
      }
      const rTurn = await turn(p, 'INFO TIMEOUT_TURN ' + MS + '\nTURN ' + opp + '\n');
      rows.push({ kind: 'turn', ...rTurn });
      try { p.kill(); } catch (e) {}

      // Phase 2: the same position replayed from scratch with a full YXBOARD.
      const seq = head.concat([mine, opp]);
      p = await bootEngine();
      const rReplay = await turn(p, 'YXBOARD ' + seq.join(' ') + ' DONE\nINFO TIMEOUT_TURN ' + MS + '\nYXNBEST 1\n');
      rows.push({ kind: 'replay', ...rReplay });
      try { p.kill(); } catch (e) {}
    }
  }

  if (MODE === 'throttle' || MODE === 'all') {
    for (const lag of [0, LAG]) {
      for (let rep = 0; rep < REPS; rep++) {
        const p = await bootEngine();
        const full = 'YXBOARD ' + MOVES.join(' ') + ' DONE\nINFO TIMEOUT_TURN ' + MS + '\nYXNBEST 1\n';
        const r = await turn(p, full, { lagMs: lag });
        rows.push({ kind: 'throttle lag=' + lag, ...r });
        try { p.kill(); } catch (e) {}
      }
    }
  }

  const out = [];
  const byKind = {};
  for (const r of rows) (byKind[r.kind] = byKind[r.kind] || []).push(r);
  for (const [kind, rs] of Object.entries(byKind)) {
    const med = (f) => { const v = rs.map(f).filter(x => x != null).sort((a, b) => a - b); return v.length ? v[Math.floor(v.length / 2)] : null; };
    const line = {
      kind,
      turns: rs.length,
      tWriteMs: +med(r => r.tWrite).toFixed(2),
      tFirstMs: +med(r => r.tFirst).toFixed(1),
      tBestMs: +med(r => r.tBest).toFixed(0),
      depth: med(r => r.depth),
      nodes: med(r => r.nodes),
      lines: med(r => r.lines),
      bytes: med(r => r.bytes),
    };
    out.push(line);
    console.log(pad(line.kind, 16) + ' turn=' + pad(line.turns, 2) +
      ' write=' + pad(line.tWriteMs + 'ms', 7) + ' first=' + pad(line.tFirstMs + 'ms', 8) +
      ' best=' + pad(line.tBestMs + 'ms', 7) + ' depth=' + pad(line.depth, 3) +
      ' nodes=' + pad(line.nodes, 10) + ' lines=' + pad(line.lines, 6) + ' bytes=' + line.bytes);
  }

  const outFile = argOf('out', '');
  if (outFile) { fs.writeFileSync(outFile, JSON.stringify({ exe: EXE, ms: MS, threads: THREADS, rule: RULE, detail: DETAIL, rows, summary: out }, null, 1)); console.log('wrote ' + outFile); }
  process.exit(0);
})();
