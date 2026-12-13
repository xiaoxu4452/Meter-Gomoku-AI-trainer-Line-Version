// picksort-equiv.js -- proves (or refutes) that "sort the remainder once, then pop from the
// head" yields exactly the same move sequence as "rescan for the minimum on every pop".
//
// The picker list is only partially ordered: fastPartialSort(limit=0) orders the non-negative
// prefix and leaves the tail in generation order, so pickNextMove<Best> rescans
// [curMove, endMove) on every call -- O(n^2) per node. This checks whether a full sort is a
// behaviour-preserving replacement before touching the engine.
'use strict';
const cmp = (a, b) => (a.score !== b.score ? a.score > b.score : a.pos < b.pos);

// Verbatim insertion-sort branch of fastPartialSort (same swap/insert pattern, same limit test).
function fastPartialSort(v, limit) {
  let sortedEnd = 0;
  for (let p = 1; p < v.length; p++) {
    if (v[p].score >= limit) {
      const tmp = v[p];
      v[p] = v[++sortedEnd];
      let q = sortedEnd;
      for (; q !== 0 && cmp(tmp, v[q - 1]); --q) v[q] = v[q - 1];
      v[q] = tmp;
    }
  }
}

function seqRescan(input, limit) {
  const v = input.map(o => ({ ...o }));
  fastPartialSort(v, limit);
  const out = [];
  let cur = 0;
  while (cur < v.length) {
    let best = cur;
    for (let i = cur + 1; i < v.length; i++) if (cmp(v[i], v[best])) best = i;
    [v[cur], v[best]] = [v[best], v[cur]];
    out.push(v[cur++].pos);
  }
  return out;
}

function seqSorted(input, limit) {
  const v = input.map(o => ({ ...o }));
  fastPartialSort(v, limit);
  return v.map(o => o.pos);
}

function rngFactory(seed) {
  let s = seed >>> 0;
  return () => { s = (s * 1664525 + 1013904223) >>> 0; return s / 4294967296; };
}
function shuffle(a, rnd) { for (let i = a.length - 1; i > 0; i--) { const j = Math.floor(rnd() * (i + 1)); [a[i], a[j]] = [a[j], a[i]]; } }

function run(label, limit, scoreRange, reps) {
  const rnd = rngFactory(0xC0FFEE);
  let bad = 0, trials = 0;
  for (let n = 1; n <= 60; n++) {
    for (let rep = 0; rep < reps; rep++) {
      const poss = Array.from({ length: n }, (_, i) => i * 7 + 3);
      shuffle(poss, rnd);
      const v = poss.map(pos => ({
        pos,
        score: Math.round((rnd() * 2 - 1) * scoreRange),
      }));
      trials++;
      const a = seqRescan(v, 0).join(','), b = seqSorted(v, -32768).join(',');
      if (a !== b) { if (!bad) console.log('first mismatch n=' + n + '\n  scan  ' + a + '\n  sort  ' + b); bad++; }
    }
  }
  console.log(`${label}: trials ${trials} mismatches ${bad} -> ${bad ? 'NOT equivalent' : 'EQUIVALENT'}`);
  return bad === 0;
}

const ok1 = run('scan(limit 0) vs full sort (narrow scores)', 0, 40, 3000);
const ok2 = run('scan(limit 0) vs full sort (full score range)', 0, 32000, 3000);
process.exit(ok1 && ok2 ? 0 : 1);
