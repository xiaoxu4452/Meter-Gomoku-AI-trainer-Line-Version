/* test-eval-scale.js -- exercise the shipped eval-scale / display-gate code in isolation.
 *
 * The UI modules cannot be required directly (they touch the DOM at load time), so the
 * two blocks under test are extracted verbatim from 30-engine.js and evaluated with
 * minimal stubs. This keeps the test honest: it runs the file that gets packed.
 */
'use strict';
const fs = require('fs');

const src = fs.readFileSync(process.argv[2] || 'Source/desktop-connect/ui/src/30-engine.js', 'utf8');
function block(startMarker, endMarker) {
  const i = src.indexOf(startMarker);
  if (i < 0) throw new Error('marker not found: ' + startMarker);
  const j = src.indexOf(endMarker, i);
  if (j < 0) throw new Error('end marker not found after ' + startMarker);
  return src.slice(i, j);
}
const scaleBlock = block('// ---------------------------------------------------------------- eval scale',
                         '\nfunction evalViewColor');
const gateBlock = block('// Display dead band for the eval readout.', '\nfunction dashEvalSet');

const store = {};
const sandbox = {
  RAPFI_EVAL_MAX: 6000,
  localStorage: { getItem: k => (k in store ? store[k] : null), setItem: (k, v) => { store[k] = String(v); } },
  G: { lastStat: null },
};
const fn = new Function('RAPFI_EVAL_MAX', 'localStorage', 'G',
  scaleBlock + '\n' + gateBlock +
  '\nreturn { scoreWin, evalScaleLearn, evalScaleSet, evalDisplayGate, getScale: () => RAPFI_EVAL_SCALE };');
const M = fn(sandbox.RAPFI_EVAL_MAX, sandbox.localStorage, sandbox.G);

let fails = 0;
const near = (a, b, eps, label) => {
  const ok = Math.abs(a - b) <= eps;
  console.log(`${ok ? 'PASS' : 'FAIL'}  ${label}: got ${a.toFixed(4)} want ${b.toFixed(4)} (+-${eps})`);
  if (!ok) fails++;
};

console.log('== default scale ==');
near(M.getScale(), 116.4, 0.01, 'default factor');

console.log('\n== winrate from eval, factor 116.4 (engine measured) ==');
// engine: eval -310 -> wr 0.0651 ; -594 -> 0.0060 ; -45 -> 0.4045
near(M.scoreWin(-310), 0.0651, 0.002, 'eval -310');
near(M.scoreWin(-594), 0.0060, 0.002, 'eval -594');
near(M.scoreWin(-45), 0.4045, 0.005, 'eval -45');
near(M.scoreWin(0), 0.5, 1e-9, 'eval 0');
near(M.scoreWin(30000 - 14), 1, 1e-9, 'mate score clamps to 1');

console.log('\n== old factor 200 would have been visibly wrong ==');
const wrong = 1 / (1 + Math.exp(310 / 200));
console.log(`     eval -310 with 200: ${wrong.toFixed(4)} vs engine 0.0651 -> ` +
  `${((wrong - 0.0651) * 100).toFixed(1)} points of error (this is the bug being fixed)`);

console.log('\n== learning converges to the engine factor from a wrong start ==');
M.evalScaleSet(200);
for (let k = 0; k < 40; k++) {
  const ev = -(120 + (k % 7) * 40);
  const wr = 1 / (1 + Math.exp(-ev / 116.4));
  M.evalScaleLearn(ev, wr);
}
near(M.getScale(), 116.4, 1.5, 'learned factor after 40 honest samples');
console.log(`     (persisted: ${store['gb_evalScale']})`);

console.log('\n== learning ignores saturated / tiny samples ==');
const before = M.getScale();
M.evalScaleLearn(-1500, 0.00001);   // mate-ish, no information
M.evalScaleLearn(-20, 0.45);        // too small to resolve
near(M.getScale(), before, 1e-9, 'factor unchanged');

console.log('\n== display gate ==');
sandbox.G.lastStat = { x: 8, y: 6 };
M.evalDisplayGate(-300);
near(M.evalDisplayGate(-306), -300, 1e-9, 'small change suppressed inside same move');
near(M.evalDisplayGate(-330), -330, 1e-9, '8% change accepted');
sandbox.G.lastStat = { x: 8, y: 6 };
near(M.evalDisplayGate(40), 40, 1e-9, 'sign flip accepted immediately');
sandbox.G.lastStat = { x: 9, y: 5 };   // best move changed -> new position
near(M.evalDisplayGate(-7), -7, 1e-9, 'different move resets the gate');
sandbox.G.lastStat = { x: 9, y: 5 };
near(M.evalDisplayGate(30000 - 7), 30000 - 7, 1e-9, 'mate entry accepted');

console.log(fails ? `\n${fails} FAILED` : '\nALL PASS');
process.exit(fails ? 1 : 0);
