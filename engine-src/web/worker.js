// SPDX-License-Identifier: GPL-3.0-only
// Web Worker hosting the Momoku WebAssembly engine (auto-selects multi-simd128 / single-simd128 / scalar).

"use strict";

// Minimal valid WebAssembly probes for feature detection (shared by main worker and em-pthread sub-workers).
const WASM_SIMD_PROBE = new Uint8Array([
  0, 97, 115, 109, 1, 0, 0, 0, 1, 5, 1, 96, 0, 1, 123, 3, 2, 1, 0, 10, 10, 1, 8, 0, 65, 0, 253, 15, 253, 98, 11,
]);
// Probes both f32x4.relaxed_madd (0xfd 0x85 0x02) and i32x4.relaxed_dot_i8x16_i7x16_add_s (0xfd 0x93 0x02).
const WASM_RELAXED_SIMD_PROBE = new Uint8Array([
  0, 97, 115, 109, 1, 0, 0, 0,
  1, 8, 1, 96, 3, 123, 123, 123, 1, 123,
  3, 2, 1, 0,
  10, 20, 1, 18, 0,
  0x20, 0, 0x20, 1, 0x20, 2, 0xfd, 0x85, 0x02,
  0x20, 1, 0x20, 2, 0xfd, 0x93, 0x02,
  0x0b,
]);

function detectSimd128() {
  try {
    return typeof WebAssembly === "object" && WebAssembly.validate(WASM_SIMD_PROBE);
  } catch {
    return false;
  }
}

function detectRelaxedSimd() {
  try {
    return typeof WebAssembly === "object" && WebAssembly.validate(WASM_RELAXED_SIMD_PROBE);
  } catch {
    return false;
  }
}

const workerQuery = new URLSearchParams(self.location.search);
const assetVersion = workerQuery.get("v") || "";

function withAssetVersion(pathOrUrl) {
  const url = new URL(pathOrUrl, self.location.href);
  if (assetVersion && !url.searchParams.has("v")) {
    url.searchParams.set("v", assetVersion);
  }
  return url.href;
}

