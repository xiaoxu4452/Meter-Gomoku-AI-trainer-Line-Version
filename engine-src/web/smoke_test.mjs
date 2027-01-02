// SPDX-License-Identifier: GPL-3.0-only
// Node.js smoke test for Momoku WebAssembly builds (single-thread and pthreads, classical and NNUE).
// Usage: node web/smoke_test.mjs <path/to/momoku-*.js> [--weight <freestyle.bin.lz4>] [--standard-weight <std.bin.lz4>] [--renju-black <b.bin.lz4> --renju-white <w.bin.lz4>]

import fs from "node:fs";
import path from "node:path";
import { createRequire } from "node:module";

const args = process.argv.slice(2);
if (args.length < 1) {
  console.error(
    "Usage: node web/smoke_test.mjs <wasm-js-path> [--weight <freestyle>] [--standard-weight <standard>] [--renju-black <renju-b> --renju-white <renju-w>]"
  );
  process.exit(2);
}

const modulePath = path.resolve(args[0]);
let weightPath = null;
let standardWeightPath = null;
let renjuBlackPath = null;
let renjuWhitePath = null;
for (let i = 1; i < args.length; i++) {
  if (args[i] === "--weight" && i + 1 < args.length) {
    weightPath = path.resolve(args[++i]);
  } else if (args[i] === "--standard-weight" && i + 1 < args.length) {
    standardWeightPath = path.resolve(args[++i]);
  } else if (args[i] === "--renju-black" && i + 1 < args.length) {
    renjuBlackPath = path.resolve(args[++i]);
  } else if (args[i] === "--renju-white" && i + 1 < args.length) {
    renjuWhitePath = path.resolve(args[++i]);
  }
}

const require = createRequire(import.meta.url);
const MomokuModule = require(modulePath);

const lines = [];
const waiters = [];

function notifyWaiters(line) {
  for (let i = waiters.length - 1; i >= 0; i--) {
    const w = waiters[i];
    if (w.predicate(line)) {
      clearTimeout(w.timer);
      waiters.splice(i, 1);
      w.resolve(line);
    }
  }
}

function waitFor(predicate, label, timeoutMs = 30000) {
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => {
      const idx = waiters.findIndex((w) => w.timer === timer);
      if (idx >= 0) waiters.splice(idx, 1);
      reject(new Error(`Timeout (${timeoutMs}ms) waiting for ${label}. Recent lines:\n${lines.slice(-10).join("\n")}`));
    }, timeoutMs);
    waiters.push({ predicate, resolve, timer });
  });
}

function assert(cond, msg) {
  if (!cond) {
    throw new Error(`Assertion failed: ${msg}`);
  }
}

