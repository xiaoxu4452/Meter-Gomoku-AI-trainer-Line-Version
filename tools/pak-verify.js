/* pak-verify.js -- independent check that a shipped ui.pak contains the expected source.
 *
 * Parses the MGPK v2 container (see tools/uipak.js for the layout) and decrypts one
 * entry with the project obfuscator, then greps the plaintext. This is the only way to
 * confirm a packed UI actually carries a fix: the container is encrypted, so plain
 * `grep ui.pak` (and every archive tool) reports nothing either way.
 *
 * usage: node tools/pak-verify.js --pak "Meter Gomoku New/calc/ui.pak" --entry calc.js \
 *          --expect "gb_evalScale" --expect "RAPFI_EVAL_SCALE"
 */
'use strict';
const fs = require('fs');
const path = require('path');

const args = process.argv.slice(2);
const argOf = (n, d) => { const i = args.indexOf('--' + n); return i >= 0 ? args[i + 1] : d; };
const PAK = argOf('pak', 'Meter Gomoku New/calc/ui.pak');
const ENTRY = argOf('entry', 'calc.js');
const EXPECT = [];
for (let i = 0; i < args.length; i++) if (args[i] === '--expect') EXPECT.push(args[i + 1]);

const O = require(path.join(__dirname, '..', '..', 'Source', 'tools', 'obfuscator.js'));
const keyJson = JSON.parse(fs.readFileSync(path.join(__dirname, '..', '..', 'Source', 'tools', 'ui-key.json'), 'utf8'));

const buf = fs.readFileSync(PAK);
if (buf.slice(0, 4).toString('ascii') !== 'MGPK') throw new Error('not an MGPK container');
const version = buf.readUInt16LE(4);
const count = buf.readUInt16LE(6);
console.log(`${PAK}: MGPK v${version}, ${count} entries, ${buf.length} bytes`);

const ENTRY_SIZE = 40;
let found = null;
for (let k = 0; k < count; k++) {
  const base = 8 + k * ENTRY_SIZE;
  const name = buf.slice(base, base + 16).toString('ascii').replace(/\0.*$/, '');
  const offset = buf.readUInt32LE(base + 16);
  const length = buf.readUInt32LE(base + 20);
  const seed2 = buf.readUInt32LE(base + 24);
  const shift = buf.readUInt8(base + 32);
  console.log(`  ${name.padEnd(14)} off=${offset} len=${length} seed2=${seed2} shift=${shift}`);
  if (name === ENTRY) found = { name, offset, length, seed2, shift };
}
if (!found) throw new Error(`entry ${ENTRY} not found`);

const cipher = buf.slice(found.offset, found.offset + found.length);
const raw = O.deobfuscateRaw(cipher, found.seed2, found.shift, keyJson.key);
const text = Buffer.isBuffer(raw) ? raw.toString('utf8') : String(raw);
console.log(`\n${ENTRY}: decrypted ${text.length} chars`);

let bad = 0;
for (const needle of EXPECT) {
  const n = text.split(needle).length - 1;
  console.log(`  ${n > 0 ? 'FOUND  ' : 'MISSING'} ${needle} ×${n}`);
  if (!n) bad++;
}
// Sanity: the shipped bundle must still contain core entry points.
for (const needle of ['function scoreWin', 'function dashEvalSet', 'function setStat']) {
  const n = text.split(needle).length - 1;
  console.log(`  ${n > 0 ? 'FOUND  ' : 'MISSING'} ${needle} ×${n}`);
  if (!n) bad++;
}
console.log(bad ? `\n${bad} check(s) failed` : '\nPAK CONTENT VERIFIED');
process.exit(bad ? 1 : 0);