// Emscripten 7+ pthreads spawns sub-workers using self.location.href (i.e. this worker.js)
// with worker name "em-pthread". Hand those sub-workers straight over to the matching pthread runtime
// so it owns self.onmessage without executing our controller bootstrap.
if (self.name === "em-pthread") {
  const requested = workerQuery.get("variant") || "auto";
  let mtVariant;
  if (requested === "multi-simd128" || requested === "multi-relaxed-simd128") {
    mtVariant = requested;
  } else {
    mtVariant = detectRelaxedSimd() ? "multi-relaxed-simd128" : "multi-simd128";
  }
  try {
    importScripts(withAssetVersion(`./wasm/momoku-${mtVariant}.js`));
  } catch (err) {
    if (mtVariant !== "multi-simd128") {
      importScripts(withAssetVersion("./wasm/momoku-multi-simd128.js"));
    } else {
      throw err;
    }
  }
} else {
(function momokuWorkerMain() {

function detectThreads() {
  try {
    if (typeof SharedArrayBuffer === "undefined" || !self.crossOriginIsolated) return false;
    new WebAssembly.Memory({ initial: 1, maximum: 1, shared: true });
    return true;
  } catch {
    return false;
  }
}

const VALID_RULES = new Set(["freestyle", "standard", "renju"]);

function normalizeRule(rule) {
  const r = String(rule || "").toLowerCase();
  return VALID_RULES.has(r) ? r : "freestyle";
}

let mod = null;
let hasPthreads = false;
let engineIsa = "";
let activeVariant = "";
let activeRule = "freestyle";
let maxThreads = 1;
let activeThreads = 1;
let activeHashMb = 32;
let searching = false;
let busyControl = false;
let activeTask = null; // { kind: 'analyze'|'play', seq, ... }
const controlQueue = [];
let pendingSearchTask = null;
let readyWaiters = [];
let lastInfoString = null;
let latestTuneParams = null;
const tuneParamSchema = new Map();
const dirtyCxxTuneParams = new Set();

// Progressive-depth scheduler for single-threaded WASM fallback (no SharedArrayBuffer).
let stSliceTimer = null;
let stSliceTask = null;

// Fallback drain timer for Emscripten pthreads: WebKit/Safari Atomics.waitAsync
// can occasionally drop a mailbox wakeup during high-frequency info bursts (e.g.
// rapid proven-loss depths 1..199). Polling momoku_drain_lines() while searching
// guarantees bestmove/info lines are never stranded in the C++ queue.
let searchDrainTimer = null;

function drainPendingEngineLines() {
  if (!mod || !hasPthreads) return;
  if (typeof mod._momoku_drain_lines === "function") {
    mod._momoku_drain_lines();
  }
}

function startSearchDrainTimer() {
  if (!hasPthreads || searchDrainTimer !== null) return;
  searchDrainTimer = setInterval(drainPendingEngineLines, 50);
}

function stopSearchDrainTimer() {
  if (searchDrainTimer !== null) {
    clearInterval(searchDrainTimer);
    searchDrainTimer = null;
  }
}

const EXCEPTION_STOP_TIMEOUT_MS = 1500;
let exceptionStopTimer = null;

function clearExceptionStopTimer() {
  if (exceptionStopTimer !== null) {
    clearTimeout(exceptionStopTimer);
    exceptionStopTimer = null;
  }
}

function handleWorkerException(prefix, detail) {
  pendingSearchTask = null;
  if (hasPthreads && searching) {
    // Stop the in-flight background search without releasing searching/activeTask or
    // stopping the drain timer, so a subsequent search waits for the stale bestmove
    // to drain and be discarded rather than inheriting it. Arm a bounded stop timeout
    // so if the underlying engine can no longer emit bestmove, app.js rebuilds the Worker.
    if (activeTask) activeTask.cancelled = true;
    try {
      stopEngineAsync();
    } catch {}
    if (exceptionStopTimer === null) {
      exceptionStopTimer = setTimeout(() => {
        exceptionStopTimer = null;
        if (!searching) return;
        stopSearchDrainTimer();
        searching = false;
        activeTask = null;
        pendingSearchTask = null;
        self.postMessage({
          type: "error",
          fatal: true,
          error: "引擎停止超时，将自动重启引擎",
        });
      }, EXCEPTION_STOP_TIMEOUT_MS);
    }
  } else {
    clearExceptionStopTimer();
    stopSearchDrainTimer();
    try {
      stopEngineAsync();
    } catch {}
    searching = false;
    activeTask = null;
  }
  self.postMessage({ type: "error", error: `${prefix}：${detail}` });
}

self.onerror = (event) => {
  const msg = event?.message || String(event || "Unknown worker error");
  handleWorkerException("引擎线程异常", msg);
};

self.onunhandledrejection = (event) => {
  const reason = event?.reason;
  const msg = reason?.message || String(reason || "Unhandled rejection");
  handleWorkerException("引擎异步异常", msg);
};

function sendCmd(line) {
  if (!mod) return;
  mod.ccall("momoku_command", null, ["string"], [line]);
}

function stopEngineAsync() {
  if (stSliceTimer !== null) {
    clearTimeout(stSliceTimer);
    stSliceTimer = null;
  }
  stSliceTask = null;
  if (mod && hasPthreads && searching) {
    mod.ccall("momoku_stop", null, [], []);
  }
}

function waitForReady() {
  return new Promise((resolve, reject) => {
    readyWaiters.push(resolve);
    try {
      sendCmd("isready");
    } catch (err) {
      const idx = readyWaiters.lastIndexOf(resolve);
      if (idx >= 0) readyWaiters.splice(idx, 1);
      reject(err);
    }
  });
}

function handleEngineLine(line) {
  if (line === "readyok") {
    const fn = readyWaiters.shift();
    if (fn) fn();
    return;
  }

  if (line.startsWith('[{"name":')) {
    try {
      const parsed = JSON.parse(line);
      if (Array.isArray(parsed)) {
        latestTuneParams = parsed;
        tuneParamSchema.clear();
        for (const item of parsed) {
          if (item && typeof item.name === "string") {
            tuneParamSchema.set(item.name, item);
          }
        }
      }
    } catch {}
    return;
  }

  if (line.startsWith("info string ")) {
    const msg = line.slice("info string ".length);
    if (!msg.startsWith("nnue_isa ")) {
      lastInfoString = msg;
    }
    self.postMessage({ type: "log", line });
    return;
  }

  if (line.startsWith("info eval ")) {
    self.postMessage({ type: "eval", seq: activeTask ? activeTask.seq : 0, line });
    return;
  }

  if (line.startsWith("info policy ")) {
    self.postMessage({ type: "policy", seq: activeTask ? activeTask.seq : 0, line });
    return;
  }

  if (line.startsWith("info depth ")) {
    if (activeTask && !activeTask.cancelled) {
      if (stSliceTask && activeTask === stSliceTask) {
        const m = /^info depth (\d+)/.exec(line);
        if (m) {
          const d = Number(m[1]);
          if (d > stSliceTask.lastDepth) stSliceTask.lastDepth = d;
        }
      }
      const stmIsBlack = Array.isArray(activeTask.moves) ? activeTask.moves.length % 2 === 0 : undefined;
      self.postMessage({ type: "info", seq: activeTask.seq, kind: activeTask.kind, stmIsBlack, line });
    }
    return;
  }

  if (line.startsWith("bestmove ")) {
    const finishedTask = activeTask;
    const wasCancelled = Boolean(finishedTask && finishedTask.cancelled);
    const hasMoreSlices = Boolean(
      stSliceTask &&
        finishedTask === stSliceTask &&
        !wasCancelled &&
        stSliceTask.nextDepth !== null &&
        stSliceTask.lastDepth >= stSliceTask.curDepth
    );
    searching = false;
    clearExceptionStopTimer();
    stopSearchDrainTimer();
    activeTask = null;

    if (finishedTask && !wasCancelled && !hasMoreSlices) {
      const move = line.split(/\s+/)[1] || "none";
      if (finishedTask.kind === "play") {
        self.postMessage({ type: "aiMove", seq: finishedTask.seq, move, line });
      } else if (finishedTask.kind === "analyze") {
        self.postMessage({ type: "analysisDone", seq: finishedTask.seq, move, line });
      }
    }

    if (!hasMoreSlices || controlQueue.length > 0 || pendingSearchTask) {
      drainTasks();
    }
    return;
  }

  self.postMessage({ type: "log", line });
}

function positionCmd(moves) {
  return moves && moves.length > 0 ? `position startpos moves ${moves.join(" ")}` : "position startpos";
}

const HASH_TIERS_MB = [128, 64, 32, 16];
const WASM_MAX_MEMORY_MB = 1024;

function selectTargetHashPlan(threads) {
  const deviceMemGb =
    typeof navigator !== "undefined" && typeof navigator.deviceMemory === "number" && navigator.deviceMemory > 0
      ? navigator.deviceMemory
      : null;
  const jsHeapLimitMb =
    typeof performance !== "undefined" &&
    performance.memory &&
    typeof performance.memory.jsHeapSizeLimit === "number" &&
    performance.memory.jsHeapSizeLimit > 0
      ? Math.floor(performance.memory.jsHeapSizeLimit / (1024 * 1024))
      : null;
  const ua = typeof navigator !== "undefined" && navigator.userAgent ? navigator.userAgent : "";
  const isMobile = /Android|iPhone|iPad|iPod|Mobile/i.test(ua);

  // Reserve linear memory inside MAXIMUM_MEMORY=1 GiB for Mix9SVQ Weights (~18 MiB single,
  // ~36 MiB dual for Renju Black+White), transient load buffer + static/heap overhead (~48 MiB),
  // per-thread stacks + dual-side NNUE Evaluators (~9 MiB/thread + 12 MiB), and allocator headroom (~128 MiB).
  const wasmReservedMb = 84 + threads * 9 + 12 + 128;
  const wasmBudgetMb = Math.max(16, WASM_MAX_MEMORY_MB - wasmReservedMb);

  let capMb = 128;
  let reason = null;

  if (deviceMemGb !== null) {
    if (deviceMemGb <= 1) {
      capMb = Math.min(capMb, 16);
      reason = `设备内存 ${deviceMemGb}GB`;
    } else if (deviceMemGb <= 2) {
      capMb = Math.min(capMb, 32);
      reason = `设备内存 ${deviceMemGb}GB`;
    } else if (deviceMemGb <= 4 && isMobile) {
      capMb = Math.min(capMb, 64);
      reason = `移动端内存 ${deviceMemGb}GB`;
    }
  }

  if (jsHeapLimitMb !== null) {
    if (jsHeapLimitMb < 512 && capMb > 32) {
      capMb = 32;
      reason = `堆内存上限 ${jsHeapLimitMb}MB`;
    } else if (jsHeapLimitMb < 1024 && capMb > 64) {
      capMb = 64;
      reason = `堆内存上限 ${jsHeapLimitMb}MB`;
    }
  }

  if (wasmBudgetMb < capMb) {
    capMb = wasmBudgetMb;
    reason = `WASM 内存预算 ${wasmBudgetMb}MB`;
  }

  const targetMb = HASH_TIERS_MB.find((mb) => mb <= capMb) || 16;
  return { targetMb, deviceMemGb, jsHeapLimitMb, wasmBudgetMb, reason };
}

function queryHashMb() {
  if (!mod) return activeHashMb;
  try {
    const mb = mod.ccall("momoku_hash_mb", "number", [], []);
    if (typeof mb === "number" && mb >= 0) return mb;
  } catch {}
  return activeHashMb;
}

async function applyHashWithFallback(requestedMb) {
  const req = Math.max(16, Number(requestedMb) || 16);
  const candidates = [req, ...HASH_TIERS_MB.filter((mb) => mb < req)];
  for (const candidate of candidates) {
    try {
      sendCmd(`setoption name Hash value ${candidate}`);
      await waitForReady();
      const actualMb = queryHashMb();
      activeHashMb = actualMb;
      return {
        requestedMb: req,
        actualMb,
        fallback: actualMb < req,
      };
    } catch (err) {
      self.postMessage({ type: "log", line: `Hash=${candidate}MB allocation failed (${err}); trying smaller tier` });
    }
  }
  activeHashMb = queryHashMb();
  return { requestedMb: req, actualMb: activeHashMb, fallback: activeHashMb < req };
}

async function queryTuneParams() {
  latestTuneParams = null;
  sendCmd("tuneparams");
  await waitForReady();
  return latestTuneParams;
}

function applySearchParamMap(paramMap, replaceAll = false) {
  let changed = false;
  const target = paramMap && typeof paramMap === "object" ? paramMap : {};
  const targetKeys = new Set(Object.keys(target));

  if (replaceAll) {
    for (const name of dirtyCxxTuneParams) {
      if (targetKeys.has(name)) continue;
      const schema = tuneParamSchema.get(name);
      if (schema && typeof schema.default === "number") {
        const defVal = Math.round(schema.default);
        if (schema.value !== defVal) {
          sendCmd(`setoption name ${name} value ${defVal}`);
          schema.value = defVal;
          changed = true;
        }
      }
    }
  }

  for (const [name, rawVal] of Object.entries(target)) {
    if (typeof name !== "string" || !/^[A-Za-z][A-Za-z0-9_]{0,63}$/.test(name)) continue;
    const schema = tuneParamSchema.get(name);
    if (tuneParamSchema.size > 0 && !schema) continue;

    if (rawVal === null || rawVal === undefined) {
      if (schema && typeof schema.default === "number") {
        const defVal = Math.round(schema.default);
        if (schema.value !== defVal) {
          sendCmd(`setoption name ${name} value ${defVal}`);
          dirtyCxxTuneParams.add(name);
          schema.value = defVal;
          changed = true;
        }
      }
      continue;
    }

    let val = Math.round(Number(rawVal));
    if (!Number.isFinite(val)) continue;
    if (schema) {
      if (typeof schema.min === "number" && val < schema.min) val = schema.min;
      if (typeof schema.max === "number" && val > schema.max) val = schema.max;
    }
    if (!schema || schema.value !== val) {
      sendCmd(`setoption name ${name} value ${val}`);
      dirtyCxxTuneParams.add(name);
      if (schema) schema.value = val;
      changed = true;
    }
  }

  return changed;
}

async function applyOptions(opts, seq = 0) {
  if (!opts) return;
  let hashResult = null;
  let ruleChanged = false;
  let searchParamsChanged = false;
  if (opts.rule != null) {
    const nextRule = normalizeRule(opts.rule);
    if (nextRule !== activeRule) {
      activeRule = nextRule;
      ruleChanged = true;
      sendCmd(`setoption name Rule value ${nextRule}`);
      await queryTuneParams();
    }
  }
  if (opts.threads != null && hasPthreads) {
    const clamped = Math.max(1, Math.min(maxThreads, Number(opts.threads) || 1));
    activeThreads = clamped;
    sendCmd(`setoption name Threads value ${clamped}`);
  }
  if (opts.swap1 != null) sendCmd(`setoption name Swap1 value ${opts.swap1 ? "true" : "false"}`);
  if (opts.multiPV != null) sendCmd(`setoption name MultiPV value ${opts.multiPV}`);
  if (opts.searchParams != null || (ruleChanged && dirtyCxxTuneParams.size > 0)) {
    searchParamsChanged = applySearchParamMap(
      opts.searchParams || {},
      Boolean(opts.replaceSearchParams || ruleChanged)
    );
  }
  if (opts.hash != null) {
    hashResult = await applyHashWithFallback(opts.hash);
  }
  if (ruleChanged || searchParamsChanged) {
    await queryTuneParams();
  } else if (opts.hash == null) {
    await waitForReady();
  }
  if (hashResult || ruleChanged || searchParamsChanged || opts.searchParams != null) {
    const reply = {
      type: "optionsApplied",
      seq,
      rule: activeRule,
      threads: activeThreads,
    };
    if (hashResult) {
      reply.hash = hashResult.actualMb;
      reply.requestedHash = hashResult.requestedMb;
      reply.hashFallback = hashResult.fallback;
    }
    if (ruleChanged || searchParamsChanged || opts.searchParams != null) {
      reply.tuneParams = latestTuneParams;
    }
    self.postMessage(reply);
  }
}

function failSearchStartup(err) {
  clearExceptionStopTimer();
  stopSearchDrainTimer();
  if (stSliceTimer !== null) {
    clearTimeout(stSliceTimer);
    stSliceTimer = null;
  }
  stSliceTask = null;
  searching = false;
  activeTask = null;
  pendingSearchTask = null;
  const detail = err?.message || String(err || "Unknown search startup error");
  self.postMessage({ type: "error", fatal: true, error: `启动搜索失败：${detail}` });
}

function runSingleThreadAnalyzeSlice() {
  if (!stSliceTask || stSliceTask.cancelled) return;
  const task = stSliceTask;
  const depth = task.nextDepth;
  if (depth == null || depth > task.cap) {
    stSliceTask = null;
    self.postMessage({ type: "analysisDone", seq: task.seq, move: "none", line: "" });
    return;
  }

  task.curDepth = depth;
  task.lastDepth = 0;
  task.nextDepth = depth >= task.cap ? null : depth < 16 ? Math.min(task.cap, depth + 2) : depth + 1;

  activeTask = task;
  searching = true;
  try {
    sendCmd(`setoption name MultiPV value ${task.multiPV}`);
    sendCmd(positionCmd(task.moves));
    // Synchronous in single-thread WASM; info lines stream to main thread during this call.
    sendCmd(`go depth ${depth}`);
  } catch (err) {
    failSearchStartup(err);
    return;
  }
  searching = false;

  if (
    !task.cancelled &&
    stSliceTask === task &&
    task.nextDepth !== null &&
    task.lastDepth >= task.curDepth &&
    controlQueue.length === 0 &&
    !pendingSearchTask
  ) {
    stSliceTimer = setTimeout(() => {
      stSliceTimer = null;
      runSingleThreadAnalyzeSlice();
    }, 0);
  } else if (stSliceTask === task) {
    stSliceTask = null;
  }
}

async function executeTask(task) {
  if (!mod) return;

  if (
    task.kind === "options" ||
    task.kind === "newGame" ||
    task.kind === "loadWeight" ||
    task.kind === "loadWeightPair" ||
    task.kind === "unloadWeight"
  ) {
    busyControl = true;
    try {
      if (task.kind === "options") {
        await applyOptions(task.options, task.seq);
      } else if (task.kind === "newGame") {
        sendCmd("ucinewgame");
        await waitForReady();
      } else if (task.kind === "loadWeight") {
        const expectedRule = task.rule ? normalizeRule(task.rule) : activeRule;
        const loadId = task.loadId || 0;
        if (expectedRule !== activeRule) {
          self.postMessage({
            type: "weightLoaded",
            ok: false,
            stale: true,
            loadId,
            rule: expectedRule,
            dual: false,
            name: task.name,
          });
        } else {
          lastInfoString = null;
          try {
            const u8 = new Uint8Array(task.buffer);
            mod.FS.writeFile("/weights.bin.lz4", u8);
            sendCmd("setoption name NNUEFile value /weights.bin.lz4");
            await waitForReady();
            if (lastInfoString) {
              self.postMessage({
                type: "weightLoaded",
                ok: false,
                loadId,
                rule: activeRule,
                dual: false,
                name: task.name,
                error: lastInfoString,
              });
            } else {
              self.postMessage({
                type: "weightLoaded",
                ok: true,
                loadId,
                rule: activeRule,
                dual: false,
                name: task.name,
                bytes: u8.byteLength,
              });
            }
          } catch (err) {
            self.postMessage({
              type: "weightLoaded",
              ok: false,
              loadId,
              rule: activeRule,
              dual: false,
              name: task.name,
              error: String(err),
            });
          } finally {
            try {
              mod.FS.unlink("/weights.bin.lz4");
            } catch {}
          }
        }
      } else if (task.kind === "loadWeightPair") {
        const expectedRule = task.rule ? normalizeRule(task.rule) : activeRule;
        const loadId = task.loadId || 0;
        const pairName = task.name || `${task.blackName || "black"} + ${task.whiteName || "white"}`;
        if (expectedRule !== activeRule) {
          self.postMessage({
            type: "weightLoaded",
            ok: false,
            stale: true,
            loadId,
            rule: expectedRule,
            dual: true,
            name: pairName,
            blackName: task.blackName,
            whiteName: task.whiteName,
          });
        } else {
          lastInfoString = null;
          let errMsg = null;
          let totalBytes = 0;
          try {
            const blackU8 = new Uint8Array(task.blackBuffer);
            totalBytes += blackU8.byteLength;
            mod.FS.writeFile("/weights_black.bin.lz4", blackU8);
            try {
              sendCmd("setoption name NNUEBlackFile value /weights_black.bin.lz4");
              await waitForReady();
            } finally {
              try {
                mod.FS.unlink("/weights_black.bin.lz4");
              } catch {}
            }
            if (lastInfoString) {
              errMsg = `黑方权重错误：${lastInfoString}`;
            } else {
              const whiteU8 = new Uint8Array(task.whiteBuffer);
              totalBytes += whiteU8.byteLength;
              mod.FS.writeFile("/weights_white.bin.lz4", whiteU8);
              try {
                sendCmd("setoption name NNUEWhiteFile value /weights_white.bin.lz4");
                await waitForReady();
              } finally {
                try {
                  mod.FS.unlink("/weights_white.bin.lz4");
                } catch {}
              }
              if (lastInfoString) {
                errMsg = `白方权重错误：${lastInfoString}`;
              }
            }
          } catch (err) {
            errMsg = String(err);
          }

          if (errMsg) {
            try {
              sendCmd("setoption name NNUEFile value <internal>");
              await waitForReady();
            } catch {}
            self.postMessage({
              type: "weightLoaded",
              ok: false,
              unloaded: true,
              loadId,
              rule: activeRule,
              dual: true,
              name: pairName,
              blackName: task.blackName,
              whiteName: task.whiteName,
              error: errMsg,
            });
          } else {
            self.postMessage({
              type: "weightLoaded",
              ok: true,
              loadId,
              rule: activeRule,
              dual: true,
              name: pairName,
              blackName: task.blackName,
              whiteName: task.whiteName,
              bytes: totalBytes,
            });
          }
        }
      } else if (task.kind === "unloadWeight") {
        const expectedRule = task.rule ? normalizeRule(task.rule) : activeRule;
        if (expectedRule !== activeRule) {
          self.postMessage({ type: "weightUnloaded", stale: true, rule: expectedRule });
        } else {
          sendCmd("setoption name NNUEFile value <internal>");
          await waitForReady();
          self.postMessage({ type: "weightUnloaded", rule: activeRule });
        }
      }
    } finally {
      busyControl = false;
      drainTasks();
    }
    return;
  }

  if (task.kind === "probe") {
    activeTask = task;
    try {
      sendCmd(positionCmd(task.moves));
      sendCmd("eval");
      sendCmd("policy");
    } catch (err) {
      failSearchStartup(err);
      return;
    }
    activeTask = null;
    drainTasks();
    return;
  }

  if (task.kind === "analyze") {
    activeTask = task;
    try {
      sendCmd(positionCmd(task.moves));
      sendCmd("eval");
      sendCmd("policy");

      if (hasPthreads) {
        sendCmd(`setoption name MultiPV value ${task.multiPV}`);
        searching = true;
        const goCmd = task.maxDepth > 0 ? `go depth ${task.maxDepth}` : "go infinite";
        sendCmd(goCmd);
        if (searching) startSearchDrainTimer();
      } else {
        const cap = task.maxDepth > 0 ? Math.min(task.maxDepth, 199) : 199;
        const startDepth = Math.min(4, cap);
        stSliceTask = { ...task, cap, nextDepth: startDepth, curDepth: 0, lastDepth: 0, cancelled: false };
        activeTask = null;
        stSliceTimer = setTimeout(() => {
          stSliceTimer = null;
          runSingleThreadAnalyzeSlice();
        }, 0);
      }
    } catch (err) {
      failSearchStartup(err);
    }
    return;
  }

  if (task.kind === "play") {
    activeTask = task;
    try {
      sendCmd(positionCmd(task.moves));
      sendCmd("eval");
      sendCmd("policy");
      sendCmd("setoption name MultiPV value 1");
      searching = true;
      const swapFlag = task.swapable ? " swapable" : "";
      if (task.depth > 0) {
        sendCmd(`go depth ${task.depth}${swapFlag}`);
      } else {
        const ms = Math.max(100, Number(task.movetime) || 2000);
        sendCmd(`go movetime ${ms}${swapFlag}`);
      }
      if (hasPthreads && searching) startSearchDrainTimer();
    } catch (err) {
      failSearchStartup(err);
    }
    return;
  }
}

function drainTasks() {
  if (searching || busyControl) return;
  if (controlQueue.length > 0) {
    executeTask(controlQueue.shift());
    return;
  }
  if (pendingSearchTask) {
    const next = pendingSearchTask;
    pendingSearchTask = null;
    executeTask(next);
  }
}

function scheduleTask(task) {
  if (stSliceTimer !== null) {
    clearTimeout(stSliceTimer);
    stSliceTimer = null;
  }
  if (stSliceTask) {
    stSliceTask.cancelled = true;
    stSliceTask = null;
  }

  if (task.kind === "stop") {
    pendingSearchTask = null;
    if (searching) {
      if (activeTask) activeTask.cancelled = true;
      stopEngineAsync();
    }
    return;
  }

  const isControl =
    task.kind === "options" ||
    task.kind === "newGame" ||
    task.kind === "loadWeight" ||
    task.kind === "loadWeightPair" ||
    task.kind === "unloadWeight";

  if (isControl) {
    controlQueue.push(task);
  } else {
    pendingSearchTask = task;
  }

  if (searching) {
    if (activeTask) activeTask.cancelled = true;
    stopEngineAsync();
  } else if (!busyControl) {
    drainTasks();
  }
}

async function fetchWithTimeout(url, asArrayBuffer, timeoutMs) {
  const ctrl = new AbortController();
  const timer = setTimeout(() => ctrl.abort(), timeoutMs);
  try {
    const resp = await fetch(url, { credentials: "same-origin", signal: ctrl.signal });
    if (!resp.ok) {
      throw new Error(`HTTP ${resp.status} fetching ${url}`);
    }
    return asArrayBuffer ? await resp.arrayBuffer() : await resp.text();
  } catch (err) {
    if (ctrl.signal.aborted) {
      throw new Error(`Timed out after ${timeoutMs}ms fetching ${url}`);
    }
    throw err;
  } finally {
    clearTimeout(timer);
  }
}

async function initEngine(msg) {
  const base = (msg.wasmBaseUrl || "./wasm").replace(/\/$/, "");
  const simd = detectSimd128();
  const relaxed = simd && detectRelaxedSimd();
  const threads = detectThreads();

  let order;
  if (msg.variant === "single-auto") {
    order = relaxed
      ? ["single-relaxed-simd128", "single-simd128", "single"]
      : simd
      ? ["single-simd128", "single"]
      : ["single"];
  } else if (msg.variant && msg.variant !== "auto") {
    order = [msg.variant];
  } else if (relaxed && threads) {
    order = ["multi-relaxed-simd128", "multi-simd128", "single-relaxed-simd128", "single-simd128", "single"];
  } else if (simd && threads) {
    order = ["multi-simd128", "single-simd128", "single"];
  } else if (relaxed) {
    order = ["single-relaxed-simd128", "single-simd128", "single"];
  } else if (simd) {
    order = ["single-simd128", "single"];
  } else {
    order = ["single"];
  }

  let lastErr = null;
  for (const variant of order) {
    const isMultiVariant = variant.startsWith("multi-");
    const scriptName = `momoku-${variant}.js`;
    const wasmName = `momoku-${variant}.wasm`;
    const scriptUrl = withAssetVersion(`${base}/${scriptName}`);
    const wasmUrl = withAssetVersion(`${base}/${wasmName}`);
    try {
      const tStart = performance.now();
      self.postMessage({ type: "status", text: `正在加载 WASM 引擎 (${variant})…` });
      self.MomokuModule = undefined;

      // Download JS glue + WASM binary in parallel with abortable timeouts so Safari Private
      // Browsing can never block indefinitely inside synchronous network importScripts().
      const [scriptText, wasmBuf] = await Promise.all([
        fetchWithTimeout(scriptUrl, false, 15000),
        fetchWithTimeout(wasmUrl, true, 20000),
      ]);
      const tFetch = performance.now();

      const blobUrl = URL.createObjectURL(new Blob([scriptText], { type: "application/javascript" }));
      try {
        importScripts(blobUrl);
      } finally {
        URL.revokeObjectURL(blobUrl);
      }
      if (typeof self.MomokuModule !== "function") {
        throw new Error(`MomokuModule factory missing from ${scriptUrl}`);
      }
      const compiledModule = await WebAssembly.compile(wasmBuf);
      const tCompile = performance.now();

      const hw = typeof navigator !== "undefined" && navigator.hardwareConcurrency ? navigator.hardwareConcurrency : 4;
      // Keep the pre-warmed pool and thread cap <= 32 so peak WASM memory (~9 MiB/thread
      // with Mix9SVQ NNUE + up to 512 MiB Hash) stays comfortably inside MAXIMUM_MEMORY=1 GiB
      // and avoids excessive worker startup on 64/128-core workstations.
      // Momoku joins old search threads before spawning new ones, so +1 spare worker suffices.
      const WASM_MAX_THREADS = 32;
      const targetMaxThreads = Math.min(WASM_MAX_THREADS, Math.max(1, hw));

      let rejectInstantiate = null;
      const instantiateErrPromise = new Promise((_, reject) => {
        rejectInstantiate = reject;
      });
      const initPromise = self.MomokuModule({
        pthreadPoolSize: targetMaxThreads + 1,
        locateFile(file) {
          return withAssetVersion(`${base}/${file}`);
        },
        instantiateWasm(imports, successCallback) {
          WebAssembly.instantiate(compiledModule, imports)
            .then((instance) => successCallback(instance, compiledModule))
            .catch((err) => {
              if (rejectInstantiate) rejectInstantiate(err);
            });
          return {};
        },
        onLine(line) {
          handleEngineLine(line);
        },
        print() {},
        printErr(text) {
          self.postMessage({ type: "log", line: `[wasm stderr] ${text}` });
        },
      });
      // Prevent late rejections on losing Promise.race branches from firing global unhandledrejection.
      initPromise.catch(() => {});
      instantiateErrPromise.catch(() => {});
      // Since JS & WASM are already downloaded and compiled in memory, MomokuModule only needs
      // to instantiate and warm up the pthread pool. Bound tightly (15s) so Safari Private
      // Browsing nested-worker stalls fail fast and trigger a clean worker.terminate() fallback.
      let timeoutId = null;
      const timeoutPromise = new Promise((_, reject) => {
        timeoutId = setTimeout(() => {
          const err = new Error(`WASM init timed out for ${variant}`);
          err.isPthreadTimeout = isMultiVariant;
          reject(err);
        }, 15000);
      });
      try {
        mod = await Promise.race([initPromise, instantiateErrPromise, timeoutPromise]);
      } finally {
        if (timeoutId !== null) clearTimeout(timeoutId);
      }
      const tWasm = performance.now();
      mod.ccall("momoku_init", null, [], []);
      hasPthreads = mod.ccall("momoku_has_pthreads", "number", [], []) === 1;
      engineIsa = mod.ccall("momoku_isa", "string", [], []);
      activeVariant = variant;
      maxThreads = hasPthreads ? targetMaxThreads : 1;
      activeThreads = maxThreads;

      const hashPlan = selectTargetHashPlan(maxThreads);
      self.postMessage({
        type: "status",
        text: hasPthreads && maxThreads > 1
          ? `初始化 ${maxThreads} 线程与 ${hashPlan.targetMb}M 缓存…`
          : `初始化引擎与 ${hashPlan.targetMb}M 缓存…`,
      });

      sendCmd("uci");
      activeRule = normalizeRule(msg.rule);
      if (activeRule !== "freestyle") {
        sendCmd(`setoption name Rule value ${activeRule}`);
      }
      if (hasPthreads && maxThreads > 1) {
        sendCmd(`setoption name Threads value ${maxThreads}`);
      }
      sendCmd("setoption name MultiPV value 4");

      const hashRes = await applyHashWithFallback(hashPlan.targetMb);
      await queryTuneParams();
      if (msg.searchParams && typeof msg.searchParams === "object") {
        if (applySearchParamMap(msg.searchParams, false)) {
          await queryTuneParams();
        }
      }
      const tReady = performance.now();
      const hashFallback = hashRes.actualMb < 128;
      const hashReason = hashRes.actualMb < hashPlan.targetMb ? "内存分配不足" : hashPlan.reason;

      self.postMessage({
        type: "ready",
        variant: activeVariant,
        isa: engineIsa,
        rule: activeRule,
        hasPthreads,
        simd,
        crossOriginIsolated: Boolean(self.crossOriginIsolated),
        maxThreads,
        threads: activeThreads,
        hash: hashRes.actualMb,
        requestedHash: 128,
        hashFallback,
        hashReason,
        deviceMemory: hashPlan.deviceMemGb,
        hardwareConcurrency: hw,
        tuneParams: latestTuneParams,
        timings: {
          fetchMs: Math.round(tFetch - tStart),
          compileMs: Math.round(tCompile - tFetch),
          poolMs: Math.round(tWasm - tCompile),
          setupMs: Math.round(tReady - tWasm),
          totalMs: Math.round(tReady - tStart),
        },
      });
      return;
    } catch (err) {
      lastErr = err;
      self.postMessage({ type: "log", line: `Fallback from ${variant}: ${err}` });
      if (err && err.isPthreadTimeout && (!msg.variant || msg.variant === "auto")) {
        // Ask main thread to terminate this Worker (killing any leaked nested pthread sub-workers
        // and freeing Safari's socket pool) and restart cleanly with single-threaded SIMD WASM.
        self.postMessage({ type: "mtFallback", variant, reason: String(err) });
        return;
      }
    }
  }

  self.postMessage({
    type: "error",
    error: `WASM 引擎加载失败：${lastErr || "未找到可用的 wasm 文件"}`,
  });
}

self.onmessage = (event) => {
  const msg = event.data;
  if (!msg || !msg.type) return;

  if (msg.type === "init") {
    initEngine(msg);
    return;
  }
  if (!mod) {
    self.postMessage({ type: "error", error: "引擎尚未初始化完成" });
    return;
  }

  switch (msg.type) {
    case "analyze":
    case "play":
    case "probe":
    case "stop":
    case "options":
    case "newGame":
    case "loadWeight":
    case "loadWeightPair":
    case "unloadWeight":
      scheduleTask({ kind: msg.type, ...msg });
      break;
    default:
      break;
  }
};

})();
}