async function main() {
  const mod = await MomokuModule({
    // Smoke test exercises at most Threads=2; cap the pre-warmed worker pool so
    // high-core hosts do not spawn dozens of idle worker_threads unnecessarily.
    pthreadPoolSize: 4,
    locateFile(file) {
      return path.join(path.dirname(modulePath), file);
    },
    onLine(line) {
      lines.push(line);
      notifyWaiters(line);
    },
    print(text) {
      // Ignore raw stdout unless debugging.
      if (process.env.MOMOKU_WASM_DEBUG) console.log("[stdout]", text);
    },
    printErr(text) {
      console.error("[stderr]", text);
    },
  });

  mod.ccall("momoku_init", null, [], []);
  const hasPthreads = mod.ccall("momoku_has_pthreads", "number", [], []);
  const isa = mod.ccall("momoku_isa", "string", [], []);
  assert(typeof mod._momoku_drain_lines === "function", "missing exported _momoku_drain_lines");
  mod._momoku_drain_lines();
  console.log(`Loaded ${path.basename(modulePath)}: isa="${isa}", pthreads=${hasPthreads}`);

  const send = (cmd) => mod.ccall("momoku_command", null, ["string"], [cmd]);
  const stopAsync = () => mod.ccall("momoku_stop", null, [], []);

  // 1. UCI handshake
  const uciDone = waitFor((l) => l === "uciok", "uciok");
  send("uci");
  await uciDone;
  assert(lines.includes("id name momoku"), "missing 'id name momoku'");

  // 2. Classical MultiPV + eval + policy
  send("setoption name Hash value 16");
  send("setoption name MultiPV value 3");
  const ready1 = waitFor((l) => l === "readyok", "readyok");
  send("isready");
  await ready1;
  const actualHashMb = mod.ccall("momoku_hash_mb", "number", [], []);
  assert(actualHashMb === 16, `expected momoku_hash_mb() === 16, got: ${actualHashMb}`);

  send("position startpos moves 7,7 8,8 6,7");
  const evalClassicalP = waitFor((l) => l.startsWith("info eval "), "classical eval");
  send("eval");
  const evalClassical = await evalClassicalP;
  assert(evalClassical.includes(" nnue 0"), `expected classical eval, got: ${evalClassical}`);

  const policyClassicalP = waitFor((l) => l.startsWith("info policy "), "classical policy");
  send("policy");
  const policyClassical = await policyClassicalP;
  assert(policyClassical.includes("nnue 0 "), `expected classical policy, got: ${policyClassical}`);

  const startIdx1 = lines.length;
  const bm1P = waitFor((l) => l.startsWith("bestmove "), "classical bestmove");
  send("go depth 5");
  const bm1 = await bm1P;
  assert(!bm1.endsWith("none"), `unexpected classical bestmove: ${bm1}`);
  const classicalInfos = lines.slice(startIdx1);
  assert(classicalInfos.some((l) => l.includes(" multipv 1 ")), "missing multipv 1 in classical search");
  assert(classicalInfos.some((l) => l.includes(" multipv 2 ")), "missing multipv 2 in classical search");
  console.log(`Classical depth 5 OK: ${bm1}`);

  // 3. Optional NNUE weight verification
  if (weightPath) {
    assert(fs.existsSync(weightPath), `weight not found: ${weightPath}`);
    const weightData = fs.readFileSync(weightPath);
    mod.FS.writeFile("/weights.bin.lz4", weightData);
    send("setoption name NNUEFile value /weights.bin.lz4");
    const readyNnue = waitFor((l) => l === "readyok", "readyok after NNUE load", 60000);
    send("isready");
    await readyNnue;
    const errLines = lines.filter((l) => l.startsWith("info string ") && !l.includes("nnue_isa"));
    assert(errLines.length === 0, `unexpected NNUE load diagnostics: ${errLines.join("; ")}`);

    const evalNnueP = waitFor((l) => l.startsWith("info eval "), "nnue eval");
    send("eval");
    const evalNnue = await evalNnueP;
    assert(evalNnue.includes(" nnue 1"), `expected NNUE eval, got: ${evalNnue}`);
    console.log(`NNUE eval OK: ${evalNnue}`);

    const policyNnueP = waitFor((l) => l.startsWith("info policy "), "nnue policy");
    send("policy");
    const policyNnue = await policyNnueP;
    assert(policyNnue.includes("nnue 1 "), `expected NNUE policy, got: ${policyNnue}`);
    console.log(`NNUE policy OK: ${policyNnue.slice(0, 90)}...`);

    const startIdx2 = lines.length;
    const bm2P = waitFor((l) => l.startsWith("bestmove "), "nnue bestmove", 60000);
    send("go depth 6");
    const bm2 = await bm2P;
    assert(!bm2.endsWith("none"), `unexpected NNUE bestmove: ${bm2}`);
    const nnueInfos = lines.slice(startIdx2);
    const lastInfo = [...nnueInfos].reverse().find((l) => l.startsWith("info depth "));
    console.log(`NNUE depth 6 OK: ${bm2} | ${lastInfo || ""}`);
    try { mod.FS.unlink("/weights.bin.lz4"); } catch {}
  }

  // 3b. Standard rule (+ optional Standard NNUE weight + overline non-win check)
  {
    const errBase = lines.length;
    send("setoption name Rule value standard");
    const readyStd = waitFor((l) => l === "readyok", "readyok after Rule=standard");
    send("isready");
    await readyStd;
    if (standardWeightPath) {
      assert(fs.existsSync(standardWeightPath), `standard weight not found: ${standardWeightPath}`);
      mod.FS.writeFile("/weights_std.bin.lz4", fs.readFileSync(standardWeightPath));
      send("setoption name NNUEFile value /weights_std.bin.lz4");
      const readyStdW = waitFor((l) => l === "readyok", "readyok after Standard NNUE", 60000);
      send("isready");
      await readyStdW;
      try { mod.FS.unlink("/weights_std.bin.lz4"); } catch {}
    }
    const newErrs = lines.slice(errBase).filter((l) => l.startsWith("info string ") && !l.includes("nnue_isa"));
    assert(newErrs.length === 0, `unexpected Standard rule/NNUE errors: ${newErrs.join("; ")}`);

    // Black has 5 stones with one gap (2,7)-(4,7) & (6,7)-(7,7) where (5,7) makes a 6-in-a-row
    // overline (NOT a win under Standard), while White threatens a single immediate exact-5 at (4,0).
    // Under Standard, Black must block the sole threat (4,0) instead of playing the non-winning overline (5,7).
    send("position startpos moves 2,7 0,0 3,7 1,0 4,7 2,0 6,7 3,0 7,7 10,10");
    const evalStdP = waitFor((l) => l.startsWith("info eval "), "standard eval");
    send("eval");
    const evalStd = await evalStdP;
    const expectedStdNnue = standardWeightPath ? " nnue 1" : " nnue 0";
    assert(evalStd.includes(expectedStdNnue), `expected Standard eval (${expectedStdNnue}), got: ${evalStd}`);

    const bmStdP = waitFor((l) => l.startsWith("bestmove "), "standard bestmove", 60000);
    send("go depth 4");
    const bmStd = await bmStdP;
    assert(
      bmStd.trim() === "bestmove 4,0",
      `Standard must block White's sole exact-5 threat at 4,0 instead of overline 5,7: ${bmStd}`
    );
    console.log(`Standard rule OK: ${bmStd}`);
  }

  // 3c. Renju rule (+ optional dual Black/White NNUE weights + forbidden move avoidance)
  {
    const errBase = lines.length;
    send("setoption name Rule value renju");
    const readyRenju = waitFor((l) => l === "readyok", "readyok after Rule=renju");
    send("isready");
    await readyRenju;
    if (renjuBlackPath && renjuWhitePath) {
      assert(fs.existsSync(renjuBlackPath), `renju black weight not found: ${renjuBlackPath}`);
      assert(fs.existsSync(renjuWhitePath), `renju white weight not found: ${renjuWhitePath}`);
      mod.FS.writeFile("/weights_rb.bin.lz4", fs.readFileSync(renjuBlackPath));
      send("setoption name NNUEBlackFile value /weights_rb.bin.lz4");
      const readyRb = waitFor((l) => l === "readyok", "readyok after Renju Black NNUE", 60000);
      send("isready");
      await readyRb;
      try { mod.FS.unlink("/weights_rb.bin.lz4"); } catch {}

      mod.FS.writeFile("/weights_rw.bin.lz4", fs.readFileSync(renjuWhitePath));
      send("setoption name NNUEWhiteFile value /weights_rw.bin.lz4");
      const readyRw = waitFor((l) => l === "readyok", "readyok after Renju White NNUE", 60000);
      send("isready");
      await readyRw;
      try { mod.FS.unlink("/weights_rw.bin.lz4"); } catch {}
    }
    const newErrs = lines.slice(errBase).filter((l) => l.startsWith("info string ") && !l.includes("nnue_isa"));
    assert(newErrs.length === 0, `unexpected Renju rule/NNUE errors: ${newErrs.join("; ")}`);

    // Position where (7,7) is a Black double-four forbidden point (horizontal 4..6,7 + vertical 7,4..6)
    send("position startpos moves 4,7 0,0 5,7 1,0 6,7 0,2 7,4 1,2 7,5 0,4 7,6 1,4");
    const evalRenjuP = waitFor((l) => l.startsWith("info eval "), "renju eval");
    send("eval");
    const evalRenju = await evalRenjuP;
    const expectedRenjuNnue = renjuBlackPath && renjuWhitePath ? " nnue 1" : " nnue 0";
    assert(evalRenju.includes(expectedRenjuNnue), `expected Renju eval (${expectedRenjuNnue}), got: ${evalRenju}`);

    const policyRenjuP = waitFor((l) => l.startsWith("info policy "), "renju policy");
    send("policy");
    const policyRenju = await policyRenjuP;
    assert(
      policyRenju.includes(renjuBlackPath && renjuWhitePath ? "nnue 1 " : "nnue 0 "),
      `expected Renju policy mode, got: ${policyRenju}`
    );
    assert(!policyRenju.includes(" 7,7:"), `Renju policy must exclude forbidden square 7,7: ${policyRenju}`);

    const bmRenjuP = waitFor((l) => l.startsWith("bestmove "), "renju bestmove", 60000);
    send("go depth 4");
    const bmRenju = await bmRenjuP;
    assert(!bmRenju.endsWith("none") && bmRenju.trim() !== "bestmove 7,7", `unexpected Renju bestmove: ${bmRenju}`);
    console.log(`Renju rule OK: ${bmRenju}`);
  }

  // Restore Freestyle (+ Freestyle NNUE if available) before pthreads regression test
  {
    const errBase = lines.length;
    send("setoption name Rule value freestyle");
    if (weightPath) {
      mod.FS.writeFile("/weights.bin.lz4", fs.readFileSync(weightPath));
      send("setoption name NNUEFile value /weights.bin.lz4");
    }
    const readyRestore = waitFor((l) => l === "readyok", "readyok after Freestyle restore", 60000);
    send("isready");
    await readyRestore;
    try { mod.FS.unlink("/weights.bin.lz4"); } catch {}
    const restoreErrs = lines.slice(errBase).filter((l) => l.startsWith("info string ") && !l.includes("nnue_isa"));
    assert(restoreErrs.length === 0, `unexpected Freestyle restore errors: ${restoreErrs.join("; ")}`);
    send("position startpos moves 7,7 8,8 6,7");
    const evalRestoreP = waitFor((l) => l.startsWith("info eval "), "freestyle restore eval");
    send("eval");
    const evalRestore = await evalRestoreP;
    const expectedRestoreNnue = weightPath ? " nnue 1" : " nnue 0";
    assert(evalRestore.includes(expectedRestoreNnue), `expected restored Freestyle eval (${expectedRestoreNnue}), got: ${evalRestore}`);
  }

  // 4. Pthreads-specific async stop & multi-thread test
  if (hasPthreads) {
    send("setoption name Threads value 2");
    send("setoption name MultiPV value 2");
    const readyMt = waitFor((l) => l === "readyok", "readyok after Threads=2");
    send("isready");
    await readyMt;

    const bmStopP = waitFor((l) => l.startsWith("bestmove "), "bestmove after stop", 15000);
    send("go infinite");
    await new Promise((r) => setTimeout(r, 250));
    stopAsync();
    const bmStop = await bmStopP;
    assert(!bmStop.endsWith("none"), `unexpected bestmove after stop: ${bmStop}`);
    console.log(`Pthreads Threads=2 + go infinite + stop OK: ${bmStop}`);

    // Regression test for rapid 199-depth proven-loss info bursts (coalesced queue + drain):
    // Black threatens open three + jump three (L5 for White), so MultiPV=1 blasts through D=1..199 in ms.
    send("setoption name MultiPV value 1");
    const readyBurst = waitFor((l) => l === "readyok", "readyok before burst");
    send("isready");
    await readyBurst;
    send(
      "position startpos moves 7,7 9,7 8,5 8,4 6,6 9,5 10,6 9,6 9,4 7,6 9,8 8,8 6,9 8,9 8,10 5,10 4,7 6,7 5,8 3,6 4,8 7,8 5,6 9,10 10,11 11,4 3,8 10,5 8,7"
    );
    const burstStart = lines.length;
    const bmBurstP = waitFor((l) => l.startsWith("bestmove "), "bestmove after proven-loss burst", 15000);
    send("go movetime 500");
    const bmBurst = await bmBurstP;
    assert(!bmBurst.endsWith("none"), `unexpected burst bestmove: ${bmBurst}`);
    const burstInfos = lines.slice(burstStart).filter((l) => l.startsWith("info depth "));
    assert(burstInfos.length >= 5, `expected multiple info lines during burst, got ${burstInfos.length}`);
    console.log(`Pthreads proven-loss burst OK: ${bmBurst} (${burstInfos.length} info lines)`);
  }

  console.log("ALL WASM SMOKE CHECKS PASSED");
  process.exit(0);
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
