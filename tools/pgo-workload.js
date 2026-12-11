#!/usr/bin/env node
/* pgo-workload.js -- drive one engine process over real positions, then let it exit cleanly.
 *
 * Why: LLVM instrumentation writes the .profraw at exit. A harness that kills the
 * process (TerminateProcess) produces 0-byte profiles, which silently merge into
 * an empty .profdata. This driver replays positions from a corpus, searches each
 * at the product clock, sends END and waits for the process to leave on its own.
 *
 * usage: node tools/pgo-workload.js --exe <gen.exe> --positions corpus-50.json --ms 300 --rule 2
 */
'use strict';
const path = require('path');
const cp = require('child_process');
const fs = require('fs');

const args = process.argv.slice(2);
const argOf = (n, d) => { const i = args.indexOf('--' + n); return i >= 0 ? args[i + 1] : d; };
const EXE = path.resolve(argOf('exe', ''));
const POS = JSON.parse(fs.readFileSync(argOf('positions', ''), 'utf8'));
const MS = +argOf('ms', 300);
const RULE = +argOf('rule', 2);
const THREADS = +argOf('threads', 8);
const HASHKB = +argOf('hashkb', 524288);
const LIMIT = +argOf('limit', POS.length);

const p = cp.spawn(EXE, [], { cwd: path.dirname(EXE), stdio: ['pipe', 'pipe', 'inherit'], windowsHide: true });
let buf = '', waiter = null, lines = [];
p.stdout.on('data', (c) => {
  buf += c.toString();
  let i;
  while ((i = buf.indexOf('\n')) >= 0) {
    const ln = buf.slice(0, i).replace(/\r$/, '');
    buf = buf.slice(i + 1);
    if (!ln) continue;
    if (waiter) { const w = waiter; waiter = null; w(ln); } else lines.push(ln);
  }
});
const next = (ms) => lines.length ? Promise.resolve(lines.shift())
  : new Promise((res) => { const t = setTimeout(() => { waiter = null; res(null); }, ms); waiter = (l) => { clearTimeout(t); res(l); }; });
const send = (s) => { try { p.stdin.write(s + '\n'); } catch (e) {} };

(async () => {
  send('START 15'); send('INFO RULE ' + RULE); send('INFO SHOW_DETAIL 1');
  send('INFO THREAD_NUM ' + THREADS); send('INFO HASH_SIZE ' + HASHKB);
  send('INFO PONDERING 0'); send('INFO TIME_LEFT 6000000'); send('INFO TIMEOUT_MATCH 6000000');
  send('INFO TIMEOUT_TURN ' + MS);
  for (let i = 0; i < 300; i++) { const ln = await next(2000); if (ln === null || ln.trim() === 'OK') break; }

  for (const pos of POS.slice(0, LIMIT)) {
    const mv = pos.moves || pos.stones || pos;
    // corpus moves are [x, y, color]; the colour is authoritative (order alone
    // is not enough once a game is replayed from a snapshot).
    const body = mv.map((m) => m[0] + ',' + m[1] + ',' + (m[2] || 1)).join(' ');
    send('YXBOARD ' + body + ' DONE');
    send('YXNBEST 1');
    for (;;) { const ln = await next(MS + 30000); if (ln === null || /^\s*\d{1,2},\d{1,2}\s*$/.test(ln)) break; }
  }
  send('END');
  p.stdin.end();
  const code = await new Promise((res) => {
    const t = setTimeout(() => { try { p.kill(); } catch (e) {} res('timeout'); }, 15000);
    p.on('exit', (c) => { clearTimeout(t); res(c); });
  });
  console.log('engine exit:', code, 'searched', Math.min(LIMIT, POS.length), 'positions');
})();
