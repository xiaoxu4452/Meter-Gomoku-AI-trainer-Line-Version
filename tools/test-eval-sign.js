/* test-eval-sign.js -- verify the dashboard score sign for all four (AI colour x side to move) cases.
 *
 * The engine's INFO EVAL is from the side to move. The dashboard must show it from the
 * view colour's side (AI's colour, or Black when neither side is the AI). That conversion
 * needs to know who is to move, which travels in the candidate's `side`. When `side` is
 * missing it silently falls back to "assume Black", so White's own advantage shows up
 * negative (and Black's shows up positive even on White's turn).
 *
 * usage: node tools/test-eval-sign.js <ui/src/30-engine.js> <ui/src/21-marks.js>
 */
'use strict';
const fs = require('fs');

const eng = fs.readFileSync(process.argv[2], 'utf8');
const marks = fs.readFileSync(process.argv[3], 'utf8');

function grab(src, start, end) {
  const i = src.indexOf(start);
  if (i < 0) throw new Error('marker not found: ' + start);
  const j = src.indexOf(end, i + start.length);
  return src.slice(i, j < 0 ? src.length : j);
}
// evalBlack / evalToView / evalViewColor / scoreTxt come from 30-engine.js; evalNum from 21-marks.js.
const code = [
  grab(marks, 'function evalNum(ev)', '\nfunction '),      // evalNum
  grab(marks, 'function fmtEval(ev)', '\nfunction flipEvalText'),  // fmtEval (text fallback)
  grab(eng, 'function evalBlack(c0)', 'function dashEvalSet'),  // evalBlack..viewEvalText
].join('\n');

const S = { aiB: false, aiW: false };
const G = { moves: [] };
const fn = new Function('S', 'G', 'RAPFI_EVAL_MAX', 'RAPFI_MATE', 'RAPFI_EVAL_SCALE', 'RAPFI_MATE_MAX_PLY', 'fmtMatePly', 'aiVsAi', 'curColor',
  code + '\nreturn { evalBlack, evalToView, evalViewColor, scoreTxt, viewEval, viewEvalText };');

function make() {
  return fn(S, G, 6000, 30000, 116.4, 500, (s, p) => s + 'M' + p,
    () => false, () => 1);
}

const M = make();
let bad = 0;

// A position where White is clearly winning. The engine reports EVAL from the side to move,
// so the raw number is +300 when White is to move, -300 when Black is to move.
function shown(aiBlack, aiWhite, sideToMove, rawEval) {
  S.aiB = aiBlack; S.aiW = aiWhite;
  const c = M.evalViewColor(sideToMove);
  const v = M.evalToView(String(rawEval), sideToMove, c);
  return v;
}

console.log('score shown on the dashboard (positive = the view colour is better)\n');
console.log('case                                   sideToMove  rawEval  shown   expected');
const rows = [
  ['AI=black, black to move (black winning)', true, false, 1, 300, 300],
  ['AI=black, white to move (white winning)', true, false, 2, 300, -300],
  ['AI=white, white to move (white winning)', false, true, 2, 300, 300],
  ['AI=white, black to move (black winning)', false, true, 1, 300, -300],
  ['no AI,   white to move (white winning)', false, false, 2, 300, -300],
  ['no AI,   black to move (black winning)', false, false, 1, 300, 300],
];
for (const [name, aiB, aiW, stm, raw, want] of rows) {
  const got = shown(aiB, aiW, stm, raw);
  const ok = got != null && Math.abs(got - want) < 1e-9;
  if (!ok) bad++;
  console.log(`${name.padEnd(38)} ${stm}          ${String(raw).padStart(5)}  ${String(got).padStart(6)}  ${String(want).padStart(6)}  ${ok ? 'PASS' : 'FAIL'}`);
}

// The panels print text, not numbers: check the formatter that 95-analysis / 96-live now use.
console.log('\nformatted text from viewEvalText (badge / PV list):');
const txtRows = [
  ['AI=black, black to move', true, false, 1, '300', '+300'],
  ['AI=black, white to move', true, false, 2, '300', '-300'],
  ['AI=white, white to move', false, true, 2, '300', '+300'],
  ['AI=white, black to move', false, true, 1, '300', '-300'],
  ['no AI,   white to move', false, false, 2, '300', '-300'],
  ['mate for the mover', true, false, 1, 'M14', '+M14'],
  ['mated for the mover', true, false, 1, '-M14', '-M14'],
];
for (const [name, aiB, aiW, stm, raw, want] of txtRows) {
  S.aiB = aiB; S.aiW = aiW;
  const got = M.viewEvalText(raw, stm);
  const ok = got === want;
  if (!ok) bad++;
  console.log(`${name.padEnd(38)} ${stm}          ${String(raw).padStart(5)}  ${String(got).padStart(6)}  ${String(want).padStart(6)}  ${ok ? 'PASS' : 'FAIL'}`);
}

// Side 0 is the documented fallback (Black perspective) and must not flip the sign of a
// value that carries its own sign.
S.aiB = false; S.aiW = false;
const zero = M.viewEvalText('-300', 0);
console.log(`\nside=0 fallback -> ${zero} (expect -300, Black perspective)`);
if (zero !== '-300') bad++;
console.log(bad ? `\n${bad} case(s) show the wrong sign` : '\nALL SIGNS CORRECT');
process.exit(bad ? 1 : 0);
