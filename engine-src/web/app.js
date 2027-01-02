// SPDX-License-Identifier: GPL-3.0-only
// Momoku Web Calculator main UI controller.

"use strict";

(() => {
  const BOARD_SIZE = 15;
  const MATE_THRESHOLD = 31750; // VALUE_MATE_IN_MAX_PLY (VALUE_MATE - MAX_PLY = 32000 - 250 in src/common.h)
  const VALUE_MATE = 32000;
  const VALID_RULES = new Set(["freestyle", "standard", "renju"]);
  const RULE_META = {
    freestyle: {
      id: "freestyle",
      label: "无禁手",
      shortLabel: "无禁手",
      desc: "黑白五连及以上即胜",
      dualWeight: false,
      weights: [
        {
          slot: "shared",
          name: "mix9svqfreestyle_bsmix.bin.lz4",
          url: "./weights/mix9svqfreestyle_bsmix.bin.lz4",
          sha256: "6bc0d1b0ff8e1d857f7f412923cd458f38f1a435087c91ae71fec3676c23ef62",
          idbKey: "active-mix9svq-freestyle",
          legacyIdbKey: "active-mix9svq",
          approxMb: "9.6",
        },
      ],
    },
    standard: {
      id: "standard",
      label: "长连不胜",
      shortLabel: "长连不胜",
      desc: "黑白恰好五连胜，六连及以上不算胜",
      dualWeight: false,
      weights: [
        {
          slot: "shared",
          name: "mix9svqstandard_bs15.bin.lz4",
          url: "./weights/mix9svqstandard_bs15.bin.lz4",
          sha256: "84334f5db96f45b3e36ebdde06d2259d878ae1eb347b7cf74574ac908b8d9e7d",
          idbKey: "active-mix9svq-standard",
          approxMb: "9.9",
        },
      ],
    },
    renju: {
      id: "renju",
      label: "有禁手",
      shortLabel: "有禁手",
      desc: "黑长连/四四/三三禁手，白五连及以上胜",
      dualWeight: true,
      weights: [
        {
          slot: "black",
          name: "mix9svqrenju_bs15_black.bin.lz4",
          url: "./weights/mix9svqrenju_bs15_black.bin.lz4",
          sha256: "7ab8c974c30da07717ce6a504616a62ac8c981500503f0ced0fadefd3f46c5ec",
          idbKey: "active-mix9svq-renju-black",
          approxMb: "9.5",
        },
        {
          slot: "white",
          name: "mix9svqrenju_bs15_white.bin.lz4",
          url: "./weights/mix9svqrenju_bs15_white.bin.lz4",
          sha256: "a31f318518d3b5630489054d9eb013fd5353c553999640c2bcfd8d95e6fe4e4e",
          idbKey: "active-mix9svq-renju-white",
          approxMb: "9.4",
        },
      ],
    },
  };
  const FORBID_LABELS = {
    overline: "长连禁手",
    "double-four": "四四禁手",
    "double-three": "三三禁手",
  };
  const ASSET_VERSION = (() => {
    try {
      const src = document.currentScript?.src;
      return src ? new URL(src, location.href).searchParams.get("v") || "" : "";
    } catch {
      return "";
    }
  })();
  const IDB_NAME = "momoku-calculator-cache";
  const IDB_STORE = "weights";
  const SHOW_FORBID_KEY = "momoku-show-forbidden";
  const SHOW_EVAL_KEY = "momoku-show-eval";
  const SHOW_EVAL_BAR_KEY = "momoku-show-eval-bar";
  const COLS = "ABCDEFGHIJKLMNO";

  function normalizeRule(rule) {
    const r = String(rule || "").toLowerCase();
    return VALID_RULES.has(r) ? r : "freestyle";
  }

  function getRuleMeta(rule = state.rule) {
    return RULE_META[normalizeRule(rule)] || RULE_META.freestyle;
  }

  const $ = (id) => document.getElementById(id);
  const esc = (t) =>
    String(t ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));

  /* ---------- IndexedDB cache for 9.6 MB NNUE weight ---------- */
  function openCacheDb() {
    return new Promise((resolve, reject) => {
      if (!("indexedDB" in window)) return reject(new Error("IndexedDB unavailable"));
      const req = indexedDB.open(IDB_NAME, 1);
      req.onupgradeneeded = () => {
        const db = req.result;
        if (!db.objectStoreNames.contains(IDB_STORE)) db.createObjectStore(IDB_STORE);
      };
      req.onsuccess = () => resolve(req.result);
      req.onerror = () => reject(req.error);
    });
  }

  async function idbGet(key) {
    try {
      const db = await openCacheDb();
      return await new Promise((resolve, reject) => {
        const tx = db.transaction(IDB_STORE, "readonly");
        const req = tx.objectStore(IDB_STORE).get(key);
        req.onsuccess = () => resolve(req.result || null);
        req.onerror = () => reject(req.error);
      });
    } catch {
      return null;
    }
  }

  async function idbSet(key, value) {
    try {
      const db = await openCacheDb();
      await new Promise((resolve, reject) => {
        const tx = db.transaction(IDB_STORE, "readwrite");
        tx.objectStore(IDB_STORE).put(value, key);
        tx.oncomplete = () => resolve();
        tx.onerror = () => reject(tx.error);
      });
    } catch {
      // Non-fatal: private mode / quota exceeded.
    }
  }

  async function idbSetMany(entries) {
    try {
      const db = await openCacheDb();
      await new Promise((resolve, reject) => {
        const tx = db.transaction(IDB_STORE, "readwrite");
        const store = tx.objectStore(IDB_STORE);
        for (const [key, value] of entries) {
          store.put(value, key);
        }
        tx.oncomplete = () => resolve();
        tx.onerror = () => reject(tx.error);
      });
    } catch {
      // Non-fatal: private mode / quota exceeded.
    }
  }

  async function idbDelete(key) {
    try {
      const db = await openCacheDb();
      await new Promise((resolve, reject) => {
        const tx = db.transaction(IDB_STORE, "readwrite");
        tx.objectStore(IDB_STORE).delete(key);
        tx.oncomplete = () => resolve();
        tx.onerror = () => reject(tx.error);
      });
    } catch {
      // Ignore
    }
  }

  /* ---------- Toast ---------- */
  let toastTimer = null;
  function showToast(msg) {
    const el = $("toast");
    el.textContent = msg;
    el.classList.add("show");
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => el.classList.remove("show"), 2400);
  }

  /* ---------- Coordinate helpers ---------- */
  // Momoku internal coordinates: x in 0..14 (left->right), y in 0..14 (top->bottom).
  // Standard Gomoku notation: A..O for x, 15..1 for y (so H8 == 7,7).
  function toStdCoord(x, y) {
    return `${COLS[x]}${BOARD_SIZE - y}`;
  }
  function toRawCoord(x, y) {
    return `${x},${y}`;
  }
  function formatCompactMoves(moves) {
    return moves.map(([x, y]) => toStdCoord(x, y).toLowerCase()).join("");
  }
  function fmtCoord(x, y) {
    return state.useRawCoords ? toRawCoord(x, y) : toStdCoord(x, y);
  }
  function parseCoordToken(tok) {
    const t = tok.trim();
    if (!t) return null;
    const raw = /^(\d{1,2}),(\d{1,2})$/.exec(t);
    if (raw) {
      const x = Number(raw[1]);
      const y = Number(raw[2]);
      if (x >= 0 && x < BOARD_SIZE && y >= 0 && y < BOARD_SIZE) return [x, y];
      return null;
    }
    const std = /^([A-Oa-o])(1[0-5]|0?[1-9])$/.exec(t);
    if (std) {
      const x = COLS.indexOf(std[1].toUpperCase());
      const row = Number(std[2]);
      const y = BOARD_SIZE - row;
      if (x >= 0 && x < BOARD_SIZE && y >= 0 && y < BOARD_SIZE) return [x, y];
      return null;
    }
    return null;
  }

  // Parses free-form or compact move strings:
  // - Compact algebraic (Gomocalc style): "f8h7f6l8", "h8i9j10"
  // - Spaced/punctuated algebraic: "H8 I9 G8", "1. H8 2. I9", "h8->i9->g8", "h8,i9,g8"
  // - Raw 0-based pairs: "7,7 8,8 6,7", "7,7_8,8_6,7"
  // - Pasted share URLs: ".../#/f8h7f6l8" or "...#m=7,7_8,8"
  function extractNotationFromInput(rawText) {
    let s = String(rawText || "").trim();
    if (!s) return { text: "", rule: null, fromUrl: false };
    // Support pasting full Gomocalc (#/<moves>) or Momoku (#m=...&r=...) URLs/hashes
    const hashIdx = s.indexOf("#");
    if (hashIdx >= 0 && (/^https?:\/\//i.test(s) || hashIdx === 0)) {
      const frag = s.slice(hashIdx + 1).trim();
      if (frag.startsWith("/")) {
        return {
          text: frag.replace(/^\/+/, "").split(/[?#]/)[0].trim(),
          rule: null,
          fromUrl: true,
        };
      }
      const params = new URLSearchParams(frag);
      const rawRule = params.get("r");
      const parsedRule = rawRule && VALID_RULES.has(rawRule.toLowerCase()) ? normalizeRule(rawRule) : null;
      const mParam = params.get("m");
      if (mParam !== null) {
        return { text: mParam.trim(), rule: parsedRule, fromUrl: true };
      }
      if (parsedRule) {
        return { text: "", rule: parsedRule, fromUrl: true };
      }
    }
    return { text: s, rule: null, fromUrl: false };
  }

  function expandMoveToken(tok) {
    const cleaned = tok.replace(/^\d+[.)]/, "").replace(/,$/, "");
    if (!cleaned) return [];
    const direct = parseCoordToken(cleaned);
    if (direct) return [{ xy: direct, raw: cleaned }];

    // Comma-separated algebraic tokens like "h8,i9,g8" or "f8h7,f6l8"
    if (cleaned.includes(",") && !/^\d{1,2},\d{1,2}$/.test(cleaned)) {
      const parts = cleaned.split(",");
      if (parts.length > 0 && parts.every((p) => p.length > 0 && !/^\d+$/.test(p))) {
        const out = [];
        for (const p of parts) {
          const sub = expandMoveToken(p);
          if (!sub) return null;
          out.push(...sub);
        }
        return out;
      }
    }

    // Concatenated compact algebraic string like "f8h7f6l8" or "h8i9j10a15"
    if (/^(?:[A-Oa-o](?:1[0-5]|[1-9]))+$/.test(cleaned)) {
      const out = [];
      const re = /([A-Oa-o])(1[0-5]|[1-9])/g;
      let m;
      while ((m = re.exec(cleaned)) !== null) {
        const x = COLS.indexOf(m[1].toUpperCase());
        const y = BOARD_SIZE - Number(m[2]);
        out.push({ xy: [x, y], raw: m[0] });
      }
      return out;
    }

    return null;
  }

  function parseMovesSequence(text, rule = state.rule) {
    const rawTrimmed = String(text || "").trim();
    if (!rawTrimmed) return { ok: true, moves: [], rule: null };

    const { text: normalized, rule: extractedRule, fromUrl } = extractNotationFromInput(rawTrimmed);
    if (!normalized) {
      return { ok: false, error: fromUrl ? "链接中未包含棋谱着法" : "未识别到有效坐标" };
    }

    const targetRule = extractedRule || rule;
    const tokens = normalized
      .replace(/(?:^|[\s;→_]+)\d+[.)]\s*/g, " ")
      .replace(/→|->|;|_/g, " ")
      .split(/\s+/)
      .filter(Boolean);

    const seen = new Set();
    const parsed = [];
    const grid = new Int8Array(BOARD_SIZE * BOARD_SIZE);
    let endedAtPly = 0;

    for (const tok of tokens) {
      const expanded = expandMoveToken(tok);
      if (!expanded) {
        const preview = tok.length > 18 ? `…${tok.slice(-14)}` : tok;
        return { ok: false, error: `无法识别着法：${preview}` };
      }
      for (const { xy, raw } of expanded) {
        if (endedAtPly > 0) {
          return { ok: false, error: `第 ${endedAtPly} 手已终局，后续着法无效` };
        }
        const k = `${xy[0]},${xy[1]}`;
        if (seen.has(k)) {
          return { ok: false, error: `存在重复落子：${raw}` };
        }
        if (targetRule === "renju" && parsed.length % 2 === 0) {
          const forbidKind = getRenjuForbiddenKind(grid, xy[0], xy[1]);
          if (forbidKind) {
            return {
              ok: false,
              error: `第 ${parsed.length + 1} 手 ${fmtCoord(xy[0], xy[1])} 为${FORBID_LABELS[forbidKind]}，无法按有禁手规则导入`,
            };
          }
        }
        seen.add(k);
        grid[xy[1] * BOARD_SIZE + xy[0]] = parsed.length % 2 === 0 ? 1 : 2;
        parsed.push(xy);
        if (detectOutcome(parsed, targetRule)) {
          endedAtPly = parsed.length;
        }
      }
    }
    if (!parsed.length) {
      return { ok: false, error: "未识别到有效坐标" };
    }
    return { ok: true, moves: parsed, rule: extractedRule };
  }

  /* ---------- Score & Calibrated 3-Rule WDL helpers ---------- */
  // Stockfish-style ply-polynomial WDL models fitted on official Mix9SVQ self-play games
  // (Freestyle: 4,300 games / 441k pos; Standard: 3,027 games / 263k pos;
  //  Renju: 2,044 full-board games / 276k pos, Black/White asymmetric for forbidden moves).
  // m = clamp(ply, plyLo, plyHi) / plyDiv
  // a(m) = c[0]*m^2 + c[1]*m + c[2] (50%-win cp threshold), b(m) = max(bMin, ...) (spread).
  const WDL_MODELS = {
    freestyle: {
      asym: false,
      plyLo: 8,
      plyHi: 120,
      plyDiv: 64,
      bMin: 45,
      a: [50.585, 41.149, 125.361],
      b: [-17.005, -26.082, 168.033],
    },
    standard: {
      asym: false,
      plyLo: 8,
      plyHi: 120,
      plyDiv: 64,
      bMin: 45,
      a: [36.601, 27.043, 165.03],
      b: [2.782, -21.873, 76.232],
    },
    renju: {
      asym: true,
      plyLo: 8,
      plyHi: 120,
      plyDiv: 64,
      bMin: 45,
      aBlack: [36.139, 26.997, 156.575],
      bBlack: [-2.835, -21.565, 95.401],
      aWhite: [34.446, 33.278, 112.055],
      bWhite: [9.014, -23.314, 92.651],
    },
  };

  function evalPoly2(c, m) {
    return (c[0] * m + c[1]) * m + c[2];
  }

  function wdlSigmoid(x) {
    const z = Math.max(-40, Math.min(40, x));
    return 1 / (1 + Math.exp(-z));
  }

  // Legacy inverse of Mix9SVQ 200 * ln(r / (1 - r)), used as classical-eval fallback.
  function cpToLegacyWinPct(cp) {
    if (!Number.isFinite(cp)) return 50;
    if (cp >= MATE_THRESHOLD) return 100;
    if (cp <= -MATE_THRESHOLD) return 0;
    return 100 * wdlSigmoid(cp / 200);
  }

  // Computes calibrated (Black Win, Draw, White Win) percentages in [0, 100] from Black-perspective cp.
  function computeWdlFromBlackCp(blackCp, ply = state.ply, rule = state.rule, useCalibrated = state.nnueLoaded) {
    if (!Number.isFinite(blackCp)) {
      return { b: 50, d: 0, w: 50, expB: 50, expW: 50 };
    }
    if (blackCp >= MATE_THRESHOLD) {
      return { b: 100, d: 0, w: 0, expB: 100, expW: 0 };
    }
    if (blackCp <= -MATE_THRESHOLD) {
      return { b: 0, d: 0, w: 100, expB: 0, expW: 100 };
    }
    if (!useCalibrated) {
      const b = cpToLegacyWinPct(blackCp);
      const w = 100 - b;
      return { b, d: 0, w, expB: b, expW: w };
    }
    const model = WDL_MODELS[normalizeRule(rule)] || WDL_MODELS.freestyle;
    const rawPly = Number(ply);
    const safePly = Number.isFinite(rawPly) ? Math.max(0, rawPly) : 0;
    const clampedPly = Math.min(model.plyHi, Math.max(model.plyLo, safePly));
    const m = clampedPly / model.plyDiv;
    const aB = Math.max(20, evalPoly2(model.asym ? model.aBlack : model.a, m));
    const bB = Math.max(model.bMin, evalPoly2(model.asym ? model.bBlack : model.b, m));
    const aW = Math.max(20, evalPoly2(model.asym ? model.aWhite : model.a, m));
    const bW = Math.max(model.bMin, evalPoly2(model.asym ? model.bWhite : model.b, m));
    let pB = wdlSigmoid((blackCp - aB) / bB);
    let pW = wdlSigmoid((-blackCp - aW) / bW);
    const s = pB + pW;
    if (s > 1) {
      pB /= s;
      pW /= s;
    }
    const pD = Math.max(0, 1 - pB - pW);
    return {
      b: pB * 100,
      d: pD * 100,
      w: pW * 100,
      expB: (pB + 0.5 * pD) * 100,
      expW: (pW + 0.5 * pD) * 100,
    };
  }

  // Computes side-to-move WDL percentages from side-to-move cp.
  function computeStmWdl(stmCp, stmIsBlack, ply = state.ply, rule = state.rule, useCalibrated = state.nnueLoaded) {
    const blackCp = !Number.isFinite(stmCp) ? null : stmIsBlack ? stmCp : -stmCp;
    const r = computeWdlFromBlackCp(blackCp, ply, rule, useCalibrated);
    return {
      stmIsBlack: Boolean(stmIsBlack),
      win: stmIsBlack ? r.b : r.w,
      draw: r.d,
      loss: stmIsBlack ? r.w : r.b,
      exp: stmIsBlack ? r.expB : r.expW,
      b: r.b,
      d: r.d,
      w: r.w,
    };
  }

  // Largest-remainder quantization so displayed percentages strictly sum to 100.0% (totalUnits=1000) or 100% (100).
  function quantizeWdlTriplet(a, b, c, totalUnits = 1000) {
    const safe = (v) => (Number.isFinite(v) && v > 0 ? v : 0);
    const raw = [safe(a), safe(b), safe(c)];
    const sum = raw[0] + raw[1] + raw[2];
    if (sum <= 0) {
      const half = Math.floor(totalUnits / 2);
      return [half, 0, totalUnits - half];
    }
    const scaled = raw.map((v) => (v * totalUnits) / sum);
    const fl = scaled.map(Math.floor);
    const rem = totalUnits - (fl[0] + fl[1] + fl[2]);
    const order = [0, 1, 2].sort((i, j) => scaled[j] - fl[j] - (scaled[i] - fl[i]));
    for (let k = 0; k < rem; k++) fl[order[k]] += 1;
    return fl;
  }

  // Always quantize in canonical (Black, Draw, White) order so eval bar & PV displays never disagree on ties.
  function quantizeStmWdl(stmWdl, totalUnits = 1000) {
    const [bQ, dQ, wQ] = quantizeWdlTriplet(stmWdl.b, stmWdl.d, stmWdl.w, totalUnits);
    return stmWdl.stmIsBlack ? [bQ, dQ, wQ] : [wQ, dQ, bQ];
  }

  // Canonical tenths-quantized expected score (W + 0.5*D in 0..1000 tenths, i.e. 0.0..100.0)
  // so Black + White expected scores always sum to exact 100.0 without tie drift.
  function quantizeStmExpectedScoreTenths(cp, stmWdl = null) {
    if (!Number.isFinite(cp)) return 500;
    if (cp >= MATE_THRESHOLD) return 1000;
    if (cp <= -MATE_THRESHOLD) return 0;
    if (stmWdl) {
      const bExpRaw = Number.isFinite(stmWdl.b) && Number.isFinite(stmWdl.d)
        ? stmWdl.b + 0.5 * stmWdl.d
        : stmWdl.stmIsBlack
          ? stmWdl.exp
          : 100 - stmWdl.exp;
      const clampedB = Math.max(0, Math.min(100, Number.isFinite(bExpRaw) ? bExpRaw : 50));
      const bExp10 = Math.round(clampedB * 10);
      return stmWdl.stmIsBlack ? bExp10 : 1000 - bExp10;
    }
    const clamped = Math.max(0, Math.min(100, cpToLegacyWinPct(cp)));
    return Math.round(clamped * 10);
  }

  function formatWdlBrief(score, stmWdl, useCalibrated = true) {
    if (!Number.isFinite(score) || !stmWdl) return "";
    if (score >= MATE_THRESHOLD) return "100%";
    if (score <= -MATE_THRESHOLD) return "0.0%";
    const [w10] = quantizeStmWdl(stmWdl, 1000);
    if (!useCalibrated) return `${(w10 / 10).toFixed(1)}%`;
    const [wInt, dInt] = quantizeStmWdl(stmWdl, 100);
    if (dInt >= 1) return `胜${wInt}% 和${dInt}%`;
    return `胜${(w10 / 10).toFixed(1)}%`;
  }

  function formatWdlTooltip(score, stmWdl, useCalibrated = true) {
    if (!Number.isFinite(score) || !stmWdl) return "";
    if (score >= MATE_THRESHOLD) return "必胜";
    if (score <= -MATE_THRESHOLD) return "必败";
    const [w10, d10, l10] = quantizeStmWdl(stmWdl, 1000);
    if (!useCalibrated) return `胜率 ${(w10 / 10).toFixed(1)}%`;
    const exp10 = quantizeStmExpectedScoreTenths(score, stmWdl);
    return `期望 ${(exp10 / 10).toFixed(1)} · 胜 ${(w10 / 10).toFixed(1)}% · 和 ${(d10 / 10).toFixed(1)}% · 负 ${(l10 / 10).toFixed(1)}%`;
  }

  function formatScoreShort(cp, winMode = false, stmWdl = null) {
    if (!Number.isFinite(cp)) return "—";
    if (cp >= MATE_THRESHOLD) {
      const m = Math.max(1, VALUE_MATE - cp);
      return `W${m}`;
    }
    if (cp <= -MATE_THRESHOLD) {
      const m = Math.max(1, VALUE_MATE + cp);
      return `L${m}`;
    }
    if (winMode) {
      const exp10 = quantizeStmExpectedScoreTenths(cp, stmWdl);
      return (exp10 / 10).toFixed(1);
    }
    return `${cp > 0 ? "+" : ""}${cp}`;
  }

  function formatScoreLong(cp, sideToMoveIsBlack) {
    if (cp == null) return "—";
    const blackCp = sideToMoveIsBlack ? cp : -cp;
    if (blackCp >= MATE_THRESHOLD) {
      return `黑必胜 (M${Math.max(1, VALUE_MATE - blackCp)})`;
    }
    if (blackCp <= -MATE_THRESHOLD) {
      return `白必胜 (M${Math.max(1, VALUE_MATE + blackCp)})`;
    }
    return `${blackCp > 0 ? "黑优 +" : blackCp < 0 ? "白优 " : "均势 "}${blackCp === 0 ? "0" : Math.abs(blackCp)}`;
  }

  /* ---------- Rule Engine: Win Detection (Freestyle / Standard / Renju) & Forbidden Moves ---------- */
  const FIVE_DIRS = [[1, 0], [0, 1], [1, 1], [1, -1]];
  const EMPTY_FORBID_MAP = new Map();

  function inBounds(x, y) {
    return x >= 0 && x < BOARD_SIZE && y >= 0 && y < BOARD_SIZE;
  }

  function buildBoardGrid(moves) {
    const grid = new Int8Array(BOARD_SIZE * BOARD_SIZE);
    for (let i = 0; i < moves.length; i++) {
      const [x, y] = moves[i];
      grid[y * BOARD_SIZE + x] = i % 2 === 0 ? 1 : 2;
    }
    return grid;
  }

  function runBounds(grid, x, y, dx, dy, color) {
    let neg = 0;
    let nx = x - dx;
    let ny = y - dy;
    while (inBounds(nx, ny) && grid[ny * BOARD_SIZE + nx] === color) {
      neg += 1;
      nx -= dx;
      ny -= dy;
    }
    let pos = 0;
    nx = x + dx;
    ny = y + dy;
    while (inBounds(nx, ny) && grid[ny * BOARD_SIZE + nx] === color) {
      pos += 1;
      nx += dx;
      ny += dy;
    }
    return [neg, pos];
  }

  // Exact Renju Black forbidden-move classifier matching Momoku C++ (Position::isForbidden):
  // - Exact-5 overrides all forbidden rules.
  // - Overline (6+), in-line double-four, and cross-line double-four are forbidden.
  // - Double-three is verified recursively: a line counts as an open three iff it can extend
  //   to a legal (non-forbidden) straight open four not preempted by a perpendicular exact-5.
  // Returns "overline" | "double-four" | "double-three" | null.
  function getRenjuForbiddenKind(grid, x, y) {
    if (!inBounds(x, y) || grid[y * BOARD_SIZE + x] !== 0) return null;

    let hasOverline = false;
    for (let d = 0; d < 4; d++) {
      const [dx, dy] = FIVE_DIRS[d];
      const [neg, pos] = runBounds(grid, x, y, dx, dy, 1);
      const runLen = 1 + neg + pos;
      if (runLen === 5) return null; // Exact-5 overrides all forbidden rules.
      if (runLen >= 6) hasOverline = true;
    }
    if (hasOverline) return "overline";

    grid[y * BOARD_SIZE + x] = 1;
    try {
      let fours = 0;
      const openThreeCandidates = [];

      for (let d = 0; d < 4; d++) {
        const [dx, dy] = FIVE_DIRS[d];
        const f5Offsets = [];
        for (const sign of [-1, 1]) {
          for (let step = 1; step <= 4; step++) {
            const k = sign * step;
            const px = x + k * dx;
            const py = y + k * dy;
            if (!inBounds(px, py)) break;
            const cell = grid[py * BOARD_SIZE + px];
            if (cell === 2) break;
            if (cell === 0) {
              const [neg, pos] = runBounds(grid, px, py, dx, dy, 1);
              const lo = k - neg;
              const hi = k + pos;
              if (hi - lo + 1 === 5 && lo <= 0 && 0 <= hi) {
                f5Offsets.push(k);
              }
            }
          }
        }

        if (f5Offsets.length > 0) {
          f5Offsets.sort((a, b) => a - b);
          if (f5Offsets.length >= 2 && (f5Offsets.length >= 3 || f5Offsets[f5Offsets.length - 1] - f5Offsets[0] < 5)) {
            return "double-four"; // In-line double-four
          }
          fours += 1;
          if (fours >= 2) return "double-four"; // Cross-line double-four
          continue;
        }

        const f4Points = [];
        for (const sign of [-1, 1]) {
          for (let step = 1; step <= 3; step++) {
            const k = sign * step;
            const px = x + k * dx;
            const py = y + k * dy;
            if (!inBounds(px, py)) break;
            const cell = grid[py * BOARD_SIZE + px];
            if (cell === 2) break;
            if (cell === 0) {
              grid[py * BOARD_SIZE + px] = 1;
              const [neg, pos] = runBounds(grid, x, y, dx, dy, 1);
              grid[py * BOARD_SIZE + px] = 0;
              const lo = -neg;
              const hi = pos;
              if (hi - lo + 1 === 4 && lo <= k && k <= hi) {
                const lx = x + (lo - 1) * dx;
                const ly = y + (lo - 1) * dy;
                const rx = x + (hi + 1) * dx;
                const ry = y + (hi + 1) * dy;
                const lOutX = lx - dx;
                const lOutY = ly - dy;
                const rOutX = rx + dx;
                const rOutY = ry + dy;
                if (
                  inBounds(lx, ly) &&
                  inBounds(rx, ry) &&
                  grid[ly * BOARD_SIZE + lx] === 0 &&
                  grid[ry * BOARD_SIZE + rx] === 0 &&
                  (!inBounds(lOutX, lOutY) || grid[lOutY * BOARD_SIZE + lOutX] !== 1) &&
                  (!inBounds(rOutX, rOutY) || grid[rOutY * BOARD_SIZE + rOutX] !== 1)
                ) {
                  f4Points.push([px, py]);
                }
              }
            }
          }
        }
        if (f4Points.length > 0) {
          openThreeCandidates.push({ dx, dy, f4Points });
        }
      }

      if (openThreeCandidates.length < 2) return null;

      const hasPerpExactFive = (px, py, lineDx, lineDy) => {
        for (let d = 0; d < 4; d++) {
          const [odx, ody] = FIVE_DIRS[d];
          if (odx === lineDx && ody === lineDy) continue;
          const [neg, pos] = runBounds(grid, px, py, odx, ody, 1);
          if (1 + neg + pos === 5) return true;
        }
        return false;
      };

      let validThrees = 0;
      for (const cand of openThreeCandidates) {
        let ok = false;
        for (const [px, py] of cand.f4Points) {
          if (!hasPerpExactFive(px, py, cand.dx, cand.dy) && !getRenjuForbiddenKind(grid, px, py)) {
            ok = true;
            break;
          }
        }
        if (ok) {
          validThrees += 1;
          if (validThrees >= 2) return "double-three";
        }
      }
      return null;
    } finally {
      grid[y * BOARD_SIZE + x] = 0;
    }
  }

  let forbidCacheKey = "";
  let forbidCacheMap = EMPTY_FORBID_MAP;

  function getForbiddenMap(moves, rule = state.rule) {
    if (rule !== "renju" || moves.length % 2 !== 0) return EMPTY_FORBID_MAP;
    const blackCount = Math.ceil(moves.length / 2);
    if (blackCount < 4) return EMPTY_FORBID_MAP;
    const key = `${rule}|${movesKey(moves)}`;
    if (key === forbidCacheKey) return forbidCacheMap;

    const grid = buildBoardGrid(moves);
    const map = new Map();
    for (let y = 0; y < BOARD_SIZE; y++) {
      for (let x = 0; x < BOARD_SIZE; x++) {
        if (grid[y * BOARD_SIZE + x] !== 0) continue;
        const kind = getRenjuForbiddenKind(grid, x, y);
        if (kind) map.set(`${x},${y}`, kind);
      }
    }
    forbidCacheKey = key;
    forbidCacheMap = map;
    return map;
  }

  function detectOutcome(moves, rule = state.rule) {
    const effRule = normalizeRule(rule);
    if (moves.length >= 9) {
      const grid = buildBoardGrid(moves);
      const lastIdx = moves.length - 1;
      const [lx, ly] = moves[lastIdx];
      const color = lastIdx % 2 === 0 ? 1 : 2;
      const exactFive = effRule === "standard" || (effRule === "renju" && color === 1);
      for (const [dx, dy] of FIVE_DIRS) {
        const line = [[lx, ly]];
        for (const sign of [-1, 1]) {
          let nx = lx + sign * dx;
          let ny = ly + sign * dy;
          while (inBounds(nx, ny) && grid[ny * BOARD_SIZE + nx] === color) {
            line.push([nx, ny]);
            nx += sign * dx;
            ny += sign * dy;
          }
        }
        if (exactFive ? line.length === 5 : line.length >= 5) {
          return { winner: color === 1 ? "black" : "white", line, reason: "five" };
        }
      }
    }
    if (moves.length >= BOARD_SIZE * BOARD_SIZE) {
      return { winner: "draw", line: [], reason: "draw" };
    }
    if (effRule === "renju" && moves.length % 2 === 0 && Math.ceil(moves.length / 2) >= 4) {
      const emptyCount = BOARD_SIZE * BOARD_SIZE - moves.length;
      const forbidMap = getForbiddenMap(moves, effRule);
      if (forbidMap.size >= emptyCount) {
        return { winner: "white", line: [], reason: "no-legal" };
      }
    }
    return null;
  }

  /* ---------- Application State ---------- */
  const state = {
    engineReady: false,
    nnueLoaded: false,
    nnueName: "",
    hasPthreads: false,
    variant: "",
    isa: "",
    maxThreads: 1,

    // Board & variation state
    mainMoves: [],       // [[x,y], ...]
    branchMoves: null,   // null when on main line; otherwise full move array of active variation
    branchOrigin: 0,     // ply where variation diverged
    ply: 0,              // visible move count in active line
    scoresByKey: new Map(), // key("x,y ...") -> { blackCp, ply, rule, nnueLoaded }

    // Modes & toggles
    rule: "freestyle",   // 'freestyle' | 'standard' | 'renju'
    mode: "analyze",     // 'analyze' | 'play-black' | 'play-white' | 'ai-vs-ai'
    analyzing: false,
    thinking: false,
    aiPlaying: false,    // true specifically while AI is computing a move/swap to play on the board
    multiPV: 4,
    movetime: 2000,
    maxDepth: 0,
    threads: 1,
    userTouchedThreads: false,
    hash: 128,
    userTouchedHash: false,
    hashSeq: 0,
    hardwareConcurrency: 0,
    deviceMemory: null,
    swap1: false,
    swap1ResolvedKey: null, // 1-ply movesKey where Swap1 was already exercised (prevents re-swap loops)
    showForbidden: true,
    showEval: true,      // user-controlled visibility for candidate overlays, PV info, and score curve
    showEvalBar: true,   // independent visibility for board-top win-rate bar (decoupled from analysis & AI play)
    renjuStaged: { black: null, white: null }, // staged local Renju dual-weight buffers before pair load
    renjuLastBuffers: { black: null, white: null }, // latest committed/in-flight Renju pair buffers for slot replacement
    showNumbers: true,
    showCand: true,
    showPolicy: false,
    showTopPv: false,
    useRawCoords: false,
    theme: "dark",
    hoverCell: null,       // [x, y] desktop pointer hover cell on board canvas

    // Live analysis output for current seq
    seq: 0,
    searchStmIsBlack: true, // side-to-move captured when current search seq started
    searchPly: 0,           // ply captured when current search seq started
    searchRule: "freestyle",// rule captured when current search seq started
    lastAiEval: null,       // { blackCp, ply, rule, nnueLoaded } held across 120ms inter-move gap in ai-vs-ai
    pvMap: new Map(),      // multipv(1..K) -> { rank, depth, seldepth, score, bound, nodes, nps, time, pv, stmIsBlack }
    hoverPvMove: null,     // temporary hover preview ("x,y") on pointer devices
    pinnedPvMove: null,    // click-toggled PV continuation preview ("x,y") on board
    pvFrozen: false,       // freezes PV table row updates while pointer hovers/presses over #pv-tbody
    pvDirtyWhileFrozen: false,
    evalInfo: null,        // { cp, w, d, l, nnue } from side-to-move perspective
    policyList: [],        // [{ x, y, pm }]
    latestStats: { depth: null, seldepth: null, nodes: null, nps: null, time: null },
    playTimer: null,
    aiNextTimer: null,
    logs: [],
  };

  function activeLine() {
    return state.branchMoves || state.mainMoves;
  }

  function currentMoves() {
    return activeLine().slice(0, state.ply);
  }

  function movesKey(moves) {
    return moves.map(([x, y]) => `${x},${y}`).join(" ");
  }

  function isSwap1Available(moves) {
    return Boolean(
      state.swap1 &&
      moves.length === 1 &&
      state.swap1ResolvedKey !== movesKey(moves)
    );
  }

  function isBlackTurn() {
    return state.ply % 2 === 0;
  }

  function isHumanVsAiMode() {
    return state.mode === "play-black" || state.mode === "play-white";
  }

  function isAiTurn(moves) {
    if (detectOutcome(moves)) return false;
    const blackToMove = moves.length % 2 === 0;
    if (state.mode === "ai-vs-ai") return true;
    if (state.mode === "play-black") return !blackToMove;
    if (state.mode === "play-white") return blackToMove;
    return false;
  }

  /* ---------- Worker communication ---------- */
  const variantOverride = new URLSearchParams(location.search).get("variant") || "auto";
  let activeVariantOverride = variantOverride;
  const MAX_WORKER_RESTARTS = 2;
  const MAX_BOOT_RETRIES = 2;
  const BOOT_FIRST_MSG_TIMEOUT_MS = 10000;
  const BOOT_READY_TIMEOUT_MS = 38000;
  let workerRestartCount = 0;
  let workerBootRetryCount = 0;
  let workerBootReceivedMsg = false;
  let workerFirstMsgTimer = null;
  let workerReadyTimer = null;
  let workerBootStartedAtMs = 0;
  let worker = null;

  function buildWorkerUrl(variant = activeVariantOverride, retryIdx = 0) {
    const params = new URLSearchParams();
    if (variant && variant !== "auto") params.set("variant", variant);
    if (ASSET_VERSION) params.set("v", ASSET_VERSION);
    if (retryIdx > 0) params.set("retry", String(retryIdx));
    return params.toString() ? `./worker.js?${params}` : "./worker.js";
  }

  function clearWorkerBootTimers() {
    if (workerFirstMsgTimer !== null) {
      clearTimeout(workerFirstMsgTimer);
      workerFirstMsgTimer = null;
    }
    if (workerReadyTimer !== null) {
      clearTimeout(workerReadyTimer);
      workerReadyTimer = null;
    }
  }

  function terminateActiveWorker() {
    if (!worker) return;
    worker.onmessage = null;
    worker.onerror = null;
    worker.onmessageerror = null;
    try {
      worker.terminate();
    } catch {}
    worker = null;
  }

  function failWorkerBoot(message) {
    clearWorkerBootTimers();
    terminateActiveWorker();
    state.engineReady = false;
    state.thinking = false;
    setAiPlaying(false);
    $("badge-wasm").innerHTML = `<span class="dot dot-err"></span><span>启动超时</span>`;
    $("search-state").textContent = "启动超时";
    appendLog("[BOOT TIMEOUT] " + message);
    showToast(message);
  }

  function startWorkerBoot(variant = activeVariantOverride, { isRetry = false, statusText = null } = {}) {
    clearWorkerBootTimers();
    if (!isRetry || !workerBootStartedAtMs) {
      workerBootStartedAtMs = performance.now();
    }
    activeVariantOverride = variant;
    workerBootReceivedMsg = false;
    terminateActiveWorker();
    if (statusText) {
      $("badge-wasm").innerHTML = `<span class="dot dot-info"></span><span>${esc(statusText)}</span>`;
    }
    createWorker(buildWorkerUrl(variant, isRetry ? workerBootRetryCount : 0));
    worker.postMessage({
      type: "init",
      variant,
      wasmBaseUrl: "./wasm",
      rule: state.rule,
      searchParams: getActiveSearchParamOverrides(state.rule),
    });

    // Safari Private Browsing can occasionally stall a newly spawned Worker or nested pthread
    // behind its ephemeral Service Worker; watch both first-message and ready deadlines so the
    // UI automatically terminates the wedged Worker and recovers (falling back to single-thread
    // SIMD if nested pthreads stall) instead of hanging forever.
    workerFirstMsgTimer = setTimeout(() => {
      if (state.engineReady || workerBootReceivedMsg) return;
      if (workerBootRetryCount < MAX_BOOT_RETRIES) {
        workerBootRetryCount += 1;
        const nextVariant =
          workerBootRetryCount >= MAX_BOOT_RETRIES && activeVariantOverride === "auto"
            ? "single-auto"
            : activeVariantOverride;
        appendLog(`[BOOT RETRY ${workerBootRetryCount}/${MAX_BOOT_RETRIES}] Worker unresponsive after ${BOOT_FIRST_MSG_TIMEOUT_MS}ms; retrying (${nextVariant})`);
        startWorkerBoot(nextVariant, {
          isRetry: true,
          statusText: nextVariant === "single-auto" ? "切换单核引擎重试…" : "引擎启动超时，正在重试…",
        });
      } else {
        failWorkerBoot("引擎启动超时（无响应），请刷新重试或退出无痕模式");
      }
    }, BOOT_FIRST_MSG_TIMEOUT_MS);

    workerReadyTimer = setTimeout(() => {
      if (state.engineReady) return;
      if (activeVariantOverride === "auto" && workerBootRetryCount < MAX_BOOT_RETRIES) {
        workerBootRetryCount += 1;
        appendLog(`[BOOT FALLBACK] Engine did not reach ready within ${BOOT_READY_TIMEOUT_MS}ms; terminating worker and retrying single-auto`);
        startWorkerBoot("single-auto", { isRetry: true, statusText: "多线程启动超时，切换单核…" });
      } else {
        failWorkerBoot("WASM 引擎加载超时，请刷新重试");
      }
    }, BOOT_READY_TIMEOUT_MS);
  }

  function setAiPlaying(active, label = "AI 思考中…") {
    state.aiPlaying = Boolean(active);
    const chip = $("ai-thinking-chip");
    if (!chip) return;
    const textEl = $("ai-thinking-text");
    if (textEl && label) textEl.textContent = label;
    chip.classList.toggle("hidden", !state.aiPlaying);
  }

  function appendLog(line) {
    state.logs.push(line);
    if (state.logs.length > 200) state.logs.shift();
    const el = $("engine-log");
    if (!el.classList.contains("hidden")) {
      el.textContent = state.logs.join("\n");
      el.scrollTop = el.scrollHeight;
    }
  }

  function restartWorker(reason) {
    if (workerRestartCount >= MAX_WORKER_RESTARTS) return false;
    workerRestartCount += 1;
    clearTimeout(state.aiNextTimer);
    clearWorkerBootTimers();
    workerBootRetryCount = 0;
    state.engineReady = false;
    state.thinking = false;
    setAiPlaying(false);
    state.nnueLoaded = false;
    state.nnueName = "";
    abortActiveWeightDownload();
    clearPendingReadyWeight();
    activeWeightAutoLoadRule = null;
    activeWeightAutoLoadEpoch = 0;
    weightAutoLoadAttemptedRule = null;
    weightLoadEpoch += 1;
    restoreNnueBadge();
    refreshLabBadgesAndHeader();
    state.renjuStaged = { black: null, white: null };
    state.renjuLastBuffers = { black: null, white: null };
    pendingWeightCaches.clear();
    latestWeightLoadId = ++nextWeightLoadId;
    state.seq += 1;
    clearTransientAnalysis();
    $("badge-wasm").innerHTML = `<span class="dot dot-info"></span><span>正在重启引擎…</span>`;
    $("search-state").textContent = "正在重启引擎…";
    appendLog(`[RESTART ${workerRestartCount}/${MAX_WORKER_RESTARTS}] ${reason}`);
    showToast(`引擎异常，正在自动重启 (${workerRestartCount}/${MAX_WORKER_RESTARTS})…`);
    startWorkerBoot(activeVariantOverride);
    initWeightAutoLoad(state.rule);
    return true;
  }

  function handleWorkerError(event) {
    const msg = event?.message || "引擎工作线程异常中断";
    appendLog("[WORKER ERROR] " + msg);
    if (state.engineReady && restartWorker(msg)) return;
    if (!state.engineReady && workerBootRetryCount < MAX_BOOT_RETRIES) {
      workerBootRetryCount += 1;
      const nextVariant =
        workerBootRetryCount >= MAX_BOOT_RETRIES && activeVariantOverride === "auto"
          ? "single-auto"
          : activeVariantOverride;
      appendLog(`[BOOT ERROR RETRY ${workerBootRetryCount}/${MAX_BOOT_RETRIES}] Retrying worker (${nextVariant})`);
      startWorkerBoot(nextVariant, {
        isRetry: true,
        statusText: nextVariant === "single-auto" ? "切换单核引擎重试…" : "引擎加载出错，正在重试…",
      });
      return;
    }
    clearWorkerBootTimers();
    terminateActiveWorker();
    state.engineReady = false;
    state.thinking = false;
    setAiPlaying(false);
    $("badge-wasm").innerHTML = `<span class="dot dot-err"></span><span>引擎错误</span>`;
    $("search-state").textContent = "引擎异常";
    showToast(`引擎异常：${msg}`);
  }

  function handleWorkerMessageError() {
    clearWorkerBootTimers();
    state.thinking = false;
    setAiPlaying(false);
    $("search-state").textContent = "通信异常";
    appendLog("[WORKER MESSAGE ERROR]");
    showToast("引擎消息解析失败");
  }

  function handleWorkerMessage(event) {
    const msg = event.data;
    if (!msg) return;
    workerBootReceivedMsg = true;

    if (msg.type === "mtFallback") {
      if (state.engineReady || activeVariantOverride === "single-auto") return;
      appendLog(`[MT FALLBACK] ${msg.variant || "multi"} stalled (${msg.reason || "timeout"}); terminating worker and retrying single-auto`);
      workerBootRetryCount = Math.min(workerBootRetryCount + 1, MAX_BOOT_RETRIES);
      startWorkerBoot("single-auto", { isRetry: true, statusText: "多线程受限，切换单核引擎…" });
      return;
    }

    if (msg.type === "status") {
      $("badge-wasm").innerHTML = `<span class="dot dot-info"></span><span>${esc(msg.text)}</span>`;
      return;
    }

    if (msg.type === "log") {
      appendLog(msg.line);
      return;
    }

    if (msg.type === "error") {
      appendLog("[ERROR] " + msg.error);
      if (msg.fatal && state.engineReady && restartWorker(msg.error)) return;
      clearWorkerBootTimers();
      state.thinking = false;
      setAiPlaying(false);
      $("badge-wasm").innerHTML = `<span class="dot dot-err"></span><span>引擎错误</span>`;
      $("search-state").textContent = "引擎错误";
      showToast(msg.error);
      return;
    }

    if (msg.type === "ready") {
      clearWorkerBootTimers();
      state.engineReady = true;
      state.hasPthreads = msg.hasPthreads;
      state.variant = msg.variant;
      state.isa = msg.isa;
      state.maxThreads = msg.maxThreads;
      state.hardwareConcurrency = msg.hardwareConcurrency || 0;
      state.deviceMemory = msg.deviceMemory || null;
      const defaultThreads = Math.max(1, Math.min(state.maxThreads, msg.threads || state.maxThreads));
      if (!state.userTouchedThreads) {
        state.threads = defaultThreads;
      } else {
        state.threads = Math.max(1, Math.min(state.maxThreads, state.threads));
      }
      const actualHash = typeof msg.hash === "number" && msg.hash >= 0 ? msg.hash : 32;
      if (!state.userTouchedHash) {
        state.hash = actualHash;
      }

      const isRelaxed = msg.variant.includes("relaxed");
      state.simdShort = isRelaxed ? "Relaxed-SIMD" : msg.variant.includes("simd128") ? "SIMD128" : "Scalar";
      updateWasmBadge();
      updateDiagRuntime();

      renderThreadControls();
      $("threads-hint").textContent = state.hasPthreads
        ? `(${state.maxThreads} 核上限)`
        : msg.crossOriginIsolated
        ? "(单线程变体)"
        : "(需 HTTPS + COOP/COEP)";

      const hashHint =
        !state.userTouchedHash && msg.hashFallback
          ? `(${msg.hashReason ? `${msg.hashReason}，已回退 ` : "已回退 "}${actualHash}M)`
          : "";
      syncHashControls(hashHint);

      let mergedTune = null;
      if (Array.isArray(msg.tuneParams)) {
        mergedTune = mergeEngineTuneParams(normalizeRule(msg.rule || state.rule), msg.tuneParams);
      }

      // Sync only user options actually modified before WASM finished initializing so
      // tweaking MultiPV/Swap1 never re-sends Hash and clears startup fallback hints.
      const syncOpts = {};
      if (normalizeRule(msg.rule) !== state.rule) syncOpts.rule = state.rule;
      if (state.hash !== actualHash) syncOpts.hash = state.hash;
      if (state.multiPV !== 4) syncOpts.multiPV = state.multiPV;
      if (state.swap1) syncOpts.swap1 = state.swap1;
      if (state.threads !== defaultThreads) syncOpts.threads = state.threads;
      const effectiveOverrides = getActiveSearchParamOverrides(state.rule);
      if (
        normalizeRule(msg.rule) !== state.rule ||
        needsInitialSearchParamSync(msg.tuneParams, effectiveOverrides, state.rule)
      ) {
        syncOpts.searchParams = effectiveOverrides;
        syncOpts.replaceSearchParams = true;
      }
      cancelPendingSearchParamSync();
      if (Object.keys(syncOpts).length > 0) {
        const nextSeq = ++state.seq;
        if (syncOpts.hash != null) state.hashSeq = nextSeq;
        worker.postMessage({
          type: "options",
          seq: nextSeq,
          options: syncOpts,
        });
      }
      refreshLabBadgesAndHeader();
      if (isLabSheetOpen() && mergedTune && (mergedTune.schemaChanged || mergedTune.overridesChanged)) {
        renderLabContent();
      }

      const e2eMs = workerBootStartedAtMs ? Math.round(performance.now() - workerBootStartedAtMs) : null;
      const timingText = msg.timings
        ? `, startup=${msg.timings.totalMs}ms${e2eMs !== null ? ` (e2e=${e2eMs}ms, ` : " ("}fetch=${msg.timings.fetchMs}ms, compile=${msg.timings.compileMs}ms, pool=${msg.timings.poolMs}ms, setup=${msg.timings.setupMs}ms)`
        : e2eMs !== null
          ? `, startup e2e=${e2eMs}ms`
          : "";
      appendLog(
        `Engine ready: ${msg.variant} (${msg.isa}), rule=${state.rule}, pthreads=${msg.hasPthreads}, threads=${state.threads}/${state.maxThreads}, hash=${actualHash}MB${msg.hashFallback ? ` (fallback: ${msg.hashReason || "low memory"})` : ""}${timingText}`
      );
      maybeShowPerfHint(msg);
      flushOrStartWeightAutoLoad();
      return;
    }

    if (msg.type === "optionsApplied") {
      if (Array.isArray(msg.tuneParams)) {
        const merged = mergeEngineTuneParams(normalizeRule(msg.rule || state.rule), msg.tuneParams);
        refreshLabBadgesAndHeader();
        if (isLabSheetOpen()) {
          if (merged.schemaChanged || merged.overridesChanged) {
            renderLabContent();
          } else {
            renderLabPresets();
            renderLabGroupTabs();
            renderLabGroupBanner();
          }
        }
      }
      if (typeof msg.hash === "number" && msg.hash >= 0) {
        if (msg.seq && state.hashSeq && msg.seq !== state.hashSeq) return;
        state.hash = msg.hash;
        const hint = msg.hashFallback ? `(内存不足，已回退 ${msg.hash}M)` : "";
        syncHashControls(hint);
        updateDiagRuntime();
        if (msg.hashFallback) {
          showToast(`内存不足，置换表已自动回退至 ${msg.hash}M`);
        }
      }
      return;
    }

    if (msg.type === "weightLoaded") {
      const msgRule = msg.rule ? normalizeRule(msg.rule) : state.rule;
      const loadId = msg.loadId || 0;
      const toCache = loadId ? pendingWeightCaches.get(loadId) || null : null;
      if (loadId) pendingWeightCaches.delete(loadId);

      if (msg.stale || msgRule !== state.rule || (loadId && loadId !== latestWeightLoadId)) {
        return;
      }
      $("weight-prog-wrap").classList.add("hidden");
      const meta = getRuleMeta(msgRule);
      if (msg.ok) {
        if (toCache) {
          if (toCache.dual && toCache.black && toCache.white) {
            const [bSpec, wSpec] = meta.weights;
            const now = Date.now();
            idbSetMany([
              [bSpec.idbKey, { name: toCache.black.name, buffer: toCache.black.buffer, savedAt: now }],
              [wSpec.idbKey, { name: toCache.white.name, buffer: toCache.white.buffer, savedAt: now }],
            ]);
          } else if (!toCache.dual && toCache.buffer) {
            const spec = meta.weights[0];
            idbSet(spec.idbKey, { name: toCache.name, buffer: toCache.buffer, savedAt: Date.now() });
          }
        }
        state.nnueLoaded = true;
        state.nnueName = msg.name;
        state.lastAiEval = null;
        if (msg.dual) {
          updateRenjuSlotButtons(msg.blackName, msg.whiteName);
        }
        setNnueBadge("pill-ok", "NNUE");
        const mb = (msg.bytes / (1024 * 1024)).toFixed(2);
        $("weight-status").innerHTML = msg.dual
          ? `已加载有禁手双权重：<code class="mono">${esc(msg.blackName || "black")}</code> + <code class="mono">${esc(msg.whiteName || "white")}</code>（共 ${mb} MB，已缓存）`
          : `已加载 <code class="mono">${esc(msg.name)}</code>（${mb} MB，已缓存）`;
        showToast(`${meta.label} Mix9SVQ NNUE 权重加载完成`);
        refreshLabBadgesAndHeader();
        triggerEngineForPosition();
      } else {
        if (msg.unloaded) {
          state.nnueLoaded = false;
          state.nnueName = "";
          state.lastAiEval = null;
          if (msgRule === "renju") {
            state.renjuStaged = { black: null, white: null };
            state.renjuLastBuffers = { black: null, white: null };
            updateRenjuSlotButtons();
          }
        }
        if (!toCache) {
          clearRuleWeightCache(msgRule);
        }
        if (!state.nnueLoaded) {
          setNnueBadge("pill-err", "权重未加载", true);
        } else {
          restoreNnueBadge();
        }
        refreshLabBadgesAndHeader();
        $("weight-status").textContent = `权重加载失败：${msg.error}`;
        showToast(`权重加载失败：${msg.error}`);
        triggerEngineForPosition();
      }
      return;
    }

    if (msg.type === "weightUnloaded") {
      if (msg.stale || (msg.rule && normalizeRule(msg.rule) !== state.rule)) return;
      state.nnueLoaded = false;
      state.nnueName = "";
      state.lastAiEval = null;
      if (state.rule === "renju") {
        state.renjuStaged = { black: null, white: null };
        state.renjuLastBuffers = { black: null, white: null };
        updateRenjuSlotButtons();
      }
      setNnueBadge("pill-err", "权重未加载", true);
      const meta = getRuleMeta(state.rule);
      $("weight-status").textContent = meta.dualWeight
        ? "NNUE 权重未加载（有禁手需导入黑/白两份 .bin.lz4 权重）"
        : "NNUE 权重未加载（可点击或拖入本地 .bin.lz4 权重）";
      refreshLabBadgesAndHeader();
      triggerEngineForPosition();
      return;
    }

    if (msg.type === "eval") {
      if (msg.seq !== state.seq) return;
      parseEvalLine(msg.line);
      renderEvalBar();
      return;
    }

    if (msg.type === "policy") {
      if (msg.seq !== state.seq) return;
      parsePolicyLine(msg.line);
      renderBoard();
      return;
    }

    if (msg.type === "info") {
      if (msg.seq !== state.seq) return;
      parseInfoLine(msg.line, msg.stmIsBlack);
      scheduleAnalysisRender();
      return;
    }

    if (msg.type === "analysisDone") {
      if (msg.seq !== state.seq) return;
      state.thinking = false;
      $("search-state").textContent = "分析完成";
      flushAnalysisRender();
      return;
    }

    if (msg.type === "aiMove") {
      if (msg.seq !== state.seq) return;
      state.thinking = false;
      setAiPlaying(false);
      $("search-state").textContent = "落子完成";
      cancelAnalysisRender();
      if (msg.move === "swap") {
        const curMoves = currentMoves();
        if (curMoves.length === 1) {
          state.swap1ResolvedKey = movesKey(curMoves);
        }
        if (state.mode === "ai-vs-ai") {
          showToast("白方选择交换先后手 (Swap1)，由原黑方执白继续落子！");
          $("search-state").textContent = "已换手，白方思考中…";
          setAiPlaying(true, "AI 思考中…");
          state.seq += 1;
          clearTransientAnalysis();
          renderAll();
          state.aiNextTimer = setTimeout(() => triggerEngineForPosition(), 120);
          return;
        }
        if (state.mode === "play-black") {
          showToast("AI 选择交换先后手 (Swap1)！已切换为由你执白落子");
          setMode("play-white", false);
          return;
        }
        if (state.mode === "play-white") {
          showToast("AI 选择交换先后手 (Swap1)！已切换为由你执黑，AI 执白落子");
          setMode("play-black", false);
          return;
        }
        showToast("AI 评估黑方占优，选择交换先后手 (Swap1)！再次点击「AI 落子」可由白方落子");
        if (state.mode === "analyze" && state.analyzing) {
          triggerEngineForPosition();
        } else {
          renderAll();
        }
        return;
      }
      const parsed = parseCoordToken(msg.move);
      if (parsed) {
        playMove(parsed[0], parsed[1], true);
      }
      return;
    }
  }

  function createWorker(url = buildWorkerUrl()) {
    worker = new Worker(url);
    worker.onerror = handleWorkerError;
    worker.onmessageerror = handleWorkerMessageError;
    worker.onmessage = handleWorkerMessage;
  }

  /* ---------- Parsing engine output lines ---------- */
  function parseEvalLine(line) {
    // info eval cp <cp> wdl <w> <d> <l> nnue <0|1>
    const m = /info eval cp (-?\d+) wdl (\d+) (\d+) (\d+) nnue (\d)/.exec(line);
    if (!m) return;
    state.evalInfo = {
      cp: Number(m[1]),
      w: Number(m[2]),
      d: Number(m[3]),
      l: Number(m[4]),
      nnue: m[5] === "1",
    };
  }

  function parsePolicyLine(line) {
    // info policy nnue <0|1> x,y:pm ...
    const parts = line.trim().split(/\s+/);
    const out = [];
    for (let i = 4; i < parts.length; i++) {
      const [coord, pmStr] = parts[i].split(":");
      const xy = parseCoordToken(coord || "");
      const pm = Number(pmStr);
      if (xy && Number.isFinite(pm)) {
        out.push({ x: xy[0], y: xy[1], pm });
      }
    }
    state.policyList = out;
  }

  function parseInfoLine(line, msgStmIsBlack) {
    const ws = line.trim().split(/\s+/);
    const pvIdx = ws.indexOf("pv");
    const limit = pvIdx >= 0 ? pvIdx : ws.length;
    let depth = null;
    let seldepth = null;
    let multipv = 1;
    let score = null;
    let bound = "";
    let nodes = null;
    let nps = null;
    let time = null;

    for (let i = 1; i < limit; ) {
      const k = ws[i];
      if (k === "depth" && i + 1 < limit) { depth = Number(ws[i + 1]); i += 2; }
      else if (k === "seldepth" && i + 1 < limit) { seldepth = Number(ws[i + 1]); i += 2; }
      else if (k === "multipv" && i + 1 < limit) { multipv = Number(ws[i + 1]); i += 2; }
      else if (k === "score" && i + 2 < limit) { score = Number(ws[i + 2]); i += 3; }
      else if (k === "lowerbound" || k === "upperbound") { bound = k; i += 1; }
      else if (k === "nodes" && i + 1 < limit) { nodes = Number(ws[i + 1]); i += 2; }
      else if (k === "nps" && i + 1 < limit) { nps = Number(ws[i + 1]); i += 2; }
      else if (k === "time" && i + 1 < limit) { time = Number(ws[i + 1]); i += 2; }
      else { i += 1; }
    }

    const pv = [];
    if (pvIdx >= 0) {
      for (let i = pvIdx + 1; i < ws.length; i++) {
        const xy = parseCoordToken(ws[i]);
        if (xy) pv.push(xy);
      }
    }

    if (depth != null) state.latestStats.depth = depth;
    if (seldepth != null) state.latestStats.seldepth = seldepth;
    if (nodes != null) state.latestStats.nodes = nodes;
    if (nps != null) state.latestStats.nps = nps;
    if (time != null) state.latestStats.time = time;

    if (pv.length > 0 && Number.isFinite(score)) {
      // Remove stale lower-depth entry if the same root move changed rank on a deeper iteration.
      const [fx, fy] = pv[0];
      for (const [r, prev] of state.pvMap.entries()) {
        if (r !== multipv && prev.pv?.length && prev.pv[0][0] === fx && prev.pv[0][1] === fy && (prev.depth ?? -1) < (depth ?? 0)) {
          state.pvMap.delete(r);
        }
      }
      const stmIsBlack = typeof msgStmIsBlack === "boolean" ? msgStmIsBlack : state.searchStmIsBlack;
      const evalPly = state.searchPly;
      const evalRule = state.searchRule;
      const evalNnue = typeof state.evalInfo?.nnue === "boolean" ? state.evalInfo.nnue : state.nnueLoaded;
      state.pvMap.set(multipv, {
        rank: multipv,
        depth,
        seldepth,
        score,
        bound,
        nodes,
        nps,
        time,
        pv,
        stmIsBlack,
        ply: evalPly,
        rule: evalRule,
        nnueLoaded: evalNnue,
      });
      if (multipv === 1) {
        for (const r of state.pvMap.keys()) {
          if (r > state.multiPV) state.pvMap.delete(r);
        }
        const blackCp = stmIsBlack ? score : -score;
        const evalEntry = { blackCp, ply: evalPly, rule: evalRule, nnueLoaded: evalNnue };
        if (evalPly > 0) {
          state.scoresByKey.set(movesKey(currentMoves()), evalEntry);
        }
        if (state.mode === "ai-vs-ai" || isHumanVsAiMode()) {
          state.lastAiEval = evalEntry;
        }
      }
    }
  }

  /* ---------- Weight loading (IndexedDB -> 6x Range parallel ./weights/ -> local picker) ---------- */
  const RANGE_CONCURRENCY = 6;
  const RANGE_CHUNK_BYTES = 1024 * 1024; // 1 MiB work-stealing chunks (~10 chunks for 9.6 MiB)
  const RANGE_MAX_RETRIES = 3;
  const RANGE_CHUNK_STALL_MS = 15000;

  const pendingWeightCaches = new Map();
  let nextWeightLoadId = 0;
  let latestWeightLoadId = 0;
  let activeWeightDownloadCtrl = null;
  let activeWeightDownloadRule = null;
  let activeWeightAutoLoadRule = null;
  let activeWeightAutoLoadEpoch = 0;
  let weightAutoLoadAttemptedRule = null;
  let pendingReadyWeight = null;
  let weightLoadEpoch = 0;
  const renjuSlotEpoch = { black: 0, white: 0 };

  function clearPendingReadyWeight() {
    pendingReadyWeight = null;
  }

  const ICON_WARN_EXCL =
    '<svg class="pill-icon" viewBox="0 0 24 24" aria-hidden="true"><circle cx="12" cy="12" r="9.5"/><line x1="12" y1="7.5" x2="12" y2="13"/><circle cx="12" cy="16.5" r="0.9" fill="currentColor" stroke="none"/></svg>';

  function setNnueBadge(cls, text, warnIcon = false) {
    const el = $("badge-nnue");
    el.className = `status-pill board-nnue-pill ${cls}`;
    el.innerHTML = `${warnIcon ? ICON_WARN_EXCL : '<span class="dot"></span>'}<span>${esc(text)}</span>`;
  }

  function restoreNnueBadge() {
    if (state.nnueLoaded) {
      setNnueBadge("pill-ok", "NNUE");
    } else {
      setNnueBadge("pill-err", "权重未加载", true);
    }
  }

  function abortActiveWeightDownload() {
    if (activeWeightDownloadCtrl) {
      activeWeightDownloadCtrl.abort();
      activeWeightDownloadCtrl = null;
    }
    activeWeightDownloadRule = null;
  }

  async function clearRuleWeightCache(rule = state.rule) {
    const meta = getRuleMeta(rule);
    for (const spec of meta.weights) {
      await idbDelete(spec.idbKey);
      if (spec.legacyIdbKey) await idbDelete(spec.legacyIdbKey);
    }
  }

  function updateRenjuSlotButtons(loadedBlackName = null, loadedWhiteName = null) {
    const bBtn = $("btn-pick-weight-black");
    const wBtn = $("btn-pick-weight-white");
    if (!bBtn || !wBtn) return;
    const bName = state.renjuStaged.black?.name || loadedBlackName || state.renjuLastBuffers.black?.name || null;
    const wName = state.renjuStaged.white?.name || loadedWhiteName || state.renjuLastBuffers.white?.name || null;
    bBtn.textContent = bName ? "黑方权重 ✓" : "黑方权重…";
    wBtn.textContent = wName ? "白方权重 ✓" : "白方权重…";
    bBtn.title = bName ? `黑方权重：${bName}` : "选择有禁手黑方 Mix9SVQ 权重";
    wBtn.title = wName ? `白方权重：${wName}` : "选择有禁手白方 Mix9SVQ 权重";
  }

  async function sendWeightBuffer(buffer, name, rule = state.rule, saveToCache = true) {
    const targetRule = normalizeRule(rule);
    if (targetRule !== state.rule) return false;
    if (!state.engineReady) {
      pendingReadyWeight = { rule: targetRule, dual: false, name, buffer, saveToCache };
      $("weight-prog-wrap").classList.add("hidden");
      setNnueBadge("pill-err", "NNUE 待载入");
      $("weight-status").textContent = `${name} 已就绪，等待引擎启动完成后自动载入…`;
      return true;
    }
    clearPendingReadyWeight();
    const loadId = ++nextWeightLoadId;
    latestWeightLoadId = loadId;
    if (saveToCache) {
      pendingWeightCaches.set(loadId, { rule: targetRule, dual: false, name, buffer: buffer.slice(0) });
    }
    setNnueBadge("pill-err", "NNUE 加载中");
    $("weight-status").textContent = `正在解压并初始化 ${name}…`;
    worker.postMessage({ type: "loadWeight", loadId, rule: targetRule, name, buffer }, [buffer]);
    return true;
  }

  async function sendWeightPairBuffers(blackBuffer, blackName, whiteBuffer, whiteName, rule = state.rule, saveToCache = true) {
    const targetRule = normalizeRule(rule);
    if (targetRule !== state.rule) return false;
    if (!state.engineReady) {
      // Preserve reusable copies in renjuLastBuffers so sequential single-slot picks before
      // engine ready retain the newly chosen opposite slot instead of falling back to IDB.
      state.renjuLastBuffers = {
        black: { name: blackName, buffer: blackBuffer.slice(0) },
        white: { name: whiteName, buffer: whiteBuffer.slice(0) },
      };
      pendingReadyWeight = {
        rule: targetRule,
        dual: true,
        blackName,
        blackBuffer,
        whiteName,
        whiteBuffer,
        saveToCache,
      };
      updateRenjuSlotButtons();
      $("weight-prog-wrap").classList.add("hidden");
      setNnueBadge("pill-err", "NNUE 待载入");
      $("weight-status").textContent = `有禁手黑/白双权重已就绪，等待引擎启动完成后自动载入…`;
      return true;
    }
    clearPendingReadyWeight();
    const loadId = ++nextWeightLoadId;
    latestWeightLoadId = loadId;
    const pairName = `${blackName} + ${whiteName}`;
    const blackCopy = blackBuffer.slice(0);
    const whiteCopy = whiteBuffer.slice(0);
    state.renjuLastBuffers = {
      black: { name: blackName, buffer: blackCopy },
      white: { name: whiteName, buffer: whiteCopy },
    };
    if (saveToCache) {
      pendingWeightCaches.set(loadId, {
        rule: targetRule,
        dual: true,
        name: pairName,
        black: { name: blackName, buffer: blackCopy },
        white: { name: whiteName, buffer: whiteCopy },
      });
    }
    setNnueBadge("pill-err", "NNUE 加载中");
    $("weight-status").textContent = `正在解压并初始化有禁手黑/白双权重…`;
    worker.postMessage(
      {
        type: "loadWeightPair",
        loadId,
        rule: targetRule,
        name: pairName,
        blackName,
        whiteName,
        blackBuffer,
        whiteBuffer,
      },
      [blackBuffer, whiteBuffer]
    );
    return true;
  }

  async function readResponseWithStallTimeout(resp, expectedLen, parentSignal, onBytes) {
    if (!resp.body || !resp.body.getReader) {
      const ab = await resp.arrayBuffer();
      if (parentSignal.aborted) throw new DOMException("Aborted", "AbortError");
      onBytes(ab.byteLength);
      return new Uint8Array(ab);
    }
    const reader = resp.body.getReader();
    const out = expectedLen > 0 ? new Uint8Array(expectedLen) : null;
    const parts = out ? null : [];
    let offset = 0;

    while (true) {
      let stallTimer = null;
      const readPromise = reader.read();
      const timeoutPromise = new Promise((_, reject) => {
        stallTimer = setTimeout(() => {
          reader.cancel().catch(() => {});
          reject(new Error("Chunk stalled"));
        }, RANGE_CHUNK_STALL_MS);
      });
      let res;
      try {
        res = await Promise.race([readPromise, timeoutPromise]);
      } finally {
        clearTimeout(stallTimer);
      }
      if (parentSignal.aborted) {
        reader.cancel().catch(() => {});
        throw new DOMException("Aborted", "AbortError");
      }
      if (res.done) break;
      const chunk = res.value;
      if (out) {
        if (offset + chunk.byteLength > out.byteLength) {
          reader.cancel().catch(() => {});
          throw new Error(`Chunk overflow (${offset + chunk.byteLength} > ${out.byteLength})`);
        }
        out.set(chunk, offset);
      } else {
        parts.push(chunk);
      }
      offset += chunk.byteLength;
      onBytes(offset);
    }

    if (out) {
      if (offset !== expectedLen) {
        throw new Error(`Truncated chunk (${offset} / ${expectedLen})`);
      }
      return out;
    }
    const merged = new Uint8Array(offset);
    let pos = 0;
    for (const p of parts) {
      merged.set(p, pos);
      pos += p.byteLength;
    }
    return merged;
  }

  async function downloadWeightRangeParallel(url, total, signal, onProgress) {
    const chunks = [];
    for (let start = 0; start < total; start += RANGE_CHUNK_BYTES) {
      const end = Math.min(total - 1, start + RANGE_CHUNK_BYTES - 1);
      chunks.push({ index: chunks.length, start, end, len: end - start + 1 });
    }

    const merged = new Uint8Array(total);
    const chunkProgress = new Array(chunks.length).fill(0);
    const groupCtrl = new AbortController();
    const onParentAbort = () => groupCtrl.abort();
    signal.addEventListener("abort", onParentAbort, { once: true });

    let nextIdx = 0;
    const reportProgress = () => {
      let sum = 0;
      for (let i = 0; i < chunkProgress.length; i++) sum += chunkProgress[i];
      onProgress(sum, total);
    };

    const fetchOneChunk = async (chunk) => {
      let lastErr = null;
      for (let attempt = 0; attempt <= RANGE_MAX_RETRIES; attempt++) {
        if (groupCtrl.signal.aborted) throw new DOMException("Aborted", "AbortError");
        chunkProgress[chunk.index] = 0;
        reportProgress();

        const reqCtrl = new AbortController();
        const linkAbort = () => reqCtrl.abort();
        groupCtrl.signal.addEventListener("abort", linkAbort, { once: true });
        let connectTimer = setTimeout(() => reqCtrl.abort(), RANGE_CHUNK_STALL_MS);

        try {
          const resp = await fetch(url, {
            headers: { Range: `bytes=${chunk.start}-${chunk.end}` },
            signal: reqCtrl.signal,
          });
          clearTimeout(connectTimer);
          connectTimer = null;

          if (resp.status === 200) {
            // Intermediary ignored Range header; fall back cleanly to single-stream download.
            const err = new Error("Server ignored Range header");
            err.fallbackSingle = true;
            throw err;
          }
          if (resp.status !== 206) {
            throw new Error(`HTTP ${resp.status} for range ${chunk.start}-${chunk.end}`);
          }
          const contentRange = resp.headers.get("Content-Range");
          if (contentRange && !contentRange.startsWith(`bytes ${chunk.start}-${chunk.end}/`)) {
            const err = new Error(`Unexpected Content-Range: ${contentRange}`);
            err.fallbackSingle = true;
            throw err;
          }

          const data = await readResponseWithStallTimeout(resp, chunk.len, reqCtrl.signal, (got) => {
            chunkProgress[chunk.index] = got;
            reportProgress();
          });
          merged.set(data, chunk.start);
          chunkProgress[chunk.index] = chunk.len;
          reportProgress();
          return;
        } catch (err) {
          if (connectTimer) clearTimeout(connectTimer);
          if (err && err.fallbackSingle) {
            groupCtrl.abort();
            throw err;
          }
          if (signal.aborted) throw err;
          lastErr = err;
          if (attempt < RANGE_MAX_RETRIES) {
            await new Promise((r) => setTimeout(r, 350 * (attempt + 1)));
          }
        } finally {
          groupCtrl.signal.removeEventListener("abort", linkAbort);
        }
      }
      groupCtrl.abort();
      throw lastErr || new Error(`Failed chunk ${chunk.index}`);
    };

    try {
      const workers = [];
      const workerCount = Math.min(RANGE_CONCURRENCY, chunks.length);
      for (let w = 0; w < workerCount; w++) {
        workers.push(
          (async () => {
            while (true) {
              if (groupCtrl.signal.aborted) return;
              const idx = nextIdx++;
              if (idx >= chunks.length) return;
              await fetchOneChunk(chunks[idx]);
            }
          })()
        );
      }
      await Promise.all(workers);
      return merged.buffer;
    } finally {
      signal.removeEventListener("abort", onParentAbort);
    }
  }

  async function downloadWeightSingleStream(url, signal, onProgress) {
    const resp = await fetch(url, { signal });
    if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
    const total = Number(resp.headers.get("Content-Length") || 0);
    if (!resp.body || !resp.body.getReader) {
      const buf = await resp.arrayBuffer();
      onProgress(buf.byteLength, total || buf.byteLength);
      return buf;
    }
    const reader = resp.body.getReader();
    const parts = [];
    let loaded = 0;
    while (true) {
      const { done, value } = await reader.read();
      if (done) break;
      if (signal.aborted) {
        reader.cancel().catch(() => {});
        throw new DOMException("Aborted", "AbortError");
      }
      parts.push(value);
      loaded += value.byteLength;
      onProgress(loaded, total);
    }
    const merged = new Uint8Array(loaded);
    let off = 0;
    for (const c of parts) {
      merged.set(c, off);
      off += c.byteLength;
    }
    return merged.buffer;
  }

  async function sha256Hex(buffer) {
    const hashBuf = await crypto.subtle.digest("SHA-256", buffer);
    return Array.from(new Uint8Array(hashBuf))
      .map((b) => b.toString(16).padStart(2, "0"))
      .join("");
  }

  function getWeightSources(weightSpec) {
    const sources = [];
    const mirrorBaseMeta = document.querySelector('meta[name="momoku-weight-mirror-base"]')?.getAttribute("content")?.trim();
    const legacyMirrorMeta = document.querySelector('meta[name="momoku-weight-mirror"]')?.getAttribute("content")?.trim();
    if (crypto?.subtle?.digest) {
      let mirrorHref = null;
      if (mirrorBaseMeta) {
        try {
          const base = mirrorBaseMeta.replace(/\/+$/, "");
          const parsed = new URL(`${base}/${weightSpec.name}`, location.href);
          if (parsed.protocol === "https:" && parsed.origin !== location.origin) {
            mirrorHref = parsed.href;
          }
        } catch {}
      } else if (legacyMirrorMeta) {
        try {
          const parsedLegacy = new URL(legacyMirrorMeta, location.href);
          if (parsedLegacy.protocol === "https:" && parsedLegacy.origin !== location.origin) {
            const dir = parsedLegacy.href.replace(/\/[^/]*$/, "");
            mirrorHref = `${dir}/${weightSpec.name}`;
          }
        } catch {}
      }
      if (mirrorHref) {
        sources.push({ url: mirrorHref, verifySha: Boolean(weightSpec.sha256) });
      }
    }
    sources.push({ url: weightSpec.url, verifySha: false });
    return sources;
  }

  async function downloadWeightFromSource(source, expectedSha256, signal, onProgress) {
    let total = 0;
    let supportsRange = false;
    try {
      const head = await fetch(source.url, { method: "HEAD", signal });
      if (head.status === 404) throw new Error("HTTP 404");
      if (head.ok) {
        total = Number(head.headers.get("Content-Length") || 0);
        supportsRange = (head.headers.get("Accept-Ranges") || "").toLowerCase().includes("bytes");
      }
    } catch (headErr) {
      if (signal.aborted || String(headErr).includes("404")) throw headErr;
    }

    let buf;
    if (supportsRange && total > RANGE_CHUNK_BYTES) {
      appendLog(`Downloading NNUE weight via ${RANGE_CONCURRENCY}x Range chunks from ${source.url} (${(total / 1048576).toFixed(2)} MB)`);
      try {
        buf = await downloadWeightRangeParallel(source.url, total, signal, onProgress);
      } catch (rangeErr) {
        if (signal.aborted) throw rangeErr;
        if (rangeErr && rangeErr.fallbackSingle) {
          appendLog("Range unsupported by proxy; falling back to single stream");
          buf = await downloadWeightSingleStream(source.url, signal, onProgress);
        } else {
          throw rangeErr;
        }
      }
    } else {
      buf = await downloadWeightSingleStream(source.url, signal, onProgress);
    }

    if (source.verifySha && expectedSha256) {
      const digest = await sha256Hex(buf);
      if (digest !== expectedSha256) {
        throw new Error(`Mirror SHA-256 mismatch (${digest.slice(0, 12)})`);
      }
    }
    return buf;
  }

  async function fetchOneSpec(spec, signal, onProgress) {
    const sources = getWeightSources(spec);
    let lastErr = null;
    for (const source of sources) {
      if (signal.aborted) throw new DOMException("Aborted", "AbortError");
      try {
        return await downloadWeightFromSource(source, spec.sha256, signal, onProgress);
      } catch (err) {
        if (signal.aborted) throw err;
        lastErr = err;
        appendLog(`Weight source failed (${source.url}): ${err}`);
      }
    }
    throw lastErr || new Error(`No weight source succeeded for ${spec.name}`);
  }

  async function fetchRemoteWeight(targetRule = state.rule) {
    const rule = normalizeRule(targetRule);
    const meta = getRuleMeta(rule);
    abortActiveWeightDownload();
    clearPendingReadyWeight();
    const myEpoch = ++weightLoadEpoch;
    const ctrl = new AbortController();
    activeWeightDownloadCtrl = ctrl;
    activeWeightDownloadRule = rule;

    const specs = meta.weights;
    const totalCount = specs.length;
    const approxTotalMb = specs.reduce((s, w) => s + Number(w.approxMb || 9.6), 0).toFixed(1);

    $("weight-status").textContent = meta.dualWeight
      ? `正在并行下载${meta.label}双权重 (~${approxTotalMb} MB)…`
      : `正在连接并下载${meta.label} Mix9SVQ 权重 (~${approxTotalMb} MB)…`;
    $("weight-prog-wrap").classList.remove("hidden");
    $("weight-prog").style.width = "0%";
    setNnueBadge("pill-err", "NNUE 0%");

    try {
      const loadedPerFile = new Array(totalCount).fill(0);
      const totalPerFile = specs.map((s) => Math.round(Number(s.approxMb || 9.6) * 1048576));
      const knownTotal = new Array(totalCount).fill(false);
      let lastUiUpdate = 0;

      const updateCombinedProgress = (force = false) => {
        if (ctrl.signal.aborted || myEpoch !== weightLoadEpoch || rule !== state.rule) return;
        const now = performance.now();
        if (!force && now - lastUiUpdate < 75) return;
        lastUiUpdate = now;

        const sumLoaded = loadedPerFile.reduce((a, b) => a + b, 0);
        const sumTotal = totalPerFile.reduce((a, b) => a + b, 0);
        const allKnown = knownTotal.every(Boolean);
        const label = meta.dualWeight ? `${meta.label}双权重` : `${meta.label}权重`;

        if (sumTotal > 0 && (allKnown || totalCount > 1)) {
          const overallPct = Math.min(100, (sumLoaded / sumTotal) * 100);
          const pctInt = Math.floor(overallPct);
          $("weight-prog").style.width = `${overallPct.toFixed(1)}%`;
          $("weight-status").textContent = `正在下载${label}… ${(sumLoaded / 1048576).toFixed(1)} / ${(sumTotal / 1048576).toFixed(1)} MB (${pctInt}%)`;
          setNnueBadge("pill-err", `NNUE ${pctInt}%`);
        } else {
          const mb = (sumLoaded / 1048576).toFixed(1);
          $("weight-status").textContent = `正在下载${label}… ${mb} MB`;
          setNnueBadge("pill-err", `NNUE ${mb}M`);
        }
      };

      const downloaded = await Promise.all(
        specs.map(async (spec, i) => {
          const buf = await fetchOneSpec(spec, ctrl.signal, (loaded, total) => {
            loadedPerFile[i] = loaded;
            if (total > 0) {
              totalPerFile[i] = total;
              knownTotal[i] = true;
            }
            const finished = total > 0 && loaded >= total;
            updateCombinedProgress(finished);
          });
          loadedPerFile[i] = buf.byteLength;
          totalPerFile[i] = buf.byteLength;
          knownTotal[i] = true;
          updateCombinedProgress(true);
          return { spec, buffer: buf };
        })
      );

      if (activeWeightDownloadCtrl === ctrl) {
        activeWeightDownloadCtrl = null;
        activeWeightDownloadRule = null;
      }
      if (ctrl.signal.aborted || myEpoch !== weightLoadEpoch || rule !== state.rule) return false;
      weightAutoLoadAttemptedRule = rule;

      if (meta.dualWeight) {
        state.renjuStaged = { black: null, white: null };
        return await sendWeightPairBuffers(
          downloaded[0].buffer,
          downloaded[0].spec.name,
          downloaded[1].buffer,
          downloaded[1].spec.name,
          rule,
          true
        );
      }
      return await sendWeightBuffer(downloaded[0].buffer, downloaded[0].spec.name, rule, true);
    } catch (err) {
      const wasAborted = ctrl.signal.aborted;
      if (!wasAborted) ctrl.abort();
      if (activeWeightDownloadCtrl === ctrl) {
        activeWeightDownloadCtrl = null;
        activeWeightDownloadRule = null;
      }
      if (wasAborted || myEpoch !== weightLoadEpoch || rule !== state.rule) return false;
      weightAutoLoadAttemptedRule = rule;
      $("weight-prog-wrap").classList.add("hidden");
      restoreNnueBadge();
      $("weight-status").textContent = state.nnueLoaded
        ? `拉取在线权重失败，继续使用当前 ${state.nnueName}`
        : meta.dualWeight
        ? "未检测到在线有禁手权重，NNUE 权重未加载（可拖入或分别导入黑/白 .bin.lz4 权重）"
        : "未检测到在线权重，NNUE 权重未加载（可点击或拖入本地 .bin.lz4 权重）";
      appendLog(`Remote weight unavailable (${rule}): ${err}`);
      return false;
    }
  }

  function flushOrStartWeightAutoLoad() {
    if (!state.engineReady) return;
    if (pendingReadyWeight && pendingReadyWeight.rule === state.rule) {
      const staged = pendingReadyWeight;
      pendingReadyWeight = null;
      if (staged.dual) {
        sendWeightPairBuffers(
          staged.blackBuffer,
          staged.blackName,
          staged.whiteBuffer,
          staged.whiteName,
          staged.rule,
          staged.saveToCache
        );
      } else {
        sendWeightBuffer(staged.buffer, staged.name, staged.rule, staged.saveToCache);
      }
      return;
    }
    if (activeWeightDownloadCtrl && activeWeightDownloadRule === state.rule) {
      // Weight download already started in parallel at boot; start classical search until it completes.
      triggerEngineForPosition();
      return;
    }
    if (activeWeightAutoLoadRule === state.rule) {
      // IndexedDB lookup already in flight and will dispatch directly once resolved.
      return;
    }
    if (weightAutoLoadAttemptedRule === state.rule) {
      triggerEngineForPosition();
      return;
    }
    clearPendingReadyWeight();
    initWeightAutoLoad(state.rule);
  }

  async function initWeightAutoLoad(targetRule = state.rule) {
    const rule = normalizeRule(targetRule);
    const meta = getRuleMeta(rule);
    clearPendingReadyWeight();
    weightAutoLoadAttemptedRule = null;
    const myEpoch = ++weightLoadEpoch;
    activeWeightAutoLoadRule = rule;
    activeWeightAutoLoadEpoch = myEpoch;

    try {
      if (meta.dualWeight) {
        const [bSpec, wSpec] = meta.weights;
        const [cachedB, cachedW] = await Promise.all([idbGet(bSpec.idbKey), idbGet(wSpec.idbKey)]);
        if (myEpoch !== weightLoadEpoch || rule !== state.rule) return;
        if (cachedB?.buffer?.byteLength > 100000 && cachedW?.buffer?.byteLength > 100000) {
          weightAutoLoadAttemptedRule = rule;
          $("weight-status").textContent = `从本地缓存加载有禁手双权重…`;
          const dispatched = await sendWeightPairBuffers(
            cachedB.buffer.slice(0),
            cachedB.name || bSpec.name,
            cachedW.buffer.slice(0),
            cachedW.name || wSpec.name,
            rule,
            false
          );
          if (!dispatched && state.engineReady) triggerEngineForPosition();
          return;
        }
        if (state.engineReady) triggerEngineForPosition();
        fetchRemoteWeight(rule);
        return;
      }

      const spec = meta.weights[0];
      let cached = await idbGet(spec.idbKey);
      if (!cached && spec.legacyIdbKey) {
        cached = await idbGet(spec.legacyIdbKey);
        if (cached && cached.buffer && cached.buffer.byteLength > 100000) {
          idbSet(spec.idbKey, cached);
        }
      }
      if (myEpoch !== weightLoadEpoch || rule !== state.rule) return;
      if (cached && cached.buffer && cached.buffer.byteLength > 100000) {
        weightAutoLoadAttemptedRule = rule;
        $("weight-status").textContent = `从本地缓存加载 ${cached.name || spec.name}…`;
        const dispatched = await sendWeightBuffer(cached.buffer.slice(0), cached.name || spec.name, rule, false);
        if (!dispatched && state.engineReady) triggerEngineForPosition();
        return;
      }
      // Download NNUE in parallel with WASM init (or classical analysis once engine is ready).
      if (state.engineReady) triggerEngineForPosition();
      fetchRemoteWeight(rule);
    } finally {
      if (activeWeightAutoLoadEpoch === myEpoch) {
        activeWeightAutoLoadRule = null;
      }
    }
  }

  function updateWasmBadge() {
    if (!state.engineReady) return;
    const simdShort = state.simdShort || "WASM";
    const label = state.hasPthreads
      ? `${simdShort} · ${state.threads}/${state.maxThreads}核`
      : `${simdShort} · 单核`;
    $("badge-wasm").innerHTML = `<span class="dot dot-ok"></span><span>${label}</span>`;
  }

  function updateDiagRuntime() {
    const diagEl = $("diag-runtime");
    if (!diagEl || !state.engineReady) return;
    const ramText = state.deviceMemory ? `${state.deviceMemory}GB` : "?";
    const verText = ASSET_VERSION ? ` | v=${ASSET_VERSION}` : "";
    diagEl.textContent = `${state.variant} | ${state.isa} | rule=${state.rule} | pthreads=${state.hasPthreads ? "on" : "off"} | hw=${state.hardwareConcurrency || "?"} | threads=${state.threads}/${state.maxThreads} | hash=${state.hash}M | ram=${ramText}${verText}`;
  }

  const MOVETIME_MIN_S = 1;
  const MOVETIME_MAX_S = 3600;

  function stepMovetimeSec(curSec, dir) {
    const s = Math.max(MOVETIME_MIN_S, Math.min(MOVETIME_MAX_S, Math.round(curSec)));
    if (dir > 0) {
      const step = s < 10 ? 1 : s < 60 ? 5 : s < 300 ? 30 : 60;
      return Math.min(MOVETIME_MAX_S, s + step);
    }
    const step = s <= 10 ? 1 : s <= 60 ? 5 : s <= 300 ? 30 : 60;
    return Math.max(MOVETIME_MIN_S, s - step);
  }

  function formatMovetimeSec(sec) {
    if (sec < 60) return `${sec}s`;
    const mins = Math.floor(sec / 60);
    const rem = sec % 60;
    return rem === 0 ? `${sec}s (${mins}m)` : `${sec}s (${mins}m${rem}s)`;
  }

  function renderMovetimeControls() {
    const grp = $("opt-movetime-group");
    if (!grp) return;
    const sec = Math.max(MOVETIME_MIN_S, Math.min(MOVETIME_MAX_S, Math.round(state.movetime / 1000)));
    const readout = $("movetime-readout");
    if (readout) readout.textContent = formatMovetimeSec(sec);
    const decBtn = grp.querySelector('button[data-step="-1"]');
    const incBtn = grp.querySelector('button[data-step="1"]');
    if (decBtn) decBtn.disabled = sec <= MOVETIME_MIN_S;
    if (incBtn) incBtn.disabled = sec >= MOVETIME_MAX_S;
    grp.querySelectorAll("button[data-val]").forEach((btn) => {
      btn.classList.toggle("on", Number(btn.dataset.val) === state.movetime);
    });
  }

  function setMovetimeMs(nextMs) {
    const sec = Math.max(MOVETIME_MIN_S, Math.min(MOVETIME_MAX_S, Math.round(nextMs / 1000)));
    state.movetime = sec * 1000;
    renderMovetimeControls();
  }

  function renderThreadControls() {
    const grp = $("opt-threads-group");
    grp.innerHTML = "";
    const max = Math.max(1, state.maxThreads);
    const dis = !state.hasPthreads;

    grp.classList.add("thread-control-stack");
    const stepper = document.createElement("div");
    stepper.className = "thread-stepper";
    stepper.innerHTML = `
      <button type="button" class="step-op" data-step="-1" ${dis || state.threads <= 1 ? "disabled" : ""} aria-label="减少线程">−</button>
      <span class="thread-readout mono">${state.threads} / ${max} 核</span>
      <button type="button" class="step-op" data-step="1" ${dis || state.threads >= max ? "disabled" : ""} aria-label="增加线程">+</button>
    `;
    grp.appendChild(stepper);

    const presets = [1, 2, 4, 8].filter((n) => n <= max);
    const row = document.createElement("div");
    row.className = "pill-group";
    for (const t of presets) {
      const b = document.createElement("button");
      b.type = "button";
      b.dataset.val = String(t);
      b.textContent = `${t}`;
      if (t === state.threads) b.classList.add("on");
      b.disabled = dis;
      row.appendChild(b);
    }
    grp.appendChild(row);
  }

  function setThreadCount(nextThreads) {
    const clamped = Math.max(1, Math.min(state.maxThreads, nextThreads));
    state.userTouchedThreads = true;
    if (clamped === state.threads && state.engineReady) return;
    state.threads = clamped;
    renderThreadControls();
    updateWasmBadge();
    updateDiagRuntime();
    if (state.engineReady) {
      worker.postMessage({ type: "options", seq: ++state.seq, options: { threads: state.threads } });
      triggerEngineForPosition();
    }
  }

  function syncHashControls(hintText = "") {
    const grp = $("opt-hash-group");
    if (grp) {
      grp.querySelectorAll("button[data-val]").forEach((btn) => {
        btn.classList.toggle("on", Number(btn.dataset.val) === state.hash);
      });
    }
    const hintEl = $("hash-hint");
    if (hintEl) {
      hintEl.textContent = hintText;
    }
  }

  /* ---------- In-App Browser / Single-Thread Performance Hint ---------- */
  const PERF_HINT_KEY = "momoku-perf-hint-dismissed";

  function detectInAppBrowser() {
    const ua = navigator.userAgent || "";
    if (/\bQQ\//i.test(ua)) return "QQ";
    if (/MicroMessenger/i.test(ua)) return "微信";
    if (/Weibo/i.test(ua)) return "微博";
    if (/DingTalk/i.test(ua)) return "钉钉";
    if (/AlipayClient/i.test(ua)) return "支付宝";
    if (/BytedanceWebview|Toutiao|Douyin/i.test(ua)) return "应用内置浏览器";
    return null;
  }

  function showPerfHint(text) {
    try {
      if (sessionStorage.getItem(PERF_HINT_KEY) === "1") return;
    } catch {}
    $("perf-hint-text").textContent = text;
    $("perf-hint").classList.remove("hidden");
  }

  function maybeShowPerfHint(msg) {
    if (msg.hasPthreads) return;
    if (variantOverride && variantOverride !== "auto") return;
    if (detectInAppBrowser()) {
      showPerfHint("当前在内置浏览器中（单核），用系统浏览器打开可开启多线程满速");
      return;
    }
    if (!msg.crossOriginIsolated) {
      // Delay slightly so normal browsers reloading via coi-serviceworker never flash the banner.
      setTimeout(() => {
        if (!window.crossOriginIsolated && !state.hasPthreads) {
          showPerfHint("当前为单核模式，用 Chrome / Safari 打开可开启多线程满速");
        }
      }, 1200);
    }
  }

  /* ---------- Engine orchestration ---------- */
  const ANALYSIS_RENDER_INTERVAL_MS = 100;
  let analysisRenderTimer = null;
  let lastAnalysisRenderAt = 0;

  function cancelAnalysisRender() {
    if (analysisRenderTimer !== null) {
      clearTimeout(analysisRenderTimer);
      analysisRenderTimer = null;
    }
  }

  function flushAnalysisRender() {
    cancelAnalysisRender();
    lastAnalysisRenderAt = performance.now();
    renderAnalysisViews();
    renderBoard();
  }

  function scheduleAnalysisRender() {
    if (analysisRenderTimer !== null) return;
    const elapsed = performance.now() - lastAnalysisRenderAt;
    const delay = elapsed >= ANALYSIS_RENDER_INTERVAL_MS ? 0 : ANALYSIS_RENDER_INTERVAL_MS - elapsed;
    analysisRenderTimer = setTimeout(() => {
      analysisRenderTimer = null;
      lastAnalysisRenderAt = performance.now();
      renderAnalysisViews();
      renderBoard();
    }, delay);
  }

  function pvMoveKey(row) {
    return row && row.pv && row.pv.length ? `${row.pv[0][0]},${row.pv[0][1]}` : null;
  }

  function findPvRowByMoveKey(moveKey) {
    if (!moveKey) return null;
    for (const row of state.pvMap.values()) {
      if (pvMoveKey(row) === moveKey) return row;
    }
    return null;
  }

  function clearTransientAnalysis() {
    cancelAnalysisRender();
    state.pvMap.clear();
    state.hoverPvMove = null;
    state.pinnedPvMove = null;
    state.pvFrozen = false;
    state.pvDirtyWhileFrozen = false;
    state.evalInfo = null;
    state.policyList = [];
    state.latestStats = { depth: null, seldepth: null, nodes: null, nps: null, time: null };
  }

  function triggerEngineForPosition(forceAiPlay = false, { suppressAi = false } = {}) {
    clearTimeout(state.aiNextTimer);
    if (!state.engineReady) {
      setAiPlaying(false);
      clearTransientAnalysis();
      renderAll();
      return;
    }

    state.seq += 1;
    state.searchStmIsBlack = isBlackTurn();
    state.searchPly = state.ply;
    state.searchRule = state.rule;
    clearTransientAnalysis();
    const moves = currentMoves();
    const rawMoves = moves.map(([x, y]) => toRawCoord(x, y));
    const outcome = detectOutcome(moves);

    if (outcome) {
      state.thinking = false;
      setAiPlaying(false);
      worker.postMessage({ type: "stop", seq: state.seq });
      $("search-state").textContent =
        outcome.winner === "draw"
          ? "满盘和棋"
          : outcome.reason === "no-legal"
          ? "黑方无合法落点"
          : `${outcome.winner === "black" ? "黑" : "白"}方已五连`;
      renderAll();
      return;
    }

    if (forceAiPlay || (!suppressAi && !state.playTimer && isAiTurn(moves))) {
      state.thinking = true;
      const swapable = isSwap1Available(moves);
      const thinkLabel = swapable ? "AI 评估换手…" : "AI 思考中…";
      setAiPlaying(true, thinkLabel);
      $("search-state").textContent = thinkLabel;
      worker.postMessage({
        type: "play",
        seq: state.seq,
        moves: rawMoves,
        movetime: state.movetime,
        depth: 0,
        swapable,
      });
      renderAll();
      return;
    }

    setAiPlaying(false);
    if (state.mode === "analyze" && state.analyzing && moves.length > 0) {
      state.thinking = true;
      $("search-state").textContent = "实时分析中…";
      worker.postMessage({
        type: "analyze",
        seq: state.seq,
        moves: rawMoves,
        multiPV: state.multiPV,
        maxDepth: state.maxDepth,
      });
    } else {
      state.thinking = false;
      $("search-state").textContent =
        suppressAi || state.playTimer
          ? "自动回放中"
          : state.mode === "analyze"
          ? state.analyzing
            ? "等待落子"
            : "未开启分析"
          : "等待你的落子";
      worker.postMessage({ type: "stop", seq: state.seq });
    }
    renderAll();
  }

  /* ---------- Board mutations & branching ---------- */
  function playMove(x, y, fromAi = false) {
    const cur = currentMoves();
    if (detectOutcome(cur)) return;
    if (cur.some(([mx, my]) => mx === x && my === y)) return;
    if (state.rule === "renju" && cur.length % 2 === 0) {
      const forbidKind = getForbiddenMap(cur, "renju").get(`${x},${y}`);
      if (forbidKind) {
        if (!fromAi) {
          showToast(`${FORBID_LABELS[forbidKind] || "禁手"}（${fmtCoord(x, y)}），黑方不可落子`);
        }
        return;
      }
    }
    stopAutoPlay();
    if (cur.length === 0) {
      state.swap1ResolvedKey = null;
    }

    const line = activeLine();
    if (state.ply < line.length) {
      // Stepping back and playing the exact same move simply steps forward.
      const next = line[state.ply];
      if (next[0] === x && next[1] === y) {
        state.ply += 1;
      } else if (!state.branchMoves) {
        // Fork into a variation branch while preserving mainMoves.
        state.branchOrigin = state.ply;
        state.branchMoves = state.mainMoves.slice(0, state.ply);
        state.branchMoves.push([x, y]);
        state.ply = state.branchMoves.length;
      } else {
        state.branchMoves = state.branchMoves.slice(0, state.ply);
        state.branchMoves.push([x, y]);
        state.ply = state.branchMoves.length;
      }
    } else {
      line.push([x, y]);
      state.ply = line.length;
    }

    syncUrlHash();
    const postMoveOutcome = detectOutcome(currentMoves());
    if (fromAi && state.mode === "ai-vs-ai" && !postMoveOutcome) {
      // Advance seq immediately so no stray message from the finished search can land during the 120ms gap,
      // and drop the previous ply's PV/ghosts before rendering the new ply while holding state.lastAiEval.
      state.seq += 1;
      setAiPlaying(true, "AI 思考中…");
      clearTransientAnalysis();
      renderAll();
      state.aiNextTimer = setTimeout(() => triggerEngineForPosition(), 120);
    } else {
      if (!fromAi || postMoveOutcome) state.lastAiEval = null;
      triggerEngineForPosition();
    }
  }

  function goToPly(target, opts = undefined) {
    const line = activeLine();
    const nextPly = Math.max(0, Math.min(line.length, target));
    if (nextPly === state.ply) return;
    state.ply = nextPly;
    state.lastAiEval = null;
    syncUrlHash();
    triggerEngineForPosition(false, opts);
  }

  function navigateToPly(target) {
    const wasPlaying = stopAutoPlay();
    const prevPly = state.ply;
    goToPly(target);
    if (wasPlaying && state.ply === prevPly) {
      triggerEngineForPosition();
    }
  }

  function undoMove() {
    if (state.ply === 0) {
      stopAutoPlay({ resumeEngine: true });
      return;
    }
    stopAutoPlay();
    // In Human vs AI mode, undo 2 plies when the AI made the last move (even if terminal)
    // and 1 ply when the human made the last move, so undo always returns cleanly to the human's turn.
    const isHumanVsAi = state.mode === "play-black" || state.mode === "play-white";
    const humanIsBlack = state.mode === "play-black";
    const lastMoverWasHuman = (state.ply - 1) % 2 === (humanIsBlack ? 0 : 1);
    const step = isHumanVsAi && !lastMoverWasHuman && state.ply >= 2 ? 2 : 1;
    const nextPly = Math.max(0, state.ply - step);
    // Undo truncates the active line and promotes it to main line so subsequent moves never fork.
    state.mainMoves = activeLine().slice(0, nextPly);
    state.branchMoves = null;
    state.branchOrigin = 0;
    state.ply = state.mainMoves.length;
    if (state.ply === 0) {
      state.swap1ResolvedKey = null;
    }
    state.lastAiEval = null;
    syncUrlHash();
    triggerEngineForPosition();
  }

  function resetGame() {
    stopAutoPlay();
    state.mainMoves = [];
    state.branchMoves = null;
    state.branchOrigin = 0;
    state.ply = 0;
    state.swap1ResolvedKey = null;
    state.scoresByKey.clear();
    state.lastAiEval = null;
    syncUrlHash();
    if (state.engineReady) {
      worker.postMessage({ type: "newGame", seq: ++state.seq });
    }
    triggerEngineForPosition();
  }

  const ICON_PLAY = '<svg viewBox="0 0 24 24" aria-hidden="true"><polygon points="6 4 20 12 6 20 6 4"/></svg>';
  const ICON_PAUSE = '<svg viewBox="0 0 24 24" aria-hidden="true"><rect x="6" y="4" width="4" height="16" rx="1"/><rect x="14" y="4" width="4" height="16" rx="1"/></svg>';

  function updateSwap1Controls() {
    const sw = $("opt-swap1");
    if (sw) sw.setAttribute("aria-checked", String(state.swap1));
    const chip = $("btn-swap1-chip");
    if (chip) chip.classList.toggle("hidden", !state.swap1);
  }

  function updateRuleControls() {
    const meta = getRuleMeta(state.rule);
    const chipVal = $("rule-chip-value");
    if (chipVal) chipVal.textContent = meta.label;
    const chipBtn = $("btn-rule-chip");
    if (chipBtn) chipBtn.title = `当前规则：${meta.label}（${meta.desc}）· 点击打开设置切换`;
    const optGroup = $("opt-rule-group");
    if (optGroup) {
      optGroup.querySelectorAll("button[data-val]").forEach((btn) => {
        btn.classList.toggle("on", btn.dataset.val === state.rule);
      });
    }
    const hint = $("rule-hint");
    if (hint) hint.textContent = `(${meta.desc})`;

    const titleEl = $("weight-group-title");
    if (titleEl) {
      titleEl.textContent = meta.dualWeight
        ? `Mix9SVQ NNUE 权重 · ${meta.label}（黑/白双权重）`
        : `Mix9SVQ NNUE 权重 · ${meta.label}`;
    }
    const pickLabel = $("btn-pick-weight-label");
    if (pickLabel) {
      pickLabel.textContent = meta.dualWeight ? "导入双权重" : "本地权重";
    }
    const slotsEl = $("renju-weight-slots");
    if (slotsEl) {
      slotsEl.classList.toggle("hidden", !meta.dualWeight);
    }
    const forbidToggle = $("opt-show-forbid");
    if (forbidToggle) {
      forbidToggle.setAttribute("aria-checked", String(state.showForbidden));
    }
    updateRenjuSlotButtons();
  }

  function setRule(nextRule, silent = false) {
    const normalized = normalizeRule(nextRule);
    if (normalized === state.rule) return;

    stopAutoPlay();
    clearTimeout(state.aiNextTimer);
    abortActiveWeightDownload();
    clearPendingReadyWeight();
    activeWeightAutoLoadRule = null;
    activeWeightAutoLoadEpoch = 0;
    weightAutoLoadAttemptedRule = null;
    weightLoadEpoch += 1;

    const hadMoves = activeLine().length > 0;
    state.rule = normalized;
    state.renjuStaged = { black: null, white: null };
    state.renjuLastBuffers = { black: null, white: null };
    state.nnueLoaded = false;
    state.nnueName = "";
    restoreNnueBadge();
    pendingWeightCaches.clear();
    latestWeightLoadId = ++nextWeightLoadId;
    forbidCacheKey = "";
    forbidCacheMap = EMPTY_FORBID_MAP;

    state.lastAiEval = null;
    state.scoresByKey.clear();
    setAiPlaying(false);
    if (hadMoves) {
      state.mainMoves = [];
      state.branchMoves = null;
      state.branchOrigin = 0;
      state.ply = 0;
      state.swap1ResolvedKey = null;
    }

    $("weight-prog-wrap").classList.add("hidden");
    restoreNnueBadge();
    updateRuleControls();
    updateDiagRuntime();
    refreshLabBadgesAndHeader();
    if (isLabSheetOpen()) renderLabContent();
    syncUrlHash();

    const meta = getRuleMeta(normalized);
    if (!silent) {
      showToast(hadMoves ? `已切换为${meta.label}并开启新对局` : `已切换为${meta.label}（${meta.desc}）`);
    }

    cancelPendingSearchParamSync();
    if (state.engineReady) {
      clearTransientAnalysis();
      renderAll();
      worker.postMessage({
        type: "options",
        seq: ++state.seq,
        options: {
          rule: normalized,
          searchParams: getActiveSearchParamOverrides(normalized),
          replaceSearchParams: true,
        },
      });
      if (hadMoves) {
        worker.postMessage({ type: "newGame", seq: ++state.seq });
      }
      initWeightAutoLoad(normalized);
    } else {
      clearTransientAnalysis();
      renderAll();
      initWeightAutoLoad(normalized);
    }
  }

  function setMode(mode, startAnalyzing = false) {
    if (mode !== state.mode) state.lastAiEval = null;
    state.mode = mode;
    if (mode === "analyze" && startAnalyzing) {
      state.analyzing = true;
    }
    document.querySelectorAll("#mode-seg button").forEach((btn) => {
      btn.classList.toggle("on", btn.dataset.mode === mode);
    });
    updateAnalyzeButton();
    triggerEngineForPosition();
  }

  function updateAnalyzeButton() {
    const btn = $("btn-toggle-analyze");
    if (state.mode !== "analyze") {
      btn.className = "ios-tile";
      btn.innerHTML = `${ICON_PLAY}<span>转分析</span>`;
      return;
    }
    if (state.analyzing) {
      btn.className = "ios-tile tile-active";
      btn.innerHTML = `${ICON_PAUSE}<span>分析中</span>`;
    } else {
      btn.className = "ios-tile";
      btn.innerHTML = `${ICON_PLAY}<span>开始分析</span>`;
    }
  }

  /* ---------- Theme (Dark / Light) ---------- */
  const THEME_KEY = "momoku-theme";
  const ICON_SUN = '<svg viewBox="0 0 24 24" aria-hidden="true"><circle cx="12" cy="12" r="4"/><path d="M12 2v2M12 20v2M4.93 4.93l1.41 1.41M17.66 17.66l1.41 1.41M2 12h2M20 12h2M4.93 19.07l1.41-1.41M17.66 6.34l1.41-1.41"/></svg>';
  const ICON_MOON = '<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M21 12.79A9 9 0 1 1 11.21 3 7 7 0 0 0 21 12.79z"/></svg>';

  function applyTheme(nextTheme, persist = true) {
    const theme = nextTheme === "light" ? "light" : "dark";
    state.theme = theme;
    if (theme === "light") {
      document.documentElement.dataset.theme = "light";
    } else {
      delete document.documentElement.dataset.theme;
    }
    const csMeta = document.querySelector('meta[name="color-scheme"]');
    if (csMeta) csMeta.setAttribute("content", theme);
    const tcMeta = document.querySelector('meta[name="theme-color"]');
    if (tcMeta) tcMeta.setAttribute("content", theme === "light" ? "#f3f5f8" : "#1e1e1e");

    const btn = $("btn-theme");
    if (btn) {
      btn.innerHTML = theme === "light" ? ICON_MOON : ICON_SUN;
      const tip = theme === "light" ? "切换深色主题" : "切换浅色主题";
      btn.title = tip;
      btn.setAttribute("aria-label", tip);
    }
    const grp = $("opt-theme-group");
    if (grp) {
      grp.querySelectorAll("button[data-val]").forEach((b) => {
        b.classList.toggle("on", b.dataset.val === theme);
      });
    }
    if (persist) {
      try {
        localStorage.setItem(THEME_KEY, theme);
      } catch {}
    }
    renderBoard();
    renderScoreChart();
  }

  function initTheme() {
    let saved = "dark";
    try {
      if (localStorage.getItem(THEME_KEY) === "light") saved = "light";
    } catch {}
    applyTheme(saved, false);
  }

  /* ---------- Full-Board HiDPI Canvas (immune to OEM Force-Dark inversion) ---------- */
  // Multi-PV win-rate band palette: >=67% emerald-jade green, 34%-66% vivid cobalt blue,
  // <=33% cool slate gray, shaded by intra-band rank order (all >= 4.5:1 WCAG AA vs #fff).
  const CAND_BAND_RAMPS = {
    green: [
      [20, 134, 84], // #148654 (vivid emerald-jade)
      [26, 98, 68], // #1a6244 (deep emerald-jade)
    ],
    blue: [
      [24, 114, 210], // #1872d2 (crisp cobalt-azure)
      [30, 82, 154], // #1e529a (deep cobalt blue)
    ],
    gray: [
      [106, 112, 122], // #6a707a (cool slate gray)
      [66, 71, 79], // #42474f (charcoal gray)
    ],
  };
  let cachedBoardFont = null;
  function getBoardFont() {
    if (!cachedBoardFont) {
      let fam = "";
      try {
        fam = getComputedStyle(document.documentElement).fontFamily || "";
      } catch {}
      // Strip leading vendor-only tokens that Canvas 2D font shorthand may ignore on Windows/Linux
      const cleaned = fam
        .split(",")
        .map((s) => s.trim())
        .filter((s) => s && s !== "-apple-system" && s !== "BlinkMacSystemFont")
        .join(", ");
      cachedBoardFont = cleaned
        ? `system-ui, ${cleaned}`
        : 'system-ui, "SF Pro Text", "Segoe UI", "Microsoft YaHei", sans-serif';
    }
    return cachedBoardFont;
  }

  // Pixel-exact optical glyph centering: renders each (font, text) once onto a tiny 3x oversampled
  // offscreen canvas and measures the actual rendered ink bounds + optical X balance so digits and
  // percentages sit dead-center inside stones and candidate badges across every OS/browser font.
  const GLYPH_MEASURE_W = 168;
  const GLYPH_MEASURE_H = 96;
  const GLYPH_OVERSAMPLE = 3;
  const GLYPH_OFFSET_CACHE = new Map();
  let glyphMeasureCtx = null;

  function getGlyphMeasureCtx() {
    if (glyphMeasureCtx !== null) return glyphMeasureCtx;
    try {
      if (typeof document === "undefined" || typeof document.createElement !== "function") {
        glyphMeasureCtx = false;
        return false;
      }
      const c = document.createElement("canvas");
      c.width = GLYPH_MEASURE_W;
      c.height = GLYPH_MEASURE_H;
      const g = c.getContext && c.getContext("2d", { willReadFrequently: true });
      glyphMeasureCtx = g && typeof g.getImageData === "function" ? g : false;
    } catch {
      glyphMeasureCtx = false;
    }
    return glyphMeasureCtx;
  }

  function measureGlyphInkOffset(font, text) {
    const key = `${font}|${text}`;
    if (GLYPH_OFFSET_CACHE.has(key)) return GLYPH_OFFSET_CACHE.get(key);
    const g = getGlyphMeasureCtx();
    if (!g) return null;
    try {
      const S = GLYPH_OVERSAMPLE;
      const anchorPxX = GLYPH_MEASURE_W / 2;
      const anchorPxY = GLYPH_MEASURE_H / 2;
      g.setTransform(1, 0, 0, 1, 0, 0);
      g.clearRect(0, 0, GLYPH_MEASURE_W, GLYPH_MEASURE_H);
      g.setTransform(S, 0, 0, S, 0, 0);
      g.font = font;
      g.textAlign = "center";
      g.textBaseline = "middle";
      g.fillStyle = "#ffffff";
      g.fillText(text, anchorPxX / S, anchorPxY / S);
      const data = g.getImageData(0, 0, GLYPH_MEASURE_W, GLYPH_MEASURE_H).data;
      let minX = GLYPH_MEASURE_W;
      let maxX = -1;
      let minY = GLYPH_MEASURE_H;
      let maxY = -1;
      let sumAX = 0;
      let sumA = 0;
      for (let y = 0; y < GLYPH_MEASURE_H; y++) {
        const rowOff = y * GLYPH_MEASURE_W * 4;
        for (let x = 0; x < GLYPH_MEASURE_W; x++) {
          const a = data[rowOff + x * 4 + 3];
          if (a >= 24) {
            if (x < minX) minX = x;
            if (x > maxX) maxX = x;
            if (y < minY) minY = y;
            if (y > maxY) maxY = y;
            sumAX += a * (x + 0.5);
            sumA += a;
          }
        }
      }
      if (
        maxX < minX ||
        maxY < minY ||
        sumA <= 0 ||
        maxX - minX + 1 >= GLYPH_MEASURE_W - 4 ||
        maxY - minY + 1 >= GLYPH_MEASURE_H - 4
      ) {
        if (GLYPH_OFFSET_CACHE.size >= 512) GLYPH_OFFSET_CACHE.clear();
        GLYPH_OFFSET_CACHE.set(key, null);
        return null;
      }
      const boxCx = (minX + maxX + 1) / 2;
      const massCx = sumAX / sumA;
      // Blend geometric ink-box center with subtle optical mass balance for asymmetric digits like "1"/"7".
      const opticalCx = boxCx * 0.75 + massCx * 0.25;
      const boxCy = (minY + maxY + 1) / 2;
      const ox = Math.max(-6, Math.min(6, (anchorPxX - opticalCx) / S));
      const oy = Math.max(-6, Math.min(6, (anchorPxY - boxCy) / S));
      const res = { ox, oy };
      if (GLYPH_OFFSET_CACHE.size >= 512) GLYPH_OFFSET_CACHE.clear();
      GLYPH_OFFSET_CACHE.set(key, res);
      return res;
    } catch {
      // Permanently disable pixel readback if blocked by browser canvas fingerprint protection.
      glyphMeasureCtx = false;
      return null;
    }
  }

  function drawCenteredText(ctx, text, cx, cy, maxWidth = undefined) {
    const str = String(text ?? "");
    const ink = measureGlyphInkOffset(ctx.font, str);
    if (ink) {
      ctx.textAlign = "center";
      ctx.textBaseline = "middle";
      if (Number.isFinite(maxWidth) && maxWidth > 0) {
        ctx.fillText(str, cx + ink.ox, cy + ink.oy, maxWidth);
      } else {
        ctx.fillText(str, cx + ink.ox, cy + ink.oy);
      }
      return;
    }
    ctx.textAlign = "center";
    ctx.textBaseline = "alphabetic";
    const m = ctx.measureText(str);
    const ascent = m.actualBoundingBoxAscent;
    const descent = m.actualBoundingBoxDescent;
    if (Number.isFinite(ascent) && Number.isFinite(descent) && ascent > 0) {
      const dx =
        Number.isFinite(m.actualBoundingBoxLeft) && Number.isFinite(m.actualBoundingBoxRight)
          ? (m.actualBoundingBoxLeft - m.actualBoundingBoxRight) / 2
          : 0;
      if (Number.isFinite(maxWidth) && maxWidth > 0) {
        ctx.fillText(str, cx + dx, cy + (ascent - descent) / 2, maxWidth);
      } else {
        ctx.fillText(str, cx + dx, cy + (ascent - descent) / 2);
      }
    } else {
      ctx.textBaseline = "middle";
      if (Number.isFinite(maxWidth) && maxWidth > 0) {
        ctx.fillText(str, cx, cy, maxWidth);
      } else {
        ctx.fillText(str, cx, cy);
      }
    }
  }
  let boardGeom = { cssSize: 390, pad: 11, inner: 368, cell: 368 / BOARD_SIZE };

  function syncBoardCanvas() {
    const canvas = $("board-canvas");
    if (!canvas) return null;
    const shell = $("board-shell") || canvas.parentElement;
    const cssSize = Math.max(240, Math.round((shell && shell.clientWidth) || canvas.clientWidth || 390));
    const dpr = Math.min(window.devicePixelRatio || 1, 3);
    const targetPx = Math.round(cssSize * dpr);
    if (canvas.width !== targetPx || canvas.height !== targetPx) {
      canvas.width = targetPx;
      canvas.height = targetPx;
    }
    const ctx = canvas.getContext("2d");
    if (!ctx) return null;
    const scale = targetPx / cssSize;
    ctx.setTransform(scale, 0, 0, scale, 0, 0);
    const pad = cssSize <= 480 ? 11 : 15;
    const inner = cssSize - pad * 2;
    const cell = inner / BOARD_SIZE;
    boardGeom = { cssSize, pad, inner, cell };
    return { ctx, cssSize, pad, inner, cell, canvas };
  }

  function boardHitTest(clientX, clientY) {
    const canvas = $("board-canvas");
    if (!canvas) return null;
    const rect = canvas.getBoundingClientRect();
    if (!rect || rect.width <= 0 || rect.height <= 0) return null;
    const px = ((clientX - rect.left) / rect.width) * boardGeom.cssSize;
    const py = ((clientY - rect.top) / rect.height) * boardGeom.cssSize;
    const x = Math.floor((px - boardGeom.pad) / boardGeom.cell);
    const y = Math.floor((py - boardGeom.pad) / boardGeom.cell);
    if (x < 0 || x >= BOARD_SIZE || y < 0 || y >= BOARD_SIZE) return null;
    return [x, y];
  }

  function handleBoardTapAt(clientX, clientY) {
    if (state.mode === "ai-vs-ai") return;
    if (isAiTurn(currentMoves()) && (state.thinking || state.playTimer)) return;
    const xy = boardHitTest(clientX, clientY);
    if (!xy) return;
    playMove(xy[0], xy[1], false);
  }

  function buildBoardChrome() {
    const canvas = $("board-canvas");
    if (!canvas) return;
    const activeNonMousePointers = new Set();
    let lastNonMousePointerAt = 0;
    canvas.addEventListener("pointerdown", (e) => {
      if (e.pointerType && e.pointerType !== "mouse") {
        activeNonMousePointers.add(e.pointerId);
        lastNonMousePointerAt = Date.now();
      }
    });
    const releaseNonMousePointer = (e) => {
      if (activeNonMousePointers.delete(e.pointerId) || (e.pointerType && e.pointerType !== "mouse")) {
        lastNonMousePointerAt = Date.now();
      }
    };
    canvas.addEventListener("pointerup", releaseNonMousePointer);
    canvas.addEventListener("pointercancel", releaseNonMousePointer);
    canvas.addEventListener("click", (e) => {
      if (e.button !== 0) return;
      handleBoardTapAt(e.clientX, e.clientY);
    });
    // Desktop mouse right-click on the board undoes the previous move without opening browser context menu.
    // Guard against keyboard context-menu keys (button === 0) and active/recent touch/pen holds on hybrid laptops.
    canvas.addEventListener("contextmenu", (e) => {
      const hasPointerType = typeof e.pointerType === "string" && e.pointerType.length > 0;
      const isMouseRightClick = hasPointerType
        ? e.pointerType === "mouse"
        : e.button === 2 &&
          activeNonMousePointers.size === 0 &&
          Date.now() - lastNonMousePointerAt > 1000 &&
          Boolean(window.matchMedia && window.matchMedia("(hover: hover) and (pointer: fine)").matches);
      if (!isMouseRightClick) return;
      e.preventDefault();
      if (state.mode === "ai-vs-ai") return;
      undoMove();
    });
    canvas.addEventListener("pointermove", (e) => {
      if (e.pointerType !== "mouse") return;
      const xy = boardHitTest(e.clientX, e.clientY);
      const prev = state.hoverCell;
      const changed =
        (xy == null) !== (prev == null) ||
        (xy && prev && (xy[0] !== prev[0] || xy[1] !== prev[1]));
      if (changed) {
        state.hoverCell = xy;
        renderBoard();
      }
    });
    canvas.addEventListener("pointerleave", () => {
      if (state.hoverCell !== null) {
        state.hoverCell = null;
        renderBoard();
      }
    });

    const shell = $("board-shell") || canvas.parentElement;
    if (typeof ResizeObserver === "function" && shell) {
      const ro = new ResizeObserver(() => renderBoard());
      ro.observe(shell);
    } else {
      window.addEventListener("resize", renderBoard);
    }
  }

  function renderCoordLabels() {
    renderBoard();
  }

  /* ---------- Rendering Board, Overlays, Eval Bar, Multi-PV, Chart, Moves ---------- */
  function pvRowWinBand(row) {
    const score = row?.score;
    if (!Number.isFinite(score)) return "blue";
    if (score >= MATE_THRESHOLD) return "green";
    if (score <= -MATE_THRESHOLD) return "gray";
    const useCal = row.nnueLoaded ?? state.nnueLoaded;
    const stmWdl = computeStmWdl(
      score,
      row.stmIsBlack ?? isBlackTurn(),
      row.ply ?? state.ply,
      row.rule ?? state.rule,
      useCal
    );
    const exp10 = quantizeStmExpectedScoreTenths(score, stmWdl);
    if (exp10 >= 667) return "green";
    if (exp10 >= 334) return "blue";
    return "gray";
  }

  function buildPvRankStyles(rows) {
    const styleMap = new Map();
    const groups = { green: [], blue: [], gray: [] };
    for (const r of rows) {
      groups[pvRowWinBand(r)].push(r);
    }
    for (const band of ["green", "blue", "gray"]) {
      const list = groups[band];
      const count = list.length;
      const [c0, c1] = CAND_BAND_RAMPS[band];
      for (let i = 0; i < count; i++) {
        const t = count > 1 ? i / (count - 1) : 0;
        const r = Math.round(c0[0] + (c1[0] - c0[0]) * t);
        const g = Math.round(c0[1] + (c1[1] - c0[1]) * t);
        const b = Math.round(c0[2] + (c1[2] - c0[2]) * t);
        styleMap.set(list[i], {
          tierClass: `cand-tier-${band}`,
          css: `rgb(${r}, ${g}, ${b})`,
        });
      }
    }
    return styleMap;
  }

  function renderBoard() {
    const moves = currentMoves();
    const outcome = detectOutcome(moves);
    const forbiddenMap = !outcome ? getForbiddenMap(moves, state.rule) : EMPTY_FORBID_MAP;
    const stoneAt = new Map();
    moves.forEach(([x, y], i) => stoneAt.set(`${x},${y}`, i));

    const winSet = new Set((outcome?.line || []).map(([x, y]) => `${x},${y}`));

    const hideEval = !state.showEval;

    // Policy heatmap lookup
    const policyMap = new Map();
    if (state.showPolicy && !outcome && !hideEval) {
      for (const p of state.policyList) {
        if (p.pm >= 5) policyMap.set(`${p.x},${p.y}`, p.pm);
      }
    }

    // Multi-PV candidate lookup (ordered by engine rank)
    const candMap = new Map();
    const pvRows = [...state.pvMap.values()].sort((a, b) => a.rank - b.rank);
    const pvStyles = buildPvRankStyles(pvRows);
    if (state.showCand && !outcome && !hideEval && state.mode === "analyze") {
      for (const row of pvRows) {
        if (!row.pv.length) continue;
        const [cx, cy] = row.pv[0];
        const k = `${cx},${cy}`;
        if (!stoneAt.has(k) && !candMap.has(k)) {
          candMap.set(k, row);
        }
      }
    }

    // PV ghost stones: hover > click-pinned PV move > "show #1 PV" toggle
    const ghostMap = new Map();
    const previewRow = hideEval
      ? null
      : findPvRowByMoveKey(state.hoverPvMove) ||
        findPvRowByMoveKey(state.pinnedPvMove) ||
        (state.showTopPv ? state.pvMap.get(1) : null);
    if (previewRow && !outcome) {
      previewRow.pv.forEach(([gx, gy], idx) => {
        const k = `${gx},${gy}`;
        if (!stoneAt.has(k) && !ghostMap.has(k)) {
          ghostMap.set(k, { step: idx + 1, isBlack: (state.ply + idx) % 2 === 0 });
        }
      });
    }

    const geom = syncBoardCanvas();
    if (geom) {
      const { ctx, cssSize, pad, cell, canvas } = geom;
      const fontFamily = getBoardFont();
      const isLightBoard = state.theme === "light";
      const cxOf = (x) => pad + (x + 0.5) * cell;
      const cyOf = (y) => pad + (y + 0.5) * cell;

      // 1. Warm wooden board gradient (full-canvas bitmap resists OEM Force-Dark)
      const woodGrad = ctx.createLinearGradient(0, 0, cssSize * 0.82, cssSize);
      woodGrad.addColorStop(0, isLightBoard ? "#ecd7b2" : "#d4a668");
      woodGrad.addColorStop(1, isLightBoard ? "#e0c492" : "#c29150");
      ctx.fillStyle = woodGrad;
      ctx.fillRect(0, 0, cssSize, cssSize);

      // 2. 15x15 Grid lines
      const firstX = cxOf(0);
      const lastX = cxOf(BOARD_SIZE - 1);
      const firstY = cyOf(0);
      const lastY = cyOf(BOARD_SIZE - 1);
      ctx.strokeStyle = isLightBoard ? "#7d5d38" : "#5b3b1b";
      ctx.lineCap = "square";
      for (let i = 0; i < BOARD_SIZE; i++) {
        const isEdge = i === 0 || i === BOARD_SIZE - 1;
        ctx.lineWidth = isEdge ? Math.max(1.2, cell * 0.04) : Math.max(0.75, cell * 0.022);
        const px = cxOf(i);
        const py = cyOf(i);
        ctx.beginPath();
        ctx.moveTo(firstX, py);
        ctx.lineTo(lastX, py);
        ctx.moveTo(px, firstY);
        ctx.lineTo(px, lastY);
        ctx.stroke();
      }

      // 3. Traditional 5 star points
      ctx.fillStyle = isLightBoard ? "#6a4c2a" : "#4e3114";
      const starR = Math.max(2.1, cell * 0.095);
      for (const [sx, sy] of [[3, 3], [11, 3], [7, 7], [3, 11], [11, 11]]) {
        ctx.beginPath();
        ctx.arc(cxOf(sx), cyOf(sy), starR, 0, Math.PI * 2);
        ctx.fill();
      }

      // 4. Symmetric left, right, and bottom coordinate labels
      const coordPx = cssSize <= 480 ? 8.5 : 9.5;
      ctx.fillStyle = isLightBoard ? "rgba(52, 34, 16, 0.72)" : "rgba(24, 16, 8, 0.72)";
      ctx.font = `500 ${coordPx}px ${fontFamily}`;
      for (let i = 0; i < BOARD_SIZE; i++) {
        const xTxt = state.useRawCoords ? String(i) : COLS[i];
        const yTxt = state.useRawCoords ? String(i) : String(BOARD_SIZE - i);
        const py = cyOf(i);
        drawCenteredText(ctx, yTxt, pad * 0.5, py);
        drawCenteredText(ctx, yTxt, cssSize - pad * 0.5, py);
        drawCenteredText(ctx, xTxt, cxOf(i), cssSize - pad * 0.5);
      }

      // 4b. Subtle under-stone outward-radiating warm crimson halo for the latest move.
      // Drawn immediately after the grid/coords (strictly beneath policy markers, candidates,
      // PV ghosts, and all stones) so it emanates naturally from under the latest stone without
      // tinting adjacent overlays or stones.
      const stoneR = cell * 0.43;
      const lastIdx = moves.length - 1;
      if (lastIdx >= 0) {
        const [lx, ly] = moves[lastIdx];
        if (!winSet.has(`${lx},${ly}`)) {
          const lcx = cxOf(lx);
          const lcy = cyOf(ly);
          const glowGrad = ctx.createRadialGradient(lcx, lcy, stoneR * 0.85, lcx, lcy, stoneR * 1.62);
          if (isLightBoard) {
            glowGrad.addColorStop(0, "rgba(201, 56, 62, 0.52)");
            glowGrad.addColorStop(0.42, "rgba(201, 56, 62, 0.26)");
            glowGrad.addColorStop(0.74, "rgba(201, 56, 62, 0.08)");
            glowGrad.addColorStop(1, "rgba(201, 56, 62, 0)");
          } else {
            glowGrad.addColorStop(0, "rgba(229, 83, 88, 0.58)");
            glowGrad.addColorStop(0.42, "rgba(229, 83, 88, 0.30)");
            glowGrad.addColorStop(0.74, "rgba(229, 83, 88, 0.09)");
            glowGrad.addColorStop(1, "rgba(229, 83, 88, 0)");
          }
          ctx.beginPath();
          ctx.arc(lcx, lcy, stoneR * 1.62, 0, Math.PI * 2);
          ctx.fillStyle = glowGrad;
          ctx.fill();
        }
      }

      // 5. Policy heatmap circles
      if (policyMap.size > 0) {
        for (const [k, pm] of policyMap.entries()) {
          if (stoneAt.has(k)) continue;
          const [x, y] = k.split(",").map(Number);
          const ratio = Math.min(1, pm / 500);
          const alpha = 0.22 + ratio * 0.65;
          const r = cell * (0.22 + ratio * 0.22);
          const cx = cxOf(x);
          const cy = cyOf(y);
          ctx.beginPath();
          ctx.arc(cx, cy, r, 0, Math.PI * 2);
          ctx.fillStyle = `rgba(139, 92, 246, ${alpha.toFixed(2)})`;
          ctx.fill();
          if (pm >= 20 && !candMap.has(k) && !ghostMap.has(k)) {
            ctx.fillStyle = "#ffffff";
            ctx.font = `700 ${Math.max(7.5, cell * 0.27).toFixed(1)}px ${fontFamily}`;
            drawCenteredText(ctx, `${Math.round(pm / 10)}%`, cx, cy);
          }
        }
      }

      // 5b. Renju Black forbidden-move markers (red X on empty forbidden intersections)
      if (state.rule === "renju" && state.showForbidden && forbiddenMap.size > 0) {
        const arm = cell * 0.21;
        const ringR = cell * 0.3;
        const lw = Math.max(1.8, cell * 0.085);
        for (const k of forbiddenMap.keys()) {
          if (stoneAt.has(k)) continue;
          const [fx, fy] = k.split(",").map(Number);
          const cx = cxOf(fx);
          const cy = cyOf(fy);
          ctx.beginPath();
          ctx.arc(cx, cy, ringR, 0, Math.PI * 2);
          ctx.fillStyle = isLightBoard ? "rgba(201, 56, 62, 0.13)" : "rgba(229, 83, 88, 0.16)";
          ctx.fill();
          ctx.beginPath();
          ctx.moveTo(cx - arm, cy - arm);
          ctx.lineTo(cx + arm, cy + arm);
          ctx.moveTo(cx + arm, cy - arm);
          ctx.lineTo(cx - arm, cy + arm);
          ctx.strokeStyle = isLightBoard ? "#c9383e" : "#e55358";
          ctx.lineWidth = lw;
          ctx.lineCap = "round";
          ctx.stroke();
        }
      }

      // 6. Desktop hover preview stone
      const canPlayNow = !outcome && state.mode !== "ai-vs-ai" && !(isAiTurn(moves) && (state.thinking || state.playTimer));
      let hoverTitle = "15x15 五子棋棋盘";
      if (state.hoverCell) {
        const [hx, hy] = state.hoverCell;
        const hk = `${hx},${hy}`;
        const label = `${toStdCoord(hx, hy)} (${hk})`;
        const hIdx = stoneAt.get(hk);
        if (hIdx != null) {
          hoverTitle = `${label} · 第 ${hIdx + 1} 手 (${hIdx % 2 === 0 ? "黑" : "白"})`;
          canvas.style.cursor = "default";
        } else if (forbiddenMap.has(hk)) {
          const reason = FORBID_LABELS[forbiddenMap.get(hk)] || "禁手";
          hoverTitle = `${label} · ${reason}（黑方不可落子）`;
          canvas.style.cursor = "not-allowed";
        } else {
          const hCand = candMap.get(hk);
          if (hCand) {
            const hUseCal = hCand.nnueLoaded ?? state.nnueLoaded;
            const hWdl = computeStmWdl(
              hCand.score,
              hCand.stmIsBlack ?? isBlackTurn(),
              hCand.ply ?? state.ply,
              hCand.rule ?? state.rule,
              hUseCal
            );
            hoverTitle = `${label} · 候选 #${hCand.rank} · 评分 ${formatScoreShort(hCand.score, false)} (${formatWdlTooltip(hCand.score, hWdl, hUseCal)})`;
          } else {
            hoverTitle = label;
          }
          canvas.style.cursor = canPlayNow ? "pointer" : "default";
          if (canPlayNow && !candMap.has(hk) && !ghostMap.has(hk)) {
            const cx = cxOf(hx);
            const cy = cyOf(hy);
            const hr = cell * 0.36;
            ctx.beginPath();
            ctx.arc(cx, cy, hr, 0, Math.PI * 2);
            ctx.fillStyle = isBlackTurn() ? "rgba(18, 24, 34, 0.48)" : "rgba(245, 248, 252, 0.62)";
            ctx.fill();
            ctx.lineWidth = 1.6;
            ctx.strokeStyle = "rgba(255, 255, 255, 0.35)";
            ctx.stroke();
          }
        }
      } else {
        canvas.style.cursor = canPlayNow ? "pointer" : "default";
      }
      canvas.title = hoverTitle;

      // 7. Multi-PV candidate badges (skipped where PV ghost occupies the cell)
      if (candMap.size > 0) {
        const badgeR = cell * (cssSize <= 480 ? 0.44 : 0.4);
        for (const [k, cand] of candMap.entries()) {
          if (ghostMap.has(k)) continue;
          const [x, y] = k.split(",").map(Number);
          const cx = cxOf(x);
          const cy = cyOf(y);
          const rankStyle = pvStyles.get(cand) || { tierClass: "cand-tier-blue", css: "rgb(24, 114, 210)" };
          const valTxt = formatScoreShort(cand.score, false);
          const subTxt = `#${cand.rank}`;

          ctx.save();
          ctx.shadowColor = "rgba(0, 0, 0, 0.35)";
          ctx.shadowBlur = 4;
          ctx.shadowOffsetY = 1.5;
          ctx.beginPath();
          ctx.arc(cx, cy, badgeR, 0, Math.PI * 2);
          ctx.fillStyle = rankStyle.css;
          ctx.fill();
          ctx.restore();

          if (cand.rank === 1) {
            ctx.beginPath();
            ctx.arc(cx, cy, badgeR + 1.4, 0, Math.PI * 2);
            ctx.strokeStyle = "rgba(20, 134, 84, 0.32)";
            ctx.lineWidth = 1.6;
            ctx.stroke();

            ctx.beginPath();
            ctx.arc(cx, cy, badgeR - 0.6, 0, Math.PI * 2);
            ctx.strokeStyle = "rgba(248, 241, 222, 0.74)";
            ctx.lineWidth = 1.3;
            ctx.stroke();
          }

          ctx.fillStyle = "#ffffff";
          let valSize = Math.max(7.2, Math.min(10.5, cell * (valTxt.length >= 5 ? 0.23 : valTxt.length >= 4 ? 0.26 : 0.28)));
          const subSize = Math.max(6.4, Math.min(8.5, cell * 0.21));
          ctx.font = `700 ${valSize.toFixed(1)}px ${fontFamily}`;
          const maxInnerW = Math.max(8, (badgeR - (cand.rank === 1 ? 1.4 : 0.4)) * 1.66);
          const measuredW = ctx.measureText(valTxt).width;
          if (Number.isFinite(measuredW) && measuredW > maxInnerW) {
            valSize = Math.max(5.8, valSize * (maxInnerW / measuredW));
            ctx.font = `700 ${valSize.toFixed(1)}px ${fontFamily}`;
          }
          drawCenteredText(ctx, valTxt, cx, cy - badgeR * 0.24, maxInnerW);
          ctx.font = `600 ${subSize.toFixed(1)}px ${fontFamily}`;
          drawCenteredText(ctx, subTxt, cx, cy + badgeR * 0.34);
        }
      }

      // 8. PV ghost stones with 4 symmetric quadrant blue arcs
      if (ghostMap.size > 0) {
        const ghostR = cell * (cssSize <= 480 ? 0.43 : 0.4);
        const arcR = ghostR * 0.9;
        const arcW = Math.max(1.8, ghostR * 0.16);
        const deg = Math.PI / 180;
        const quadrants = [
          [18 * deg, 72 * deg],
          [108 * deg, 162 * deg],
          [198 * deg, 252 * deg],
          [288 * deg, 342 * deg],
        ];
        for (const [k, ghost] of ghostMap.entries()) {
          const [x, y] = k.split(",").map(Number);
          const cx = cxOf(x);
          const cy = cyOf(y);

          ctx.beginPath();
          ctx.arc(cx, cy, ghostR, 0, Math.PI * 2);
          ctx.fillStyle = ghost.isBlack ? "rgba(20, 22, 28, 0.74)" : "rgba(242, 244, 248, 0.84)";
          ctx.fill();

          ctx.strokeStyle = "#3794ff";
          ctx.lineWidth = arcW;
          ctx.lineCap = "round";
          for (const [a0, a1] of quadrants) {
            ctx.beginPath();
            ctx.arc(cx, cy, arcR, a0, a1);
            ctx.stroke();
          }

          ctx.fillStyle = ghost.isBlack ? "#dceeff" : "#0e4a7b";
          ctx.font = `700 ${Math.max(8.5, Math.min(11.5, cell * 0.32)).toFixed(1)}px ${fontFamily}`;
          drawCenteredText(ctx, String(ghost.step), cx, cy);
        }
      }

      // 9. Placed stones (Black & White) — exact CSS radial-gradient(farthest-corner) matte dome
      for (let i = 0; i < moves.length; i++) {
        const [x, y] = moves[i];
        const key = `${x},${y}`;
        const cx = cxOf(x);
        const cy = cyOf(y);
        const isB = i % 2 === 0;
        const isLast = i === lastIdx;
        const isWin = winSet.has(key);

        ctx.save();
        if (isWin) {
          ctx.shadowColor = "rgba(250, 204, 21, 0.72)";
          ctx.shadowBlur = 10;
        } else if (isLast) {
          ctx.shadowColor = isB ? "rgba(0, 0, 0, 0.44)" : "rgba(0, 0, 0, 0.32)";
          ctx.shadowBlur = 2.8;
          ctx.shadowOffsetX = 0.4;
          ctx.shadowOffsetY = 1.0;
        } else {
          ctx.shadowColor = isB ? "rgba(0, 0, 0, 0.55)" : "rgba(0, 0, 0, 0.4)";
          ctx.shadowBlur = 3.5;
          ctx.shadowOffsetX = 1;
          ctx.shadowOffsetY = 2;
        }

        // CSS radial-gradient(circle at 33% 28% / 32% 26%) uses farthest-corner (~1.97r / 2.02r)
        // centered on the same upper-left point, producing a smooth velvety matte stone dome.
        const gx = isB ? cx - stoneR * 0.34 : cx - stoneR * 0.36;
        const gy = isB ? cy - stoneR * 0.44 : cy - stoneR * 0.48;
        const grad = ctx.createRadialGradient(gx, gy, 0, gx, gy, stoneR * (isB ? 1.97 : 2.02));
        if (isB) {
          grad.addColorStop(0, "#484a52");
          grad.addColorStop(0.5, "#191a1e");
          grad.addColorStop(1, "#09090b");
        } else {
          grad.addColorStop(0, "#ffffff");
          grad.addColorStop(0.58, "#efefef");
          grad.addColorStop(1, "#cfd3da");
        }

        ctx.beginPath();
        ctx.arc(cx, cy, stoneR, 0, Math.PI * 2);
        ctx.fillStyle = grad;
        ctx.fill();
        ctx.restore();

        if (!isB) {
          ctx.beginPath();
          ctx.arc(cx, cy, stoneR - 0.5, 0, Math.PI * 2);
          ctx.strokeStyle = "rgba(130, 134, 142, 0.45)";
          ctx.lineWidth = 1;
          ctx.stroke();
        }

        if (isWin) {
          ctx.beginPath();
          ctx.arc(cx, cy, stoneR + 1.2, 0, Math.PI * 2);
          ctx.strokeStyle = "#facc15";
          ctx.lineWidth = Math.max(2.2, cell * 0.075);
          ctx.stroke();
        }

        if (state.showNumbers) {
          const numStr = String(i + 1);
          const scale = numStr.length >= 3 ? 0.31 : 0.36;
          const fontPx = Math.max(9, Math.min(12.5, cell * scale));
          ctx.fillStyle = isB ? "#f0f0f2" : "#161618";
          ctx.font = `700 ${fontPx.toFixed(1)}px ${fontFamily}`;
          drawCenteredText(ctx, numStr, cx, cy);
        }
      }
    }

    // Banners
    const winEl = $("banner-win");
    if (outcome) {
      winEl.classList.remove("hidden");
      winEl.innerHTML =
        outcome.winner === "draw"
          ? "<b>满盘和棋</b>（225 手无五连）"
          : outcome.reason === "no-legal"
          ? `<b>白方获胜！</b>（黑方无合法落点，共 ${moves.length} 手）`
          : `<b>${outcome.winner === "black" ? "黑方" : "白方"}五连获胜！</b>（共 ${moves.length} 手）`;
    } else {
      winEl.classList.add("hidden");
    }

    const brEl = $("banner-branch");
    if (state.branchMoves) {
      brEl.classList.remove("hidden");
      $("branch-text").textContent = `当前处于变着分支（分叉自第 ${state.branchOrigin} 手，主线共 ${state.mainMoves.length} 手）`;
    } else {
      brEl.classList.add("hidden");
    }

    const swapEl = $("banner-swap");
    if (isSwap1Available(moves) && !outcome) {
      swapEl.classList.remove("hidden");
    } else {
      swapEl.classList.add("hidden");
    }

    // Ply controls & turn indicator
    const lineLen = activeLine().length;
    $("b-range").max = String(lineLen);
    $("b-range").value = String(state.ply);
    $("b-ply").textContent = `${state.ply} / ${lineLen}`;
    $("turn-hint").textContent = outcome
      ? "已终局"
      : `${isBlackTurn() ? "黑走" : "白走"} · #${state.ply + 1}`;
  }

  function renderEvalBar() {
    const moves = currentMoves();
    const outcome = detectOutcome(moves);
    const pv1 = state.pvMap.get(1);
    const hasSearchScore = Boolean(!outcome && pv1 && Number.isFinite(pv1.score));
    const fallbackEval =
      !outcome && !hasSearchScore && (state.mode === "ai-vs-ai" || isHumanVsAiMode()) ? state.lastAiEval : null;
    const rawCached =
      !outcome && !hasSearchScore && !fallbackEval ? state.scoresByKey.get(movesKey(moves)) : undefined;
    const cachedEval =
      rawCached && typeof rawCached === "object"
        ? rawCached
        : Number.isFinite(rawCached)
          ? { blackCp: rawCached, ply: state.ply, rule: state.rule, nnueLoaded: state.nnueLoaded }
          : null;
    const hasCachedScore = Boolean(cachedEval && Number.isFinite(cachedEval.blackCp));
    const hasEval = Boolean(outcome) || hasSearchScore || Boolean(fallbackEval) || hasCachedScore;
    const showBar = state.showEvalBar;
    const wrap = $("eval-bar-wrap");
    if (wrap) {
      wrap.classList.toggle("eval-off", !showBar);
    }
    if (!showBar) {
      $("wdl-black").textContent = "—";
      $("wdl-white").textContent = "—";
      const drawEl = $("wdl-draw");
      if (drawEl) {
        drawEl.textContent = "和 —";
        drawEl.classList.add("hidden");
      }
      const barEl = $("wdl-bar");
      if (barEl) barEl.title = "黑胜 / 和棋 / 白胜 概率估计";
      const scoreEl = $("eval-score");
      scoreEl.textContent = "—";
      scoreEl.className = "eval-score";
      return;
    }

    let b10 = 500;
    let d10 = 0;
    let w10 = 500;
    let blackCp = null;
    let evalPly = state.ply;
    let evalRule = state.rule;
    let evalUseCal = state.nnueLoaded;

    if (outcome) {
      if (outcome.winner === "black") {
        b10 = 1000;
        d10 = 0;
        w10 = 0;
      } else if (outcome.winner === "white") {
        b10 = 0;
        d10 = 0;
        w10 = 1000;
      } else {
        b10 = 0;
        d10 = 1000;
        w10 = 0;
      }
    } else {
      if (hasSearchScore) {
        const stmIsBlack = pv1.stmIsBlack ?? isBlackTurn();
        blackCp = stmIsBlack ? pv1.score : -pv1.score;
        evalPly = pv1.ply ?? state.ply;
        evalRule = pv1.rule ?? state.rule;
        evalUseCal = pv1.nnueLoaded ?? state.nnueLoaded;
      } else if (fallbackEval) {
        blackCp = fallbackEval.blackCp;
        evalPly = fallbackEval.ply ?? state.ply;
        evalRule = fallbackEval.rule ?? state.rule;
        evalUseCal = fallbackEval.nnueLoaded ?? state.nnueLoaded;
      } else if (hasCachedScore) {
        blackCp = cachedEval.blackCp;
        evalPly = cachedEval.ply ?? state.ply;
        evalRule = cachedEval.rule ?? state.rule;
        evalUseCal = cachedEval.nnueLoaded ?? state.nnueLoaded;
      }

      if (hasEval && Number.isFinite(blackCp)) {
        const wdl = computeWdlFromBlackCp(blackCp, evalPly, evalRule, evalUseCal);
        [b10, d10, w10] = quantizeWdlTriplet(wdl.b, wdl.d, wdl.w, 1000);
      }
    }

    const bStr = (b10 / 10).toFixed(1);
    const dStr = (d10 / 10).toFixed(1);
    const wStr = (w10 / 10).toFixed(1);
    $("bar-b").style.width = `${bStr}%`;
    $("bar-d").style.width = `${dStr}%`;
    $("bar-w").style.width = `${wStr}%`;
    $("wdl-black").textContent = hasEval ? `${bStr}%` : "—";
    $("wdl-white").textContent = hasEval ? `${wStr}%` : "—";
    const drawEl = $("wdl-draw");
    if (drawEl) {
      const showDraw = hasEval && d10 >= 5;
      drawEl.textContent = showDraw ? `和 ${dStr}%` : "和 —";
      drawEl.classList.toggle("hidden", !showDraw);
    }
    const barEl = $("wdl-bar");
    if (barEl) {
      barEl.title = hasEval
        ? `黑胜 ${bStr}% · 和棋 ${dStr}% · 白胜 ${wStr}%`
        : "黑胜 / 和棋 / 白胜 概率估计";
    }

    const scoreEl = $("eval-score");
    if (outcome) {
      scoreEl.textContent = outcome.winner === "black" ? "黑胜" : outcome.winner === "white" ? "白胜" : "和棋";
      scoreEl.className =
        "eval-score" + (outcome.winner === "black" ? " win" : outcome.winner === "white" ? " loss" : "");
    } else {
      scoreEl.textContent = !Number.isFinite(blackCp) ? "—" : formatScoreLong(blackCp, true);
      const clsCp = Number.isFinite(blackCp) ? blackCp : 0;
      scoreEl.className =
        "eval-score" +
        (clsCp >= MATE_THRESHOLD ? " win" : clsCp <= -MATE_THRESHOLD ? " loss" : clsCp < -20 ? " neg" : "");
    }
  }

  function createPvRowElement() {
    const tr = document.createElement("tr");
    tr.innerHTML =
      '<td><span class="pv-rank"></span></td>' +
      "<td><b></b></td>" +
      '<td class="pv-score-cell"><b></b><small class="pv-wdl"></small></td>' +
      '<td class="mono"></td>' +
      '<td class="pv-line"><div class="pv-line-text"></div></td>';
    return tr;
  }

  function updatePvSelectionClasses() {
    const tbody = $("pv-tbody");
    tbody.querySelectorAll("tr[data-move]").forEach((rowEl) => {
      rowEl.classList.toggle("pv-selected", Boolean(state.pinnedPvMove) && rowEl.dataset.move === state.pinnedPvMove);
    });
  }

  function renderPvDetail() {
    const el = $("pv-detail");
    if (!el) return;
    if (!state.showEval || !state.pinnedPvMove) {
      el.classList.add("hidden");
      return;
    }
    const row = findPvRowByMoveKey(state.pinnedPvMove);
    if (!row || !row.pv.length) {
      el.classList.add("hidden");
      return;
    }
    const rows = [...state.pvMap.values()].sort((a, b) => a.rank - b.rank);
    const pvStyles = buildPvRankStyles(rows);
    const rankStyle = pvStyles.get(row) || { tierClass: "cand-tier-blue", css: "rgb(24, 114, 210)" };
    const moveTxt = fmtCoord(row.pv[0][0], row.pv[0][1]);
    const boundTag = row.bound === "lowerbound" ? " ≥" : row.bound === "upperbound" ? " ≤" : "";
    const rowUseCal = row.nnueLoaded ?? state.nnueLoaded;
    const rowWdl = computeStmWdl(
      row.score,
      row.stmIsBlack ?? isBlackTurn(),
      row.ply ?? state.ply,
      row.rule ?? state.rule,
      rowUseCal
    );
    const wdlText = formatWdlTooltip(row.score, rowWdl, rowUseCal);
    const fullSeq = row.pv.map(([x, y]) => fmtCoord(x, y)).join(" → ");
    el.innerHTML =
      `<div class="pv-detail-head">` +
      `<span class="pv-rank ${rankStyle.tierClass}" style="background-color:${rankStyle.css}">#${row.rank}</span>` +
      `<span>${esc(moveTxt)}</span>` +
      `<span class="pv-detail-meta">${esc(formatScoreShort(row.score, false))}${boundTag} (${esc(wdlText)}) · 共 ${row.pv.length} 手</span>` +
      `</div>` +
      `<div class="pv-detail-seq">${esc(fullSeq)}</div>`;
    el.classList.remove("hidden");
  }

  function renderPvTable(forceUpdate = false) {
    const tbody = $("pv-tbody");
    const hideEval = !state.showEval;
    const rows = hideEval ? [] : [...state.pvMap.values()].sort((a, b) => a.rank - b.rank);
    const hasLiveRows = Boolean(tbody.querySelector("tr[data-move]"));

    if (!rows.length) {
      state.pvDirtyWhileFrozen = false;
      const curMoves = currentMoves();
      const outcome = detectOutcome(curMoves);
      const emptyMsg = hideEval
        ? "已在设置中隐藏评估与推荐"
        : outcome
        ? "对局已结束"
        : state.playTimer
        ? "自动回放中…"
        : state.mode === "analyze" && !state.analyzing
        ? "点击「开始分析」后实时展示候选变化"
        : state.mode === "analyze" && curMoves.length === 0
        ? "棋盘为空，落第一手后自动开始实时分析"
        : isHumanVsAiMode() && state.engineReady && !state.thinking && !isAiTurn(curMoves)
        ? "轮到你落子 · AI 思考时将展示最新评估"
        : "等待引擎搜索结果…";
      if (hasLiveRows || tbody.children.length !== 1 || !tbody.firstElementChild.querySelector(".empty-cell")) {
        tbody.innerHTML = `<tr><td colspan="5" class="empty-cell">${emptyMsg}</td></tr>`;
      } else {
        tbody.firstElementChild.firstElementChild.textContent = emptyMsg;
      }
      renderPvDetail();
      return;
    }

    // Keep row positions stable while the user hovers or presses over the PV list;
    // background search updates flush immediately once the pointer leaves or click completes.
    if (state.pvFrozen && !forceUpdate && hasLiveRows) {
      state.pvDirtyWhileFrozen = true;
      return;
    }
    state.pvDirtyWhileFrozen = false;

    if (!hasLiveRows) {
      tbody.innerHTML = "";
    }

    while (tbody.children.length < rows.length) {
      tbody.appendChild(createPvRowElement());
    }
    while (tbody.children.length > rows.length) {
      tbody.lastElementChild.remove();
    }

    const pvStyles = buildPvRankStyles(rows);
    for (let i = 0; i < rows.length; i++) {
      const r = rows[i];
      const tr = tbody.children[i];
      const first = r.pv[0];
      const moveKey = first ? `${first[0]},${first[1]}` : "";
      const moveTxt = first ? fmtCoord(first[0], first[1]) : "—";
      const rowUseCal = r.nnueLoaded ?? state.nnueLoaded;
      const rowWdl = computeStmWdl(
        r.score,
        r.stmIsBlack ?? isBlackTurn(),
        r.ply ?? state.ply,
        r.rule ?? state.rule,
        rowUseCal
      );
      const boundTag = r.bound === "lowerbound" ? " ≥" : r.bound === "upperbound" ? " ≤" : "";
      const pvText = r.pv.map(([x, y]) => fmtCoord(x, y)).join(" → ");
      const rankStyle = pvStyles.get(r) || { tierClass: "cand-tier-blue", css: "rgb(24, 114, 210)" };

      tr.dataset.move = moveKey;
      tr.dataset.rank = String(r.rank);
      tr.classList.toggle("pv-selected", Boolean(state.pinnedPvMove) && moveKey === state.pinnedPvMove);

      const cells = tr.children;
      const rankBadge = cells[0].firstElementChild;
      rankBadge.className = `pv-rank ${rankStyle.tierClass}`;
      rankBadge.style.backgroundColor = rankStyle.css;
      rankBadge.textContent = `#${r.rank}`;

      cells[1].firstElementChild.textContent = moveTxt;

      cells[2].children[0].textContent = `${formatScoreShort(r.score, false)}${boundTag}`;
      cells[2].children[1].textContent = formatWdlBrief(r.score, rowWdl, rowUseCal);
      cells[2].title = formatWdlTooltip(r.score, rowWdl, rowUseCal);

      cells[3].textContent = r.depth != null ? String(r.depth) : "—";

      cells[4].firstElementChild.textContent = pvText;
      cells[4].title = pvText;
    }
    renderPvDetail();
  }

  function renderAnalysisViews() {
    renderEvalBar();

    const hideEval = !state.showEval;
    const st = state.latestStats;
    $("st-depth").textContent = !hideEval && st.depth != null ? `${st.depth}${st.seldepth ? ` / ${st.seldepth}` : ""}` : "—";
    $("st-nodes").textContent = !hideEval && st.nodes != null ? st.nodes.toLocaleString() : "—";
    $("st-nps").textContent = !hideEval && st.nps != null ? `${Math.round(st.nps / 1000).toLocaleString()}k` : "—";
    $("st-time").textContent = !hideEval && st.time != null ? (st.time >= 1000 ? `${(st.time / 1000).toFixed(2)}s` : `${st.time}ms`) : "—";

    renderPvTable();
    renderScoreChart();
  }

  function renderScoreChart() {
    const el = $("score-chart");
    if (!state.showEval) {
      el.innerHTML = '<div class="empty-cell">已在设置中隐藏胜率走势曲线（可在设置中重新开启）</div>';
      return;
    }
    const isLight = state.theme === "light";
    const line = activeLine();
    const pts = [];
    for (let p = 1; p <= line.length; p++) {
      const key = movesKey(line.slice(0, p));
      if (state.scoresByKey.has(key)) {
        const entry = state.scoresByKey.get(key);
        const cp = typeof entry === "number" ? entry : entry?.blackCp;
        if (!Number.isFinite(cp)) continue;
        const y = cp / (Math.abs(cp) + 600);
        pts.push([p, y, p % 2 === 1 ? (isLight ? "#1d7850" : "#3ec488") : (isLight ? "#388ce8" : "#9cdcfe")]);
      }
    }

    const W = Math.max(300, Math.min(620, el.clientWidth || 520));
    const H = 148;
    const L = 44;
    const R = 10;
    const T = 10;
    const B = 22;
    const xMax = Math.max(1, line.length);
    const X = (x) => L + (x / xMax) * (W - L - R);
    const Y = (y) => T + ((1 - (y + 1) / 2)) * (H - T - B);
    const cpY = (v) => v / (Math.abs(v) + 600);

    const yTicks = [
      { v: cpY(-32000), label: "白胜" },
      { v: cpY(-600), label: "-600" },
      { v: 0, label: "0" },
      { v: cpY(600), label: "+600" },
      { v: cpY(32000), label: "黑胜" },
    ];

    let s = `<svg viewBox="0 0 ${W} ${H}" preserveAspectRatio="none">`;
    for (const t of yTicks) {
      s += `<line class="grid" x1="${L}" x2="${W - R}" y1="${Y(t.v)}" y2="${Y(t.v)}"/><text x="${L - 5}" y="${Y(t.v) + 4}" text-anchor="end">${t.label}</text>`;
    }
    const xt = Math.min(6, xMax);
    for (let i = 0; i <= xt; i++) {
      const v = Math.round((xMax * i) / xt);
      s += `<text x="${X(v)}" y="${H - 6}" text-anchor="middle">${v}</text>`;
    }
    s += `<line class="axis" x1="${L}" x2="${L}" y1="${T}" y2="${H - B}"/><line class="axis" x1="${L}" x2="${W - R}" y1="${H - B}" y2="${H - B}"/>`;
    s += `<line x1="${L}" x2="${W - R}" y1="${Y(0)}" y2="${Y(0)}" stroke="${isLight ? "#b8bcc6" : "#46464a"}" stroke-width="1.2"/>`;
    if (pts.length >= 2) {
      s += `<polyline points="${pts.map((p) => `${X(p[0])},${Y(p[1])}`).join(" ")}" fill="none" stroke="${isLight ? "#4b9cf5" : "#3794ff"}" stroke-width="2"/>`;
    }
    for (const p of pts) {
      s += `<circle cx="${X(p[0])}" cy="${Y(p[1])}" r="2.8" fill="${p[2]}"/>`;
    }
    s += `<line x1="${X(state.ply)}" x2="${X(state.ply)}" y1="${T}" y2="${H - B}" stroke="${isLight ? "#c9383e" : "#e55358"}" stroke-width="1.6"/>`;
    s += "</svg>";
    el.innerHTML = s;
    el.style.cursor = "pointer";
    el.firstChild.onclick = (ev) => {
      const r = el.firstChild.getBoundingClientRect();
      const px = ((ev.clientX - r.left) / r.width) * W;
      const ply = Math.round(((px - L) / (W - L - R)) * xMax);
      navigateToPly(ply);
    };
  }

  function setMovesStatus(text, isError = false) {
    const statusEl = $("moves-status");
    if (statusEl) {
      statusEl.textContent = text || "";
      statusEl.classList.toggle("is-err", Boolean(isError));
    }
    const inputEl = $("moves-input");
    if (inputEl) {
      inputEl.classList.toggle("is-error", Boolean(isError));
    }
  }

  function syncNotationInput({ force = false } = {}) {
    const inputEl = $("moves-input");
    if (!inputEl) return;
    const moves = currentMoves();
    const compact = formatCompactMoves(moves);
    if (force || document.activeElement !== inputEl) {
      if (inputEl.value !== compact) inputEl.value = compact;
      setMovesStatus(moves.length ? `${moves.length} 手` : "", false);
    } else if (!inputEl.classList.contains("is-error")) {
      setMovesStatus(moves.length ? `${moves.length} 手` : "", false);
    }
  }

  function renderMoveList() {
    syncNotationInput();
    const el = $("move-list");
    if (!el) return;
    const line = activeLine();
    if (!line.length) {
      el.innerHTML = "";
      el.classList.add("hidden");
      return;
    }
    el.classList.remove("hidden");
    el.innerHTML = line
      .map(([x, y], i) => {
        const cls = `move-chip ${i % 2 === 0 ? "b" : "w"}${i + 1 === state.ply ? " cur" : ""}`;
        return `<button type="button" class="${cls}" data-k="${i + 1}" title="第 ${i + 1} 手 · ${toStdCoord(x, y)} (${x},${y})">${i + 1}. ${fmtCoord(x, y)}</button>`;
      })
      .join("");
    el.querySelectorAll("button[data-k]").forEach((btn) => {
      btn.onclick = () => navigateToPly(Number(btn.dataset.k));
    });
    const curBtn = el.querySelector(".cur");
    if (curBtn) {
      const box = el.getBoundingClientRect();
      const rect = curBtn.getBoundingClientRect();
      if (rect.top < box.top) {
        el.scrollTop -= box.top - rect.top + 4;
      } else if (rect.bottom > box.bottom) {
        el.scrollTop += rect.bottom - box.bottom + 4;
      }
    }
  }

  function renderAll() {
    renderBoard();
    renderAnalysisViews();
    renderMoveList();
  }

  /* ---------- Autoplay ---------- */
  function stopAutoPlay({ resumeEngine = false } = {}) {
    if (!state.playTimer) return false;
    clearInterval(state.playTimer);
    state.playTimer = null;
    $("b-play").innerHTML = ICON_PLAY;
    if (resumeEngine) {
      triggerEngineForPosition();
    }
    return true;
  }
  function toggleAutoPlay() {
    if (state.playTimer) return stopAutoPlay({ resumeEngine: true });
    const len = activeLine().length;
    if (len === 0) return;
    $("b-play").innerHTML = ICON_PAUSE;
    state.playTimer = setInterval(() => {
      if (state.ply >= activeLine().length) return stopAutoPlay({ resumeEngine: true });
      goToPly(state.ply + 1, { suppressAi: true });
    }, 450);
    if (state.ply >= len) {
      goToPly(0, { suppressAi: true });
    } else {
      triggerEngineForPosition(false, { suppressAi: true });
    }
  }

  /* ---------- URL hash & import/export ---------- */
  function syncUrlHash() {
    const moves = currentMoves();
    const parts = [];
    if (state.rule !== "freestyle") {
      parts.push(`r=${state.rule}`);
    }
    if (moves.length) {
      parts.push(`m=${moves.map(([x, y]) => `${x},${y}`).join("_")}`);
    }
    if (!parts.length) {
      history.replaceState(null, "", location.pathname + location.search);
    } else {
      history.replaceState(null, "", `#${parts.join("&")}`);
    }
  }

  function loadFromUrlHash() {
    const frag = location.hash.slice(1);
    if (!frag) return;
    let raw = null;
    if (frag.startsWith("/")) {
      raw = frag.replace(/^\/+/, "");
    } else {
      const h = new URLSearchParams(frag);
      const rawRule = h.get("r");
      if (rawRule && VALID_RULES.has(rawRule.toLowerCase())) {
        state.rule = normalizeRule(rawRule);
      }
      raw = h.get("m");
    }
    if (!raw) return;
    const tokens = raw.split(/[_\s]+/).filter(Boolean);
    const seen = new Set();
    const parsed = [];
    const grid = new Int8Array(BOARD_SIZE * BOARD_SIZE);
    outer: for (const tok of tokens) {
      const expanded = expandMoveToken(tok);
      if (!expanded) break;
      for (const { xy } of expanded) {
        const k = `${xy[0]},${xy[1]}`;
        if (seen.has(k)) break outer;
        if (state.rule === "renju" && parsed.length % 2 === 0 && getRenjuForbiddenKind(grid, xy[0], xy[1])) {
          break outer;
        }
        seen.add(k);
        grid[xy[1] * BOARD_SIZE + xy[0]] = parsed.length % 2 === 0 ? 1 : 2;
        parsed.push(xy);
        if (detectOutcome(parsed, state.rule)) break outer;
      }
    }
    if (parsed.length) {
      state.mainMoves = parsed;
      state.ply = parsed.length;
    }
  }

  function applyMovesFromNotation(text, { announce = false } = {}) {
    const res = parseMovesSequence(text, state.rule);
    if (!res.ok) {
      setMovesStatus(res.error, true);
      if (announce) showToast(res.error);
      return false;
    }
    setMovesStatus(res.moves.length ? `${res.moves.length} 手` : "", false);
    const ruleChanged = Boolean(res.rule && res.rule !== state.rule);
    if (!ruleChanged && movesKey(res.moves) === movesKey(currentMoves())) {
      return true;
    }
    if (ruleChanged) {
      setRule(res.rule, true);
    }
    stopAutoPlay();
    clearTimeout(state.aiNextTimer);
    state.mainMoves = res.moves;
    state.branchMoves = null;
    state.branchOrigin = 0;
    state.ply = res.moves.length;
    state.swap1ResolvedKey = null;
    state.scoresByKey.clear();
    state.lastAiEval = null;
    syncUrlHash();
    if (res.moves.length === 0 && state.engineReady && worker) {
      worker.postMessage({ type: "newGame", seq: ++state.seq });
    }
    if (ruleChanged) {
      const meta = getRuleMeta(res.rule);
      showToast(`已按链接切换为${meta.label}并加载 ${res.moves.length} 手`);
    } else if (announce) {
      showToast(res.moves.length ? `已加载 ${res.moves.length} 手棋谱` : "已清空棋盘");
    }
    triggerEngineForPosition();
    return true;
  }

  /* ---------- Advanced Search Parameters Lab ---------- */
  const SEARCH_PARAMS_STORAGE_LEGACY_KEY = "momoku-search-params-v1";
  const SEARCH_PARAMS_STORAGE_PREFIX = "momoku-search-params-v1-";
  const SEARCH_META = window.MOMOKU_SEARCH_PARAMS_META || {
    GROUPS: [],
    SCOPES: {},
    RULE_DEFAULTS: { freestyle: {}, standard: {}, renju: {} },
    PARAMS: [],
    PARAM_BY_NAME: Object.create(null),
    PRESETS: [],
  };

  // Classical-only policy weights are hidden from the Web Lab UI even if C++ `tuneparams` emits them.
  const EXCLUDED_LAB_PARAMS = new Set(["PolicySelfWeight", "PolicyOppWeight"]);

  function isExcludedLabParam(nameOrItem) {
    if (!nameOrItem) return false;
    if (typeof nameOrItem === "string") return EXCLUDED_LAB_PARAMS.has(nameOrItem);
    return (
      EXCLUDED_LAB_PARAMS.has(nameOrItem.name) ||
      nameOrItem.group === "classical" ||
      nameOrItem.scope === "classical"
    );
  }

  function isKnownLabParam(name, rule = state.rule) {
    if (!name || isExcludedLabParam(name)) return false;
    const r = normalizeRule(rule);
    return Boolean(SEARCH_META.PARAM_BY_NAME[name] || (liveRuleSchemas[r] && liveRuleSchemas[r][name]));
  }

  const searchParamOverridesByRule = {
    freestyle: Object.create(null),
    standard: Object.create(null),
    renju: Object.create(null),
  };
  const liveRuleSchemas = {
    freestyle: null,
    standard: null,
    renju: null,
  };
  const labUiState = {
    activeGroup: "all",
    searchQuery: "",
    onlyModified: false,
  };
  let pendingParamSyncTimer = null;
  let pendingParamPatch = null;
  let pendingParamReplaceAll = false;

  function parseStrictIntValue(rawVal) {
    if (typeof rawVal === "number") {
      return Number.isFinite(rawVal) && Number.isInteger(rawVal) ? rawVal : null;
    }
    if (typeof rawVal === "string") {
      const s = rawVal.trim();
      if (/^-?\d+$/.test(s)) {
        const n = Number(s);
        return Number.isSafeInteger(n) ? n : null;
      }
    }
    return null;
  }

  function getParamSpec(name, rule = state.rule) {
    const r = normalizeRule(rule);
    const meta = SEARCH_META.PARAM_BY_NAME[name] || null;
    const live = liveRuleSchemas[r]?.[name] || null;
    const ruleDefMap = SEARCH_META.RULE_DEFAULTS[r] || SEARCH_META.RULE_DEFAULTS.freestyle || {};
    const fallbackDef = typeof ruleDefMap[name] === "number" ? ruleDefMap[name] : meta?.default;
    const defVal = typeof live?.default === "number" ? Math.round(live.default) : Math.round(Number(fallbackDef ?? 0));
    const minVal = typeof live?.min === "number" ? Math.round(live.min) : Math.round(Number(meta?.min ?? 0));
    const maxVal = typeof live?.max === "number" ? Math.round(live.max) : Math.round(Number(meta?.max ?? 1000));
    const stepVal = Math.max(1, typeof live?.step === "number" ? Math.round(live.step) : Math.round(Number(meta?.step ?? 1)));
    const group = (live && typeof live.group === "string" && live.group) || meta?.group || "fixed";
    const scope = (live && typeof live.scope === "string" && live.scope) || meta?.scope || "shared";
    const category = (live && typeof live.category === "string" && live.category) || meta?.category || "pruning";
    return {
      name,
      title: meta?.title || name,
      summary: meta?.summary || "引擎 UCI 搜索调参项。",
      up: meta?.up || "数值增大时请观察搜索深度、NPS 与候选招法变化。",
      down: meta?.down || "数值减小时请观察搜索深度、NPS 与候选招法变化。",
      detail: meta?.detail || "",
      unit: meta?.unit || "",
      enumLabels: meta?.enumLabels || null,
      default: defVal,
      min: minVal,
      max: maxVal,
      step: stepVal,
      category,
      group,
      scope,
    };
  }

  function getAllParamSpecs(rule = state.rule) {
    const r = normalizeRule(rule);
    const seen = new Set();
    const list = [];
    for (const p of SEARCH_META.PARAMS) {
      if (isExcludedLabParam(p)) continue;
      seen.add(p.name);
      list.push(getParamSpec(p.name, r));
    }
    const liveMap = liveRuleSchemas[r];
    if (liveMap) {
      for (const name of Object.keys(liveMap)) {
        if (isExcludedLabParam(liveMap[name]) || isExcludedLabParam(name)) continue;
        if (!seen.has(name)) {
          seen.add(name);
          list.push(getParamSpec(name, r));
        }
      }
    }
    return list;
  }

  function clampParamValue(spec, rawVal) {
    let val = Math.round(Number(rawVal));
    if (!Number.isFinite(val)) return spec.default;
    if (val < spec.min) val = spec.min;
    if (val > spec.max) val = spec.max;
    return val;
  }

  function getActiveSearchParamOverrides(rule = state.rule) {
    const r = normalizeRule(rule);
    const src = searchParamOverridesByRule[r] || {};
    const out = {};
    for (const [name, val] of Object.entries(src)) {
      if (typeof val === "number" && Number.isFinite(val)) out[name] = val;
    }
    return out;
  }

  function getEffectiveParamValue(name, rule = state.rule) {
    const r = normalizeRule(rule);
    const ov = searchParamOverridesByRule[r];
    if (ov && Object.prototype.hasOwnProperty.call(ov, name)) return ov[name];
    return getParamSpec(name, r).default;
  }

  function getModifiedCount(rule = state.rule) {
    const r = normalizeRule(rule);
    return Object.keys(searchParamOverridesByRule[r] || {}).length;
  }

  function saveSearchParamOverridesForRule(rule = state.rule) {
    const r = normalizeRule(rule);
    const key = SEARCH_PARAMS_STORAGE_PREFIX + r;
    try {
      const overrides = getActiveSearchParamOverrides(r);
      if (Object.keys(overrides).length > 0) {
        localStorage.setItem(key, JSON.stringify(overrides));
      } else {
        localStorage.removeItem(key);
      }
    } catch {}
  }

  function normalizeRuleOverrides(rule) {
    const r = normalizeRule(rule);
    const store = searchParamOverridesByRule[r];
    if (!store) return false;
    let changed = false;
    for (const name of Object.keys(store)) {
      if (!isKnownLabParam(name, r)) {
        delete store[name];
        changed = true;
        continue;
      }
      const parsed = parseStrictIntValue(store[name]);
      if (parsed === null) {
        delete store[name];
        changed = true;
        continue;
      }
      const spec = getParamSpec(name, r);
      const clamped = clampParamValue(spec, parsed);
      if (clamped === spec.default) {
        delete store[name];
        changed = true;
      } else if (store[name] !== clamped) {
        store[name] = clamped;
        changed = true;
      }
    }
    return changed;
  }

  function loadSearchParamOverridesFromStorage() {
    if (!SEARCH_META.PARAMS.length) return;
    try {
      let legacyParsed = null;
      const legacyRaw = localStorage.getItem(SEARCH_PARAMS_STORAGE_LEGACY_KEY);
      if (legacyRaw) {
        try {
          const obj = JSON.parse(legacyRaw);
          if (obj && typeof obj === "object") legacyParsed = obj;
        } catch {}
      }
      for (const r of ["freestyle", "standard", "renju"]) {
        let bucket = null;
        let fromLegacy = false;
        const ruleRaw = localStorage.getItem(SEARCH_PARAMS_STORAGE_PREFIX + r);
        if (ruleRaw) {
          try {
            const obj = JSON.parse(ruleRaw);
            if (obj && typeof obj === "object" && !Array.isArray(obj)) bucket = obj;
          } catch {}
        } else if (legacyParsed && legacyParsed[r] && typeof legacyParsed[r] === "object") {
          bucket = legacyParsed[r];
          fromLegacy = true;
        }
        if (!bucket) continue;
        const target = Object.create(null);
        let strippedExcluded = false;
        for (const [name, rawVal] of Object.entries(bucket)) {
          if (isExcludedLabParam(name)) {
            strippedExcluded = true;
            continue;
          }
          if (!SEARCH_META.PARAM_BY_NAME[name]) continue;
          const parsed = parseStrictIntValue(rawVal);
          if (parsed === null) continue;
          const spec = getParamSpec(name, r);
          const clamped = clampParamValue(spec, parsed);
          if (clamped !== spec.default) target[name] = clamped;
        }
        searchParamOverridesByRule[r] = target;
        if (strippedExcluded || (fromLegacy && Object.keys(target).length > 0)) {
          saveSearchParamOverridesForRule(r);
        }
      }
      if (legacyRaw !== null) {
        localStorage.removeItem(SEARCH_PARAMS_STORAGE_LEGACY_KEY);
      }
    } catch {}
  }

  function mergeEngineTuneParams(rule, tuneParams) {
    if (!Array.isArray(tuneParams)) return { schemaChanged: false, overridesChanged: false };
    const r = normalizeRule(rule);
    const prev = liveRuleSchemas[r];
    const map = Object.create(null);
    let schemaChanged = false;
    const ruleDefMap = SEARCH_META.RULE_DEFAULTS[r] || SEARCH_META.RULE_DEFAULTS.freestyle || {};
    for (const item of tuneParams) {
      if (!item || typeof item.name !== "string") continue;
      if (isExcludedLabParam(item)) continue;
      map[item.name] = item;
      if (!schemaChanged) {
        if (prev) {
          const old = prev[item.name];
          if (
            !old ||
            old.default !== item.default ||
            old.min !== item.min ||
            old.max !== item.max ||
            old.step !== item.step ||
            old.group !== item.group ||
            old.scope !== item.scope
          ) {
            schemaChanged = true;
          }
        } else {
          const meta = SEARCH_META.PARAM_BY_NAME[item.name];
          const staticDef = typeof ruleDefMap[item.name] === "number" ? ruleDefMap[item.name] : meta?.default;
          if (
            !meta ||
            staticDef !== item.default ||
            meta.min !== item.min ||
            meta.max !== item.max ||
            meta.step !== item.step ||
            meta.group !== item.group ||
            meta.scope !== item.scope
          ) {
            schemaChanged = true;
          }
        }
      }
    }
    if (!schemaChanged && prev && Object.keys(prev).length !== Object.keys(map).length) {
      schemaChanged = true;
    }
    liveRuleSchemas[r] = map;
    const overridesChanged = normalizeRuleOverrides(r);
    if (overridesChanged) {
      saveSearchParamOverridesForRule(r);
    }
    return { schemaChanged, overridesChanged };
  }

  function needsInitialSearchParamSync(engineParams, activeOverrides, rule) {
    const r = normalizeRule(rule);
    const keys = Object.keys(activeOverrides || {});
    if (!Array.isArray(engineParams)) return keys.length > 0;
    const engMap = Object.create(null);
    for (const item of engineParams) {
      if (!item || typeof item.name !== "string" || isExcludedLabParam(item)) continue;
      engMap[item.name] = item;
    }
    for (const [name, item] of Object.entries(engMap)) {
      const expected = Object.prototype.hasOwnProperty.call(activeOverrides, name)
        ? activeOverrides[name]
        : typeof item.default === "number"
          ? Math.round(item.default)
          : getParamSpec(name, r).default;
      if (typeof item.value === "number" && Math.round(item.value) !== expected) return true;
    }
    for (const name of keys) {
      if (!engMap[name]) continue;
      if (typeof engMap[name].value !== "number" || Math.round(engMap[name].value) !== activeOverrides[name]) {
        return true;
      }
    }
    return false;
  }

  function cancelPendingSearchParamSync() {
    if (pendingParamSyncTimer !== null) {
      clearTimeout(pendingParamSyncTimer);
      pendingParamSyncTimer = null;
    }
    pendingParamPatch = null;
    pendingParamReplaceAll = false;
  }

  function flushSearchParamSync() {
    if (pendingParamSyncTimer !== null) {
      clearTimeout(pendingParamSyncTimer);
      pendingParamSyncTimer = null;
    }
    if (!pendingParamPatch && !pendingParamReplaceAll) return;
    const patch = pendingParamPatch || {};
    const replaceAll = pendingParamReplaceAll;
    pendingParamPatch = null;
    pendingParamReplaceAll = false;
    if (!state.engineReady || !worker) return;
    worker.postMessage({
      type: "options",
      seq: ++state.seq,
      options: {
        searchParams: patch,
        replaceSearchParams: replaceAll,
      },
    });
    clearTransientAnalysis();
    renderEvalBar();
    renderPvTable();
    renderBoard();
    triggerEngineForPosition();
  }

  function scheduleSearchParamSync(patch, { replaceAll = false, immediate = false } = {}) {
    if (replaceAll) {
      pendingParamPatch = { ...(patch || {}) };
      pendingParamReplaceAll = true;
    } else {
      if (!pendingParamPatch) pendingParamPatch = {};
      Object.assign(pendingParamPatch, patch || {});
    }
    if (immediate) {
      flushSearchParamSync();
      return;
    }
    if (pendingParamSyncTimer !== null) clearTimeout(pendingParamSyncTimer);
    pendingParamSyncTimer = setTimeout(flushSearchParamSync, 180);
  }

  function detectMatchingPresetId(rule = state.rule) {
    const r = normalizeRule(rule);
    const active = getActiveSearchParamOverrides(r);
    const activeKeys = Object.keys(active);
    for (const preset of SEARCH_META.PRESETS) {
      const normalizedPreset = {};
      for (const [k, v] of Object.entries(preset.overrides || {})) {
        const spec = getParamSpec(k, r);
        const clamped = clampParamValue(spec, v);
        if (clamped !== spec.default) normalizedPreset[k] = clamped;
      }
      const pKeys = Object.keys(normalizedPreset);
      if (pKeys.length !== activeKeys.length) continue;
      if (pKeys.every((k) => active[k] === normalizedPreset[k])) return preset.id;
    }
    return null;
  }

  function isLabSheetOpen() {
    const el = $("lab-sheet");
    return Boolean(el && !el.classList.contains("hidden"));
  }

  function refreshLabBadgesAndHeader() {
    const r = state.rule;
    const count = getModifiedCount(r);
    const navBadge = $("lab-nav-badge");
    if (navBadge) {
      navBadge.textContent = String(count);
      navBadge.classList.toggle("hidden", count === 0);
    }
    const boardChip = $("btn-lab-chip");
    if (boardChip) {
      boardChip.textContent = `调参 ${count}`;
      boardChip.classList.toggle("hidden", count === 0);
    }
    const settingsBadge = $("settings-lab-count");
    if (settingsBadge) {
      settingsBadge.textContent = count > 0 ? `已改 ${count} 项` : "默认";
      settingsBadge.classList.toggle("modified", count > 0);
    }
    const rulePill = $("lab-rule-pill");
    if (rulePill) rulePill.textContent = getRuleMeta(r).label;
    const modPill = $("lab-mod-pill");
    if (modPill) {
      const total = getAllParamSpecs(r).length;
      modPill.textContent = count > 0 ? `已改 ${count} / ${total}` : "全部默认";
      modPill.classList.toggle("active", count > 0);
    }
    const onlyModBtn = $("btn-lab-only-mod");
    if (onlyModBtn) {
      onlyModBtn.textContent = count > 0 ? `仅看已改 (${count})` : "仅看已改";
      onlyModBtn.classList.toggle("on", labUiState.onlyModified);
      onlyModBtn.setAttribute("aria-pressed", String(labUiState.onlyModified));
    }
    const resetAllBtn = $("btn-lab-reset-all");
    if (resetAllBtn) resetAllBtn.disabled = count === 0;
  }

  function renderLabPresets() {
    const wrap = $("lab-presets");
    const descEl = $("lab-preset-desc");
    if (!wrap) return;
    const activePresetId = detectMatchingPresetId(state.rule);
    wrap.innerHTML = SEARCH_META.PRESETS.map(
      (p) =>
        `<button type="button" class="lab-preset-btn${p.id === activePresetId ? " on" : ""}" data-preset="${esc(p.id)}" title="${esc(p.desc)}">` +
        `<span>${esc(p.label)}</span><small>${esc(p.tag)}</small></button>`
    ).join("");
    if (descEl) {
      const matched = SEARCH_META.PRESETS.find((p) => p.id === activePresetId);
      if (matched) {
        descEl.textContent = `${matched.label}：${matched.desc}`;
      } else {
        const count = getModifiedCount(state.rule);
        descEl.textContent = `自定义实验组合：当前已修改 ${count} 项搜索参数（按规则独立保存，调整后实时生效）。`;
      }
    }
  }

  function renderLabGroupTabs() {
    const tabsEl = $("lab-group-tabs");
    if (!tabsEl) return;
    const allSpecs = getAllParamSpecs(state.rule);
    const overrides = searchParamOverridesByRule[state.rule] || {};
    const totalMod = Object.keys(overrides).length;
    const items = [
      { id: "all", label: "全部", count: allSpecs.length, hasMod: totalMod > 0 },
      ...SEARCH_META.GROUPS.map((g) => {
        const groupSpecs = allSpecs.filter((s) => s.group === g.id);
        const hasMod = groupSpecs.some((s) => Object.prototype.hasOwnProperty.call(overrides, s.name));
        return { id: g.id, label: g.shortLabel || g.label, count: groupSpecs.length, hasMod };
      }).filter((g) => g.count > 0),
    ];
    tabsEl.innerHTML = items
      .map(
        (t) =>
          `<button type="button" role="tab" aria-selected="${t.id === labUiState.activeGroup ? "true" : "false"}" class="lab-group-tab${t.id === labUiState.activeGroup ? " on" : ""}" data-group="${esc(t.id)}">` +
          `${t.hasMod ? '<i class="tab-dot" aria-hidden="true"></i>' : ""}` +
          `<span>${esc(t.label)}</span><span class="tab-count">${t.count}</span></button>`
      )
      .join("");
  }

  function renderParamCardHtml(spec, curVal, isModified) {
    const scopeMeta = SEARCH_META.SCOPES[spec.scope] || { label: "", cls: "", tip: "" };
    const scopeBadgeHtml = scopeMeta.label
      ? `<span class="param-scope ${esc(scopeMeta.cls)}" title="${esc(scopeMeta.tip)}">${esc(scopeMeta.label)}</span>`
      : "";
    const unitHtml = spec.unit ? `<small>${esc(spec.unit)}</small>` : "";
    const resetBtnHtml = isModified
      ? `<button type="button" class="param-reset-btn" data-reset-param="${esc(spec.name)}">重置</button>`
      : "";

    let controlsHtml = "";
    if (Array.isArray(spec.enumLabels) && spec.enumLabels.length > 0) {
      const activeEnum = spec.enumLabels.find((e) => e.val === curVal) || spec.enumLabels[0];
      controlsHtml =
        `<div class="param-enum-group" data-enum-param="${esc(spec.name)}">` +
        spec.enumLabels
          .map(
            (opt) =>
              `<button type="button" class="param-enum-btn${opt.val === curVal ? " on" : ""}" data-enum-val="${opt.val}">${esc(opt.label)}</button>`
          )
          .join("") +
        `</div>` +
        `<div class="param-enum-desc" data-role="enum-desc">${esc(activeEnum?.desc || "")}</div>`;
    } else {
      controlsHtml =
        `<div class="param-controls">` +
        `<input type="range" class="param-slider" data-slider-param="${esc(spec.name)}" min="${spec.min}" max="${spec.max}" step="1" value="${curVal}" aria-label="${esc(spec.title)}">` +
        `<div class="param-stepper">` +
        `<button type="button" class="param-step-btn" data-step-param="${esc(spec.name)}" data-step-dir="-1" aria-label="减小 ${esc(spec.title)}">−</button>` +
        `<input type="number" class="param-num-input mono" data-num-param="${esc(spec.name)}" min="${spec.min}" max="${spec.max}" step="1" value="${curVal}" aria-label="${esc(spec.title)} 数值">` +
        `<button type="button" class="param-step-btn" data-step-param="${esc(spec.name)}" data-step-dir="1" aria-label="增大 ${esc(spec.title)}">+</button>` +
        `</div></div>` +
        `<div class="param-bounds mono"><span>最小 ${spec.min}</span><span>点按步长 ${spec.step}</span><span>最大 ${spec.max}</span></div>`;
    }

    const detailHtml = spec.detail
      ? `<details class="param-more"><summary>详细原理与生效方式</summary><div class="param-more-body">${esc(spec.detail)}</div></details>`
      : "";

    return (
      `<article class="param-card${isModified ? " modified" : ""}" data-param-card="${esc(spec.name)}">` +
      `<div class="param-card-head">` +
      `<div class="param-title-col">` +
      `<div class="param-title-line"><span class="param-title">${esc(spec.title)}</span>${scopeBadgeHtml}</div>` +
      `<span class="param-code mono">${esc(spec.name)}</span>` +
      `</div>` +
      `<div class="param-val-col">` +
      `<span class="param-val-readout mono" data-role="readout">${curVal}${unitHtml}</span>` +
      `<div class="param-def-row"><span>默认 ${spec.default}</span><span data-role="reset-slot">${resetBtnHtml}</span></div>` +
      `</div>` +
      `</div>` +
      controlsHtml +
      `<div class="param-doc">` +
      `<div class="param-summary">${esc(spec.summary)}</div>` +
      `<div class="param-impacts">` +
      `<div class="param-impact-row"><span class="impact-tag up">↑ 调大</span><span>${esc(spec.up)}</span></div>` +
      `<div class="param-impact-row"><span class="impact-tag down">↓ 调小</span><span>${esc(spec.down)}</span></div>` +
      `</div>` +
      detailHtml +
      `</div>` +
      `</article>`
    );
  }

  function renderLabGroupBanner() {
    const bannerEl = $("lab-group-banner");
    if (!bannerEl) return;
    const r = state.rule;
    const allSpecs = getAllParamSpecs(r);
    const overrides = searchParamOverridesByRule[r] || {};
    const q = labUiState.searchQuery.trim();
    if (q) {
      bannerEl.innerHTML =
        `<div><strong>全局搜索「${esc(q)}」</strong>：已跨全部分组匹配参数名、中文名与调参影响说明。</div>`;
    } else if (labUiState.activeGroup === "all") {
      const ruleLabel = getRuleMeta(r).label;
      bannerEl.innerHTML =
        `<div><strong>${esc(ruleLabel)} · 全部 ${allSpecs.length} 项搜索参数</strong>：按正交调参分组排列，修改后自动保存并实时同步给 WASM 引擎（自动清空置换表重算）。</div>`;
    } else {
      const gMeta = SEARCH_META.GROUPS.find((g) => g.id === labUiState.activeGroup);
      const groupModCount = allSpecs.filter(
        (s) => s.group === labUiState.activeGroup && Object.prototype.hasOwnProperty.call(overrides, s.name)
      ).length;
      const resetGroupBtn =
        groupModCount > 0
          ? `<button type="button" class="ios-pill lab-group-banner-reset" data-reset-group="${esc(labUiState.activeGroup)}">重置本组 (${groupModCount})</button>`
          : "";
      bannerEl.innerHTML =
        `<div><strong>${esc(gMeta?.label || labUiState.activeGroup)}</strong>：${esc(gMeta?.desc || "")}</div>${resetGroupBtn}`;
    }
  }

  function renderLabContent() {
    refreshLabBadgesAndHeader();
    renderLabPresets();
    renderLabGroupTabs();
    renderLabGroupBanner();

    const r = state.rule;
    const allSpecs = getAllParamSpecs(r);
    const overrides = searchParamOverridesByRule[r] || {};
    const q = labUiState.searchQuery.trim().toLowerCase();

    const filtered = allSpecs.filter((spec) => {
      if (!q && labUiState.activeGroup !== "all" && spec.group !== labUiState.activeGroup) return false;
      const isMod = Object.prototype.hasOwnProperty.call(overrides, spec.name);
      if (labUiState.onlyModified && !isMod) return false;
      if (q) {
        const hay = `${spec.name} ${spec.title} ${spec.summary} ${spec.up} ${spec.down} ${spec.detail} ${spec.group} ${spec.scope}`.toLowerCase();
        if (!hay.includes(q)) return false;
      }
      return true;
    });

    const listEl = $("lab-param-list");
    if (!listEl) return;
    if (!filtered.length) {
      listEl.innerHTML = labUiState.onlyModified
        ? `<div class="lab-empty">当前筛选条件下没有已修改的参数。</div>`
        : `<div class="lab-empty">未找到匹配「${esc(labUiState.searchQuery)}」的搜索参数。</div>`;
      return;
    }

    listEl.innerHTML = filtered
      .map((spec) => {
        const isMod = Object.prototype.hasOwnProperty.call(overrides, spec.name);
        const curVal = isMod ? overrides[spec.name] : spec.default;
        return renderParamCardHtml(spec, curVal, isMod);
      })
      .join("");
  }

  function updateParamCardInPlace(name, curVal, isModified) {
    const card = $("lab-param-list")?.querySelector(`[data-param-card="${CSS.escape(name)}"]`);
    if (!card) return;
    const spec = getParamSpec(name, state.rule);
    card.classList.toggle("modified", isModified);
    const readout = card.querySelector('[data-role="readout"]');
    if (readout) {
      readout.innerHTML = `${curVal}${spec.unit ? `<small>${esc(spec.unit)}</small>` : ""}`;
    }
    const resetSlot = card.querySelector('[data-role="reset-slot"]');
    if (resetSlot) {
      resetSlot.innerHTML = isModified
        ? `<button type="button" class="param-reset-btn" data-reset-param="${esc(name)}">重置</button>`
        : "";
    }
    const slider = card.querySelector("[data-slider-param]");
    if (slider && Number(slider.value) !== curVal) slider.value = String(curVal);
    const numInput = card.querySelector("[data-num-param]");
    if (numInput && document.activeElement !== numInput && Number(numInput.value) !== curVal) {
      numInput.value = String(curVal);
    }
    const enumGroup = card.querySelector("[data-enum-param]");
    if (enumGroup) {
      enumGroup.querySelectorAll("[data-enum-val]").forEach((btn) => {
        btn.classList.toggle("on", Number(btn.dataset.enumVal) === curVal);
      });
      const enumDesc = card.querySelector('[data-role="enum-desc"]');
      if (enumDesc && Array.isArray(spec.enumLabels)) {
        const activeEnum = spec.enumLabels.find((e) => e.val === curVal);
        enumDesc.textContent = activeEnum?.desc || "";
      }
    }
  }

  function setSingleSearchParam(name, rawVal, { immediate = false, inPlace = true } = {}) {
    const r = state.rule;
    if (!isKnownLabParam(name, r)) return;
    const spec = getParamSpec(name, r);
    const val = clampParamValue(spec, rawVal);
    const store = searchParamOverridesByRule[r];
    const isModified = val !== spec.default;
    if (isModified) {
      store[name] = val;
    } else {
      delete store[name];
    }
    saveSearchParamOverridesForRule(r);
    scheduleSearchParamSync({ [name]: isModified ? val : null }, { immediate });
    refreshLabBadgesAndHeader();
    renderLabPresets();
    renderLabGroupTabs();
    renderLabGroupBanner();
    if (inPlace && !(labUiState.onlyModified && !isModified)) {
      updateParamCardInPlace(name, val, isModified);
    } else if (isLabSheetOpen()) {
      renderLabContent();
    }
  }

  function resetGroupSearchParams(groupId) {
    const r = state.rule;
    const store = searchParamOverridesByRule[r];
    const patch = {};
    let count = 0;
    for (const spec of getAllParamSpecs(r)) {
      if (spec.group !== groupId) continue;
      if (Object.prototype.hasOwnProperty.call(store, spec.name)) {
        delete store[spec.name];
        patch[spec.name] = null;
        count += 1;
      }
    }
    if (count === 0) return;
    saveSearchParamOverridesForRule(r);
    scheduleSearchParamSync(patch, { immediate: true });
    renderLabContent();
    showToast(`已恢复该分组 ${count} 项参数为默认值`);
  }

  function applySearchParamOverridesBulk(newOverrides, toastMsg) {
    const r = state.rule;
    const nextStore = Object.create(null);
    for (const [name, rawVal] of Object.entries(newOverrides || {})) {
      if (!isKnownLabParam(name, r)) continue;
      const spec = getParamSpec(name, r);
      const clamped = clampParamValue(spec, rawVal);
      if (clamped !== spec.default) nextStore[name] = clamped;
    }
    searchParamOverridesByRule[r] = nextStore;
    saveSearchParamOverridesForRule(r);
    scheduleSearchParamSync(getActiveSearchParamOverrides(r), { replaceAll: true, immediate: true });
    renderLabContent();
    if (toastMsg) showToast(toastMsg);
  }

  function applySearchParamPreset(presetId) {
    const preset = SEARCH_META.PRESETS.find((p) => p.id === presetId);
    if (!preset) return;
    applySearchParamOverridesBulk(preset.overrides || {}, `已应用预设：${preset.label}`);
  }

  function parseImportedSearchParams(text, rule = state.rule) {
    const trimmed = String(text || "").trim();
    if (!trimmed) throw new Error("请输入 JSON 或 UCI setoption 文本");
    const r = normalizeRule(rule);
    const parsedPairs = {};
    let unknownCount = 0;
    let invalidValueCount = 0;
    let explicitEmptyObject = false;

    if (trimmed.startsWith("{")) {
      const obj = JSON.parse(trimmed);
      if (!obj || typeof obj !== "object" || Array.isArray(obj)) {
        throw new Error("JSON 顶层必须是参数对象");
      }
      const source =
        obj.overrides && typeof obj.overrides === "object" && !Array.isArray(obj.overrides)
          ? obj.overrides
          : obj[r] && typeof obj[r] === "object" && !Array.isArray(obj[r])
            ? obj[r]
            : obj;
      if (Object.keys(source).length === 0) {
        explicitEmptyObject = true;
      }
      const entries = Object.entries(source).filter(([name]) => name !== "rule" && name !== "modifiedCount");
      for (const [name, val] of entries) {
        if (!isKnownLabParam(name, r)) {
          unknownCount += 1;
          continue;
        }
        const parsed = parseStrictIntValue(val);
        if (parsed === null) {
          invalidValueCount += 1;
          continue;
        }
        parsedPairs[name] = parsed;
      }
      if (!explicitEmptyObject && Object.keys(parsedPairs).length === 0) {
        throw new Error(
          invalidValueCount > 0
            ? "未解析到有效的整数参数值（拒绝 null / 非整数），已保留原配置"
            : "未匹配到可调搜索参数，已保留原配置"
        );
      }
    } else {
      const lines = trimmed.split(/\r?\n/);
      let matchedAny = false;
      for (const rawLine of lines) {
        const line = rawLine.trim();
        if (!line || line.startsWith("#") || line.startsWith("//")) continue;
        const m = /^(?:setoption\s+name\s+)?([A-Za-z][A-Za-z0-9_]*)\s*(?:value\s+|=)\s*(-?\d+)(?:\s*(?:#|\/\/).*)?$/i.exec(line);
        if (!m) continue;
        matchedAny = true;
        const name = m[1];
        const val = parseStrictIntValue(m[2]);
        if (val === null) {
          invalidValueCount += 1;
          continue;
        }
        if (!isKnownLabParam(name, r)) {
          unknownCount += 1;
          continue;
        }
        parsedPairs[name] = val;
      }
      if (!matchedAny) {
        throw new Error("未识别到合法的 JSON 或整数 setoption name <参数> value <数值>");
      }
      if (Object.keys(parsedPairs).length === 0) {
        throw new Error("输入中没有匹配的搜索调参项（如 Hash/Threads 属基础设置），已保留原配置");
      }
    }
    return { overrides: parsedPairs, unknownCount, invalidValueCount, explicitEmptyObject };
  }

  /* ---------- Event Wiring ---------- */
  function bindEvents() {
    $("b-first").onclick = () => navigateToPly(0);
    $("b-prev").onclick = () => navigateToPly(state.ply - 1);
    $("b-next").onclick = () => navigateToPly(state.ply + 1);
    $("b-last").onclick = () => navigateToPly(activeLine().length);
    $("b-play").onclick = toggleAutoPlay;
    $("b-range").oninput = (e) => navigateToPly(Number(e.target.value));

    $("btn-undo").onclick = undoMove;
    $("btn-new").onclick = resetGame;
    $("btn-ai-now").onclick = () => { stopAutoPlay(); triggerEngineForPosition(true); };
    $("btn-best-play").onclick = () => {
      const top = state.pvMap.get(1);
      if (top && top.pv.length) {
        playMove(top.pv[0][0], top.pv[0][1], false);
      } else {
        triggerEngineForPosition(true);
      }
    };
    $("btn-do-swap").onclick = () => { stopAutoPlay(); triggerEngineForPosition(true); };

    $("btn-branch-back").onclick = () => {
      state.branchMoves = null;
      state.ply = Math.min(state.ply, state.mainMoves.length);
      state.lastAiEval = null;
      syncUrlHash();
      triggerEngineForPosition();
    };
    $("btn-branch-promote").onclick = () => {
      if (!state.branchMoves) return;
      state.mainMoves = state.branchMoves.slice();
      state.branchMoves = null;
      state.branchOrigin = 0;
      syncUrlHash();
      showToast("已将当前变着设为主线");
      renderAll();
    };

    // Delegated PV table interactions: keep <tr> nodes alive across updates, freeze row
    // reordering while hovered/pressed, and pin preview by first-move key instead of rank.
    const pvTbody = $("pv-tbody");
    const canHoverPv = Boolean(window.matchMedia && window.matchMedia("(hover: hover)").matches);
    let pvUnfreezeTimer = null;
    const cancelPvUnfreezeTimer = () => {
      if (pvUnfreezeTimer !== null) {
        clearTimeout(pvUnfreezeTimer);
        pvUnfreezeTimer = null;
      }
    };
    const unfreezePvTable = () => {
      cancelPvUnfreezeTimer();
      if (!state.pvFrozen) return;
      state.pvFrozen = false;
      if (state.pvDirtyWhileFrozen) {
        state.pvDirtyWhileFrozen = false;
        renderPvTable(true);
      }
    };
    const unfreezeIfNotHovered = () => {
      if (!(canHoverPv && pvTbody.matches(":hover"))) {
        unfreezePvTable();
      }
    };
    pvTbody.addEventListener("pointerenter", (e) => {
      if (e.pointerType === "mouse" && canHoverPv) {
        cancelPvUnfreezeTimer();
        state.pvFrozen = true;
      }
    });
    pvTbody.addEventListener("pointerover", (e) => {
      if (e.pointerType !== "mouse" || !canHoverPv) return;
      const tr = e.target.closest("tr[data-move]");
      if (tr) {
        cancelPvUnfreezeTimer();
        state.pvFrozen = true;
      }
      const key = tr ? tr.dataset.move || null : null;
      if (key !== state.hoverPvMove) {
        state.hoverPvMove = key;
        renderBoard();
      }
    });
    pvTbody.addEventListener("pointerleave", () => {
      if (state.hoverPvMove !== null) {
        state.hoverPvMove = null;
        renderBoard();
      }
      unfreezePvTable();
    });
    pvTbody.addEventListener("pointerdown", (e) => {
      if (e.target.closest("tr[data-move]")) {
        cancelPvUnfreezeTimer();
        state.pvFrozen = true;
      }
    });
    pvTbody.addEventListener("pointercancel", () => {
      if (state.hoverPvMove !== null) {
        state.hoverPvMove = null;
        renderBoard();
      }
      unfreezePvTable();
    });
    pvTbody.addEventListener("click", (e) => {
      const tr = e.target.closest("tr[data-move]");
      if (!tr || !tr.dataset.move) return;
      const key = tr.dataset.move;
      state.hoverPvMove = null;
      state.pinnedPvMove = state.pinnedPvMove === key ? null : key;
      updatePvSelectionClasses();
      renderPvDetail();
      renderBoard();
      unfreezeIfNotHovered();
    });
    window.addEventListener("pointerup", () => {
      if (!state.pvFrozen) return;
      // Delay unfreeze slightly so touch pointerup->click reads the frozen row first.
      cancelPvUnfreezeTimer();
      pvUnfreezeTimer = setTimeout(() => {
        pvUnfreezeTimer = null;
        unfreezeIfNotHovered();
      }, 80);
    });

    // Display overlay iOS icon toggle tiles
    const bindToggleTile = (id, key, onChange) => {
      const el = $(id);
      if (!el) return;
      el.classList.toggle("active", Boolean(state[key]));
      el.setAttribute("aria-pressed", String(Boolean(state[key])));
      el.onclick = () => {
        state[key] = !state[key];
        el.classList.toggle("active", state[key]);
        el.setAttribute("aria-pressed", String(state[key]));
        onChange();
      };
    };
    bindToggleTile("t-num", "showNumbers", renderBoard);
    bindToggleTile("t-cand", "showCand", renderBoard);
    bindToggleTile("t-eval-bar", "showEvalBar", () => {
      try {
        localStorage.setItem(SHOW_EVAL_BAR_KEY, state.showEvalBar ? "1" : "0");
      } catch {}
      renderEvalBar();
    });
    bindToggleTile("t-policy", "showPolicy", renderBoard);
    bindToggleTile("t-pv", "showTopPv", renderBoard);
    bindToggleTile("t-coord", "useRawCoords", () => {
      renderCoordLabels();
      renderAll();
    });

    // Level 2 sub-tabs (Display / Score Curve / Live Notation)
    document.querySelectorAll("#sub-tabs button[data-tab]").forEach((btn) => {
      btn.onclick = () => {
        const target = btn.dataset.tab;
        document.querySelectorAll("#sub-tabs button[data-tab]").forEach((b) => {
          b.classList.toggle("on", b === btn);
        });
        ["display", "chart", "moves"].forEach((name) => {
          $(`tab-${name}`).classList.toggle("hidden", name !== target);
        });
        if (target === "chart") renderScoreChart();
      };
    });

    // Level 3 Settings & Advanced Search Lab Drawers (WAI-ARIA modal focus management)
    let lastSheetOpener = null;
    let activeSheetId = null;
    const getActiveSheetEl = () => (activeSheetId ? $(activeSheetId) : null);
    const isSheetOpen = () => Boolean(activeSheetId && $(activeSheetId) && !$(activeSheetId).classList.contains("hidden"));
    const getSheetFocusables = () => {
      const el = getActiveSheetEl();
      if (!el) return [];
      return [...el.querySelectorAll(
        'button:not([disabled]), [href], input:not([disabled]):not([type="hidden"]), select:not([disabled]), textarea:not([disabled]), summary, [tabindex]:not([tabindex="-1"])'
      )].filter((node) => !node.closest(".hidden") && node.offsetParent !== null);
    };

    const openSheet = (focusTarget = null, scrollTarget = null) => {
      if (!activeSheetId) {
        lastSheetOpener = document.activeElement instanceof HTMLElement ? document.activeElement : null;
      }
      $("lab-sheet")?.classList.add("hidden");
      activeSheetId = "settings-sheet";
      $("sheet-backdrop").classList.remove("hidden");
      $("settings-sheet").classList.remove("hidden");
      refreshLabBadgesAndHeader();
      const body = $("settings-sheet")?.querySelector(".sheet-body");
      if (scrollTarget && typeof scrollTarget.scrollIntoView === "function") {
        scrollTarget.scrollIntoView({ block: "center", behavior: "auto" });
      } else if (body) {
        body.scrollTop = 0;
      }
      const target =
        (focusTarget && typeof focusTarget.focus === "function" && focusTarget) ||
        $("btn-close-settings");
      setTimeout(() => {
        if (activeSheetId === "settings-sheet" && target && typeof target.focus === "function") target.focus();
      }, 0);
    };

    const openLabSheet = ({ onlyModified = false } = {}) => {
      if (!activeSheetId) {
        lastSheetOpener = document.activeElement instanceof HTMLElement ? document.activeElement : null;
      }
      $("settings-sheet")?.classList.add("hidden");
      activeSheetId = "lab-sheet";
      labUiState.onlyModified = Boolean(onlyModified && getModifiedCount(state.rule) > 0);
      $("sheet-backdrop").classList.remove("hidden");
      $("lab-sheet").classList.remove("hidden");
      $("lab-import-panel")?.classList.add("hidden");
      renderLabContent();
      const body = $("lab-body");
      if (body) body.scrollTop = 0;
      const target = $("btn-close-lab");
      setTimeout(() => {
        if (activeSheetId === "lab-sheet" && target && typeof target.focus === "function") target.focus();
      }, 0);
    };

    const closeSheet = () => {
      if (!isSheetOpen()) return;
      flushSearchParamSync();
      $("sheet-backdrop").classList.add("hidden");
      $("settings-sheet").classList.add("hidden");
      $("lab-sheet")?.classList.add("hidden");
      activeSheetId = null;
      const opener = lastSheetOpener;
      lastSheetOpener = null;
      const canRestore =
        opener &&
        opener.isConnected &&
        typeof opener.focus === "function" &&
        !opener.closest(".hidden") &&
        opener.offsetParent !== null;
      if (canRestore) {
        opener.focus();
      } else {
        const fallback = $("btn-rule-chip") || $("btn-open-settings");
        if (fallback && typeof fallback.focus === "function") fallback.focus();
      }
    };
    $("btn-theme").onclick = () => applyTheme(state.theme === "light" ? "dark" : "light", true);
    $("btn-open-settings").onclick = () => openSheet();
    $("btn-open-lab").onclick = () => openLabSheet({ onlyModified: false });
    $("btn-settings-open-lab").onclick = () => openLabSheet({ onlyModified: false });
    const labChipBtn = $("btn-lab-chip");
    if (labChipBtn) labChipBtn.onclick = () => openLabSheet({ onlyModified: true });
    $("badge-nnue").onclick = () =>
      openSheet(
        $("btn-reload-remote") || $("btn-pick-weight"),
        $("weight-dropzone")?.closest(".sheet-group") || $("weight-dropzone")
      );
    const ruleChipBtn = $("btn-rule-chip");
    if (ruleChipBtn) {
      ruleChipBtn.onclick = () =>
        openSheet($("opt-rule-group")?.querySelector("button.on") || $("opt-rule-group")?.querySelector("button"));
    }
    const swap1ChipBtn = $("btn-swap1-chip");
    if (swap1ChipBtn) swap1ChipBtn.onclick = () => openSheet($("opt-swap1"));
    $("btn-close-settings").onclick = closeSheet;
    $("btn-close-lab").onclick = closeSheet;
    $("sheet-backdrop").onclick = closeSheet;

    // Advanced Search Lab Interactions
    $("lab-presets").addEventListener("click", (e) => {
      const btn = e.target.closest("button[data-preset]");
      if (btn) applySearchParamPreset(btn.dataset.preset);
    });
    $("lab-group-tabs").addEventListener("click", (e) => {
      const btn = e.target.closest("button[data-group]");
      if (!btn) return;
      labUiState.activeGroup = btn.dataset.group;
      renderLabContent();
      const body = $("lab-body");
      if (body) body.scrollTop = 0;
    });
    $("lab-search").addEventListener("input", (e) => {
      labUiState.searchQuery = e.target.value || "";
      renderLabContent();
    });
    $("btn-lab-only-mod").onclick = () => {
      labUiState.onlyModified = !labUiState.onlyModified;
      renderLabContent();
    };
    $("lab-group-banner").addEventListener("click", (e) => {
      const btn = e.target.closest("button[data-reset-group]");
      if (btn) resetGroupSearchParams(btn.dataset.resetGroup);
    });
    $("lab-param-list").addEventListener("input", (e) => {
      const slider = e.target.closest("input[data-slider-param]");
      if (slider) {
        setSingleSearchParam(slider.dataset.sliderParam, Number(slider.value), { immediate: false, inPlace: true });
        return;
      }
      const numInput = e.target.closest("input[data-num-param]");
      if (numInput) {
        const parsed = parseStrictIntValue(numInput.value);
        if (parsed !== null) {
          const name = numInput.dataset.numParam;
          const spec = getParamSpec(name, state.rule);
          // Avoid premature min-clamping while the user is mid-typing a larger number (e.g. "5" -> "50000").
          if (parsed >= spec.min && parsed <= spec.max) {
            setSingleSearchParam(name, parsed, { immediate: false, inPlace: true });
          }
        }
      }
    });
    $("lab-param-list").addEventListener("change", (e) => {
      const slider = e.target.closest("input[data-slider-param]");
      if (slider) {
        setSingleSearchParam(slider.dataset.sliderParam, Number(slider.value), { immediate: true, inPlace: true });
        return;
      }
      const numInput = e.target.closest("input[data-num-param]");
      if (numInput) {
        const name = numInput.dataset.numParam;
        const spec = getParamSpec(name, state.rule);
        const clamped = clampParamValue(spec, numInput.value === "" ? spec.default : Number(numInput.value));
        numInput.value = String(clamped);
        setSingleSearchParam(name, clamped, { immediate: true, inPlace: true });
      }
    });
    $("lab-param-list").addEventListener("click", (e) => {
      const resetBtn = e.target.closest("button[data-reset-param]");
      if (resetBtn) {
        const name = resetBtn.dataset.resetParam;
        const spec = getParamSpec(name, state.rule);
        setSingleSearchParam(name, spec.default, { immediate: true, inPlace: !labUiState.onlyModified });
        return;
      }
      const stepBtn = e.target.closest("button[data-step-param]");
      if (stepBtn) {
        const name = stepBtn.dataset.stepParam;
        const dir = Number(stepBtn.dataset.stepDir) || 0;
        const spec = getParamSpec(name, state.rule);
        const cur = getEffectiveParamValue(name, state.rule);
        setSingleSearchParam(name, cur + dir * spec.step, { immediate: true, inPlace: true });
        return;
      }
      const enumBtn = e.target.closest("button[data-enum-val]");
      if (enumBtn) {
        const group = enumBtn.closest("[data-enum-param]");
        if (!group) return;
        setSingleSearchParam(group.dataset.enumParam, Number(enumBtn.dataset.enumVal), { immediate: true, inPlace: true });
      }
    });
    $("btn-lab-copy-uci").onclick = async () => {
      const overrides = getActiveSearchParamOverrides(state.rule);
      const entries = Object.entries(overrides);
      if (!entries.length) {
        showToast("当前全部为默认参数，暂无已修改的 UCI 命令");
        return;
      }
      const lines = entries.map(([k, v]) => `setoption name ${k} value ${v}`).join("\n");
      try {
        if (!navigator.clipboard?.writeText) throw new Error("clipboard unavailable");
        await navigator.clipboard.writeText(lines);
        showToast(`已复制 ${entries.length} 条 UCI setoption 命令`);
      } catch {
        $("lab-import-panel").classList.remove("hidden");
        $("lab-import-text").value = lines;
        $("lab-import-text").select();
        showToast("已将 UCI 命令填入下方文本框供手动复制");
      }
    };
    $("btn-lab-copy-json").onclick = async () => {
      const overrides = getActiveSearchParamOverrides(state.rule);
      const payload = JSON.stringify(
        { rule: state.rule, modifiedCount: Object.keys(overrides).length, overrides },
        null,
        2
      );
      try {
        if (!navigator.clipboard?.writeText) throw new Error("clipboard unavailable");
        await navigator.clipboard.writeText(payload);
        showToast("已复制当前搜索参数 JSON 配置");
      } catch {
        $("lab-import-panel").classList.remove("hidden");
        $("lab-import-text").value = payload;
        $("lab-import-text").select();
        showToast("已将配置 JSON 填入下方文本框供手动复制");
      }
    };
    $("btn-lab-toggle-import").onclick = () => {
      const panel = $("lab-import-panel");
      const opening = panel.classList.contains("hidden");
      panel.classList.toggle("hidden", !opening);
      if (opening) {
        $("lab-import-text").focus();
      }
    };
    $("btn-lab-import-cancel").onclick = () => {
      $("lab-import-panel").classList.add("hidden");
    };
    $("btn-lab-import-apply").onclick = () => {
      try {
        const { overrides, unknownCount, invalidValueCount, explicitEmptyObject } = parseImportedSearchParams(
          $("lab-import-text").value,
          state.rule
        );
        const appliedCount = Object.keys(overrides).length;
        const skipped = unknownCount + invalidValueCount;
        const msg = explicitEmptyObject
          ? "已导入空配置并恢复当前规则默认值"
          : skipped > 0
            ? `已应用 ${appliedCount} 项参数（忽略 ${skipped} 项无效/未知项）`
            : `已导入并应用 ${appliedCount} 项搜索参数`;
        applySearchParamOverridesBulk(overrides, msg);
        $("lab-import-panel").classList.add("hidden");
      } catch (err) {
        showToast(`导入失败：${err?.message || err}`);
      }
    };
    $("btn-lab-reset-all").onclick = () => {
      if (getModifiedCount(state.rule) === 0) return;
      applySearchParamOverridesBulk({}, `已将${getRuleMeta(state.rule).label}全部搜索参数恢复默认`);
    };

    document.querySelectorAll("#mode-seg button").forEach((btn) => {
      btn.onclick = () => setMode(btn.dataset.mode);
    });

    $("btn-toggle-analyze").onclick = () => {
      if (state.mode !== "analyze") {
        setMode("analyze", true);
        return;
      }
      state.analyzing = !state.analyzing;
      updateAnalyzeButton();
      triggerEngineForPosition();
    };

    // Level 3 Pill Selectors (event delegation handles dynamic thread buttons & stepper too)
    document.querySelectorAll(".pill-group[data-opt]").forEach((group) => {
      group.addEventListener("click", (e) => {
        const opt = group.dataset.opt;
        if (opt === "threads") {
          const stepBtn = e.target.closest("button[data-step]");
          if (stepBtn && !stepBtn.disabled) {
            setThreadCount(state.threads + Number(stepBtn.dataset.step));
            return;
          }
          const valBtn = e.target.closest("button[data-val]");
          if (valBtn && !valBtn.disabled) {
            setThreadCount(Number(valBtn.dataset.val));
          }
          return;
        }
        if (opt === "movetime") {
          const stepBtn = e.target.closest("button[data-step]");
          if (stepBtn && !stepBtn.disabled) {
            const curSec = Math.round(state.movetime / 1000);
            setMovetimeMs(stepMovetimeSec(curSec, Number(stepBtn.dataset.step)) * 1000);
            return;
          }
          const valBtn = e.target.closest("button[data-val]");
          if (valBtn && !valBtn.disabled) {
            setMovetimeMs(Number(valBtn.dataset.val));
          }
          return;
        }
        if (opt === "rule") {
          const valBtn = e.target.closest("button[data-val]");
          if (valBtn && !valBtn.disabled) {
            setRule(valBtn.dataset.val);
          }
          return;
        }
        if (opt === "theme") {
          const valBtn = e.target.closest("button[data-val]");
          if (valBtn && !valBtn.disabled) {
            applyTheme(valBtn.dataset.val, true);
          }
          return;
        }
        const btn = e.target.closest("button[data-val]");
        if (!btn || btn.disabled) return;
        const val = Number(btn.dataset.val);
        group.querySelectorAll("button").forEach((b) => b.classList.toggle("on", b === btn));
        if (opt === "multipv") {
          state.multiPV = val;
          triggerEngineForPosition();
        } else if (opt === "maxdepth") {
          state.maxDepth = val;
          triggerEngineForPosition();
        } else if (opt === "hash") {
          state.userTouchedHash = true;
          state.hash = val;
          syncHashControls("");
          updateDiagRuntime();
          if (state.engineReady) {
            const nextSeq = ++state.seq;
            state.hashSeq = nextSeq;
            worker.postMessage({ type: "options", seq: nextSeq, options: { hash: state.hash } });
            triggerEngineForPosition();
          }
        }
      });
    });

    $("opt-swap1").onclick = () => {
      state.swap1 = !state.swap1;
      state.swap1ResolvedKey = null;
      updateSwap1Controls();
      renderBoard();
      if (state.engineReady) {
        worker.postMessage({ type: "options", seq: ++state.seq, options: { swap1: state.swap1 } });
        triggerEngineForPosition();
      }
    };

    const optShowForbid = $("opt-show-forbid");
    if (optShowForbid) {
      optShowForbid.onclick = () => {
        state.showForbidden = !state.showForbidden;
        optShowForbid.setAttribute("aria-checked", String(state.showForbidden));
        try {
          localStorage.setItem(SHOW_FORBID_KEY, state.showForbidden ? "1" : "0");
        } catch {}
        renderBoard();
      };
    }

    const optShowEval = $("opt-show-eval");
    if (optShowEval) {
      optShowEval.setAttribute("aria-checked", String(state.showEval));
      optShowEval.onclick = () => {
        state.showEval = !state.showEval;
        optShowEval.setAttribute("aria-checked", String(state.showEval));
        try {
          localStorage.setItem(SHOW_EVAL_KEY, state.showEval ? "1" : "0");
        } catch {}
        renderAll();
      };
    }

    // Weight file picker & drag-drop (supports single weight & Renju Black/White dual weights)
    const inferRenjuSlot = (name) => {
      const lower = String(name || "").toLowerCase();
      const hasB = /black|黑/.test(lower);
      const hasW = /white|白/.test(lower);
      if (hasB && !hasW) return "black";
      if (hasW && !hasB) return "white";
      return null;
    };

    const handleRenjuSlotFile = async (file, slot, startRule, myEpoch, mySlotEpoch) => {
      if (!file) return;
      const meta = getRuleMeta("renju");
      const [bSpec, wSpec] = meta.weights;
      const buf = await file.arrayBuffer();
      if (myEpoch !== weightLoadEpoch || mySlotEpoch !== renjuSlotEpoch[slot] || startRule !== state.rule) return;

      const selfEntry = { name: file.name, buffer: buf };
      state.renjuStaged[slot] = selfEntry;

      const otherSlot = slot === "black" ? "white" : "black";
      let other = state.renjuStaged[otherSlot] || state.renjuLastBuffers[otherSlot];
      if (!other) {
        const cachedOther = await idbGet(otherSlot === "black" ? bSpec.idbKey : wSpec.idbKey);
        if (myEpoch !== weightLoadEpoch || mySlotEpoch !== renjuSlotEpoch[slot] || startRule !== state.rule) return;
        // Re-check live staged/last buffers first in case the opposite slot finished reading while awaiting IDB.
        other = state.renjuStaged[otherSlot] || state.renjuLastBuffers[otherSlot];
        if (!other && cachedOther?.buffer?.byteLength > 100000) {
          other = { name: cachedOther.name || (otherSlot === "black" ? bSpec.name : wSpec.name), buffer: cachedOther.buffer.slice(0) };
        }
      }
      updateRenjuSlotButtons();

      if (other) {
        const black = slot === "black" ? selfEntry : other;
        const white = slot === "white" ? selfEntry : other;
        state.renjuStaged = { black: null, white: null };
        await sendWeightPairBuffers(black.buffer.slice(0), black.name, white.buffer.slice(0), white.name, startRule, true);
      } else {
        const needText = otherSlot === "black" ? "黑方" : "白方";
        $("weight-status").innerHTML = `已选择${slot === "black" ? "黑方" : "白方"}权重 <code class="mono">${esc(file.name)}</code>，请继续选择${needText}权重`;
        showToast(`已暂存${slot === "black" ? "黑方" : "白方"}权重，请继续导入${needText}权重`);
      }
    };

    const handleWeightFiles = async (fileList, forcedSlot = null) => {
      const files = Array.from(fileList || []).filter(Boolean);
      if (!files.length) return;
      const startRule = state.rule;
      abortActiveWeightDownload();
      clearPendingReadyWeight();
      activeWeightAutoLoadRule = null;
      activeWeightAutoLoadEpoch = 0;
      weightAutoLoadAttemptedRule = startRule;
      $("weight-prog-wrap").classList.add("hidden");

      if (startRule !== "renju") {
        const myEpoch = ++weightLoadEpoch;
        const file = files[0];
        const buf = await file.arrayBuffer();
        if (myEpoch !== weightLoadEpoch || startRule !== state.rule) return;
        await sendWeightBuffer(buf, file.name, startRule, true);
        return;
      }

      if (forcedSlot === "black" || forcedSlot === "white") {
        // Keep independent per-slot read epochs so selecting Black then White before
        // the first file finishes reading never cancels the opposite slot.
        const myEpoch = weightLoadEpoch;
        const mySlotEpoch = ++renjuSlotEpoch[forcedSlot];
        await handleRenjuSlotFile(files[0], forcedSlot, startRule, myEpoch, mySlotEpoch);
        return;
      }

      if (files.length >= 2) {
        const myEpoch = ++weightLoadEpoch;
        let blackFile = null;
        let whiteFile = null;
        for (const f of files) {
          const s = inferRenjuSlot(f.name);
          if (s === "black" && !blackFile) blackFile = f;
          else if (s === "white" && !whiteFile) whiteFile = f;
        }
        if (!blackFile || !whiteFile) {
          showToast("无法根据文件名识别黑/白权重，请分别点击「黑方权重」「白方权重」导入");
          return;
        }
        const [bBuf, wBuf] = await Promise.all([blackFile.arrayBuffer(), whiteFile.arrayBuffer()]);
        if (myEpoch !== weightLoadEpoch || startRule !== state.rule) return;
        state.renjuStaged = { black: null, white: null };
        await sendWeightPairBuffers(bBuf, blackFile.name, wBuf, whiteFile.name, startRule, true);
        return;
      }

      const single = files[0];
      const guessed = inferRenjuSlot(single.name);
      if (guessed) {
        const myEpoch = weightLoadEpoch;
        const mySlotEpoch = ++renjuSlotEpoch[guessed];
        await handleRenjuSlotFile(single, guessed, startRule, myEpoch, mySlotEpoch);
      } else {
        showToast("有禁手需黑/白两份权重，请一次选择两份或分别点击「黑方权重」「白方权重」导入");
      }
    };

    $("btn-pick-weight").onclick = () => {
      $("weight-file").click();
    };
    $("weight-file").onchange = (e) => {
      if (e.target.files?.length) handleWeightFiles(e.target.files);
      e.target.value = "";
    };
    const btnPickBlack = $("btn-pick-weight-black");
    const btnPickWhite = $("btn-pick-weight-white");
    const fileBlack = $("weight-file-black");
    const fileWhite = $("weight-file-white");
    if (btnPickBlack && fileBlack) {
      btnPickBlack.onclick = () => {
        fileBlack.click();
      };
      fileBlack.onchange = (e) => {
        if (e.target.files?.length) handleWeightFiles(e.target.files, "black");
        e.target.value = "";
      };
    }
    if (btnPickWhite && fileWhite) {
      btnPickWhite.onclick = () => {
        fileWhite.click();
      };
      fileWhite.onchange = (e) => {
        if (e.target.files?.length) handleWeightFiles(e.target.files, "white");
        e.target.value = "";
      };
    }
    const dz = $("weight-dropzone");
    dz.addEventListener("dragover", (e) => { e.preventDefault(); dz.classList.add("dragover"); });
    dz.addEventListener("dragleave", () => dz.classList.remove("dragover"));
    dz.addEventListener("drop", (e) => {
      e.preventDefault();
      dz.classList.remove("dragover");
      if (e.dataTransfer?.files?.length) handleWeightFiles(e.dataTransfer.files);
    });
    $("btn-reload-remote").onclick = () => fetchRemoteWeight(state.rule);

    // Live Notation Import / Export & Share
    const copyTextWithFallback = async (text) => {
      let copied = false;
      try {
        if (navigator.clipboard?.writeText) {
          await navigator.clipboard.writeText(text);
          copied = true;
        }
      } catch {}
      if (!copied) {
        const prevFocus = document.activeElement instanceof HTMLElement ? document.activeElement : null;
        let ta = null;
        try {
          ta = document.createElement("textarea");
          ta.value = text;
          ta.setAttribute("readonly", "");
          ta.style.position = "fixed";
          ta.style.opacity = "0";
          ta.style.pointerEvents = "none";
          document.body.appendChild(ta);
          ta.focus();
          ta.select();
          ta.setSelectionRange(0, text.length);
          copied = Boolean(document.execCommand && document.execCommand("copy"));
        } catch {
          copied = false;
        } finally {
          if (ta && ta.parentNode) ta.parentNode.removeChild(ta);
          if (prevFocus && prevFocus.isConnected) {
            try { prevFocus.focus(); } catch {}
          }
        }
      }
      return copied;
    };

    const movesInput = $("moves-input");
    if (movesInput) {
      movesInput.addEventListener("input", () => {
        applyMovesFromNotation(movesInput.value, { announce: false });
      });
      movesInput.addEventListener("blur", () => {
        // Normalize formatting or restore synced board code after editing finishes.
        syncNotationInput({ force: true });
      });
    }
    const btnCopyCompact = $("btn-copy-compact");
    if (btnCopyCompact) {
      btnCopyCompact.onclick = async () => {
        const moves = currentMoves();
        if (!moves.length) {
          showToast("当前为空盘，暂无可复制棋谱");
          return;
        }
        const text = formatCompactMoves(moves);
        if (movesInput) movesInput.value = text;
        const copied = await copyTextWithFallback(text);
        if (!copied && movesInput) {
          movesInput.focus();
          movesInput.select();
        }
        showToast(copied ? `已复制局面代码（${moves.length} 手）` : "已选中局面代码，请手动复制");
      };
    }
    const btnCopyRaw = $("btn-copy-raw");
    if (btnCopyRaw) {
      btnCopyRaw.onclick = async () => {
        const moves = currentMoves();
        if (!moves.length) {
          showToast("当前为空盘，暂无可复制棋谱");
          return;
        }
        const text = moves.map(([x, y]) => toRawCoord(x, y)).join(" ");
        const copied = await copyTextWithFallback(text);
        if (!copied && movesInput) {
          movesInput.value = text;
          movesInput.focus();
          movesInput.select();
        }
        showToast(copied ? `已复制 7,7 坐标棋谱（${moves.length} 手）` : "已选中 7,7 坐标，请手动复制");
      };
    }
    $("btn-share").onclick = async () => {
      syncUrlHash();
      const copied = await copyTextWithFallback(location.href);
      showToast(copied ? "分享链接已复制到剪贴板" : "复制失败，请从地址栏手动复制链接");
    };
    $("btn-perf-copy").onclick = async () => {
      syncUrlHash();
      const copied = await copyTextWithFallback(location.href);
      showToast(copied ? "链接已复制，请在系统浏览器粘贴打开" : "复制失败，请从地址栏手动复制链接");
    };
    const QQ_GROUP_NUMBER = "873375521";
    const copyQqGroup = async () => {
      const copied = await copyTextWithFallback(QQ_GROUP_NUMBER);
      showToast(copied ? `已复制 QQ 群号：${QQ_GROUP_NUMBER}` : `请手动复制 QQ 群号：${QQ_GROUP_NUMBER}`);
    };
    const btnQqGroup = $("btn-qq-group");
    if (btnQqGroup) btnQqGroup.onclick = copyQqGroup;
    const btnDiagQq = $("btn-diag-qq");
    if (btnDiagQq) btnDiagQq.onclick = copyQqGroup;
    $("btn-perf-close").onclick = () => {
      $("perf-hint").classList.add("hidden");
      try {
        sessionStorage.setItem(PERF_HINT_KEY, "1");
      } catch {}
    };
    $("btn-toggle-log").onclick = () => {
      const el = $("engine-log");
      const opening = el.classList.contains("hidden");
      el.classList.toggle("hidden");
      $("btn-toggle-log").textContent = opening ? "收起原始日志" : "展开原始日志";
      if (opening) {
        el.textContent = state.logs.join("\n");
        el.scrollTop = el.scrollHeight;
      }
    };

    // Prevent iOS Safari / WebView rapid double-tap zoom while ensuring every rapid tap
    // (e.g., repeated Undo / Step / Board moves) fires immediately without blocking scroll or pinch.
    let lastTapEndAt = 0;
    let tapStartX = 0;
    let tapStartY = 0;
    let tapMoved = false;
    document.addEventListener(
      "touchstart",
      (e) => {
        if (e.touches.length !== 1) {
          tapMoved = true;
          return;
        }
        tapStartX = e.touches[0].clientX;
        tapStartY = e.touches[0].clientY;
        tapMoved = false;
      },
      { passive: true }
    );
    document.addEventListener(
      "touchmove",
      (e) => {
        if (tapMoved) return;
        if (e.touches.length !== 1) {
          tapMoved = true;
          return;
        }
        const dx = e.touches[0].clientX - tapStartX;
        const dy = e.touches[0].clientY - tapStartY;
        if (dx * dx + dy * dy > 100) {
          tapMoved = true;
        }
      },
      { passive: true }
    );
    document.addEventListener(
      "touchcancel",
      () => {
        tapMoved = true;
      },
      { passive: true }
    );
    document.addEventListener(
      "touchend",
      (e) => {
        if (tapMoved || e.touches.length > 0 || e.changedTouches.length !== 1) return;
        const originEl = e.target instanceof Element ? e.target : e.target?.parentElement || null;
        if (!originEl || originEl.closest("input, textarea, select, a, label")) return;
        const now = Date.now();
        const isRapidTap = now - lastTapEndAt < 350;
        lastTapEndAt = now;
        if (!isRapidTap) return;
        e.preventDefault();
        if (originEl === $("board-canvas")) {
          const t = e.changedTouches[0];
          handleBoardTapAt(t.clientX, t.clientY);
          return;
        }
        const interactive = originEl.closest("button, tr[data-move], summary");
        if (interactive && !interactive.disabled) {
          interactive.click();
        }
      },
      { passive: false }
    );

    // Keyboard navigation & modal dialog focus containment
    document.addEventListener("keydown", (e) => {
      if (e.key === "Escape") {
        if (isSheetOpen()) {
          e.preventDefault();
          closeSheet();
        }
        return;
      }
      if (isSheetOpen()) {
        if (e.key === "Tab") {
          const focusables = getSheetFocusables();
          if (!focusables.length) return;
          const first = focusables[0];
          const last = focusables[focusables.length - 1];
          const sheetEl = getActiveSheetEl();
          if (!sheetEl) return;
          if (e.shiftKey) {
            if (document.activeElement === first || !sheetEl.contains(document.activeElement)) {
              e.preventDefault();
              last.focus();
            }
          } else if (document.activeElement === last || !sheetEl.contains(document.activeElement)) {
            e.preventDefault();
            first.focus();
          }
        }
        return;
      }
      const targetEl = e.target instanceof Element ? e.target : null;
      const tag = targetEl?.tagName;
      if (tag === "TEXTAREA" || tag === "SELECT" || (tag === "INPUT" && targetEl.type !== "checkbox" && targetEl.type !== "range")) {
        return;
      }
      // Do not hijack Space on interactive buttons/links/switches/tabs (preserves native keyboard activation).
      if (e.key === " " && targetEl?.closest('button, a, summary, input, [role="button"], [role="switch"], [role="tab"]')) {
        return;
      }
      const map = {
        ArrowLeft: () => navigateToPly(state.ply - 1),
        ArrowRight: () => navigateToPly(state.ply + 1),
        Home: () => navigateToPly(0),
        End: () => navigateToPly(activeLine().length),
        " ": toggleAutoPlay,
      };
      if (map[e.key]) {
        e.preventDefault();
        map[e.key]();
      }
    });
  }

  /* ---------- Bootstrap ---------- */
  try {
    if (localStorage.getItem(SHOW_FORBID_KEY) === "0") state.showForbidden = false;
    if (localStorage.getItem(SHOW_EVAL_KEY) === "0") state.showEval = false;
    if (localStorage.getItem(SHOW_EVAL_BAR_KEY) === "0") state.showEvalBar = false;
  } catch {}
  loadSearchParamOverridesFromStorage();
  initTheme();
  buildBoardChrome();
  loadFromUrlHash();
  bindEvents();
  updateRuleControls();
  updateSwap1Controls();
  refreshLabBadgesAndHeader();
  renderMovetimeControls();
  updateAnalyzeButton();
  renderAll();

  startWorkerBoot(activeVariantOverride);
  // Prefetch / load NNUE weights from IndexedDB or network in parallel with WASM engine startup.
  initWeightAutoLoad(state.rule);
})();
