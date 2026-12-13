#!/usr/bin/env node
/* pos-probe.js -- ask one engine about one explicit position.
 *
 * Why this exists: the match and probe tools all consume opening files or corpora, but a
 * rule question ("is this point forbidden?", "does the engine claim a win here?") is about
 * a single hand-built board. This takes the board as text, so a claim can be checked in one
 * command instead of by editing a corpus.
 *
 * usage:
 *   node tools/pos-probe.js --exe rapfi-native/RapfiEngine-avx512vnni.exe --rule 2 \
 *     --board "7,4,1 7,5,1 7,6,1 3,7,1 4,7,1 5,7,1 6,7,1" --side 1 --ms 300
 *   node tools/pos-probe.js ... --forbid               # list black's forbidden points
 *   node tools/pos-probe.js ... --searchdefend         # one eval per legal root move
 *   node tools/pos-probe.js ... --info "TUNE lmr 120"   # extra INFO lines before the search
 *
 *   --board   "x,y,color" triples, color 1 = black, 2 = white, in protocol coordinates.
 *   --side    side to move (1|2); defaults to the colour with fewer stones.
 *   --ms      thinking budget per move, default 300.
 *   --forbid  send YXSHOWFORBID and print the raw reply; no search is started.
 *   --info    extra INFO lines, "a|b" for several (the INFO prefix is added for you).
 */
'use strict';
const path = require('path');
const cp = require('child_process');

const argv = process.argv.slice(2);
const argOf = (name, fallback) => {
  const i = argv.indexOf('--' + name);
  return i >= 0 && i + 1 < argv.length ? argv[i + 1] : fallback;
};
const has = name => argv.includes('--' + name);

const EXE = path.resolve(argOf('exe', 'rapfi-native/RapfiEngine-avx512vnni.exe'));
const RULE = +argOf('rule', 0);
const MS = +argOf('ms', 300);
const THREADS = +argOf('threads', 1);
const HASH_KB = +argOf('hashkb', 524288);
const NBEST = +argOf('nbest', 1);
const BOARD = String(argOf('board', '')).trim();
const EXTRA_INFO = String(argOf('info', ''));

if (!BOARD) {
  console.error('need --board "x,y,color ..."');
  process.exit(2);
}

const stones = BOARD.split(/\s+/).map(entry => entry.split(',').map(Number));
if (stones.some(entry => entry.length !== 3 || entry.some(Number.isNaN))) {
  console.error('bad --board: expected "x,y,color" triples');
  process.exit(2);
}
const blackCount = stones.filter(entry => entry[2] === 1).length;
const whiteCount = stones.length - blackCount;
const SIDE = +argOf('side', blackCount <= whiteCount ? 1 : 2);

const engine = cp.spawn(EXE, [], {
  cwd: path.dirname(EXE),
  stdio: ['pipe', 'pipe', 'inherit'],
  windowsHide: true,
});

// Engine stdout, split into complete lines, with a waiter for the next one.
const inbox = [];
let waiter = null;
let partial = '';
engine.stdout.on('data', chunk => {
  partial += chunk.toString();
  let newline;
  while ((newline = partial.indexOf('\n')) >= 0) {
    const line = partial.slice(0, newline).trim();
    partial = partial.slice(newline + 1);
    if (!line) continue;
    if (waiter) {
      const resolve = waiter;
      waiter = null;
      resolve(line);
    } else {
      inbox.push(line);
    }
  }
});
engine.on('error', err => {
  console.error('cannot start ' + EXE + ': ' + err.message);
  process.exit(1);
});
const send = line => engine.stdin.write(line + '\n');

/** Next line, or null if the engine stays silent for `timeoutMs`. */
function nextLine(timeoutMs) {
  if (inbox.length) return Promise.resolve(inbox.shift());
  return new Promise(resolve => {
    const timer = setTimeout(() => {
      waiter = null;
      resolve(null);
    }, timeoutMs);
    waiter = line => {
      clearTimeout(timer);
      resolve(line);
    };
  });
}

async function collectUntil(isDone, timeoutMs) {
  const lines = [];
  const deadline = Date.now() + timeoutMs;
  for (;;) {
    const remaining = deadline - Date.now();
    if (remaining <= 0) return { lines, timedOut: true };
    const line = await nextLine(remaining);
    if (line === null) return { lines, timedOut: true };
    lines.push(line);
    if (isDone(line)) return { lines, timedOut: false };
  }
}

(async () => {
  send('START 15');
  send('INFO RULE ' + RULE);
  send('INFO THREAD_NUM ' + THREADS);
  send('INFO HASH_SIZE ' + HASH_KB);
  send('INFO TIMEOUT_TURN ' + MS);
  send('INFO SHOW_DETAIL 1');
  for (const extra of EXTRA_INFO.split('|'))
    if (extra.trim()) send('INFO ' + extra.trim());

  const ready = await collectUntil(line => line === 'OK' || /^ERROR/.test(line), 15000);
  if (!ready.lines.includes('OK')) {
    console.error('engine did not become ready: ' + (ready.lines.join(' | ') || '(silent)'));
    process.exit(1);
  }

  send('YXBOARD ' + stones.map(([x, y, color]) => x + ',' + y + ',' + color).join(' ') + ' DONE');

  if (has('forbid')) {
    send('YXSHOWFORBID');
    const reply = await collectUntil(line => line.startsWith('FORBID'), 10000);
    console.log(reply.lines.join('\n') || '(no reply)');
  } else {
    // YXSEARCHDEFEND takes no argument; it searches every legal root move and prints one
    // block per move. Both commands end with a bare "x,y" best-move line.
    send(has('searchdefend') ? 'YXSEARCHDEFEND' : 'YXNBEST ' + NBEST);
    const t0 = Date.now();
    const reply = await collectUntil(line => /^\d{1,2},\d{1,2}$/.test(line) || /^ERROR/.test(line),
                                     Math.max(2000, MS + 5000));
    console.log(`# rule ${RULE} side ${SIDE} budget ${MS}ms  (${Date.now() - t0} ms wall)`);
    for (const line of reply.lines) console.log(line);
    if (reply.timedOut) console.log('# timed out');
  }

  send('END');
  setTimeout(() => {
    try {
      engine.kill();
    } catch (e) {
      // already gone
    }
    process.exit(0);
  }, 100);
})();
