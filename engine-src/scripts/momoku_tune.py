#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
#
# Copyright (C) 2024-2026 Momoku contributors
#
# This file is part of Momoku.
"""Momoku cross-platform verification, Stockfish-style Pentanomial SPRT, SPSA tuner, and PR helper.

Zero external dependencies (Python 3.10+ standard library only).
Supports classical and Rapfi Mix9SVQ NNUE evaluation on Linux, macOS, and Windows.
"""

from __future__ import annotations

import argparse
import concurrent.futures
from collections import deque
from contextlib import ExitStack, closing
import dataclasses
import hashlib
import json
import math
import os
import platform
import queue
import random
import re
import shlex
import shutil
import statistics
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path
from typing import Any


REPO_ROOT = Path(__file__).resolve().parent.parent
VERIFY_CMAKE_INIT = REPO_ROOT / "scripts" / "verify-cmake-version.cmake"
NNUE_ISA_NAMES = {"SSE": "SSE4.1", "AVX2": "AVX2/FMA", "AVX2VNNI": "AVX2VNNI",
                  "AVX2VNNIINT8": "AVX2VNNIINT8", "AVX512": "AVX512",
                  "AVX512VNNI": "AVX512VNNI", "NEON": "NEON",
                  "NEON_DOTPROD": "NEON_DOTPROD", "NEON_I8MM": "NEON_I8MM",
                  "SCALAR": "SCALAR", "disabled": "disabled"}
OPENINGS_DIR = REPO_ROOT / "bench" / "openings"
DEFAULT_STC_OPENINGS = OPENINGS_DIR / "stc_tune_256.json"
DEFAULT_LTC_OPENINGS = OPENINGS_DIR / "ltc_validate_256.json"
DEFAULT_STANDARD_STC_OPENINGS = OPENINGS_DIR / "stc_standard_256.json"
DEFAULT_STANDARD_LTC_OPENINGS = OPENINGS_DIR / "ltc_standard_256.json"
DEFAULT_RENJU_STC_OPENINGS = OPENINGS_DIR / "stc_renju_256.json"
DEFAULT_RENJU_LTC_OPENINGS = OPENINGS_DIR / "ltc_renju_256.json"
DEFAULT_UHO_STC_OPENINGS = OPENINGS_DIR / "stc_uho_freestyle.json"
DEFAULT_UHO_LTC_OPENINGS = OPENINGS_DIR / "ltc_uho_freestyle.json"
DEFAULT_UHO_RENJU_STC_OPENINGS = OPENINGS_DIR / "stc_uho_renju.json"
DEFAULT_UHO_RENJU_LTC_OPENINGS = OPENINGS_DIR / "ltc_uho_renju.json"
SUPPORTED_BOOK_STYLES = ("balanced", "uho")
DEFAULT_BOOK_STYLE = "balanced"
DEFAULT_PRIVATE_OPENINGS = REPO_ROOT.parent / "data" / "momoku-private" / "blind_review_256.json"
DEFAULT_STANDARD_PRIVATE_OPENINGS = REPO_ROOT.parent / "data" / "momoku-private" / "blind_review_standard_256.json"
DEFAULT_RENJU_PRIVATE_OPENINGS = REPO_ROOT.parent / "data" / "momoku-private" / "blind_review_renju_256.json"
SUPPORTED_RULES = ("freestyle", "standard", "renju")
DEFAULT_RULE = "freestyle"
DEFAULT_NNUE_CANDIDATES_BY_RULE: dict[str, list[Path]] = {
    "freestyle": [
        REPO_ROOT.parent / "third_party" / "rapfi" / "Networks" / "mix9svq" / "mix9svqfreestyle_bsmix.bin.lz4",
        REPO_ROOT / "weights" / "mix9svqfreestyle_bsmix.bin.lz4",
    ],
    "standard": [
        REPO_ROOT.parent / "third_party" / "rapfi" / "Networks" / "mix9svq" / "mix9svqstandard_bs15.bin.lz4",
        REPO_ROOT / "weights" / "mix9svqstandard_bs15.bin.lz4",
    ],
    "renju": [],
}
DEFAULT_NNUE_PAIR_CANDIDATES_BY_RULE: dict[str, list[tuple[Path, Path]]] = {
    "renju": [
        (
            REPO_ROOT.parent / "third_party" / "rapfi" / "Networks" / "mix9svq" / "mix9svqrenju_bs15_black.bin.lz4",
            REPO_ROOT.parent / "third_party" / "rapfi" / "Networks" / "mix9svq" / "mix9svqrenju_bs15_white.bin.lz4",
        ),
        (
            REPO_ROOT / "weights" / "mix9svqrenju_bs15_black.bin.lz4",
            REPO_ROOT / "weights" / "mix9svqrenju_bs15_white.bin.lz4",
        ),
    ],
}
DEFAULT_NNUE_CANDIDATES = DEFAULT_NNUE_CANDIDATES_BY_RULE["freestyle"]

PRESETS: dict[str, dict[str, Any]] = {
    "quick": {
        "tc": "5+0.05",
        "openings": DEFAULT_STC_OPENINGS,
        "elo0": 0.0,
        "elo1": 30.0,
        "alpha": 0.05,
        "beta": 0.05,
        "nodes": 8_000,
        "movetime": 80,
        "max_pairs": 64,
        "description": "Fast inner-loop screening on STC book (up to 128 games; INCONCLUSIVE is normal)",
    },
    "stc": {
        "tc": "20+0.2",
        "openings": DEFAULT_STC_OPENINGS,
        "elo0": 0.0,
        "elo1": 4.0,
        "alpha": 0.05,
        "beta": 0.05,
        "nodes": 40_000,
        "movetime": 250,
        "max_pairs": 20000,
        "description": "Short-control Pentanomial SPRT [0, +4] on STC book (20+0.2 @ REF_NPS 450k; cap 40000 games)",
    },
    "ltc": {
        "tc": "60+0.6",
        "openings": DEFAULT_LTC_OPENINGS,
        "elo0": 0.0,
        "elo1": 4.0,
        "alpha": 0.05,
        "beta": 0.05,
        "nodes": 120_000,
        "movetime": 600,
        "max_pairs": 16000,
        "description": "Long-control Pentanomial SPRT [0, +4] on HELD-OUT LTC book (60+0.6 @ REF_NPS 450k; cap 32000 games)",
    },
    "vltc": {
        "tc": "180+1.8",
        "openings": DEFAULT_LTC_OPENINGS,
        "elo0": 0.0,
        "elo1": 4.0,
        "alpha": 0.05,
        "beta": 0.05,
        "nodes": 360_000,
        "movetime": 1800,
        "max_pairs": 12000,
        "description": "Very-long-control Pentanomial SPRT [0, +4] on HELD-OUT LTC book (180+1.8 @ REF_NPS 450k; cap 24000 games)",
    },
    "simplify": {
        "tc": "60+0.6",
        "openings": DEFAULT_LTC_OPENINGS,
        "elo0": -4.0,
        "elo1": 2.0,
        "alpha": 0.05,
        "beta": 0.05,
        "nodes": 60_000,
        "movetime": 250,
        "max_pairs": 16000,
        "description": "Stockfish-style non-regression / simplification SPRT [-4, +2] on HELD-OUT LTC book",
    },
}


# Fishtest-style time-control scaling. Every clock match first measures the base engine's
# single-thread NPS while `workers` copies run concurrently (the same load as the match) and
# multiplies the nominal TC by REFERENCE_NPS / measured, so a slower or busier machine gets
# proportionally more time and results stay comparable across hosts.
# Reference: 32-core AMD EPYC AVX512VNNI concurrent single-core NPS (~450k NNUE / 1.28M classical),
# calibrated 2026-12-19 so modern 32-core hosts run STC at ~200k nodes/move and LTC at ~600k nodes/move.
REFERENCE_NPS = {"nnue": 450_000, "classical": 1_280_000}
NPS_PROBE_DEPTH = 16


def available_cpus() -> int:
    if hasattr(os, "sched_getaffinity"):
        return len(os.sched_getaffinity(0))
    return os.cpu_count() or 1


def parse_tc(tc: str) -> tuple[float, float]:
    """'10+0.1' -> (10000.0, 100.0) milliseconds (base, increment)."""
    m = re.fullmatch(r"\s*(\d+(?:\.\d+)?)\s*(?:\+\s*(\d+(?:\.\d+)?))?\s*", tc)
    if not m:
        raise ValueError(f"invalid time control {tc!r}; expected BASE+INC in seconds, e.g. 10+0.1")
    return float(m.group(1)) * 1000.0, float(m.group(2) or 0.0) * 1000.0


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def normalize_rule(raw: Any, *, context: str = "rule") -> str:
    if raw is None:
        return DEFAULT_RULE
    val = str(raw).strip().lower()
    if val not in SUPPORTED_RULES:
        raise ValueError(
            f"{context}: unsupported rule {raw!r}; expected one of: {', '.join(SUPPORTED_RULES)}"
        )
    return val


def normalize_book_style(raw: Any, *, context: str = "book_style") -> str:
    if raw is None:
        return DEFAULT_BOOK_STYLE
    val = str(raw).strip().lower()
    if val not in SUPPORTED_BOOK_STYLES:
        raise ValueError(
            f"{context}: unsupported book style {raw!r}; expected one of: {', '.join(SUPPORTED_BOOK_STYLES)}"
        )
    return val


def default_openings_for_rule(
    preset: str,
    rule: str = DEFAULT_RULE,
    *,
    book_style: str = DEFAULT_BOOK_STYLE,
) -> Path:
    eff_rule = normalize_rule(rule, context="openings rule")
    eff_style = normalize_book_style(book_style, context="openings book_style")
    is_ltc = preset in ("ltc", "vltc", "simplify")
    if eff_style == "uho":
        if eff_rule == "freestyle":
            path = DEFAULT_UHO_LTC_OPENINGS if is_ltc else DEFAULT_UHO_STC_OPENINGS
        elif eff_rule == "renju":
            path = DEFAULT_UHO_RENJU_LTC_OPENINGS if is_ltc else DEFAULT_UHO_RENJU_STC_OPENINGS
        else:
            raise FileNotFoundError(
                f"no official UHO opening book for rule {eff_rule!r}; "
                f"pass --openings PATH or generate it with scripts/openings/build_uho_books.py --rule {eff_rule}"
            )
        if not path.is_file():
            raise FileNotFoundError(
                f"default {eff_rule} UHO opening book not found: {path}; "
                f"pass --openings PATH or generate it with scripts/openings/build_uho_books.py --rule {eff_rule}"
            )
        return path
    if eff_rule == "freestyle":
        return DEFAULT_LTC_OPENINGS if is_ltc else DEFAULT_STC_OPENINGS
    if eff_rule == "standard":
        path = DEFAULT_STANDARD_LTC_OPENINGS if is_ltc else DEFAULT_STANDARD_STC_OPENINGS
    else:
        path = DEFAULT_RENJU_LTC_OPENINGS if is_ltc else DEFAULT_RENJU_STC_OPENINGS
    if not path.is_file():
        raise FileNotFoundError(
            f"default {eff_rule} opening book not found: {path}; "
            f"pass --openings PATH or generate it with scripts/openings/build_books.py --rule {eff_rule}"
        )
    return path


def _all_held_out_ltc_books() -> tuple[Path, ...]:
    return (
        DEFAULT_LTC_OPENINGS,
        DEFAULT_STANDARD_LTC_OPENINGS,
        DEFAULT_RENJU_LTC_OPENINGS,
        DEFAULT_UHO_LTC_OPENINGS,
        DEFAULT_UHO_RENJU_LTC_OPENINGS,
    )


def _all_public_opening_books() -> tuple[Path, ...]:
    return (
        DEFAULT_STC_OPENINGS,
        DEFAULT_LTC_OPENINGS,
        DEFAULT_STANDARD_STC_OPENINGS,
        DEFAULT_STANDARD_LTC_OPENINGS,
        DEFAULT_RENJU_STC_OPENINGS,
        DEFAULT_RENJU_LTC_OPENINGS,
        DEFAULT_UHO_STC_OPENINGS,
        DEFAULT_UHO_LTC_OPENINGS,
        DEFAULT_UHO_RENJU_STC_OPENINGS,
        DEFAULT_UHO_RENJU_LTC_OPENINGS,
    )


def resolve_gate_book_style(report: dict[str, Any], preset: str, rule: str) -> str:
    """Detect whether a gate report used the official UHO or balanced book for (preset, rule)."""
    digest = report.get("openings_sha256")
    if _is_valid_sha256(digest):
        try:
            uho_book = default_openings_for_rule(preset, rule, book_style="uho")
            if uho_book.is_file() and sha256_file(uho_book) == digest:
                return "uho"
        except (FileNotFoundError, OSError):
            pass
    return DEFAULT_BOOK_STYLE


def find_default_nnue_pair(rule: str = DEFAULT_RULE, *, env_only: bool = False) -> tuple[Path, Path] | None:
    eff_rule = normalize_rule(rule, context="NNUE rule")
    if eff_rule != "renju":
        return None
    env_b = os.environ.get("MOMOKU_NNUE_RENJU_BLACK_WEIGHT")
    env_w = os.environ.get("MOMOKU_NNUE_RENJU_WHITE_WEIGHT")
    if env_b or env_w:
        if not (env_b and env_w):
            raise FileNotFoundError(
                "Both MOMOKU_NNUE_RENJU_BLACK_WEIGHT and MOMOKU_NNUE_RENJU_WHITE_WEIGHT must be set together"
            )
        pb, pw = Path(env_b), Path(env_w)
        if not pb.is_file():
            raise FileNotFoundError(f"MOMOKU_NNUE_RENJU_BLACK_WEIGHT: {pb}")
        if not pw.is_file():
            raise FileNotFoundError(f"MOMOKU_NNUE_RENJU_WHITE_WEIGHT: {pw}")
        return pb.resolve(), pw.resolve()
    if env_only:
        return None
    for cb, cw in DEFAULT_NNUE_PAIR_CANDIDATES_BY_RULE.get(eff_rule, []):
        if cb.is_file() and cw.is_file():
            return cb.resolve(), cw.resolve()
    return None


def find_default_nnue(rule: str = DEFAULT_RULE, *, env_only: bool = False) -> Path | None:
    eff_rule = normalize_rule(rule, context="NNUE rule")
    env_name = {
        "freestyle": "MOMOKU_NNUE_WEIGHT",
        "standard": "MOMOKU_NNUE_STANDARD_WEIGHT",
        "renju": "MOMOKU_NNUE_RENJU_WEIGHT",
    }[eff_rule]
    env = os.environ.get(env_name)
    if env:
        p = Path(env)
        if not p.is_file():
            raise FileNotFoundError(f"{env_name}: {p}")
        return p.resolve()
    if env_only:
        return None
    candidates = DEFAULT_NNUE_CANDIDATES if eff_rule == "freestyle" else DEFAULT_NNUE_CANDIDATES_BY_RULE.get(eff_rule, [])
    for cand in candidates:
        if cand.is_file():
            return cand.resolve()
    return None


def find_default_nnue_resolved(rule: str = DEFAULT_RULE) -> tuple[Path | None, Path | None, Path | None]:
    """Resolve default NNUE weights with explicit env vars taking precedence over disk auto-discovery.

    Priority:
      1. Explicit dual-weight env vars (Renju: MOMOKU_NNUE_RENJU_BLACK_WEIGHT + MOMOKU_NNUE_RENJU_WHITE_WEIGHT)
      2. Explicit single-weight env var (MOMOKU_NNUE[_STANDARD|_RENJU]_WEIGHT)
      3. Auto-discovered dual-weight files on disk
      4. Auto-discovered single-weight file on disk
    """
    eff_rule = normalize_rule(rule, context="NNUE rule")
    env_pair = find_default_nnue_pair(eff_rule, env_only=True)
    if env_pair is not None:
        return None, env_pair[0], env_pair[1]
    env_single = find_default_nnue(eff_rule, env_only=True)
    if env_single is not None:
        return env_single, None, None
    disk_pair = find_default_nnue_pair(eff_rule, env_only=False)
    if disk_pair is not None:
        return None, disk_pair[0], disk_pair[1]
    disk_single = find_default_nnue(eff_rule, env_only=False)
    return disk_single, None, None


def resolve_nnue_args(
    rule: str = DEFAULT_RULE,
    *,
    nnue: Any = None,
    nnue_black: Any = None,
    nnue_white: Any = None,
    no_nnue: bool = False,
    auto_default: bool = True,
) -> tuple[Path | None, Path | None, Path | None]:
    """Resolve single-weight or dual-weight (black/white) NNUE paths with strict mutual exclusion."""
    eff_rule = normalize_rule(rule, context="NNUE rule")
    if no_nnue:
        return None, None, None
    raw_single = str(nnue).strip() if nnue is not None else ""
    raw_black = str(nnue_black).strip() if nnue_black is not None else ""
    raw_white = str(nnue_white).strip() if nnue_white is not None else ""
    if nnue_black is not None and not raw_black:
        raise ValueError("--nnue-black must not be empty")
    if nnue_white is not None and not raw_white:
        raise ValueError("--nnue-white must not be empty")
    if nnue is not None and not raw_single:
        raise ValueError("--nnue must not be empty")
    has_single = bool(raw_single)
    has_pair = bool(raw_black) or bool(raw_white)
    if has_single and has_pair:
        raise ValueError("cannot combine --nnue with --nnue-black / --nnue-white")
    if bool(raw_black) != bool(raw_white):
        raise ValueError("both --nnue-black and --nnue-white must be specified together")
    if has_single:
        return Path(raw_single).resolve(), None, None
    if has_pair:
        return None, Path(raw_black).resolve(), Path(raw_white).resolve()
    if not auto_default:
        return None, None, None
    return find_default_nnue_resolved(eff_rule)


def nnue_cli_flags(
    nnue: Path | None = None,
    nnue_black: Path | None = None,
    nnue_white: Path | None = None,
) -> list[str]:
    if nnue is not None and (nnue_black is not None or nnue_white is not None):
        raise ValueError("cannot combine nnue with nnue_black / nnue_white")
    if (nnue_black is None) != (nnue_white is None):
        raise ValueError("both nnue_black and nnue_white must be specified together")
    if nnue_black is not None and nnue_white is not None:
        return ["--nnue-black", str(nnue_black), "--nnue-white", str(nnue_white)]
    if nnue is not None:
        return ["--nnue", str(nnue)]
    return []


def nnue_uci_options(
    nnue: Path | None = None,
    nnue_black: Path | None = None,
    nnue_white: Path | None = None,
) -> dict[str, str]:
    if nnue is not None and (nnue_black is not None or nnue_white is not None):
        raise ValueError("cannot combine nnue with nnue_black / nnue_white")
    if (nnue_black is None) != (nnue_white is None):
        raise ValueError("both nnue_black and nnue_white must be specified together")
    if nnue_black is not None and nnue_white is not None:
        return {"NNUEBlackFile": str(nnue_black), "NNUEWhiteFile": str(nnue_white)}
    if nnue is not None:
        return {"NNUEFile": str(nnue)}
    return {}


def nnue_digest_key(record: dict[str, Any] | None) -> tuple[Any, ...]:
    """Canonical comparable NNUE digest identity: ('none',), ('single', sha), or ('pair', b_sha, w_sha)."""
    if not isinstance(record, dict):
        return ("none",)
    s = record.get("nnue_sha256")
    b = record.get("nnue_black_sha256")
    w = record.get("nnue_white_sha256")
    if b is not None or w is not None:
        return ("pair", b, w)
    if s is not None:
        return ("single", s)
    return ("none",)


def validate_nnue_report_fields(
    record: dict[str, Any],
    *,
    require_sha_if_path: bool = True,
    context: str = "report",
) -> list[str]:
    """Validate single-weight vs dual-weight NNUE path/sha256 consistency in a report/record."""
    errors: list[str] = []
    has_s_path = bool(record.get("nnue"))
    has_s_sha = record.get("nnue_sha256") is not None
    has_b_path = bool(record.get("nnue_black"))
    has_w_path = bool(record.get("nnue_white"))
    has_b_sha = record.get("nnue_black_sha256") is not None
    has_w_sha = record.get("nnue_white_sha256") is not None
    has_any_single = has_s_path or has_s_sha
    has_any_pair = has_b_path or has_w_path or has_b_sha or has_w_sha

    if has_any_single and has_any_pair:
        errors.append(f"{context}: cannot mix single nnue with dual nnue_black/nnue_white")
        return errors
    if has_any_single:
        if has_s_path != has_s_sha:
            errors.append(f"{context}: inconsistent nnue path and nnue_sha256")
        elif has_s_sha and not _is_valid_sha256(record.get("nnue_sha256")):
            errors.append(f"{context}: missing or invalid nnue_sha256")
    if has_any_pair:
        if has_b_path != has_w_path:
            errors.append(f"{context}: both nnue_black and nnue_white must be specified together")
        if has_b_sha != has_w_sha:
            errors.append(f"{context}: both nnue_black_sha256 and nnue_white_sha256 must be specified together")
        if (has_b_path != has_b_sha) or (has_w_path != has_w_sha):
            errors.append(f"{context}: inconsistent nnue_black/nnue_white paths and digests")
        if require_sha_if_path or has_b_sha:
            if not _is_valid_sha256(record.get("nnue_black_sha256")):
                errors.append(f"{context}: missing or invalid nnue_black_sha256")
        if require_sha_if_path or has_w_sha:
            if not _is_valid_sha256(record.get("nnue_white_sha256")):
                errors.append(f"{context}: missing or invalid nnue_white_sha256")
    return errors


def find_private_openings(rule: str = DEFAULT_RULE) -> Path | None:
    eff_rule = normalize_rule(rule, context="private openings rule")
    env_name = {
        "freestyle": "MOMOKU_PRIVATE_OPENINGS",
        "standard": "MOMOKU_PRIVATE_STANDARD_OPENINGS",
        "renju": "MOMOKU_PRIVATE_RENJU_OPENINGS",
    }[eff_rule]
    env = os.environ.get(env_name)
    if env:
        p = Path(env)
        if not p.is_file():
            raise FileNotFoundError(f"{env_name}: {p}")
        return p.resolve()
    default_path = {
        "freestyle": DEFAULT_PRIVATE_OPENINGS,
        "standard": DEFAULT_STANDARD_PRIVATE_OPENINGS,
        "renju": DEFAULT_RENJU_PRIVATE_OPENINGS,
    }[eff_rule]
    if default_path.is_file():
        return default_path.resolve()
    return None


def d4_canonical_key(moves: list[tuple[int, int]], n: int = 15) -> tuple[int, tuple[tuple[int, int], ...], tuple[tuple[int, int], ...]]:
    def transforms(x: int, y: int) -> tuple[tuple[int, int], ...]:
        return (
            (x, y),
            (y, x),
            (n - 1 - x, y),
            (x, n - 1 - y),
            (n - 1 - x, n - 1 - y),
            (n - 1 - y, x),
            (y, n - 1 - x),
            (n - 1 - y, n - 1 - x),
        )

    blacks = moves[0::2]
    whites = moves[1::2]
    best = None
    for t in range(8):
        b = tuple(sorted(transforms(x, y)[t] for x, y in blacks))
        w = tuple(sorted(transforms(x, y)[t] for x, y in whites))
        key = (len(moves), b, w)
        if best is None or key < best:
            best = key
    assert best is not None
    return best


def find_cmake() -> str:
    for cand in (
        shutil.which("cmake"),
        str(REPO_ROOT.parent / ".h3-env" / "bin" / "cmake"),
    ):
        if cand and Path(cand).is_file():
            return cand
    raise FileNotFoundError("cmake not found in PATH")


def find_ctest(cmake_bin: str) -> str:
    sibling = Path(cmake_bin).with_name("ctest.exe" if os.name == "nt" else "ctest")
    if sibling.is_file():
        return str(sibling)
    found = shutil.which("ctest")
    if found:
        return found
    raise FileNotFoundError("ctest not found")


def git_rev_short(worktree: Path | None = None) -> str:
    worktree = worktree or REPO_ROOT
    try:
        out = subprocess.check_output(["git", "rev-parse", "--short", "HEAD"], cwd=worktree, text=True).strip()
        dirty = subprocess.check_output(["git", "status", "--porcelain"], cwd=worktree, text=True).strip()
        return f"{out}-dirty" if dirty else out
    except Exception:
        return "unknown"


# ---------------------------------------------------------------------------
# Gomoku rules (15x15 freestyle / standard / renju) & UCI process wrapper
# ---------------------------------------------------------------------------


def _renju_in_bounds(x: int, y: int, n: int = 15) -> bool:
    return 0 <= x < n and 0 <= y < n


def _renju_run_bounds(
    owner: dict[tuple[int, int], int], x: int, y: int, dx: int, dy: int, color: int
) -> tuple[int, int]:
    """Assuming (x, y) is `color`, return (neg_len, pos_len) of contiguous `color` stones from (x, y)."""
    neg = 0
    nx, ny = x - dx, y - dy
    while owner.get((nx, ny)) == color:
        neg += 1
        nx -= dx
        ny -= dy
    pos = 0
    nx, ny = x + dx, y + dy
    while owner.get((nx, ny)) == color:
        pos += 1
        nx += dx
        ny += dy
    return neg, pos


def is_renju_forbidden(owner: dict[tuple[int, int], int], x: int, y: int) -> bool:
    """Return True iff playing Black (0) at empty square (x, y) is forbidden under 15x15 Renju.

    Matches Momoku C++ (`Position::isForbidden`) and Rapfi `YXSHOWFORBID`:
    - Exact-5 overrides all forbidden rules.
    - Overline (6+ in a row), in-line double-four, and cross-line double-four are forbidden.
    - Double-three is verified recursively: a line counts as an open three iff it can extend
      to a legal (non-forbidden) straight open four not preempted by a perpendicular exact-5.
    """
    if not _renju_in_bounds(x, y) or (x, y) in owner:
        return False

    has_overline = False
    for dx, dy in _FIVE_DIRS:
        neg, pos = _renju_run_bounds(owner, x, y, dx, dy, 0)
        run_len = 1 + neg + pos
        if run_len == 5:
            return False
        if run_len >= 6:
            has_overline = True
    if has_overline:
        return True

    owner[(x, y)] = 0
    try:
        fours = 0
        open_three_candidates: list[tuple[int, int, list[tuple[int, int]]]] = []

        for dx, dy in _FIVE_DIRS:
            f5_offsets: list[int] = []
            for sign in (-1, 1):
                for step in range(1, 5):
                    k = sign * step
                    px, py = x + k * dx, y + k * dy
                    if not _renju_in_bounds(px, py):
                        break
                    cell = owner.get((px, py))
                    if cell == 1:
                        break
                    if cell is None:
                        neg, pos = _renju_run_bounds(owner, px, py, dx, dy, 0)
                        lo, hi = k - neg, k + pos
                        if hi - lo + 1 == 5 and lo <= 0 <= hi:
                            f5_offsets.append(k)

            if f5_offsets:
                f5_offsets.sort()
                if len(f5_offsets) >= 2 and (len(f5_offsets) >= 3 or f5_offsets[-1] - f5_offsets[0] < 5):
                    return True  # In-line double-four
                fours += 1
                if fours >= 2:
                    return True  # Cross-line double-four
                continue

            f4_points: list[tuple[int, int]] = []
            for sign in (-1, 1):
                for step in range(1, 4):
                    k = sign * step
                    px, py = x + k * dx, y + k * dy
                    if not _renju_in_bounds(px, py):
                        break
                    cell = owner.get((px, py))
                    if cell == 1:
                        break
                    if cell is None:
                        owner[(px, py)] = 0
                        neg, pos = _renju_run_bounds(owner, x, y, dx, dy, 0)
                        del owner[(px, py)]
                        lo, hi = -neg, pos
                        if hi - lo + 1 == 4 and lo <= k <= hi:
                            lx, ly = x + (lo - 1) * dx, y + (lo - 1) * dy
                            rx, ry = x + (hi + 1) * dx, y + (hi + 1) * dy
                            if (
                                _renju_in_bounds(lx, ly)
                                and _renju_in_bounds(rx, ry)
                                and (lx, ly) not in owner
                                and (rx, ry) not in owner
                                and owner.get((lx - dx, ly - dy)) != 0
                                and owner.get((rx + dx, ry + dy)) != 0
                            ):
                                f4_points.append((px, py))
            if f4_points:
                open_three_candidates.append((dx, dy, f4_points))

        if len(open_three_candidates) < 2:
            return False

        def _has_perp_f5(px: int, py: int, line_dx: int, line_dy: int) -> bool:
            for odx, ody in _FIVE_DIRS:
                if (odx, ody) == (line_dx, line_dy):
                    continue
                neg, pos = _renju_run_bounds(owner, px, py, odx, ody, 0)
                if 1 + neg + pos == 5:
                    return True
            return False

        valid_threes = 0
        for dx, dy, f4_points in open_three_candidates:
            if any(not _has_perp_f5(px, py, dx, dy) and not is_renju_forbidden(owner, px, py) for px, py in f4_points):
                valid_threes += 1
                if valid_threes >= 2:
                    return True
        return False
    finally:
        del owner[(x, y)]


def has_renju_black_legal_move(owner: dict[tuple[int, int], int], n: int = 15) -> bool:
    """Return True iff at least one empty square on the board is legal (non-forbidden) for Black."""
    if len(owner) >= n * n:
        return False
    for x in range(n):
        for y in range(n):
            if (x, y) not in owner and not is_renju_forbidden(owner, x, y):
                return True
    return False


def is_rule_win(moves: list[tuple[int, int]], rule: str = DEFAULT_RULE) -> bool:
    eff_rule = normalize_rule(rule)
    if len(moves) < 9:
        return False
    x, y = moves[-1]
    color = (len(moves) - 1) % 2
    owner = {pt: idx % 2 for idx, pt in enumerate(moves)}
    return _forms_win(owner, x, y, color, eff_rule)


def is_freestyle_win(moves: list[tuple[int, int]]) -> bool:
    return is_rule_win(moves, "freestyle")


class UciEngine:
    def __init__(self, executable: Path, timeout: float = 60.0):
        self.executable = Path(executable).resolve()
        self.timeout = timeout
        self.proc = subprocess.Popen(
            [str(self.executable)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            bufsize=1,
        )
        self._lines: queue.Queue[tuple[str | None, float]] = queue.Queue()
        self._stderr_lines: list[str] = []

        def _read_stdout() -> None:
            assert self.proc.stdout is not None
            for line in self.proc.stdout:
                self._lines.put((line.strip(), time.monotonic()))
            self._lines.put((None, time.monotonic()))

        def _read_stderr() -> None:
            assert self.proc.stderr is not None
            for line in self.proc.stderr:
                self._stderr_lines.append(line.rstrip())

        threading.Thread(target=_read_stdout, daemon=True).start()
        threading.Thread(target=_read_stderr, daemon=True).start()

    def _reap_returncode(self, timeout: float = 1.0) -> int | None:
        rc = self.proc.poll()
        if rc is None:
            try:
                rc = self.proc.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                rc = self.proc.poll()
        return rc

    def send(self, command: str) -> None:
        validate_uci_line(command)
        rc = self.proc.poll()
        if rc is not None:
            raise RuntimeError(f"engine exited unexpectedly ({rc}): {self._stderr_lines[-5:]}")
        assert self.proc.stdin is not None
        try:
            self.proc.stdin.write(command + "\n")
            self.proc.stdin.flush()
        except (BrokenPipeError, OSError) as exc:
            rc = self._reap_returncode(timeout=1.0)
            if rc is not None:
                raise RuntimeError(f"engine exited unexpectedly ({rc}): {self._stderr_lines[-5:]}") from exc
            raise

    def wait(self, prefix: str, allow_info_string: bool = False) -> list[str]:
        collected: list[str] = []
        deadline = time.monotonic() + self.timeout
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError(f"engine watchdog expired ({self.timeout}s) waiting for '{prefix}'")
            try:
                line, self.received_at = self._lines.get(timeout=remaining)
            except queue.Empty as exc:
                raise TimeoutError(f"engine watchdog expired ({self.timeout}s) waiting for '{prefix}'") from exc
            if line is None:
                rc = self._reap_returncode(timeout=1.0)
                raise RuntimeError(f"engine terminated with code {rc}: {self._stderr_lines[-5:]}")
            if line.startswith("info string ") and not allow_info_string:
                # Non-diagnostic errors are reported as info string
                if not line.startswith("info string nnue_isa "):
                    raise RuntimeError(f"engine protocol error: {line}")
            if line.startswith("bestmove ") and prefix != "bestmove ":
                raise RuntimeError(f"unexpected bestmove while awaiting {prefix!r}")
            collected.append(line)
            if line.startswith(prefix):
                return collected

    def configure(self, options: dict[str, str | int]) -> None:
        canonical = canonicalize_uci_options(options, "UciEngine.configure")
        self.send("uci")
        self.wait("uciok", allow_info_string=True)
        # Apply BoardSize and Rule before NNUE weights, and NNUE weights before tunable parameters
        # so rule_mask validation and rule-profile defaults apply cleanly regardless of dict order.
        def _opt_priority(kv: tuple[str, tuple[str, str]]) -> int:
            k = kv[0]
            if k in ("boardsize", "rule"):
                return 0
            if k in ("nnuefile", "nnueblackfile", "nnuewhitefile"):
                return 1
            return 2

        ordered = sorted(canonical.items(), key=_opt_priority)
        for norm, (k_clean, v_clean) in ordered:
            if norm == "databasefile" and not _is_asset_option_unset("DatabaseFile", v_clean):
                if not Path(v_clean).is_file():
                    raise FileNotFoundError(f"DatabaseFile does not exist at engine configure time: {v_clean}")
            self.send(f"setoption name {k_clean} value {v_clean}")
        self.send("isready")
        self.wait("readyok")

    def close(self) -> None:
        try:
            if self.proc.poll() is None:
                self.send("quit")
                self.proc.wait(timeout=3.0)
        except Exception:
            pass
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait()


def validate_uci_line(line: str, context: str = "UCI command") -> str:
    """Reject CR/LF/NUL and other ASCII control chars so each send() emits exactly one UCI line."""
    if not isinstance(line, str):
        raise ValueError(f"{context}: expected string, got {type(line).__name__}")
    if any(ord(ch) < 32 or ord(ch) == 127 for ch in line):
        raise ValueError(f"{context}: control characters are forbidden in UCI line {line!r}")
    return line


def validate_uci_option_entry(key: Any, value: Any, context: str = "UCI option") -> tuple[str, str]:
    """Validate a single UCI option key/value pair against protocol line-boundary and keyword injection."""
    if not isinstance(key, str):
        raise ValueError(f"{context}: option name must be a string, got {type(key).__name__}")
    if any(ord(ch) < 32 or ord(ch) == 127 for ch in key):
        raise ValueError(f"{context}: control characters are forbidden in option name {key!r}")
    if key != key.strip():
        raise ValueError(f"{context}: option name {key!r} must not have leading or trailing whitespace")
    k = key
    if not k:
        raise ValueError(f"{context}: empty option name")
    if re.search(r"(?:^|\s)value(?:\s|$)", k, re.IGNORECASE):
        raise ValueError(f"{context}: option name {key!r} must not contain the UCI 'value' delimiter")
    if value is None:
        raise ValueError(f"{context}: option {k!r} has None value")
    v = str(value)
    if any(ord(ch) < 32 or ord(ch) == 127 for ch in v):
        raise ValueError(f"{context}: control characters are forbidden in option {k!r} value {v!r}")
    return k, v


def canonicalize_uci_options(
    opts: dict[str, Any] | None, context: str = "UCI options"
) -> dict[str, tuple[str, str]]:
    """Validate and canonicalize a UCI option mapping, rejecting case/whitespace aliases."""
    if opts is None:
        return {}
    if not isinstance(opts, dict):
        raise ValueError(f"{context}: expected option mapping, got {type(opts).__name__}")
    canonical: dict[str, tuple[str, str]] = {}
    for key, value in opts.items():
        k_clean, v_clean = validate_uci_option_entry(key, value, context)
        norm = k_clean.lower()
        if norm in canonical:
            prev_k, _ = canonical[norm]
            raise ValueError(f"{context}: duplicate UCI option {key!r} (conflicts with {prev_k!r})")
        canonical[norm] = (k_clean, v_clean)
    return canonical


def validate_uci_options_map(opts: dict[str, Any] | None, context: str = "UCI options") -> None:
    """Validate every key/value entry in a UCI option dict and reject duplicate normalized keys."""
    canonicalize_uci_options(opts, context)


def parse_kv_options(items: list[str]) -> dict[str, str]:
    out: dict[str, str] = {}
    seen_ci: dict[str, str] = {}
    for item in items:
        if "=" not in item:
            raise ValueError(f"Invalid option '{item}', expected KEY=VALUE")
        k, v = item.split("=", 1)
        k_clean, v_clean = validate_uci_option_entry(k.strip(), v.strip(), "CLI option")
        norm = k_clean.lower()
        if norm in seen_ci:
            raise ValueError(f"CLI option: duplicate UCI option {k_clean!r} (conflicts with {seen_ci[norm]!r})")
        seen_ci[norm] = k_clean
        out[k_clean] = v_clean
    return out


def _find_rule_options(opts: dict[str, Any] | None) -> list[tuple[str, str]]:
    """Return all (key, value) entries configuring the UCI Rule option (any casing)."""
    out: list[tuple[str, str]] = []
    for key, value in (opts or {}).items():
        if str(key).strip().lower() == "rule":
            out.append((str(key), str(value).strip()))
    return out


def reject_rule_in_opts(opts: dict[str, Any] | None, context: str) -> None:
    """Forbid configuring Rule inside per-side UCI options; use top-level --rule instead."""
    validate_uci_options_map(opts, context)
    found = _find_rule_options(opts)
    if found:
        key, val = found[0]
        raise ValueError(
            f"{context}: overriding {key}={val!r} via per-side UCI options is forbidden; "
            f"pass top-level --rule {{{','.join(SUPPORTED_RULES)}}} instead"
        )


def validate_options_for_rule(
    opts: dict[str, Any] | None,
    expected_rule: str,
    context: str,
    *,
    require_explicit_non_freestyle: bool = False,
) -> None:
    """Verify an engine's UCI option map is well-formed and consistent with `expected_rule`."""
    validate_uci_options_map(opts, context)
    eff_rule = normalize_rule(expected_rule, context=f"{context} expected rule")
    found = _find_rule_options(opts)
    if len(found) > 1:
        raise ValueError(f"{context}: duplicate Rule options {found!r}")
    if not found:
        if require_explicit_non_freestyle and eff_rule != "freestyle":
            raise ValueError(f"{context}: missing explicit Rule={eff_rule!r} option for {eff_rule} match")
        return
    key, val = found[0]
    parsed = normalize_rule(val, context=f"{context} {key}")
    if parsed != eff_rule:
        raise ValueError(
            f"{context}: {key}={val!r} does not match {eff_rule} adjudicator"
        )


def options_with_rule(opts: dict[str, str | int], rule: str) -> dict[str, str | int]:
    """Return effective engine options, ensuring Rule is set first when rule != freestyle."""
    eff_rule = normalize_rule(rule)
    validate_options_for_rule(opts, eff_rule, "engine options")
    if eff_rule == "freestyle":
        return dict(opts)
    out: dict[str, str | int] = {"Rule": eff_rule}
    for key, value in opts.items():
        if str(key).strip().lower() != "rule":
            out[key] = value
    return out


# ---------------------------------------------------------------------------
# Stockfish Fishtest-grade Pentanomial SPRT & Elo Statistics
# ---------------------------------------------------------------------------


def logistic_score(elo: float) -> float:
    return 1.0 / (1.0 + math.pow(10.0, -elo / 400.0))


def score_to_elo(score: float) -> float:
    s = min(max(score, 1e-6), 1.0 - 1e-6)
    return -400.0 * math.log10(1.0 / s - 1.0)


def _pentanomial_max_ll(counts: list[int], target_mu: float) -> float:
    """Constrained MLE log-likelihood max_{q: sum q=1, sum q*x=target_mu} sum n_i log q_i.

    Matches Fishtest's exact Pentanomial GLRT formulation.
    """
    xs = (0.0, 0.25, 0.5, 0.75, 1.0)
    # Regularize lightly (0.5 pseudocount total spread across bins) so degenerate early pairs stay finite.
    reg = [c + 0.1 for c in counts]
    total = sum(reg)
    # Find Lagrange multiplier lam in (lam_min, lam_max) such that sum reg_i*(x_i - mu) / (total + lam*(x_i - mu)) = 0
    # Valid domain requires total + lam * (x_i - mu) > 0 for all i.
    eps = 1e-12
    lam_lo = -1e18
    lam_hi = 1e18
    for x in xs:
        d = x - target_mu
        if d > 0:
            lam_lo = max(lam_lo, -total / d + eps)
        elif d < 0:
            lam_hi = min(lam_hi, -total / d - eps)

    def f(lam: float) -> float:
        return sum(n * (x - target_mu) / (total + lam * (x - target_mu)) for n, x in zip(reg, xs))

    # f(lam) is strictly decreasing in (lam_lo, lam_hi)
    lo, hi = lam_lo, lam_hi
    for _ in range(100):
        mid = 0.5 * (lo + hi)
        if f(mid) > 0:
            lo = mid
        else:
            hi = mid
    lam = 0.5 * (lo + hi)
    ll = 0.0
    for n, x in zip(reg, xs):
        q = n / (total + lam * (x - target_mu))
        ll += n * math.log(max(q, 1e-300))
    return ll


@dataclasses.dataclass
class SprtStats:
    pairs: int
    games: int
    wins: int
    draws: int
    losses: int
    pentanomial: list[int]  # [LL, LD, WL+DD, WD, WW]
    score: float
    elo: float
    elo_err95: float
    nelo: float
    los: float
    llr: float
    lower_bound: float
    upper_bound: float
    status: str  # "running" | "H1_ACCEPTED" | "H0_REJECTED" | "INCONCLUSIVE"


def compute_pentanomial_sprt(
    pentanomial: list[int],
    wins: int,
    draws: int,
    losses: int,
    elo0: float,
    elo1: float,
    alpha: float = 0.05,
    beta: float = 0.05,
) -> SprtStats:
    pairs = sum(pentanomial)
    games = wins + draws + losses
    lower = math.log(beta / (1.0 - alpha))
    upper = math.log((1.0 - beta) / alpha)

    if pairs == 0:
        return SprtStats(0, 0, 0, 0, 0, list(pentanomial), 0.5, 0.0, 0.0, 0.0, 0.5, 0.0, lower, upper, "running")

    xs = (0.0, 0.25, 0.5, 0.75, 1.0)
    mu = sum(c * x for c, x in zip(pentanomial, xs)) / pairs
    var = sum(c * (x - mu) ** 2 for c, x in zip(pentanomial, xs)) / max(pairs, 1)
    # Use a conservative floor only when sample variance is strictly zero (e.g. all pairs WL)
    # so early 95% CI is never misleadingly reported as ±0.04 Elo.
    eff_var = var if var > 1e-9 else 0.0625 / max(pairs, 1)
    se = math.sqrt(eff_var / pairs)

    elo = score_to_elo(mu)
    elo_lo = score_to_elo(mu - 1.95996398454 * se)
    elo_hi = score_to_elo(mu + 1.95996398454 * se)
    elo_err95 = 0.5 * (elo_hi - elo_lo)

    # Normalized Elo (Fishtest nElo: 800/ln(10) * (mu - 0.5) / sqrt(2 * var))
    nelo = (800.0 / math.log(10.0)) * (mu - 0.5) / math.sqrt(max(2.0 * eff_var, 1e-9))

    # Likelihood of Superiority (LOS)
    z = (mu - 0.5) / max(se, 1e-12)
    los = 0.5 * (1.0 + math.erf(z / math.sqrt(2.0)))

    mu0 = logistic_score(elo0)
    mu1 = logistic_score(elo1)
    llr = _pentanomial_max_ll(pentanomial, mu1) - _pentanomial_max_ll(pentanomial, mu0)

    status = "running"
    if llr >= upper:
        status = "H1_ACCEPTED"
    elif llr <= lower:
        status = "H0_REJECTED"

    return SprtStats(
        pairs=pairs,
        games=games,
        wins=wins,
        draws=draws,
        losses=losses,
        pentanomial=list(pentanomial),
        score=mu,
        elo=elo,
        elo_err95=elo_err95,
        nelo=nelo,
        los=los,
        llr=llr,
        lower_bound=lower,
        upper_bound=upper,
        status=status,
    )


# ---------------------------------------------------------------------------
# Built-in bench & paired A/B speed benchmark
# ---------------------------------------------------------------------------


_DUAL_NNUE_BENCH_CACHE: dict[tuple[str, int, int], bool] = {}


def ensure_binary_supports_dual_nnue_bench(binary: Path) -> None:
    """Fail fast if a binary lacks `--nnue-black`/`--nnue-white` bench CLI support.

    Legacy pre-PR#118 binaries parsed unrecognized flags as positional `nnuePath` arguments,
    silently loading only the white weight for both sides instead of the requested pair.
    Probing with `--nnue-black <internal>` alone exits non-zero with the explicit pair
    diagnostic on PR#118+ binaries, while legacy binaries silently accept it or fail differently.
    """
    resolved = Path(binary).resolve()
    st = resolved.stat() if resolved.is_file() else None
    cache_key = (str(resolved), st.st_mtime_ns if st else -1, st.st_size if st else -1)
    if st is not None and _DUAL_NNUE_BENCH_CACHE.get(cache_key) is True:
        return
    probe = subprocess.run(
        [str(binary), "bench", "--depth", "1", "--nnue-black", "<internal>"],
        capture_output=True,
        text=True,
    )
    combined = (probe.stderr or "") + "\n" + (probe.stdout or "")
    if probe.returncode == 0 or "both --nnue-black and --nnue-white must be specified together" not in combined:
        raise RuntimeError(
            f"Bench binary {binary} does not support dual-weight --nnue-black/--nnue-white CLI "
            f"(probe rc={probe.returncode}); upgrade engine binary before running dual-weight bench/NPS calibration"
        )
    if st is not None:
        _DUAL_NNUE_BENCH_CACHE[cache_key] = True


def run_builtin_bench_once(
    binary: Path,
    depth: int | None = None,
    nodes: int | None = None,
    nnue: Path | None = None,
    cpu: int | None = None,
    rule: str = DEFAULT_RULE,
    *,
    nnue_black: Path | None = None,
    nnue_white: Path | None = None,
) -> dict[str, Any]:
    eff_rule = normalize_rule(rule, context="bench rule")
    flags = nnue_cli_flags(nnue, nnue_black, nnue_white)
    if nnue_black is not None or nnue_white is not None:
        ensure_binary_supports_dual_nnue_bench(binary)
    cmd: list[str] = []
    if cpu is not None and hasattr(os, "sched_getaffinity") and cpu not in os.sched_getaffinity(0):
        raise ValueError(f"bench CPU {cpu} is outside the process affinity")
    if cpu is not None and platform.system() == "Linux" and shutil.which("taskset"):
        cmd.extend(["taskset", "-c", str(cpu)])
    cmd.extend([str(binary), "bench"])
    if nodes is not None:
        cmd.extend(["--nodes", str(nodes)])
    elif depth is not None:
        cmd.extend(["--depth", str(depth)])
    if eff_rule != "freestyle":
        cmd.extend(["--rule", eff_rule])
    cmd.extend(flags)

    proc = subprocess.run(cmd, capture_output=True, text=True, check=True)
    text = proc.stderr + "\n" + proc.stdout

    def grab(pattern: str) -> str:
        m = re.search(pattern, text)
        if not m:
            raise RuntimeError(f"Could not parse '{pattern}' from bench output:\n{text}")
        return m.group(1).strip()

    rule_match = re.search(r"Rule\s*:\s*(\S+)", text)
    if eff_rule != "freestyle":
        if not rule_match or rule_match.group(1).strip().lower() != eff_rule:
            raise RuntimeError(
                f"Bench binary {binary} did not confirm requested rule '{eff_rule}':\n{text}"
            )
    elif rule_match and rule_match.group(1).strip().lower() != "freestyle":
        raise RuntimeError(
            f"Bench binary {binary} reported unexpected rule '{rule_match.group(1)}':\n{text}"
        )

    return {
        "rule": eff_rule,
        "nnue_info": grab(r"NNUE enabled\s*:\s*(.+)"),
        "time_ms": int(grab(r"Total time \(ms\)\s*:\s*(\d+)")),
        "nodes": int(grab(r"Nodes searched\s*:\s*(\d+)")),
        "nps": int(grab(r"Nodes/second\s*:\s*(\d+)")),
        "signature": grab(r"Bench signature\s*:\s*(0x[0-9a-fA-F]+)"),
    }


def measure_concurrent_nps(
    binary: Path,
    nnue: Path | None,
    concurrency: int,
    depth: int = NPS_PROBE_DEPTH,
    rule: str = DEFAULT_RULE,
    *,
    nnue_black: Path | None = None,
    nnue_white: Path | None = None,
) -> dict[str, Any]:
    """Single-thread NPS of `binary` while `concurrency` copies run at once (fishtest-style probe)."""
    eff_rule = normalize_rule(rule, context="NPS probe rule")
    if nnue_black is not None or nnue_white is not None:
        ensure_binary_supports_dual_nnue_bench(binary)
    concurrency = max(1, concurrency)
    with concurrent.futures.ThreadPoolExecutor(max_workers=concurrency) as pool:
        runs = list(
            pool.map(
                lambda _: run_builtin_bench_once(
                    binary,
                    depth=depth,
                    nnue=nnue,
                    rule=eff_rule,
                    nnue_black=nnue_black,
                    nnue_white=nnue_white,
                ),
                range(concurrency),
            )
        )
    if len({(r["signature"], r["nodes"]) for r in runs}) != 1 or any(r["nps"] <= 0 for r in runs):
        raise ValueError("speed probe produced inconsistent search signatures or invalid NPS")
    samples = sorted(r["nps"] for r in runs)
    return {
        "rule": eff_rule,
        "median_nps": int(statistics.median(samples)),
        "min_nps": samples[0],
        "max_nps": samples[-1],
        "concurrency": concurrency,
        "depth": depth,
        "signature": runs[0]["signature"],
    }


MAX_NODESTIME = 10_000


def parse_nodestime(raw: Any, *, use_nnue: bool = True, context: str = "--nodestime") -> int:
    """Parse Stockfish-style nodestime (nodes per virtual ms): 0 (disabled), 1..10000, or 'auto'."""
    if raw is None:
        return 0
    if isinstance(raw, bool):
        raise ValueError(f"{context} must be an integer in [0, {MAX_NODESTIME}] or 'auto', got {raw!r}")
    if isinstance(raw, int):
        val = raw
    elif isinstance(raw, str):
        text = raw.strip().lower()
        if text in ("", "0", "off", "false", "none"):
            return 0
        if text == "auto":
            ref = REFERENCE_NPS["nnue" if use_nnue else "classical"]
            return max(1, min(MAX_NODESTIME, int(ref) // 1000))
        if not re.fullmatch(r"\d+", text):
            raise ValueError(f"{context} must be an integer in [0, {MAX_NODESTIME}] or 'auto', got {raw!r}")
        val = int(text)
    else:
        raise ValueError(f"{context} must be an integer in [0, {MAX_NODESTIME}] or 'auto', got {raw!r}")
    if not 0 <= val <= MAX_NODESTIME:
        raise ValueError(f"{context} must be in [0, {MAX_NODESTIME}], got {val}")
    return val


def reject_nodestime_in_opts(opts: dict[str, Any] | None, context: str) -> None:
    """Reject raw nodestime in per-engine UCI option maps so both sides always share --nodestime."""
    for raw_key in opts or {}:
        if str(raw_key).strip().lower() == "nodestime":
            raise ValueError(f"{context}: set nodestime via --nodestime instead of raw UCI options")


def supports_game_clock(binary: Path, options: dict[str, str | int]) -> bool:
    """Only the legacy parser's explicit rejection of btime proves lack of clock support."""
    with closing(UciEngine(binary, timeout=30.0)) as eng:
        eng.configure(options)
        eng.send("position startpos moves 7,7")
        eng.send("go btime 2000 wtime 2000 binc 0 winc 0")
        try:
            eng.wait("bestmove ")
        except RuntimeError as exc:
            if str(exc) == "engine protocol error: info string unsupported go argument 'btime'":
                return False
            raise
    return True


def probe_clock_support(binary: Path, options: dict[str, str | int]) -> None:
    if not supports_game_clock(binary, options):
        raise SystemExit(f"{binary} rejects btime; use simplify --mode movetime for the legacy baseline")


def supports_nodestime(binary: Path, options: dict[str, str | int], nodestime: int = 450) -> bool:
    """Check that the engine advertises and accepts UCI option `nodestime`."""
    if not (isinstance(nodestime, int) and not isinstance(nodestime, bool) and 1 <= nodestime <= MAX_NODESTIME):
        raise ValueError(f"nodestime must be in [1, {MAX_NODESTIME}], got {nodestime!r}")
    with closing(UciEngine(binary, timeout=30.0)) as eng:
        eng.send("uci")
        uci_lines = eng.wait("uciok")
        if not any(ln.startswith("option name nodestime ") for ln in uci_lines):
            return False
        probe_opts = {k: v for k, v in (options or {}).items() if str(k).strip().lower() != "nodestime"}
        probe_opts["nodestime"] = nodestime
        try:
            eng.configure(probe_opts)
        except RuntimeError:
            return False
    return True


def probe_nodestime_support(binary: Path, options: dict[str, str | int], nodestime: int) -> None:
    if not supports_nodestime(binary, options, nodestime):
        raise SystemExit(
            f"{binary} does not support UCI option 'nodestime={nodestime}'; rebuild from a revision with nodestime support"
        )


def budget_label(report: dict[str, Any]) -> str:
    mode = report.get("mode")
    if mode == "clock":
        nt = int(report.get("nodestime") or 0)
        if nt > 0:
            return f"clock {report['tc']} (nodestime={nt} nodes/ms, {nt * 1000:,} virtual NPS)"
        base_ms, inc_ms = report["tc_ms"]
        scaled = f"{base_ms / 1000:.3g}+{inc_ms / 1000:.3g}s"
        return f"clock {report['tc']} (scaled x{report.get('tc_scale', 1.0):.3f} -> {scaled})"
    if mode == "nodes":
        return f"nodes={report['nodes']}"
    return f"movetime={report['movetime']}ms"


def cmd_bench(args: argparse.Namespace) -> int:
    binary = Path(args.engine).resolve()
    rule = normalize_rule(getattr(args, "rule", DEFAULT_RULE), context="--rule")
    nnue, nnue_black, nnue_white = resolve_nnue_args(
        rule,
        nnue=getattr(args, "nnue", None),
        nnue_black=getattr(args, "nnue_black", None),
        nnue_white=getattr(args, "nnue_white", None),
        auto_default=False,
    )
    result = run_builtin_bench_once(
        binary,
        depth=args.depth,
        nodes=args.nodes,
        nnue=nnue,
        cpu=args.cpu,
        rule=rule,
        nnue_black=nnue_black,
        nnue_white=nnue_white,
    )
    result["engine"] = str(binary)
    result["engine_sha256"] = sha256_file(binary)
    result["nnue"] = str(nnue) if nnue else None
    if nnue_black and nnue_white:
        result["nnue_black"] = str(nnue_black)
        result["nnue_white"] = str(nnue_white)
    result["git_rev"] = git_rev_short()
    print(json.dumps(result, indent=2))
    return 0


def bridge_hash(binary: Path) -> str | None:
    for name in ("libmomoku_rapfi.so", "libmomoku_rapfi.dylib", "momoku_rapfi.dll", "libmomoku_rapfi.dll"):
        path = binary.parent / name
        if path.is_file():
            return sha256_file(path)
    return None


def summarize_bench_pairs(samples: list[dict[str, Any]]) -> dict[str, Any]:
    if not isinstance(samples, list) or not samples:
        raise ValueError("insufficient evidence: missing paired samples")
    deltas = []
    signatures = set()
    for i, sample in enumerate(samples):
        order = ["base", "cand"] if i % 2 == 0 else ["cand", "base"]
        if list(sample["order"]) != order:
            raise ValueError(f"incorrect order in paired round {i + 1}")
        for tag in order:
            row = sample[tag]
            if (type(row["nps"]) is not int or row["nps"] <= 0 or type(row["nodes"]) is not int
                    or row["nodes"] <= 0 or not isinstance(row["signature"], str) or not row["signature"]):
                raise ValueError(f"invalid {tag} sample in round {i + 1}")
            signatures.add((row["nodes"], row["signature"]))
        base = sample["base"]["nps"]
        deltas.append((sample["cand"]["nps"] - base) * 100 / base)
    summary = {
        "rounds": len(samples),
        "non_functional_identical": len(signatures) == 1,
        "median_delta_pct": statistics.median(deltas),
        "mean_delta_pct": statistics.mean(deltas),
        "min_delta_pct": min(deltas),
        "max_delta_pct": max(deltas),
        "stdev_delta_pct": statistics.stdev(deltas) if len(deltas) > 1 else 0.0,
    }
    for tag in ("base", "cand"):
        summary[f"{tag}_nodes"] = samples[-1][tag]["nodes"]
        summary[f"{tag}_signature"] = samples[-1][tag]["signature"]
        summary[f"{tag}_median_nps"] = int(statistics.median(pair[tag]["nps"] for pair in samples))
    return summary


def cmd_bench_ab(args: argparse.Namespace) -> int:
    base = Path(args.base).resolve()
    cand = Path(args.cand).resolve()
    rule = normalize_rule(getattr(args, "rule", DEFAULT_RULE), context="--rule")
    nnue, nnue_black, nnue_white = resolve_nnue_args(
        rule,
        nnue=getattr(args, "nnue", None),
        nnue_black=getattr(args, "nnue_black", None),
        nnue_white=getattr(args, "nnue_white", None),
        auto_default=False,
    )

    if args.rounds < 1:
        raise ValueError("bench-ab requires at least one paired round")

    # Warmup
    run_builtin_bench_once(
        base, depth=args.depth, nodes=args.nodes, nnue=nnue, cpu=args.cpu, rule=rule,
        nnue_black=nnue_black, nnue_white=nnue_white,
    )
    run_builtin_bench_once(
        cand, depth=args.depth, nodes=args.nodes, nnue=nnue, cpu=args.cpu, rule=rule,
        nnue_black=nnue_black, nnue_white=nnue_white,
    )

    samples = []
    for r in range(args.rounds):
        order = ("base", "cand") if r % 2 == 0 else ("cand", "base")
        res: dict[str, dict[str, Any]] = {}
        for tag in order:
            b = base if tag == "base" else cand
            res[tag] = run_builtin_bench_once(
                b, depth=args.depth, nodes=args.nodes, nnue=nnue, cpu=args.cpu, rule=rule,
                nnue_black=nnue_black, nnue_white=nnue_white,
            )

        b_nps = res["base"]["nps"]
        c_nps = res["cand"]["nps"]
        delta_pct = (c_nps - b_nps) * 100.0 / max(1, b_nps)
        samples.append({"order": order, "base": res["base"], "cand": res["cand"]})
        print(
            f"round {r + 1}/{args.rounds}: base={b_nps:,} nps  cand={c_nps:,} nps  delta={delta_pct:+.2f}%",
            flush=True,
        )

    report: dict[str, Any] = {
        "schema": "momoku-bench-ab-v1",
        "rule": rule,
        "base": str(base),
        "cand": str(cand),
        "base_sha256": sha256_file(base),
        "cand_sha256": sha256_file(cand),
        "nnue": str(nnue) if nnue else None,
        "depth": args.depth,
        "nodes": args.nodes,
        "samples": samples,
        "base_bridge_sha256": bridge_hash(base),
        "cand_bridge_sha256": bridge_hash(cand),
        "nnue_sha256": sha256_file(nnue) if nnue else None,
        **summarize_bench_pairs(samples),
    }
    if nnue_black and nnue_white:
        report["nnue_black"] = str(nnue_black)
        report["nnue_white"] = str(nnue_white)
        report["nnue_black_sha256"] = sha256_file(nnue_black)
        report["nnue_white_sha256"] = sha256_file(nnue_white)
    if args.output:
        out_path = Path(args.output)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    print("\n=== Paired A/B Bench Summary ===")
    eval_label = (
        f"NNUE ({nnue_black.name} / {nnue_white.name})"
        if (nnue_black and nnue_white)
        else (f"NNUE ({nnue.name})" if nnue else "classical")
    )
    print(f"Rule: {rule} | Eval mode: {eval_label}")
    for tag in ("base", "cand"):
        print(f"{tag}: {report[f'{tag}_median_nps']:,} nps, nodes={report[f'{tag}_nodes']}, sig={report[f'{tag}_signature']}")
    print(f"Paired median: {report['median_delta_pct']:+.2f}% (range [{report['min_delta_pct']:+.2f}%, {report['max_delta_pct']:+.2f}%])")
    print(f"Identical bench: {report['non_functional_identical']}")
    return 0


# ---------------------------------------------------------------------------
# Protocol smoke test & full verification
# ---------------------------------------------------------------------------


def run_protocol_smoke(
    binary: Path,
    nnue: Path | None = None,
    rule: str = DEFAULT_RULE,
    *,
    nnue_black: Path | None = None,
    nnue_white: Path | None = None,
) -> None:
    eff_rule = normalize_rule(rule, context="protocol smoke rule")
    eng = UciEngine(binary, timeout=30.0)
    try:
        eng.send("uci")
        uci_lines = eng.wait("uciok", allow_info_string=True)
        assert any(l.startswith("id name momoku") for l in uci_lines), "missing id name"
        assert any("option name NNUEFile" in l for l in uci_lines), "missing NNUEFile option"

        eng.send("setoption name Threads value 1")
        eng.send("setoption name Hash value 16")
        if eff_rule != "freestyle":
            eng.send(f"setoption name Rule value {eff_rule}")
        for opt_k, opt_v in nnue_uci_options(nnue, nnue_black, nnue_white).items():
            eng.send(f"setoption name {opt_k} value {opt_v}")
        eng.send("isready")
        eng.wait("readyok")

        eng.send("tuneparams")
        tp_line = eng._lines.get(timeout=5.0)[0]
        assert tp_line is not None
        params = json.loads(tp_line)
        assert isinstance(params, list) and len(params) >= 20, "unexpected tuneparams payload"

        # Invalid option must report info string and keep engine alive
        eng.send("setoption name DefinitelyUnknownOption value 42")
        err_line = eng._lines.get(timeout=5.0)[0]
        assert err_line and err_line.startswith("info string "), f"expected info string error, got {err_line}"

        # Test go nodes, go depth, go movetime
        eng.send("ucinewgame")
        eng.send("position startpos moves 7,7 8,8 6,7")
        eng.send("go nodes 500")
        lines = eng.wait("bestmove ")
        assert lines[-1].startswith("bestmove ") and lines[-1] != "bestmove none"

        eng.send("position startpos moves 7,7 8,8 6,7")
        eng.send("go depth 4")
        lines = eng.wait("bestmove ")
        assert lines[-1].startswith("bestmove ") and lines[-1] != "bestmove none"

        eng.send("position startpos moves 7,7 8,8 6,7")
        eng.send("go movetime 100")
        lines = eng.wait("bestmove ")
        assert lines[-1].startswith("bestmove ") and lines[-1] != "bestmove none"

    finally:
        eng.close()


def default_preset(has_nnue: bool) -> str:
    if platform.system() == "Windows":
        return "nnue-avx2" if has_nnue else "release"
    if platform.machine().lower() in {"aarch64", "arm64"}:
        return "linux-nnue-neon" if has_nnue else "linux-native"
    return "linux-nnue-avx2" if has_nnue else "linux-release"


def _resolve_ctest_freestyle_weight(
    rule: str,
    nnue: Path | None,
    *,
    nnue_black: Path | None = None,
    nnue_white: Path | None = None,
) -> Path | None:
    """CTest's momoku.nnue.search fixture requires a Freestyle weight; keep it separate from Standard/Renju weights."""
    if rule == "freestyle":
        if nnue is not None:
            return nnue
        if nnue_black is not None and nnue_white is not None:
            try:
                default_fs = find_default_nnue("freestyle")
            except FileNotFoundError:
                default_fs = None
            return default_fs or nnue_black
        return None
    try:
        return find_default_nnue("freestyle")
    except FileNotFoundError:
        return None


def cmd_verify(args: argparse.Namespace) -> int:
    worktree = Path(args.worktree).resolve() if args.worktree else REPO_ROOT
    rule = normalize_rule(getattr(args, "rule", DEFAULT_RULE), context="--rule")
    nnue, nnue_black, nnue_white = resolve_nnue_args(
        rule,
        nnue=getattr(args, "nnue", None),
        nnue_black=getattr(args, "nnue_black", None),
        nnue_white=getattr(args, "nnue_white", None),
        auto_default=True,
    )
    has_weights = (nnue is not None and nnue.is_file()) or (
        nnue_black is not None and nnue_white is not None and nnue_black.is_file() and nnue_white.is_file()
    )
    preset = args.preset or default_preset(has_weights)

    explicit_nnue = bool(
        getattr(args, "nnue", None) or getattr(args, "nnue_black", None) or getattr(args, "nnue_white", None)
    )
    if ("nnue" in preset or explicit_nnue) and not has_weights:
        env_hint = {
            "freestyle": "--nnue PATH or MOMOKU_NNUE_WEIGHT",
            "standard": "--nnue PATH or MOMOKU_NNUE_STANDARD_WEIGHT",
            "renju": "--nnue-black B --nnue-white W or MOMOKU_NNUE_RENJU_BLACK_WEIGHT + MOMOKU_NNUE_RENJU_WHITE_WEIGHT",
        }[rule]
        print(f"Preset {preset} ({rule}) requires local NNUE weight file(s). Set {env_hint}.", file=sys.stderr)
        return 1

    ctest_nnue = _resolve_ctest_freestyle_weight(rule, nnue, nnue_black=nnue_black, nnue_white=nnue_white)
    cmake = find_cmake()
    ctest = find_ctest(cmake)
    summary: dict[str, Any] = {
        "schema": "momoku-verify-v1",
        "rule": rule,
        "preset": preset,
        "nnue": None,
        "ctest_nnue_fixture": str(ctest_nnue) if ctest_nnue else None,
        "checks": {},
    }

    # 1. Optional clang-format check
    if not args.skip_format and shutil.which("clang-format"):
        src_files = [
            str(p)
            for p in sorted(
                list((worktree / "src").glob("*.cpp"))
                + list((worktree / "src").glob("*.h"))
                + list((worktree / "tests").glob("*.cpp"))
                + list((worktree / "bench").glob("*.cpp"))
            )
        ]
        cf = subprocess.run(["clang-format", "--dry-run", "--Werror"] + src_files, capture_output=True, text=True)
        summary["checks"]["clang_format"] = "PASS" if cf.returncode == 0 else "FAIL"
        if cf.returncode != 0:
            print("clang-format check FAILED:\n" + cf.stderr, file=sys.stderr)
            if args.strict_format:
                return 1
    else:
        summary["checks"]["clang_format"] = "SKIPPED"

    # 2. Configure & build target preset
    print(f"[verify:{rule}] Configuring & building preset '{preset}'...", flush=True)
    cfg_cmd = [cmake, "--preset", preset, "-C", str(VERIFY_CMAKE_INIT)]
    if ctest_nnue is not None:
        cfg_cmd.append(f"-DMOMOKU_NNUE_TEST_WEIGHT={ctest_nnue}")
    else:
        cfg_cmd.append("-DMOMOKU_NNUE_TEST_WEIGHT=")
    if "nnue" in preset:
        rapfi_root = REPO_ROOT.parent / "third_party" / "rapfi" / "Rapfi"
        if not (worktree / "src" / "nnue" / "network.h").exists() and rapfi_root.is_dir():
            cfg_cmd.append(f"-DRAPFI_ROOT={rapfi_root}")
    subprocess.run(cfg_cmd, cwd=worktree, check=True)
    build_preset = f"{preset}-build"
    subprocess.run([cmake, "--build", "--preset", build_preset, "-j", str(args.jobs)], cwd=worktree, check=True)
    summary["checks"]["build"] = "PASS"

    configuration = build_configuration(worktree, preset)
    run_build_tests(ctest, worktree, preset, configuration)
    summary["checks"]["ctest"] = "PASS"
    summary["checks"]["ctest_nnue_search"] = "PASS" if ctest_nnue is not None else "SKIPPED"
    engine_bin = built_engine_path(worktree, preset, configuration)
    summary.update(
        build_record(
            worktree, preset, engine_bin, nnue, rule=rule, nnue_black=nnue_black, nnue_white=nnue_white
        )
    )
    weight = verification_weight(summary, nnue)
    weight_b = verification_weight(summary, nnue_black)
    weight_w = verification_weight(summary, nnue_white)
    summary["nnue"] = str(weight) if weight else None
    if weight_b and weight_w:
        summary["nnue_black"] = str(weight_b)
        summary["nnue_white"] = str(weight_w)

    print(f"[verify:{rule}] Protocol smoke test on {engine_bin.name}...", flush=True)
    run_protocol_smoke(engine_bin, weight, rule=rule, nnue_black=weight_b, nnue_white=weight_w)
    summary["checks"]["protocol_smoke"] = "PASS"

    print(f"[verify:{rule}] Running Stockfish-style deterministic bench (depth={args.bench_depth})...", flush=True)
    bench_classical = run_builtin_bench_once(engine_bin, depth=args.bench_depth, nnue=None, rule=rule)
    verify_bench_identity(summary, bench_classical, enabled=False)
    summary["bench_classical"] = bench_classical
    if weight is not None or (weight_b is not None and weight_w is not None):
        bench_nnue = run_builtin_bench_once(
            engine_bin, depth=args.bench_depth, nnue=weight, rule=rule,
            nnue_black=weight_b, nnue_white=weight_w,
        )
        verify_bench_identity(summary, bench_nnue, enabled=True)
        summary["bench_nnue"] = bench_nnue
    summary["checks"]["engine_isa"] = "PASS"

    # 5. Optional ASan + UBSan check on Linux
    if args.asan and platform.system() == "Linux":
        print(f"[verify:{rule}] Running ASan + UBSan suite (linux-asan)...", flush=True)
        asan_cfg = [cmake, "--preset", "linux-asan"]
        if ctest_nnue is not None:
            asan_cfg.append(f"-DMOMOKU_NNUE_TEST_WEIGHT={ctest_nnue}")
        else:
            asan_cfg.append("-DMOMOKU_NNUE_TEST_WEIGHT=")
        subprocess.run(asan_cfg, cwd=worktree, check=True)
        subprocess.run([cmake, "--build", "--preset", "linux-asan-build", "-j", str(args.jobs)], cwd=worktree, check=True)
        subprocess.run(
            [ctest, "--test-dir", str(worktree / "build" / "cmake" / "linux-asan"), "--output-on-failure"],
            cwd=worktree,
            check=True,
        )
        summary["checks"]["asan_ubsan"] = "PASS"
    else:
        summary["checks"]["asan_ubsan"] = "SKIPPED"

    if args.output:
        out_path = Path(args.output)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")

    print("\n=== Verify Summary ===")
    print(json.dumps(summary, indent=2))
    return 0


# ---------------------------------------------------------------------------
# Parallel Color-Swapped Pentanomial SPRT Match Runner
# ---------------------------------------------------------------------------


MATE_SCORE_THRESHOLD = 30000  # |cp| at or above this is a proven win/loss (VALUE_MATE - ply)
MOVETIME_SOFT_LIMIT_S = 2.0  # movetime overrun guard: max(2 s, 3 x movetime)
LEGACY_DEFAULT_DRAW_ADJUDICATION: dict[str, int] = {
    "min_ply": 100,     # earliest total ply where score-based draw adjudication may trigger
    "consec_plies": 8,  # consecutive exact-bound engine plies with |score| <= max_cp
    "max_cp": 20,       # maximum absolute centipawn score for score-based draw adjudication
    "max_ply": 140,     # soft ply cap to avoid playing out dead 225-stone draws
}
DEFAULT_DRAW_ADJUDICATION: dict[str, int] = {
    **LEGACY_DEFAULT_DRAW_ADJUDICATION,
    "grace_cp": 300,       # defer ply-cap draw when confirmed |score| >= grace_cp
    "grace_max_ply": 180,  # hard ply ceiling for non-mate grace deferral (proven mate defers to 225)
}
DRAW_ADJUDICATION_ENDS = ("draw_adjudicated_score", "draw_adjudicated_ply")
DEFAULT_WIN_ADJUDICATION: dict[str, int] = {
    "min_ply": 20,          # earliest total ply where score-based win adjudication may trigger
    "consec_plies": 6,      # consecutive confirmed plies agreeing on the same winner (3 full move pairs)
    "min_cp": 1000,         # minimum confirmed |score| in cp (~99.3% Mix9SVQ winrate)
    "mate_consec_plies": 2, # consecutive plies confirming proven mate (|cp| >= 30000); 0 disables mate shortcut
}
WIN_ADJUDICATION_ENDS = ("win_adjudicated_score", "win_adjudicated_mate")


def normalize_draw_adjudication(raw: dict[str, Any] | None) -> dict[str, int] | None:
    if raw is None:
        return None
    if not isinstance(raw, dict):
        raise ValueError("draw_adjudication must be a dict or None")
    unknown = sorted(set(raw) - set(DEFAULT_DRAW_ADJUDICATION))
    if unknown:
        raise ValueError(f"unknown draw_adjudication keys: {unknown}")
    cfg: dict[str, int] = {}
    for name in LEGACY_DEFAULT_DRAW_ADJUDICATION:
        value = raw.get(name)
        if type(value) is not int:
            raise ValueError(f"draw_adjudication.{name} must be an integer")
        cfg[name] = value
    if cfg["min_ply"] < 1 or cfg["consec_plies"] < 1 or cfg["max_cp"] < 0:
        raise ValueError(f"invalid draw adjudication parameters: {cfg}")
    if cfg["max_ply"] < cfg["min_ply"] or cfg["max_ply"] > 225:
        raise ValueError(f"draw max_ply must satisfy min_ply <= max_ply <= 225: {cfg}")
    if "grace_cp" in raw or "grace_max_ply" in raw:
        for name in ("grace_cp", "grace_max_ply"):
            value = raw.get(name)
            if type(value) is not int:
                raise ValueError(f"draw_adjudication.{name} must be an integer")
            cfg[name] = value
        if cfg["grace_cp"] < 0:
            raise ValueError(f"draw grace_cp must be >= 0: {cfg}")
        if cfg["grace_max_ply"] < cfg["max_ply"] or cfg["grace_max_ply"] > 225:
            raise ValueError(f"draw grace_max_ply must satisfy max_ply <= grace_max_ply <= 225: {cfg}")
    return cfg


def resolve_draw_adjudication(args: argparse.Namespace) -> dict[str, int] | None:
    if getattr(args, "no_draw_adjudication", False):
        return None
    max_ply = getattr(args, "draw_max_ply", DEFAULT_DRAW_ADJUDICATION["max_ply"])
    raw_grace_max = getattr(args, "draw_grace_max_ply", None)
    grace_max_ply = (
        min(225, max(DEFAULT_DRAW_ADJUDICATION["grace_max_ply"], max_ply + 40))
        if raw_grace_max is None
        else raw_grace_max
    )
    return normalize_draw_adjudication(
        {
            "min_ply": getattr(args, "draw_min_ply", DEFAULT_DRAW_ADJUDICATION["min_ply"]),
            "consec_plies": getattr(args, "draw_consec_plies", DEFAULT_DRAW_ADJUDICATION["consec_plies"]),
            "max_cp": getattr(args, "draw_max_cp", DEFAULT_DRAW_ADJUDICATION["max_cp"]),
            "max_ply": max_ply,
            "grace_cp": getattr(args, "draw_grace_cp", DEFAULT_DRAW_ADJUDICATION["grace_cp"]),
            "grace_max_ply": grace_max_ply,
        }
    )


def format_draw_adjudication(raw: dict[str, Any] | None) -> str:
    try:
        draw_adj = normalize_draw_adjudication(raw)
    except ValueError as exc:
        return f"invalid ({exc})"
    if draw_adj is None:
        return "disabled (play to 225 plies)"
    base = (
        f"ply >= {draw_adj['min_ply']} & {draw_adj['consec_plies']} consec plies "
        f"|score| <= {draw_adj['max_cp']} cp"
    )
    grace_max = draw_adj.get("grace_max_ply", draw_adj["max_ply"])
    grace_cp = draw_adj.get("grace_cp", 0)
    if "grace_max_ply" in draw_adj and grace_max > draw_adj["max_ply"]:
        if grace_cp > 0:
            return f"{base}, cap {draw_adj['max_ply']} plies (grace to {grace_max} if |cp| >= {grace_cp}, mate to 225)"
        return f"{base}, cap {draw_adj['max_ply']} plies (mate grace to 225)"
    return f"{base}, hard cap {draw_adj['max_ply']} plies"


def draw_decisive_tier(score: int | None, bound: str | None, grace_cp: int) -> int:
    """Classify a move's confirmed decisiveness for ply-cap deferral: 0=none, 1=high-eval, 2=proven-mate."""
    if score is None or type(score) is not int:
        return 0
    if bound is None:
        confirmed = abs(score)
    elif bound == "l" and score > 0:
        confirmed = score
    elif bound == "u" and score < 0:
        confirmed = -score
    else:
        confirmed = 0
    if confirmed >= MATE_SCORE_THRESHOLD:
        return 2
    if grace_cp > 0 and confirmed >= grace_cp:
        return 1
    return 0


def step_draw_adjudication(
    total_plies: int,
    score: int | None,
    bound: str | None,
    draw_run: int,
    draw_adj: dict[str, int] | None,
    prev_decisive: int = 0,
) -> tuple[int, int, str | None]:
    """Update consecutive draw-score streak & decisive tier; return (new_run, cur_decisive, end_reason_or_None)."""
    if draw_adj is None or total_plies >= 225:
        return 0, 0, None
    if score is not None and bound is None and abs(score) <= draw_adj["max_cp"]:
        draw_run += 1
    else:
        draw_run = 0
    grace_max_ply = draw_adj.get("grace_max_ply", draw_adj["max_ply"])
    grace_cp = draw_adj.get("grace_cp", 0)
    grace_enabled = "grace_max_ply" in draw_adj and grace_max_ply > draw_adj["max_ply"]
    cur_decisive = draw_decisive_tier(score, bound, grace_cp) if grace_enabled else 0
    if total_plies >= draw_adj["min_ply"] and draw_run >= draw_adj["consec_plies"]:
        return draw_run, cur_decisive, "draw_adjudicated_score"
    if total_plies >= draw_adj["max_ply"]:
        if not grace_enabled:
            return draw_run, cur_decisive, "draw_adjudicated_ply"
        active_tier = max(cur_decisive, prev_decisive)
        # Proven mate: always allow play to finish (up to board_full at 225).
        if active_tier >= 2:
            return draw_run, cur_decisive, None
        # Decisive non-mate advantage (>= grace_cp): defer up to grace_max_ply.
        if active_tier >= 1 and total_plies < grace_max_ply:
            return draw_run, cur_decisive, None
        return draw_run, cur_decisive, "draw_adjudicated_ply"
    return draw_run, cur_decisive, None


def normalize_win_adjudication(raw: dict[str, Any] | None) -> dict[str, int] | None:
    if raw is None:
        return None
    if not isinstance(raw, dict):
        raise ValueError("win_adjudication must be a dict or None")
    unknown = sorted(set(raw) - set(DEFAULT_WIN_ADJUDICATION))
    if unknown:
        raise ValueError(f"unknown win_adjudication keys: {unknown}")
    cfg: dict[str, int] = {}
    for name in DEFAULT_WIN_ADJUDICATION:
        value = raw.get(name)
        if type(value) is not int:
            raise ValueError(f"win_adjudication.{name} must be an integer")
        cfg[name] = value
    if not (1 <= cfg["min_ply"] <= 224) or cfg["consec_plies"] < 1:
        raise ValueError(f"invalid win adjudication parameters: {cfg}")
    if not (100 <= cfg["min_cp"] < MATE_SCORE_THRESHOLD) or cfg["mate_consec_plies"] < 0:
        raise ValueError(f"invalid win adjudication parameters: {cfg}")
    return cfg


def resolve_win_adjudication(args: argparse.Namespace) -> dict[str, int] | None:
    if getattr(args, "no_win_adjudication", False):
        return None
    return normalize_win_adjudication(
        {
            "min_ply": getattr(args, "win_min_ply", DEFAULT_WIN_ADJUDICATION["min_ply"]),
            "consec_plies": getattr(args, "win_consec_plies", DEFAULT_WIN_ADJUDICATION["consec_plies"]),
            "min_cp": getattr(args, "win_min_cp", DEFAULT_WIN_ADJUDICATION["min_cp"]),
            "mate_consec_plies": getattr(
                args, "win_mate_consec_plies", DEFAULT_WIN_ADJUDICATION["mate_consec_plies"]
            ),
        }
    )


def format_win_adjudication(raw: dict[str, Any] | None) -> str:
    try:
        win_adj = normalize_win_adjudication(raw)
    except ValueError as exc:
        return f"invalid ({exc})"
    if win_adj is None:
        return "disabled (play to five / full board)"
    base = (
        f"ply >= {win_adj['min_ply']} & {win_adj['consec_plies']} consec plies "
        f"|score| >= {win_adj['min_cp']} cp"
    )
    if win_adj["mate_consec_plies"] > 0:
        return f"{base}, or {win_adj['mate_consec_plies']} consec plies proven mate"
    return base


def step_win_adjudication(
    total_plies: int,
    mover_side: str,
    score: int | None,
    bound: str | None,
    win_side: str | None,
    win_score_run: int,
    win_mate_run: int,
    win_adj: dict[str, int] | None,
) -> tuple[str | None, int, int, str | None]:
    """Update two-sided decisive win/mate streak; return (win_side, score_run, mate_run, end_reason_or_None)."""
    if win_adj is None or total_plies >= 225:
        return None, 0, 0, None
    confirmed_side: str | None = None
    confirmed_cp = 0
    if score is not None and type(score) is int:
        if score > 0 and bound in (None, "l"):
            confirmed_side = mover_side
            confirmed_cp = score
        elif score < 0 and bound in (None, "u"):
            confirmed_side = "white" if mover_side == "black" else "black"
            confirmed_cp = -score
    is_mate = confirmed_side is not None and confirmed_cp >= MATE_SCORE_THRESHOLD
    is_score = confirmed_side is not None and (is_mate or confirmed_cp >= win_adj["min_cp"])
    if not is_score or confirmed_side is None:
        return None, 0, 0, None
    if confirmed_side == win_side:
        win_score_run += 1
        win_mate_run = (win_mate_run + 1) if is_mate else 0
    else:
        win_side = confirmed_side
        win_score_run = 1
        win_mate_run = 1 if is_mate else 0
    if win_adj["mate_consec_plies"] > 0 and win_mate_run >= win_adj["mate_consec_plies"]:
        return win_side, win_score_run, win_mate_run, "win_adjudicated_mate"
    if total_plies >= win_adj["min_ply"] and win_score_run >= win_adj["consec_plies"]:
        return win_side, win_score_run, win_mate_run, "win_adjudicated_score"
    return win_side, win_score_run, win_mate_run, None


def movetime_limit_s(movetime_ms: int) -> float:
    return max(MOVETIME_SOFT_LIMIT_S, 3.0 * movetime_ms / 1000.0)


def parse_search_info(lines: list[str]) -> dict[str, Any]:
    """Read the played move's final PV and the whole search's node count."""
    info: dict[str, Any] = {"depth": None, "seldepth": None, "score": None, "bound": None, "nodes": None, "pv": []}
    reply = lines[-1].split() if lines else []
    bestmove = reply[1] if len(reply) >= 2 and reply[0] == "bestmove" else None
    for ln in lines:
        if not ln.startswith("info ") or ln.startswith("info string "):
            continue
        ws = ln.split()
        if "nodes" in ws:
            try:
                info["nodes"] = int(ws[ws.index("nodes") + 1])
            except (IndexError, ValueError):
                pass
        if "pv" not in ws:
            continue
        pv_start = ws.index("pv")
        pv = ws[pv_start + 1 :]
        if not pv or (bestmove is not None and pv[0] != bestmove):
            continue
        info.update(depth=None, seldepth=None, score=None, bound=None, pv=pv)
        i = 1
        while i < pv_start:
            key = ws[i]
            if key in ("depth", "seldepth") and i + 1 < pv_start:
                try:
                    info[key] = int(ws[i + 1])
                except ValueError:
                    pass
                i += 2
            elif key == "score" and i + 2 < pv_start and ws[i + 1] in ("cp", "mate"):
                try:
                    value = int(ws[i + 2])
                except ValueError:
                    value = None
                if ws[i + 1] == "mate" and value is not None:
                    value = (32000 - abs(value)) * (1 if value > 0 else -1)
                info["score"] = value
                info["bound"] = None
                i += 3
            elif key in ("lowerbound", "upperbound"):
                info["bound"] = key[0]  # "l" | "u"
                i += 1
            else:
                i += 1
    return info


def play_single_game(
    opening_moves: list[tuple[int, int]],
    black_bin: Path,
    white_bin: Path,
    black_opts: dict[str, str | int],
    white_opts: dict[str, str | int],
    mode: str,
    nodes_budget: int,
    movetime_ms: int,
    watchdog_s: float,
    tc_ms: tuple[float, float] | None = None,
    draw_adj: dict[str, int] | None = None,
    rule: str = DEFAULT_RULE,
    win_adj: dict[str, int] | None = None,
    nodestime: int = 0,
) -> dict[str, Any]:
    """Plays one 15x15 Gomoku game (freestyle or standard) with strict legality, timeout, and node-budget checks.

    mode="clock" plays a sudden-death game clock (`tc_ms` = (base, increment) in ms) exactly like
    cutechess/fishtest: the harness owns both clocks, charges the full wall time of every `go`
    (including protocol latency), adds the increment after each move, and forfeits a side whose
    clock drops below zero. When `nodestime > 0`, both engines run Stockfish-style nodes-as-time
    (`setoption name nodestime value <N>`) and the harness deducts `nodes / nodestime` virtual ms
    instead of wall-clock time for deterministic, hardware-independent clock play.

    Every engine move is recorded with its search telemetry so the game can be replayed,
    audited (`verify-games`) and visualised (`report.html`) after the fact.
    """
    eff_rule = normalize_rule(rule, context="play_single_game rule")
    if isinstance(nodestime, bool) or not isinstance(nodestime, int) or not 0 <= nodestime <= MAX_NODESTIME:
        raise ValueError(f"nodestime must be an integer in [0, {MAX_NODESTIME}], got {nodestime!r}")
    if nodestime > 0 and mode != "clock":
        raise ValueError(f"nodestime={nodestime} requires mode='clock' (got mode={mode!r})")
    if draw_adj is not None and len(opening_moves) > draw_adj["max_ply"]:
        raise ValueError(f"opening exceeds draw cap of {draw_adj['max_ply']} plies")
    reject_nodestime_in_opts(black_opts, "black engine options")
    reject_nodestime_in_opts(white_opts, "white engine options")
    validate_options_for_rule(black_opts, eff_rule, "black engine options")
    validate_options_for_rule(white_opts, eff_rule, "white engine options")
    eff_black_opts = options_with_rule(black_opts, eff_rule)
    eff_white_opts = options_with_rule(white_opts, eff_rule)
    if nodestime > 0:
        eff_black_opts["nodestime"] = nodestime
        eff_white_opts["nodestime"] = nodestime
    moves = list(opening_moves)
    occupied: set[tuple[int, int]] = set()
    owner: dict[tuple[int, int], int] = {}
    for idx, pt in enumerate(moves):
        if not (0 <= pt[0] < 15 and 0 <= pt[1] < 15) or pt in occupied:
            raise ValueError(f"illegal move in opening at ply {idx + 1}: {pt}")
        col = idx % 2
        if eff_rule == "renju" and col == 0 and is_renju_forbidden(owner, pt[0], pt[1]):
            raise ValueError(f"Renju forbidden Black move in opening at ply {idx + 1}: {pt}")
        occupied.add(pt)
        owner[pt] = col
        if _forms_win(owner, pt[0], pt[1], col, eff_rule):
            raise ValueError(f"opening already contains winning line at ply {idx + 1}: {pt}")
    if eff_rule == "renju" and len(moves) % 2 == 0 and len(moves) < 225 and not has_renju_black_legal_move(owner):
        raise ValueError(f"Renju opening leaves Black with zero legal moves at ply {len(moves)}")
    with ExitStack() as engines:
        black_eng = engines.enter_context(closing(UciEngine(black_bin, timeout=watchdog_s)))
        white_eng = engines.enter_context(closing(UciEngine(white_bin, timeout=watchdog_s)))
        black_eng.configure(eff_black_opts)
        white_eng.configure(eff_white_opts)
        black_eng.send("ucinewgame")
        white_eng.send("ucinewgame")
        black_eng.send("isready")
        white_eng.send("isready")
        black_eng.wait("readyok")
        white_eng.wait("readyok")

        winner: str | None = None
        win_side: str | None = None
        win_score_run = 0
        win_mate_run = 0
        draw_run, prev_decisive, end_reason = step_draw_adjudication(len(moves), None, None, 0, draw_adj, 0)
        search_log: list[dict[str, Any]] = []
        forfeit: dict[str, Any] | None = None
        base_ms, inc_ms = tc_ms if tc_ms else (0.0, 0.0)
        clock = {"black": float(base_ms), "white": float(base_ms)}
        if mode == "clock" and not tc_ms:
            raise ValueError("clock mode requires tc_ms=(base_ms, inc_ms)")

        while end_reason is None and len(moves) < 225:
            side = "black" if len(moves) % 2 == 0 else "white"
            eng = black_eng if side == "black" else white_eng

            mstr = " ".join(f"{x},{y}" for x, y in moves)
            eng.send(f"position startpos moves {mstr}" if moves else "position startpos")
            if mode == "clock":
                go_cmd = (
                    f"go btime {int(clock['black'])} wtime {int(clock['white'])} "
                    f"binc {int(inc_ms)} winc {int(inc_ms)}"
                )
            elif mode == "nodes":
                go_cmd = f"go nodes {nodes_budget}"
            else:
                go_cmd = f"go movetime {movetime_ms}"
            t0 = time.monotonic()
            eng.send(go_cmd)
            lines = eng.wait("bestmove ")
            elapsed = eng.received_at - t0
            dispatch_ms = (time.monotonic() - eng.received_at) * 1000.0
            if elapsed < 0:
                raise RuntimeError("bestmove predates go")
            # Finish the response before the next turn. Extra replies are protocol faults.
            eng.send("isready")
            eng.wait("readyok")
            info = parse_search_info(lines)
            clock_spent_ms = elapsed * 1000.0
            if mode == "clock":
                clock_before = clock[side]
                if nodestime > 0:
                    if info["nodes"] is None or info["nodes"] < 0:
                        raise RuntimeError(f"{side} omitted valid node count in nodestime mode (ply {len(moves)})")
                    clock_spent_ms = info["nodes"] / float(nodestime)
                clock[side] -= clock_spent_ms
                if clock[side] < 0:
                    forfeit = {
                        "side": side,
                        "ms": round(clock_spent_ms, 4) if nodestime > 0 else elapsed * 1000.0,
                        "clock_before": clock_before,
                        **({"nodes": info["nodes"], "nodestime": nodestime} if nodestime > 0 else {}),
                    }
                    break
                clock[side] += inc_ms

            best_parts = lines[-1].split()
            if len(best_parts) < 2 or best_parts[1] == "none":
                raise RuntimeError(f"{side} returned '{lines[-1]}' on non-full board (ply {len(moves)})")
            x_s, y_s = best_parts[1].split(",")
            move = (int(x_s), int(y_s))
            if not (0 <= move[0] < 15 and 0 <= move[1] < 15) or move in occupied:
                raise RuntimeError(f"{side} played illegal move {move} at ply {len(moves)}")
            if eff_rule == "renju" and side == "black" and is_renju_forbidden(owner, move[0], move[1]):
                raise RuntimeError(f"black played Renju forbidden move {move} at ply {len(moves)}")

            if mode == "nodes":
                if info["nodes"] is None or info["nodes"] > nodes_budget:
                    raise RuntimeError(f"{side} node budget violated: {info['nodes']} > {nodes_budget}")
            elif mode == "movetime" and elapsed > movetime_limit_s(movetime_ms):
                raise RuntimeError(f"{side} severely exceeded movetime ({elapsed:.2f}s vs {movetime_ms}ms)")

            search_log.append(
                {
                    "depth": info["depth"],
                    "seldepth": info["seldepth"],
                    "score": info["score"],  # centipawns from the mover's perspective
                    "bound": info["bound"],
                    "nodes": info["nodes"],
                    "ms": round(elapsed * 1000.0, 4),
                    **({"virtual_ms": round(clock_spent_ms, 4)} if (mode == "clock" and nodestime > 0) else {}),
                    "dispatch_ms": round(dispatch_ms, 4),
                    "pv": info["pv"][:10],
                    "clock": round(clock[side], 4) if mode == "clock" else None,
                }
            )
            color = 0 if side == "black" else 1
            moves.append(move)
            occupied.add(move)
            owner[move] = color
            if _forms_win(owner, move[0], move[1], color, eff_rule):
                winner = side
                end_reason = "five"
                break
            if eff_rule == "renju" and side == "white" and len(moves) < 225 and not has_renju_black_legal_move(owner):
                winner = "white"
                end_reason = "no_legal_moves"
                break
            win_side, win_score_run, win_mate_run, win_end = step_win_adjudication(
                len(moves), side, info["score"], info["bound"], win_side, win_score_run, win_mate_run, win_adj
            )
            if win_end is not None:
                winner = win_side
                end_reason = win_end
                break
            draw_run, prev_decisive, end_reason = step_draw_adjudication(
                len(moves), info["score"], info["bound"], draw_run, draw_adj, prev_decisive
            )

        if forfeit is not None:
            winner = "white" if forfeit["side"] == "black" else "black"
            end_reason = "time_forfeit"
        elif end_reason is None:
            end_reason = "five" if winner else "board_full"
        return {
            "winner": winner,  # "black" | "white" | None (draw)
            "end": end_reason,
            "forfeit": forfeit,
            "plies": len(moves),
            "opening_plies": len(opening_moves),
            "moves": [f"{x},{y}" for x, y in moves],
            "search": search_log,  # aligned with moves[opening_plies:]
        }


def cand_points(game: dict[str, Any], cand_color: str) -> int:
    """Candidate points of one game, doubled (2 = win, 1 = draw, 0 = loss)."""
    if game["winner"] is None:
        return 1
    return 2 if game["winner"] == cand_color else 0


def play_opening_pair(
    pair_idx: int,
    opening: dict[str, Any],
    base_bin: Path,
    cand_bin: Path,
    base_opts: dict[str, str | int],
    cand_opts: dict[str, str | int],
    mode: str,
    nodes_budget: int,
    movetime_ms: int,
    watchdog_s: float,
    tc_ms: tuple[float, float] | None = None,
    draw_adj: dict[str, int] | None = None,
    rule: str = DEFAULT_RULE,
    win_adj: dict[str, int] | None = None,
    nodestime: int = 0,
) -> dict[str, Any]:
    eff_rule = normalize_rule(rule, context="play_opening_pair rule")
    coords = [tuple(map(int, m.split(","))) for m in opening["moves"]]
    limits = (mode, nodes_budget, movetime_ms, watchdog_s, tc_ms, draw_adj, eff_rule, win_adj, nodestime)

    # Alternate which color assignment runs first, keeping result keys stable.
    games = {}
    first_forfeit = None
    for cand_black in ((True, False) if pair_idx % 2 == 0 else (False, True)):
        arms = (cand_bin, base_bin, cand_opts, base_opts) if cand_black else (base_bin, cand_bin, base_opts, cand_opts)
        try:
            g = play_single_game(coords, *arms, *limits)
        except Exception as exc:
            if first_forfeit is not None:
                raise RuntimeError(
                    f"pair game 1 already forfeited ({first_forfeit}) before game 2 aborted ({type(exc).__name__})"
                ) from exc
            raise
        if first_forfeit is None and g.get("forfeit"):
            first_forfeit = g.get("forfeit")
        games[cand_black] = g
    g1, g2 = games[True], games[False]

    p1 = cand_points(g1, "black")
    p2 = cand_points(g2, "white")
    pair_bin = p1 + p2  # 0=LL, 1=LD, 2=WL/DD, 3=WD, 4=WW

    wins = int(p1 == 2) + int(p2 == 2)
    draws = int(p1 == 1) + int(p2 == 1)
    losses = int(p1 == 0) + int(p2 == 0)

    return {
        "pair_idx": pair_idx,
        "opening_id": opening["id"],
        "opening_moves": opening["moves"],
        "pair_bin": pair_bin,
        "cand_wins": wins,
        "draws": draws,
        "cand_losses": losses,
        "game_cand_black": g1,
        "game_cand_white": g2,
    }


# ---------------------------------------------------------------------------
# Tactical & statistical anomaly detection (shared by local match & cluster)
# ---------------------------------------------------------------------------

ANOMALY_EVAL_SWING_CP = 1000
ANOMALY_EVAL_REVERSAL_EDGE_CP = 200
ANOMALY_BLUNDER_TO_MATE_PREV_CP = 150
ANOMALY_HIGH_MATE_PLIES = 12
ANOMALY_SHORT_MATE_PLIES = 16
ANOMALY_LOW_CLOCK_MS = 200.0
ANOMALY_LOW_CLOCK_PRE_INC_MS = 20.0
ANOMALY_FAST_FIVE_MAX_PLIES = 28
ANOMALY_FAST_FIVE_MAX_SEARCH_PLIES = 20
ANOMALY_HIGH_DRAW_PLY_RATE = 0.10
ANOMALY_COLOR_ASYM_MIN_PAIRS = 50
ANOMALY_COLOR_ASYM_Z = 3.5
ANOMALY_COLOR_ASYM_MIN_DIFF = 0.08

_ANOMALY_KIND_RANK = {
    "mate_flip": 0,
    "phantom_win": 1,
    "blunder_to_mate": 2,
    "deep_blunder_to_mate": 3,
    "eval_cliff": 4,
    "low_clock": 5,
}


def _is_upper_bound(bound: Any) -> bool:
    return bound in ("u", "upperbound")


def _is_lower_bound(bound: Any) -> bool:
    return bound in ("l", "lowerbound")


def _is_exact_bound(bound: Any) -> bool:
    return bound is None or bound == ""


def is_ply_cap_truncated_mate(
    end_reason: Any, w_ply: Any, w_score: Any, total_plies: Any
) -> bool:
    """True when an exact mate declared at w_ply could not complete before draw_adjudicated_ply cutoff."""
    if end_reason != "draw_adjudicated_ply":
        return False
    if not (
        isinstance(w_ply, int)
        and not isinstance(w_ply, bool)
        and isinstance(w_score, int)
        and not isinstance(w_score, bool)
        and isinstance(total_plies, int)
        and not isinstance(total_plies, bool)
    ):
        return False
    return w_ply + max(0, 32000 - w_score) > total_plies


def effective_blunder_mate_plies(cur_cp: Any, prev_ply: Any, ply: Any) -> int | None:
    """Mate distance in plies normalized to the next own turn after prev_ply.

    When intermediate forced single-moves (depth<=1) are skipped, ply - prev_ply > 2;
    adding (ply - prev_ply - 2) restores the true mate distance right after prev_ply's move.
    """
    if not (isinstance(cur_cp, int) and not isinstance(cur_cp, bool)):
        return None
    if cur_cp > -MATE_SCORE_THRESHOLD:
        return None
    cur_mate_plies = max(0, 32000 + cur_cp)
    extra_plies = 0
    if (
        isinstance(prev_ply, int)
        and not isinstance(prev_ply, bool)
        and isinstance(ply, int)
        and not isinstance(ply, bool)
        and ply > prev_ply + 2
    ):
        extra_plies = ply - prev_ply - 2
    return cur_mate_plies + extra_plies


def classify_blunder_to_mate(
    prev_cp: Any, cur_cp: Any, prev_ply: Any, ply: Any
) -> tuple[str, str] | None:
    """Classify a non-losing/winning -> mated transition into high (short mate) vs warn (deep VCT).

    - Short mate (effective_mate_plies <= ANOMALY_HIGH_MATE_PLIES, prev_cp >= 0):
      ("blunder_to_mate", "high") — likely a real tactical blunder or search/pruning blind spot.
    - Deep VCT horizon (effective_mate_plies > ANOMALY_HIGH_MATE_PLIES, with either
      prev_cp >= ANOMALY_BLUNDER_TO_MATE_PREV_CP or effective_mate_plies <= ANOMALY_SHORT_MATE_PLIES):
      ("deep_blunder_to_mate", "warn") — kept for review without triggering false high alerts.
    """
    if not (isinstance(prev_cp, int) and not isinstance(prev_cp, bool)):
        return None
    if prev_cp < 0 or prev_cp >= MATE_SCORE_THRESHOLD:
        return None
    eff_plies = effective_blunder_mate_plies(cur_cp, prev_ply, ply)
    if eff_plies is None:
        return None
    if eff_plies <= ANOMALY_HIGH_MATE_PLIES:
        return ("blunder_to_mate", "high")
    if prev_cp >= ANOMALY_BLUNDER_TO_MATE_PREV_CP or eff_plies <= ANOMALY_SHORT_MATE_PLIES:
        return ("deep_blunder_to_mate", "warn")
    return None


def low_clock_pre_inc_threshold_ms(tc_ms: Any = None) -> float:
    """Pre-increment remaining-clock threshold (ms) for low_clock warnings.

    Capped at `ANOMALY_LOW_CLOCK_MS` (200 ms) on pre-increment remaining time so
    long-increment TCs (such as LTC 60+0.6 where inc_ms > 200 ms) still detect
    genuine near-forfeits while staying safely below TimeManagement's steady-state
    floor (~0.25 * inc_ms + 17.5 ms).
    """
    if isinstance(tc_ms, (list, tuple)) and len(tc_ms) == 2:
        raw_base, raw_inc = tc_ms
        if (
            isinstance(raw_base, (int, float))
            and not isinstance(raw_base, bool)
            and isinstance(raw_inc, (int, float))
            and not isinstance(raw_inc, bool)
            and math.isfinite(float(raw_base))
            and math.isfinite(float(raw_inc))
            and float(raw_base) > 0.0
            and float(raw_inc) >= 0.0
        ):
            base_ms = float(raw_base)
            inc_ms = float(raw_inc)
            raw_pre = inc_ms * 0.20 if inc_ms > 0.0 else base_ms * 0.005
            return min(ANOMALY_LOW_CLOCK_MS, max(ANOMALY_LOW_CLOCK_PRE_INC_MS, raw_pre))
    return ANOMALY_LOW_CLOCK_MS


def low_clock_threshold_ms(tc_ms: Any = None) -> float:
    """Post-increment remaining-clock threshold (ms) for low_clock warnings.

    `play_single_game` records `clock` after adding `inc_ms`, so when scaled
    `(base_ms, inc_ms)` is known the post-increment threshold is
    `inc_ms + low_clock_pre_inc_threshold_ms(tc_ms)`.
    """
    if isinstance(tc_ms, (list, tuple)) and len(tc_ms) == 2:
        raw_base, raw_inc = tc_ms
        if (
            isinstance(raw_base, (int, float))
            and not isinstance(raw_base, bool)
            and isinstance(raw_inc, (int, float))
            and not isinstance(raw_inc, bool)
            and math.isfinite(float(raw_base))
            and math.isfinite(float(raw_inc))
            and float(raw_base) > 0.0
            and float(raw_inc) >= 0.0
        ):
            return float(raw_inc) + low_clock_pre_inc_threshold_ms(tc_ms)
    return ANOMALY_LOW_CLOCK_MS


def detect_game_anomalies(
    game: dict[str, Any],
    *,
    max_events: int = 3,
    tc_ms: tuple[float, float] | list[float] | None = None,
) -> list[dict[str, Any]]:
    """Inspect one completed game's per-move telemetry for tactical or clock anomalies.

    All checks are read-only advisory signals (never invalidate a legally completed game):
    - `mate_flip` (high): same side claims a confirmed win (>= +30000, non-upperbound)
      and later flips to a confirmed loss (<= -30000, non-lowerbound).
    - `phantom_win` (high): same side claims an exact winning mate score yet fails to win.
    - `blunder_to_mate` (high): same side drops from >= 0 cp to a short mate (effective distance
      <= 12 plies from the next own turn, accounting for skipped forced single-moves).
    - `deep_blunder_to_mate` (warn): same side drops from >= +150 cp to a deeper mate (> 12 plies),
      or from >= 0 cp to a 13-16 ply mate (typical Freestyle VCT horizon jump).
    - `eval_cliff` (warn): same side drops >= 1000 cp crossing from >= +200 to <= -200
      in one turn (non-mate scores, aspiration-bound filtered).
    - `low_clock` (warn): remaining post-increment clock drops below the TC-scaled near-forfeit
      threshold (`low_clock_threshold_ms(tc_ms)`, pre-increment margin capped at 200 ms) without forfeiting.
    """
    search = game.get("search")
    if not isinstance(search, list) or not search:
        return []

    opening_plies = int(game.get("opening_plies", 0))
    moves = game.get("moves") or []
    winner = game.get("winner")
    end_reason = game.get("end")
    total_plies = int(game.get("plies", len(moves)))
    low_clock_ms = low_clock_threshold_ms(tc_ms if tc_ms is not None else game.get("tc_ms"))

    prev_entry: dict[str, tuple[int, str, int, Any, int | None]] = {}
    confirmed_win: dict[str, tuple[int, str, int, int | None]] = {}
    exact_win: dict[str, tuple[int, str, int, int | None]] = {}
    had_mate_flip: dict[str, bool] = {"black": False, "white": False}
    blunder_mate_event: dict[str, dict[str, Any]] = {}
    worst_cliff: dict[str, dict[str, Any]] = {}
    min_clock: dict[str, tuple[float, int, str]] = {}
    events: list[dict[str, Any]] = []

    for k, entry in enumerate(search):
        if not isinstance(entry, dict):
            continue
        move_idx = opening_plies + k
        ply = move_idx + 1  # 1-based ply
        side = "black" if move_idx % 2 == 0 else "white"
        move_str = str(moves[move_idx]) if move_idx < len(moves) else ""
        score = entry.get("score")
        bound = entry.get("bound")
        depth = entry.get("depth")
        depth_int = int(depth) if isinstance(depth, int) and not isinstance(depth, bool) else None
        nodes = entry.get("nodes")
        nodes_int = int(nodes) if isinstance(nodes, int) and not isinstance(nodes, bool) else None
        is_forced_instant = (depth_int is not None and depth_int <= 1) or (nodes_int is not None and nodes_int == 0)
        clock = entry.get("clock")
        if isinstance(clock, (int, float)) and not isinstance(clock, bool) and clock < low_clock_ms:
            prev_mc = min_clock.get(side)
            if prev_mc is None or float(clock) < prev_mc[0]:
                min_clock[side] = (float(clock), ply, move_str)

        if not isinstance(score, int) or isinstance(score, bool):
            continue

        # 1. mate_flip: previously claimed confirmed winning mate, now mated.
        if (
            side in confirmed_win
            and not had_mate_flip[side]
            and score <= -MATE_SCORE_THRESHOLD
            and not _is_lower_bound(bound)
        ):
            w_ply, w_move, w_score, w_depth = confirmed_win[side]
            events.append(
                {
                    "kind": "mate_flip",
                    "severity": "high",
                    "side": side,
                    "ply": ply,
                    "prev_ply": w_ply,
                    "move": w_move,
                    "cur_move": move_str,
                    "prev_cp": w_score,
                    "cur_cp": score,
                    "swing_cp": score - w_score,
                    "prev_depth": w_depth,
                    "cur_depth": depth_int,
                }
            )
            had_mate_flip[side] = True
        elif side in prev_entry and not had_mate_flip[side]:
            p_ply, p_move, p_score, p_bound, p_depth = prev_entry[side]
            # 2. blunder_to_mate / deep_blunder_to_mate: non-losing/winning -> suddenly mated.
            #    Keep at most one event per side, but never let an earlier deep VCT warn
            #    suppress a subsequent high-severity short-mate blunder.
            prev_blunder = blunder_mate_event.get(side)
            blunder_cls = (
                classify_blunder_to_mate(p_score, score, p_ply, ply)
                if (
                    (prev_blunder is None or prev_blunder["severity"] != "high")
                    and not _is_upper_bound(p_bound)
                    and not _is_lower_bound(bound)
                )
                else None
            )
            if blunder_cls is not None:
                b_kind, b_sev = blunder_cls
                if prev_blunder is None or b_sev == "high":
                    blunder_mate_event[side] = {
                        "kind": b_kind,
                        "severity": b_sev,
                        "side": side,
                        "ply": ply,
                        "prev_ply": p_ply,
                        "move": p_move,
                        "cur_move": move_str,
                        "prev_cp": p_score,
                        "cur_cp": score,
                        "swing_cp": score - p_score,
                        "prev_depth": p_depth,
                        "cur_depth": depth_int,
                    }
            # 3. eval_cliff: sharp non-mate reversal across zero (>= 1000 cp).
            elif (
                not is_forced_instant
                and abs(p_score) < MATE_SCORE_THRESHOLD
                and abs(score) < MATE_SCORE_THRESHOLD
                and not _is_upper_bound(p_bound)
                and not _is_lower_bound(bound)
                and p_score >= ANOMALY_EVAL_REVERSAL_EDGE_CP
                and score <= -ANOMALY_EVAL_REVERSAL_EDGE_CP
                and (p_score - score) >= ANOMALY_EVAL_SWING_CP
            ):
                cand_ev = {
                    "kind": "eval_cliff",
                    "severity": "warn",
                    "side": side,
                    "ply": ply,
                    "prev_ply": p_ply,
                    "move": p_move,
                    "cur_move": move_str,
                    "prev_cp": p_score,
                    "cur_cp": score,
                    "swing_cp": score - p_score,
                    "prev_depth": p_depth,
                    "cur_depth": depth_int,
                }
                prev_worst = worst_cliff.get(side)
                if prev_worst is None or abs(cand_ev["swing_cp"]) > abs(prev_worst["swing_cp"]):
                    worst_cliff[side] = cand_ev

        if score >= MATE_SCORE_THRESHOLD and not _is_upper_bound(bound):
            confirmed_win[side] = (ply, move_str, score, depth_int)
            if _is_exact_bound(bound):
                prev_ew = exact_win.get(side)
                exp_ply = ply + max(0, 32000 - score)
                if prev_ew is None or exp_ply < prev_ew[0] + max(0, 32000 - prev_ew[2]):
                    exact_win[side] = (ply, move_str, score, depth_int)
        # Do not let a singleForcedMove instant reply (depth<=1 static eval or nodes==0 warm-TT
        # reuse) overwrite the last real search baseline: if the side later drops to mated, trace
        # back to the last real choice so move attribution and effective mate distance stay accurate.
        if not is_forced_instant:
            prev_entry[side] = (ply, move_str, score, bound, depth_int)

    # 4. phantom_win: exact winning mate declared, yet game did not end in a win for that side.
    for side in ("black", "white"):
        if side in exact_win and not had_mate_flip[side] and winner != side and end_reason != "time_forfeit":
            w_ply, w_move, w_score, w_depth = exact_win[side]
            if is_ply_cap_truncated_mate(end_reason, w_ply, w_score, total_plies):
                continue
            events.append(
                {
                    "kind": "phantom_win",
                    "severity": "high",
                    "side": side,
                    "ply": total_plies,
                    "prev_ply": w_ply,
                    "move": w_move,
                    "cur_move": None,
                    "prev_cp": w_score,
                    "cur_cp": None,
                    "swing_cp": None,
                    "prev_depth": w_depth,
                    "cur_depth": None,
                    "end": end_reason,
                    "winner": winner,
                }
            )

    events.extend(blunder_mate_event.values())
    events.extend(worst_cliff.values())

    # 5. low_clock: near-forfeit clock warning (actual forfeits are already hard INVALID faults).
    if end_reason != "time_forfeit":
        for side in ("black", "white"):
            if side in min_clock:
                mc, ply, move_str = min_clock[side]
                events.append(
                    {
                        "kind": "low_clock",
                        "severity": "warn",
                        "side": side,
                        "ply": ply,
                        "prev_ply": ply,
                        "move": move_str,
                        "cur_move": move_str,
                        "prev_cp": None,
                        "cur_cp": None,
                        "swing_cp": None,
                        "prev_depth": None,
                        "cur_depth": None,
                        "clock_ms": mc,
                    }
                )

    events.sort(
        key=lambda e: (
            0 if e["severity"] == "high" else 1,
            _ANOMALY_KIND_RANK.get(e["kind"], 99),
            -abs(e["swing_cp"] or 0),
            e.get("ply", 0),
        )
    )
    return events[:max_events]


def detect_pair_anomalies(
    pair: dict[str, Any],
    *,
    cand_label: str = "cand",
    base_label: str = "base",
    max_per_game: int = 3,
    tc_ms: tuple[float, float] | list[float] | None = None,
) -> list[dict[str, Any]]:
    """Run detect_game_anomalies on both games of a paired opening and tag engine roles."""
    out: list[dict[str, Any]] = []
    for key, game_tag, cand_black in (("game_cand_black", "a", True), ("game_cand_white", "b", False)):
        g = pair.get(key)
        if not isinstance(g, dict):
            continue
        for ev in detect_game_anomalies(g, max_events=max_per_game, tc_ms=tc_ms):
            is_cand = (ev["side"] == "black") == cand_black
            rec = dict(ev)
            rec["game"] = game_tag
            rec["engine"] = cand_label if is_cand else base_label
            rec["role"] = "cand" if is_cand else "base"
            rec["pair_idx"] = int(pair.get("pair_idx", 0))
            rec["opening_id"] = str(pair.get("opening_id", ""))
            out.append(rec)
    return out


def format_anomaly_event(ev: dict[str, Any]) -> str:
    sev = str(ev.get("severity", "warn")).upper()
    kind = str(ev.get("kind", "anomaly"))
    oid = ev.get("opening_id") or "?"
    eng = ev.get("engine") or ev.get("role") or "?"
    side = ev.get("side") or "?"
    ply = ev.get("ply")
    mv = ev.get("move") or ""
    pcp = ev.get("prev_cp")
    ccp = ev.get("cur_cp")
    pcp_s = f"{pcp:+d}" if isinstance(pcp, int) and not isinstance(pcp, bool) else "?"
    ccp_s = f"{ccp:+d}" if isinstance(ccp, int) and not isinstance(ccp, bool) else "?"
    if kind == "low_clock":
        clk = ev.get("clock_ms")
        clk_s = f"{float(clk):.1f}" if isinstance(clk, (int, float)) and not isinstance(clk, bool) else str(clk)
        return f"[{sev}] {kind} {oid} {eng}({side}) ply {ply} move {mv}: clock {clk_s} ms"
    if kind == "phantom_win":
        return (
            f"[{sev}] {kind} {oid} {eng}({side}) ply {ev.get('prev_ply')} move {mv}: "
            f"claimed {pcp_s} but ended {ev.get('end')} (winner={ev.get('winner')})"
        )
    return f"[{sev}] {kind} {oid} {eng}({side}) ply {ev.get('prev_ply')}->{ply} move {mv}: {pcp_s} -> {ccp_s}"


class MatchAnomalyTracker:
    """Streaming tactical & statistical anomaly aggregator for a 2-engine SPRT/match."""

    def __init__(
        self,
        *,
        cand_label: str = "cand",
        base_label: str = "base",
        max_events: int = 50,
        tc_ms: tuple[float, float] | list[float] | None = None,
    ):
        self.cand_label = cand_label
        self.base_label = base_label
        self.max_events = max_events
        self.tc_ms = tc_ms
        self.low_clock_ms = low_clock_threshold_ms(tc_ms)
        self.pairs = 0
        self.games = 0
        self.draw_ply_games = 0
        self.color_diffs: list[float] = []  # per-pair (cand_as_black_pts - cand_as_white_pts) in [-1, 1]
        self.opening_stats: dict[str, list[int]] = {}  # oid -> [games, fast_five, min_plies]
        self.opening_moves: dict[str, list[str]] = {}  # oid -> opening move list
        self.kind_counts: dict[str, int] = {}
        self.kind_role_counts: dict[str, dict[str, int]] = {}
        self.role_high_counts: dict[str, int] = {"cand": 0, "base": 0}
        self.game_events: list[dict[str, Any]] = []

    def add_pair(self, pair: dict[str, Any]) -> list[dict[str, Any]]:
        self.pairs += 1
        oid = str(pair.get("opening_id", ""))
        g1 = pair.get("game_cand_black") or {}
        g2 = pair.get("game_cand_white") or {}
        p1 = cand_points(g1, "black") * 0.5
        p2 = cand_points(g2, "white") * 0.5
        self.color_diffs.append(p1 - p2)

        op_entry = self.opening_stats.setdefault(oid, [0, 0, 999])
        if oid not in self.opening_moves:
            om = pair.get("opening_moves")
            self.opening_moves[oid] = list(om) if isinstance(om, list) else []
        for g in (g1, g2):
            self.games += 1
            op_entry[0] += 1
            end = g.get("end")
            plies = int(g.get("plies", len(g.get("moves") or [])))
            op_plies = int(g.get("opening_plies", len(pair.get("opening_moves") or [])))
            if end == "draw_adjudicated_ply":
                self.draw_ply_games += 1
            if (
                end == "five"
                and plies <= ANOMALY_FAST_FIVE_MAX_PLIES
                and (plies - op_plies) <= ANOMALY_FAST_FIVE_MAX_SEARCH_PLIES
            ):
                op_entry[1] += 1
                if plies < op_entry[2]:
                    op_entry[2] = plies

        evs = detect_pair_anomalies(
            pair, cand_label=self.cand_label, base_label=self.base_label, tc_ms=self.tc_ms
        )
        for ev in evs:
            k = ev["kind"]
            self.kind_counts[k] = self.kind_counts.get(k, 0) + 1
            rc = self.kind_role_counts.setdefault(k, {"cand": 0, "base": 0})
            if ev["role"] in rc:
                rc[ev["role"]] += 1
            if ev["severity"] == "high" and ev["role"] in self.role_high_counts:
                self.role_high_counts[ev["role"]] += 1
            rec = dict(ev)
            rec["seq"] = pair.get("seq", self.pairs)
            g_src = g1 if ev["game"] == "a" else g2
            if isinstance(g_src.get("moves"), list):
                rec["moves"] = g_src["moves"]
            self.game_events.append(rec)
        if len(self.game_events) > self.max_events * 2:
            self._trim_events()
        return evs

    def _trim_events(self) -> None:
        self.game_events.sort(
            key=lambda e: (
                0 if e["severity"] == "high" else 1,
                _ANOMALY_KIND_RANK.get(e["kind"], 99),
                -abs(e.get("swing_cp") or 0),
                e.get("pair_idx", 0),
            )
        )
        del self.game_events[self.max_events :]

    def summarize(self) -> dict[str, Any]:
        self._trim_events()
        warnings: list[dict[str, Any]] = []

        # 1. High-severity tactical anomalies
        for kind, title in (
            ("mate_flip", "正负杀反转 (Mate Flip)"),
            ("phantom_win", "虚报必胜未赢 (Phantom Win)"),
            ("blunder_to_mate", "优势/均势突遭绝杀 (Blunder to Mate)"),
        ):
            cnt = self.kind_counts.get(kind, 0)
            if cnt > 0:
                rc = self.kind_role_counts.get(kind, {})
                c_cnt = int(rc.get("cand", 0))
                b_cnt = int(rc.get("base", 0))
                warnings.append(
                    {
                        "code": kind,
                        "severity": "high",
                        "title": title,
                        "count": cnt,
                        "detail": (
                            f"检测到 {cnt} 起 {kind}（{self.cand_label}: {c_cnt}, "
                            f"{self.base_label}: {b_cnt}），疑似搜索/剪枝/着法生成存在战术盲区。"
                        ),
                    }
                )

        # 2. Asymmetric high-severity blunders between cand & base
        ch, bh = self.role_high_counts["cand"], self.role_high_counts["base"]
        if ch >= bh + 3 and ch >= max(3, bh * 2):
            warnings.append(
                {
                    "code": "asymmetric_blunders",
                    "severity": "high",
                    "title": f"{self.cand_label} 战术漏杀显著偏多",
                    "count": ch,
                    "detail": f"{self.cand_label} 触发 {ch} 次高危战术异常，显著高于 {self.base_label} 的 {bh} 次。",
                }
            )

        # 3. Deep VCT horizon, non-mate eval cliff & low clock warnings
        deep_cnt = self.kind_counts.get("deep_blunder_to_mate", 0)
        if deep_cnt > 0:
            rc = self.kind_role_counts.get("deep_blunder_to_mate", {})
            c_cnt = int(rc.get("cand", 0))
            b_cnt = int(rc.get("base", 0))
            warnings.append(
                {
                    "code": "deep_blunder_to_mate",
                    "severity": "warn",
                    "title": "长 VCT 地平线被杀 (Deep Blunder to Mate)",
                    "count": deep_cnt,
                    "detail": (
                        f"检测到 {deep_cnt} 起 deep_blunder_to_mate（{self.cand_label}: {c_cnt}, "
                        f"{self.base_label}: {b_cnt}），属 > {ANOMALY_HIGH_MATE_PLIES} 步长杀地平线跳变。"
                    ),
                }
            )
        cliff_cnt = self.kind_counts.get("eval_cliff", 0)
        if cliff_cnt > 0:
            warnings.append(
                {
                    "code": "eval_cliff",
                    "severity": "warn",
                    "title": "评估大幅反转跳变 (Eval Cliff)",
                    "count": cliff_cnt,
                    "detail": f"检测到 {cliff_cnt} 起单步跨零下跌 >= {ANOMALY_EVAL_SWING_CP} cp 的评估断崖。",
                }
            )
        lc_cnt = self.kind_counts.get("low_clock", 0)
        if lc_cnt >= 3 or (self.games >= 20 and lc_cnt / self.games >= 0.02):
            warnings.append(
                {
                    "code": "low_clock",
                    "severity": "warn",
                    "title": "残局低时风险 (Low Clock)",
                    "count": lc_cnt,
                    "detail": f"{lc_cnt} 局剩余时间曾跌破 {round(self.low_clock_ms, 1):g} ms，存在超时判负风险。",
                }
            )

        # 4. Opening fast-five concentration
        fast_ops = []
        for oid, (g_cnt, ff_cnt, min_p) in self.opening_stats.items():
            if ff_cnt >= 4 or (ff_cnt >= 3 and g_cnt > 0 and ff_cnt / g_cnt >= 0.25):
                fast_ops.append((ff_cnt, g_cnt, min_p, oid))
        fast_ops.sort(reverse=True)
        if fast_ops:
            top_txt = ", ".join(f"{oid} ({ff}/{g}局, 最短{mp}手)" for ff, g, mp, oid in fast_ops[:5])
            sev = "high" if fast_ops[0][0] >= 10 and fast_ops[0][1] > 0 and fast_ops[0][0] / fast_ops[0][1] >= 0.30 else "warn"
            warnings.append(
                {
                    "code": "opening_fast_five",
                    "severity": sev,
                    "title": "开局集中速杀异常",
                    "count": len(fast_ops),
                    "detail": f"{len(fast_ops)} 个开局频繁在 <= {ANOMALY_FAST_FIVE_MAX_PLIES} 手内速决：{top_txt}。",
                    "openings": [
                        {
                            "opening_id": oid,
                            "fast_five": ff,
                            "games": g,
                            "min_plies": mp,
                            "moves": self.opening_moves.get(oid, []),
                        }
                        for ff, g, mp, oid in fast_ops[:5]
                    ],
                }
            )

        # 5. Color asymmetry on cand (catches P1/P2 sign bugs)
        if self.pairs >= ANOMALY_COLOR_ASYM_MIN_PAIRS:
            n = len(self.color_diffs)
            mean_d = sum(self.color_diffs) / n
            var_d = sum((x - mean_d) ** 2 for x in self.color_diffs) / max(1, n - 1)
            se_d = math.sqrt(var_d / n) if var_d > 0 else 0.0
            z = (abs(mean_d) / se_d) if se_d > 1e-9 else (99.9 if abs(mean_d) > 0 else 0.0)
            if z >= ANOMALY_COLOR_ASYM_Z and abs(mean_d) >= ANOMALY_COLOR_ASYM_MIN_DIFF:
                stronger = "执黑" if mean_d > 0 else "执白"
                warnings.append(
                    {
                        "code": "color_asymmetry",
                        "severity": "warn",
                        "title": "先后手战绩异常不对称",
                        "count": 1,
                        "detail": (
                            f"{self.cand_label} {stronger}得分率偏高 {abs(mean_d) * 100:.1f}% "
                            f"(z={z:.2f}, n={n} 对)，请排查黑白视角/符号逻辑。"
                        ),
                    }
                )

        # 6. High draw-by-ply-cap rate
        if self.games >= 40 and self.draw_ply_games / self.games > ANOMALY_HIGH_DRAW_PLY_RATE:
            rate = self.draw_ply_games / self.games * 100.0
            warnings.append(
                {
                    "code": "high_draw_ply_cap",
                    "severity": "warn",
                    "title": "步数上限判和比例偏高",
                    "count": self.draw_ply_games,
                    "detail": f"{self.draw_ply_games}/{self.games} 局 ({rate:.1f}%) 触及最大步数判和，可能存在评估尺度漂移或判和阈值过严。",
                }
            )

        high_n = sum(1 for w in warnings if w["severity"] == "high")
        warn_n = sum(1 for w in warnings if w["severity"] == "warn")
        return {
            "high_count": high_n,
            "warn_count": warn_n,
            "total_warnings": len(warnings),
            "kind_counts": dict(self.kind_counts),
            "warnings": warnings,
            "game_events": list(self.game_events),
        }


def summarize_match_anomalies(
    pairs: list[dict[str, Any]],
    *,
    cand_label: str = "cand",
    base_label: str = "base",
    tc_ms: tuple[float, float] | list[float] | None = None,
) -> dict[str, Any]:
    tracker = MatchAnomalyTracker(cand_label=cand_label, base_label=base_label, tc_ms=tc_ms)
    for pr in pairs:
        tracker.add_pair(pr)
    return tracker.summarize()


def _print_anomalies(anomalies: dict[str, Any]) -> None:
    if not anomalies or (not anomalies.get("warnings") and not anomalies.get("game_events")):
        return
    print(
        f"\n=== Anomaly warnings: {anomalies['high_count']} high, {anomalies['warn_count']} warn ==="
    )
    for w in anomalies.get("warnings", []):
        print(f"  [{w['severity'].upper():>4}] {w['code']:<20} {w['detail']}")
    for ev in anomalies.get("game_events", [])[:8]:
        print(f"    -> {format_anomaly_event(ev)}")


def render_pr_match_markdown(report: dict[str, Any]) -> str:
    s = report["sprt"]
    p = s["pentanomial"]
    rule = str(report.get("rule") or DEFAULT_RULE)
    lines = [
        f"### Verification Match ({report['preset'].upper()} · {report['mode']} · {rule})",
        "",
        f"- **Rule**: `{rule}`",
        f"- **Status**: `{s['status']}` (`LLR = {s['llr']:+.3f}` in `[{s['lower_bound']:.2f}, {s['upper_bound']:.2f}]`, bounds `[{report['elo0']:+.1f}, {report['elo1']:+.1f}]`)",
        f"- **Elo**: `{s['elo']:+.2f} ± {s['elo_err95']:.2f}` (95% CI), `nElo = {s['nelo']:+.2f}`, `LOS = {s['los']*100:.1f}%`",
        f"- **Score**: `{s['score']*100:.2f}%` over **{s['games']} games** ({s['pairs']} pairs) — `W/D/L = {s['wins']}/{s['draws']}/{s['losses']}`",
        f"- **Pentanomial `[LL, LD, WL/DD, WD, WW]`**: `{p}`",
        f"- **Budget**: `{budget_label(report)}`, `Hash={report['hash_mb']}MiB`, `Threads=1`",
        *(
            [f"- **Draw adjudication**: `{format_draw_adjudication(report.get('draw_adjudication'))}`"]
            if "draw_adjudication" in report
            else []
        ),
        *(
            [f"- **Win adjudication**: `{format_win_adjudication(report.get('win_adjudication'))}`"]
            if "win_adjudication" in report
            else []
        ),
        f"- **Openings**: `{Path(report['openings']).name}` (`sha256:{report['openings_sha256'][:12]}`)",
        *(
            [
                f"- **Nodes-as-time**: `nodestime={int(report['nodestime'])}` nodes/ms "
                f"(`{int(report['nodestime']) * 1000:,}` virtual NPS); time forfeits: `{report.get('time_forfeits', 0)}`"
            ]
            if int(report.get("nodestime") or 0) > 0
            else (
                [
                    f"- **Speed probe**: base `{report['nps_probe']['median_nps']:,}` NPS x{report['nps_probe']['concurrency']} concurrent "
                    f"vs reference `{report['reference_nps']:,}` -> TC scale `{report['tc_scale']:.3f}`; "
                    f"time forfeits: `{report.get('time_forfeits', 0)}`"
                ]
                if report.get("nps_probe")
                else []
            )
        ),
        *(
            [
                f"- **NNUE**: `{Path(report['nnue_black']).name}` (`sha256:{str(report.get('nnue_black_sha256') or '')[:12]}`) / "
                f"`{Path(report['nnue_white']).name}` (`sha256:{str(report.get('nnue_white_sha256') or '')[:12]}`)"
            ]
            if (report.get("nnue_black") and report.get("nnue_white"))
            else [
                f"- **NNUE**: `{Path(report['nnue']).name if report.get('nnue') else 'disabled'}`"
                + (f" (`sha256:{report['nnue_sha256'][:12]}`)" if report.get("nnue_sha256") else "")
            ]
        ),
        f"- **Base opts**: `{report['base_options']}`",
        f"- **Cand opts**: `{report['cand_options']}`",
    ]
    anoms = report.get("anomalies")
    if isinstance(anoms, dict) and anoms.get("total_warnings", 0) > 0:
        summary_bits = ", ".join(f"`{w['code']}`({w['count']})" for w in anoms.get("warnings", [])[:5])
        lines.append(
            f"- **Anomaly warnings**: `{anoms.get('high_count', 0)} high / {anoms.get('warn_count', 0)} warn` — {summary_bits}"
        )
    return "\n".join(lines) + "\n"


def load_match_openings_from_data(
    data: dict[str, Any],
    source_name: str,
    draw_adj: dict[str, int] | None,
    rule: str = DEFAULT_RULE,
    *,
    require_explicit_non_freestyle: bool = False,
) -> list[dict[str, Any]]:
    eff_rule = normalize_rule(rule, context="openings rule")
    raw_book_rule = data.get("rule")
    if raw_book_rule is None:
        if require_explicit_non_freestyle and eff_rule != "freestyle":
            raise ValueError(f"opening book {source_name} must explicitly declare rule={eff_rule!r}")
    else:
        book_rule = normalize_rule(raw_book_rule, context=f"opening book {source_name} rule")
        if book_rule != eff_rule:
            raise ValueError(f"opening book {source_name} declares rule={book_rule!r}, expected {eff_rule!r}")
    openings = data["openings"]
    if not openings:
        raise ValueError("opening book is empty")
    for opening in openings:
        plies = len(opening["moves"])
        if draw_adj is not None and plies >= draw_adj["max_ply"]:
            raise ValueError(f"opening {opening['id']} has {plies} plies and must be shorter "
                             f"than the draw cap of {draw_adj['max_ply']}")
        moves = []
        owner: dict[tuple[int, int], int] = {}
        for ply, token in enumerate(opening["moves"]):
            x, y = map(int, token.split(","))
            if not (0 <= x < 15 and 0 <= y < 15) or (x, y) in owner:
                raise ValueError(f"illegal opening {opening['id']}: {token}")
            color = ply % 2
            if eff_rule == "renju" and color == 0 and is_renju_forbidden(owner, x, y):
                raise ValueError(f"Renju forbidden move in opening {opening['id']} at ply {ply + 1}: {token}")
            moves.append((x, y))
            owner[(x, y)] = color
            if _forms_win(owner, x, y, color, eff_rule) or len(moves) == 225:
                raise ValueError(f"terminal opening {opening['id']}")
        if eff_rule == "renju" and len(moves) % 2 == 0 and not has_renju_black_legal_move(owner):
            raise ValueError(f"terminal Renju opening {opening['id']} (Black has zero legal moves)")
    return openings


def load_match_openings(
    path: Path,
    draw_adj: dict[str, int] | None,
    rule: str = DEFAULT_RULE,
    *,
    require_explicit_non_freestyle: bool = False,
) -> list[dict[str, Any]]:
    data = json.loads(path.read_text(encoding="utf-8"))
    return load_match_openings_from_data(
        data,
        path.name,
        draw_adj,
        rule=rule,
        require_explicit_non_freestyle=require_explicit_non_freestyle,
    )


WEIGHT_ASSET_OPTIONS = ("NNUEFile", "NNUEBlackFile", "NNUEWhiteFile", "EvalFile", "PolicyFile", "DatabaseFile")
DATABASE_OPTION_NAMES = frozenset(
    {
        "databasefile",
        "databasereadonly",
        "databasecompress",
        "databasequeryply",
        "databasebookmindepth",
        "databasewriteply",
        "databasewritemindepth",
        "databasebackups",
    }
)
SHA256_HEX_RE = re.compile(r"^[0-9a-f]{64}$")
GATE_MAX_MIN_PAIRS = 16
MIN_OFFICIAL_BOOK_OPENINGS = 256
V3_REQUIRED_CONFIG_KEYS = (
    "schema",
    "preset",
    "mode",
    "elo0",
    "elo1",
    "alpha",
    "beta",
    "seed",
    "min_pairs",
    "planned_pairs",
    "workers",
    "hash_mb",
    "base_sha256",
    "cand_sha256",
    "openings_sha256",
    "base_options",
    "cand_options",
)


def _is_valid_sha256(val: Any) -> bool:
    return isinstance(val, str) and bool(SHA256_HEX_RE.fullmatch(val.strip().lower()))


def _is_internal_nnue_value(val: Any) -> bool:
    """Match C++ engine exact case-sensitive internal sentinels (src/nnue.cpp:30)."""
    return isinstance(val, str) and val.strip() in ("<internal>", "default")


def _is_unloaded_database_value(val: Any) -> bool:
    """Match C++ engine exact case-sensitive unloaded DB sentinels (src/engine.cpp:load_database)."""
    return isinstance(val, str) and val.strip() in ("", "<none>", "none")


def _is_false_uci_bool(val: Any) -> bool:
    return isinstance(val, str) and val.strip().lower() in ("false", "0", "off")


def _is_asset_option_unset(opt_name: str, val: Any) -> bool:
    if val is None:
        return True
    s = str(val).strip()
    if s == "":
        return True
    if opt_name == "DatabaseFile":
        return _is_unloaded_database_value(s)
    return _is_internal_nnue_value(s)


def _validate_database_opts(
    canonical: dict[str, tuple[str, str]],
    context: str,
    *,
    forbid_database: bool,
) -> list[str]:
    errs: list[str] = []
    db_entry = canonical.get("databasefile")
    has_db = db_entry is not None and not _is_unloaded_database_value(db_entry[1])
    ro_entry = canonical.get("databasereadonly")
    writable = ro_entry is not None and _is_false_uci_bool(ro_entry[1])
    if forbid_database and has_db:
        errs.append(f"{context}: external DatabaseFile is forbidden in official PR gates")
    if writable:
        errs.append(f"{context}: DatabaseReadonly=false is forbidden during match evaluation")
    return errs


def _nnue_options_match_calibration(
    opts: dict[str, Any],
    expected_nnue: Any,
    expected_nnue_black: Any = None,
    expected_nnue_white: Any = None,
) -> bool:
    try:
        canonical = canonicalize_uci_options(opts, "NNUE calibration options")
    except ValueError:
        return False
    nnue_entry = canonical.get("nnuefile")
    black_entry = canonical.get("nnueblackfile")
    white_entry = canonical.get("nnuewhitefile")
    if expected_nnue_black is not None or expected_nnue_white is not None:
        if expected_nnue is not None or expected_nnue_black is None or expected_nnue_white is None:
            return False
        if nnue_entry is not None:
            return False
        return (
            black_entry is not None
            and white_entry is not None
            and not _is_internal_nnue_value(black_entry[1])
            and not _is_internal_nnue_value(white_entry[1])
            and black_entry[1] == str(expected_nnue_black)
            and white_entry[1] == str(expected_nnue_white)
        )
    if black_entry is not None or white_entry is not None:
        return False
    if expected_nnue is None:
        return nnue_entry is None or _is_internal_nnue_value(nnue_entry[1])
    return (
        nnue_entry is not None
        and not _is_internal_nnue_value(nnue_entry[1])
        and nnue_entry[1] == str(expected_nnue)
    )


def gate_configuration(
    report: dict[str, Any],
    preset: str,
    book: Path,
    legacy_base: Path | None = None,
    expected_rule: str | None = None,
) -> list[str]:
    """Check the actual clock and resources, including runs supplied to pr-check."""
    expected = PRESETS[preset]
    errors = []
    report_rule: str | None = None
    try:
        report_rule = normalize_rule(report.get("rule"), context="report rule")
    except ValueError as exc:
        errors.append(str(exc))
    if expected_rule is not None:
        exp_rule = normalize_rule(expected_rule, context="expected rule")
        if report_rule is not None and report_rule != exp_rule:
            errors.append(f"report rule {report_rule!r} != expected {exp_rule!r}")
    is_v3_or_non_fs = report.get("schema") == "momoku-sprt-match-v3" or (report_rule is not None and report_rule != "freestyle")
    fixed_legacy = preset == "simplify" and report["mode"] == "movetime"
    raw_nodestime = report.get("nodestime")
    if raw_nodestime not in (None, 0):
        errors.append("nodestime matches cannot be used as official wall-clock PR gates")
    if report["preset"] != preset or (not fixed_legacy and (report["mode"] != "clock" or report.get("tc") != expected["tc"])):
        errors.append("incorrect preset, mode or clock")
    if any(report[k] != expected[k] for k in ("elo0", "elo1", "alpha", "beta")):
        errors.append("incorrect SPRT hypotheses or bounds")
    if is_v3_or_non_fs or "min_pairs" in report:
        mp = report.get("min_pairs")
        if type(mp) is not int or not 1 <= mp <= GATE_MAX_MIN_PAIRS:
            errors.append(f"non-standard min_pairs ({mp!r}); official gates require 1..{GATE_MAX_MIN_PAIRS}")
    if is_v3_or_non_fs or "planned_pairs" in report:
        pp = report.get("planned_pairs")
        mp_lo = report.get("min_pairs") if type(report.get("min_pairs")) is int else 1
        if type(pp) is not int or not max(1, mp_lo) <= pp <= expected["max_pairs"]:
            errors.append(f"non-standard planned_pairs ({pp!r}); expected {max(1, mp_lo)}..{expected['max_pairs']}")
    if is_v3_or_non_fs:
        for sha_field in ("base_sha256", "cand_sha256", "openings_sha256"):
            if not _is_valid_sha256(report.get(sha_field)):
                errors.append(f"missing or invalid {sha_field}")
    else:
        for sha_field in ("base_sha256", "cand_sha256", "openings_sha256"):
            if sha_field in report and not _is_valid_sha256(report.get(sha_field)):
                errors.append(f"missing or invalid {sha_field}")
    errors.extend(validate_nnue_report_fields(report, require_sha_if_path=is_v3_or_non_fs, context="gate report"))
    book_matches = report.get("openings_sha256") == sha256_file(book)
    if not book_matches:
        errors.append("wrong opening book")
    try:
        raw = report.get("draw_adjudication")
        draw_adj = normalize_draw_adjudication(raw)
        if raw is not None and draw_adj not in (DEFAULT_DRAW_ADJUDICATION, LEGACY_DEFAULT_DRAW_ADJUDICATION):
            errors.append("non-standard draw adjudication")
        raw_win = report.get("win_adjudication")
        win_adj = normalize_win_adjudication(raw_win)
        if raw_win is not None and win_adj != DEFAULT_WIN_ADJUDICATION:
            errors.append("non-standard win adjudication")
        if book_matches and report_rule is not None and (draw_adj is not None or report_rule != "freestyle"):
            load_match_openings(
                book,
                draw_adj,
                rule=report_rule,
                require_explicit_non_freestyle=True,
            )
    except (KeyError, TypeError, ValueError) as exc:
        errors.append(str(exc))
    opts = [report[key] for key in ("base_options", "cand_options")]
    canonical_opts: list[dict[str, tuple[str, str]]] = []
    for side_key, side_opts in zip(("base_options", "cand_options"), opts):
        try:
            canonical_opts.append(canonicalize_uci_options(side_opts, side_key))
        except ValueError as exc:
            errors.append(str(exc))
            canonical_opts.append({})
    if any(
        co.get("threads", ("", ""))[1] != "1" or co.get("hash", ("", ""))[1] != str(report["hash_mb"])
        for co in canonical_opts
    ):
        errors.append("unequal or unsupported search resources")
    probe = report.get("nps_probe") or {}
    if not isinstance(probe, dict):
        probe = {}
    nps = probe.get("median_nps", 0)
    if any(
        not _nnue_options_match_calibration(
            o, report.get("nnue"), report.get("nnue_black"), report.get("nnue_white")
        )
        for o in opts
    ):
        errors.append("NNUE differs from the calibrated network")
    if report_rule is not None:
        for side_key, side_opts in zip(("base_options", "cand_options"), opts):
            try:
                validate_options_for_rule(
                    side_opts,
                    report_rule,
                    side_key,
                    require_explicit_non_freestyle=True,
                )
            except ValueError as exc:
                if str(exc) not in errors:
                    errors.append(str(exc))
                break
    for side_key, co in zip(("base_options", "cand_options"), canonical_opts):
        if "nodestime" in co:
            errors.append(f"{side_key}: raw nodestime option is forbidden in official PR gates")
        for db_err in _validate_database_opts(co, side_key, forbid_database=True):
            if db_err not in errors:
                errors.append(db_err)
    if fixed_legacy:
        unsupported = report.get("base_supports_game_clock") is False
        if "base_supports_game_clock" not in report and legacy_base is not None:
            # For archived reports, execute only a caller-supplied file with the recorded digest.
            unsupported = (sha256_file(legacy_base) == report.get("base_sha256")
                           and not supports_game_clock(legacy_base, {"Threads": 1}))
        if (not unsupported or report.get("movetime") != expected["movetime"]
                or report.get("tc") is not None or report.get("tc_ms") is not None or probe):
            errors.append("simplify movetime requires a verified clock-unsupported baseline and 250 ms per move")
        return errors
    has_nnue_cal = bool(
        (report.get("nnue") and report.get("nnue_sha256"))
        or (
            report.get("nnue_black")
            and report.get("nnue_white")
            and report.get("nnue_black_sha256")
            and report.get("nnue_white_sha256")
        )
    )
    nps_ref = REFERENCE_NPS["nnue" if has_nnue_cal else "classical"]
    probe_rule = probe.get("rule")
    probe_rule_invalid = False
    if report_rule is not None:
        if probe_rule is None:
            probe_rule_invalid = report_rule != "freestyle"
        else:
            probe_rule_invalid = str(probe_rule).strip().lower() != report_rule
    probe_depth = probe.get("depth")
    probe_depth_invalid = probe_depth is not None and (type(probe_depth) is not int or probe_depth <= 0)
    if (
        type(nps) is not int
        or nps <= 0
        or type(probe.get("concurrency")) is not int
        or probe.get("concurrency") != report["workers"]
        or report.get("reference_nps") != nps_ref
        or probe_rule_invalid
        or probe_depth_invalid
    ):
        errors.append("missing or inconsistent NPS calibration")
    else:
        actual = report.get("tc_ms") or []
        nominal = parse_tc(expected["tc"])
        if len(actual) != 2 or any(
            isinstance(a, bool) or not isinstance(a, (int, float)) or not math.isfinite(a)
            or not math.isclose(a, n * nps_ref / nps, rel_tol=0, abs_tol=0.051)
            for a, n in zip(actual, nominal)
        ):
            errors.append("clock differs from measured calibration")
    return errors


def cmd_match(args: argparse.Namespace) -> int:
    preset_cfg = PRESETS[args.preset]
    rule = normalize_rule(getattr(args, "rule", DEFAULT_RULE), context="--rule")
    base_bin = Path(args.base).resolve()
    cand_bin = Path(args.cand).resolve() if args.cand else base_bin
    book_style = normalize_book_style(getattr(args, "book_style", DEFAULT_BOOK_STYLE), context="--book-style")
    openings_path = (
        Path(args.openings).resolve()
        if args.openings
        else default_openings_for_rule(args.preset, rule, book_style=book_style)
    )
    nnue, nnue_black, nnue_white = resolve_nnue_args(
        rule,
        nnue=getattr(args, "nnue", None),
        nnue_black=getattr(args, "nnue_black", None),
        nnue_white=getattr(args, "nnue_white", None),
        no_nnue=bool(getattr(args, "no_nnue", False)),
        auto_default=True,
    )

    raw_base_extra = parse_kv_options(args.base_opt or [])
    raw_cand_extra = parse_kv_options(args.cand_opt or [])
    for side, extra in (("base", raw_base_extra), ("cand", raw_cand_extra)):
        try:
            reject_rule_in_opts(extra, f"--{side}-opt")
            reject_nodestime_in_opts(extra, f"--{side}-opt")
        except ValueError as exc:
            raise SystemExit(str(exc)) from exc

    mode = args.mode
    nodes_budget = args.nodes if args.nodes is not None else preset_cfg["nodes"]
    movetime_ms = args.movetime if args.movetime is not None else preset_cfg["movetime"]
    elo0 = args.elo0 if args.elo0 is not None else preset_cfg["elo0"]
    elo1 = args.elo1 if args.elo1 is not None else preset_cfg["elo1"]
    alpha = args.alpha if args.alpha is not None else preset_cfg["alpha"]
    beta = args.beta if args.beta is not None else preset_cfg["beta"]
    max_pairs = args.max_pairs if args.max_pairs is not None else preset_cfg["max_pairs"]
    if min(max_pairs, args.min_pairs, args.workers, args.hash_mb, nodes_budget, movetime_ms) <= 0:
        raise ValueError("budgets, workers and pair counts must be positive")
    if not (math.isfinite(elo0) and math.isfinite(elo1) and elo0 < elo1 and 0 < alpha < 1 - beta < 1):
        raise ValueError("invalid SPRT hypotheses or error probabilities")
    use_nnue = (nnue is not None or (nnue_black is not None and nnue_white is not None)) and not args.no_nnue
    nodestime = parse_nodestime(getattr(args, "nodestime", 0), use_nnue=use_nnue, context="--nodestime")
    if nodestime > 0 and mode != "clock":
        raise ValueError(f"--nodestime={nodestime} requires --mode clock (got --mode {mode})")
    tc_nominal = getattr(args, "tc", None) or preset_cfg["tc"]
    tc_ms: tuple[float, float] | None = None
    tc_scale = 1.0
    nps_probe: dict[str, Any] | None = None
    reference_nps = nodestime * 1000 if nodestime > 0 else REFERENCE_NPS["nnue" if use_nnue else "classical"]
    watchdog = args.watchdog
    if not math.isfinite(watchdog) or watchdog <= 0:
        raise ValueError("watchdog must be finite and positive")
    draw_adj = resolve_draw_adjudication(args)
    win_adj = resolve_win_adjudication(args)
    openings = load_match_openings(openings_path, draw_adj, rule=rule)
    if mode == "clock":
        base_ms, inc_ms = parse_tc(tc_nominal)
        if nodestime == 0 and not getattr(args, "no_tc_scaling", False):
            print(f"[match] measuring base NPS ({rule}) with {args.workers} concurrent bench runs...", flush=True)
            nps_probe = measure_concurrent_nps(
                base_bin,
                nnue if use_nnue else None,
                args.workers,
                rule=rule,
                nnue_black=nnue_black if use_nnue else None,
                nnue_white=nnue_white if use_nnue else None,
            )
            if reference_nps > 0:
                tc_scale = reference_nps / max(1, nps_probe["median_nps"])
        tc_ms = (base_ms * tc_scale, inc_ms * tc_scale)
        if not all(math.isfinite(v) for v in tc_ms) or tc_ms[0] < 1:
            raise ValueError("invalid scaled clock")
        watchdog = max(args.watchdog, tc_ms[0] / 1000.0 * 1.5 + 30.0)
        if nodestime > 0:
            watchdog = max(watchdog, 300.0)

    rng = random.Random(args.seed)
    rng.shuffle(openings)
    if max_pairs > len(openings):
        if mode == "nodes" or (mode == "clock" and nodestime > 0):
            mode_desc = "fixed-node mode" if mode == "nodes" else f"deterministic nodestime={nodestime} mode"
            print(
                f"Warning: max_pairs ({max_pairs}) > unique openings ({len(openings)}); capping at {len(openings)} for {mode_desc} to avoid duplicate deterministic games.",
                file=sys.stderr,
            )
            max_pairs = len(openings)
        else:
            # Cycle openings if wall-clock mode requests more pairs
            openings = (openings * ((max_pairs // len(openings)) + 1))[:max_pairs]
    else:
        openings = openings[:max_pairs]

    common_opts: dict[str, str | int] = {"Threads": 1, "Hash": args.hash_mb}
    if rule != "freestyle":
        common_opts["Rule"] = rule
    if use_nnue:
        common_opts.update(nnue_uci_options(nnue, nnue_black, nnue_white))
    base_opts = {**common_opts, **raw_base_extra}
    cand_opts = {**common_opts, **raw_cand_extra}
    weight_option_lookup = {opt.lower(): opt for opt in WEIGHT_ASSET_OPTIONS}
    side_asset_meta: dict[str, str] = {}
    for side, opts in (("base", base_opts), ("cand", cand_opts)):
        if str(opts.get("Threads", 1)) != "1":
            raise SystemExit(f"--{side}-opt Threads must stay 1: multi-threaded search is not validated yet.")
        side_canon = canonicalize_uci_options(opts, f"--{side}-opt")
        db_errs = _validate_database_opts(side_canon, f"--{side}-opt", forbid_database=False)
        if db_errs:
            raise SystemExit("; ".join(db_errs))
        for raw_key in list(opts.keys()):
            value = opts[raw_key]
            option = weight_option_lookup.get(str(raw_key).strip().lower())
            if option and not _is_asset_option_unset(option, value):
                asset = Path(str(value)).resolve()
                if not asset.is_file():
                    raise SystemExit(f"--{side}-opt {option} must reference an existing file: {asset}")
                opts[raw_key] = str(asset)
                side_asset_meta[f"{side}_{option}"] = str(asset)
                side_asset_meta[f"{side}_{option}_sha256"] = sha256_file(asset)
    run_base_opts = dict(base_opts)
    run_cand_opts = dict(cand_opts)
    staging_stack = ExitStack()
    try:
        try:
            staged_db_copies = _stage_database_copies(
                staging_stack,
                {"base": run_base_opts, "cand": run_cand_opts},
                side_asset_meta,
                prefix="momoku_match_db_",
            )
        except ValueError as exc:
            raise SystemExit(str(exc)) from exc

        if mode == "clock":
            probe_clock_support(base_bin, run_base_opts)
            if cand_bin != base_bin or run_cand_opts != run_base_opts:
                probe_clock_support(cand_bin, run_cand_opts)
            if nodestime > 0:
                probe_nodestime_support(base_bin, run_base_opts, nodestime)
                if cand_bin != base_bin or run_cand_opts != run_base_opts:
                    probe_nodestime_support(cand_bin, run_cand_opts, nodestime)

        out_dir = Path(args.output).resolve() if args.output else None
        meta: dict[str, Any] = {
            "schema": "momoku-sprt-match-v3",
            "git_rev": git_rev_short(),
            "preset": args.preset,
            "rule": rule,
            "mode": mode,
            **({"nodestime": nodestime} if nodestime > 0 else {}),
            "nodes": nodes_budget,
            "movetime": movetime_ms,
            "tc": tc_nominal if mode == "clock" else None,
            "tc_ms": list(tc_ms) if tc_ms else None,
            "tc_scale": round(tc_scale, 4),
            "reference_nps": reference_nps if mode == "clock" else None,
            "nps_probe": nps_probe,
            "draw_adjudication": draw_adj,
            "win_adjudication": win_adj,
            "hash_mb": args.hash_mb,
            "elo0": elo0,
            "elo1": elo1,
            "alpha": alpha,
            "beta": beta,
            "seed": args.seed,
            "min_pairs": args.min_pairs,
            "planned_pairs": len(openings),
            "workers": args.workers,
            "cpu_affinity": sorted(os.sched_getaffinity(0)) if hasattr(os, "sched_getaffinity") else None,
            "host": platform.node(),
            "started_at": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
            "base": str(base_bin),
            "base_sha256": sha256_file(base_bin),
            "cand": str(cand_bin),
            "cand_sha256": sha256_file(cand_bin),
            "nnue": str(nnue) if (nnue and use_nnue) else None,
            "nnue_sha256": sha256_file(nnue) if (nnue and use_nnue) else None,
            **(
                {
                    "nnue_black": str(nnue_black),
                    "nnue_white": str(nnue_white),
                    "nnue_black_sha256": sha256_file(nnue_black),
                    "nnue_white_sha256": sha256_file(nnue_white),
                }
                if (use_nnue and nnue_black and nnue_white)
                else {}
            ),
            "openings": str(openings_path),
            "openings_sha256": sha256_file(openings_path),
            "base_options": base_opts,
            "cand_options": cand_opts,
        }

        if args.preset == "simplify" and mode == "movetime":
            meta["base_supports_game_clock"] = supports_game_clock(base_bin, run_base_opts)

        for side, binary in (("base", base_bin), ("cand", cand_bin)):
            for name in ("libmomoku_rapfi.so", "libmomoku_rapfi.dylib", "momoku_rapfi.dll", "libmomoku_rapfi.dll"):
                bridge = binary.parent / name
                if bridge.is_file():
                    meta[f"{side}_bridge"] = str(bridge)
                    meta[f"{side}_bridge_sha256"] = sha256_file(bridge)
                    break

        meta.update(side_asset_meta)

        games_log = None
        if out_dir is not None:
            out_dir.mkdir(parents=True, exist_ok=True)
            if any((out_dir / name).exists() for name in ("games.jsonl", "report.json", "unscored.jsonl")):
                raise FileExistsError(f"existing match evidence in {out_dir}; choose a new output directory")
            with (out_dir / "match_meta.json").open("x", encoding="utf-8") as f:
                json.dump(meta, f, indent=2)
            games_log = (out_dir / "games.jsonl").open("x", encoding="utf-8")

        pentanomial = [0, 0, 0, 0, 0]
        wins = draws = losses = forfeits = unscored = 0
        errors: list[str] = []
        stats = compute_pentanomial_sprt(pentanomial, wins, draws, losses, elo0, elo1, alpha, beta)
        t_start = time.monotonic()
        print(f"[match:{args.preset}:{rule}] {budget_label(meta)}, {len(openings)} scheduled pairs, workers={args.workers}", flush=True)
        anomaly_tracker = MatchAnomalyTracker(cand_label="cand", base_label="base", tc_ms=tc_ms)
        renderer = None
        last_render = -math.inf
        pending = deque()
        next_idx = 0
        stopped = False
        try:
            with concurrent.futures.ThreadPoolExecutor(max_workers=args.workers) as pool:
                while pending or (not stopped and next_idx < len(openings)):
                    while not stopped and len(pending) < args.workers and next_idx < len(openings):
                        pair_kwargs = {"nodestime": nodestime} if nodestime > 0 else {}
                        future = pool.submit(play_opening_pair, next_idx, openings[next_idx], base_bin, cand_bin,
                                             run_base_opts, run_cand_opts, mode, nodes_budget, movetime_ms, watchdog, tc_ms,
                                             draw_adj, rule, win_adj, **pair_kwargs)
                        pending.append((next_idx, future))
                        next_idx += 1
                    idx, future = pending.popleft()
                    if stopped and future.cancel():
                        continue
                    try:
                        pair = future.result()
                    except Exception as exc:
                        errors.append(f"pair {idx}: {type(exc).__name__}: {exc}")
                        stopped = True
                        continue
                    flags = sum(pair[k]["end"] == "time_forfeit" for k in ("game_cand_black", "game_cand_white"))
                    if stopped:
                        unscored += 1
                        if flags:
                            errors.append(f"unscored pair {idx}: {flags} time forfeit(s)")
                        if out_dir:
                            with (out_dir / "unscored.jsonl").open("a", encoding="utf-8") as f:
                                f.write(json.dumps(pair, separators=(",", ":")) + "\n")
                        continue
                    forfeits += flags
                    pentanomial[pair["pair_bin"]] += 1
                    wins += pair["cand_wins"]
                    draws += pair["draws"]
                    losses += pair["cand_losses"]
                    stats = compute_pentanomial_sprt(pentanomial, wins, draws, losses, elo0, elo1, alpha, beta)
                    pair["seq"] = stats.pairs
                    pair["elapsed_s"] = round(time.monotonic() - t_start, 2)
                    pair_anoms = anomaly_tracker.add_pair(pair)
                    if games_log:
                        games_log.write(json.dumps(pair, separators=(",", ":")) + "\n")
                        games_log.flush()
                    print(f"  pairs={stats.pairs}/{len(openings)} W/D/L={wins}/{draws}/{losses} "
                          f"Elo={stats.elo:+.2f}±{stats.elo_err95:.2f} LLR={stats.llr:+.3f}", flush=True)
                    for ev in pair_anoms:
                        if ev["severity"] == "high":
                            print(f"    ! {format_anomaly_event(ev)}", flush=True)
                    if out_dir and getattr(args, "live_report", False) and time.monotonic() - last_render >= 5:
                        if renderer is None or renderer.poll() is not None:
                            renderer = subprocess.Popen([sys.executable, __file__, "render-report", "--dir", str(out_dir)],
                                                        stdout=subprocess.DEVNULL)
                            last_render = time.monotonic()
                    stopped = flags > 0 or (stats.status != "running" and stats.pairs >= args.min_pairs)
        finally:
            if games_log:
                games_log.close()
            if renderer is not None:
                renderer.wait()  # prevent a stale live snapshot replacing the final report

        errors.extend(_verify_staged_database_copies(staged_db_copies, phase="match"))
    finally:
        staging_stack.close()

    for asset_key, asset_str in side_asset_meta.items():
        if asset_key.endswith("_sha256"):
            continue
        asset_path = Path(asset_str)
        expected_sha = side_asset_meta[f"{asset_key}_sha256"]
        try:
            if not asset_path.is_file():
                errors.append(f"{asset_key} missing after match: {asset_path}")
            elif sha256_file(asset_path) != expected_sha:
                errors.append(f"{asset_key} modified during match: {asset_path}")
        except OSError as exc:
            errors.append(f"{asset_key} unreadable after match ({exc}): {asset_path}")

    if errors or forfeits:
        stats = dataclasses.replace(stats, status="INVALID")
    elif stats.status == "running" or stats.pairs < args.min_pairs:
        stats = dataclasses.replace(stats, status="INCONCLUSIVE")

    anomalies = anomaly_tracker.summarize()
    report = {
        **meta,
        "time_forfeits": forfeits,
        "run_errors": errors,
        "unscored_pairs": unscored,
        "unscored_sha256": sha256_file(out_dir / "unscored.jsonl") if out_dir and unscored else None,
        "finished_at": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "elapsed_seconds": round(time.monotonic() - t_start, 2),
        "games_sha256": sha256_file(out_dir / "games.jsonl") if out_dir is not None else None,
        "sprt": dataclasses.asdict(stats),
        "anomalies": anomalies,
    }

    md = render_pr_match_markdown(report)
    if out_dir is not None:
        (out_dir / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        audit = audit_match_dir(out_dir)
        (out_dir / "audit.json").write_text(json.dumps(audit, indent=2) + "\n", encoding="utf-8")
        md += f"- **Independent audit (`verify-games`)**: `{audit['status']}` — {audit['summary']}\n"
        (out_dir / "pr_report.md").write_text(md, encoding="utf-8")
        html_path = render_match_html(out_dir)
        print(f"[match] audit: {audit['status']} — {audit['summary']}")
        print(f"[match] interactive report: {html_path}")

    print("\n" + md)
    _print_anomalies(anomalies)
    for err in errors:
        print(err, file=sys.stderr)
    return int(bool(errors or forfeits or (out_dir and audit["status"] != "PASS")))


# ---------------------------------------------------------------------------
# Match audit (`verify-games`) & interactive HTML report (`render-report`)
# ---------------------------------------------------------------------------

REPORT_TEMPLATE = Path(__file__).resolve().parent / "match_report_template.html"
REPORT_DATA_PLACEHOLDER = "/*__MOMOKU_REPORT_DATA__*/null"
PAIR_BIN_LABELS = ("LL", "LD", "WL/DD", "WD", "WW")
_FIVE_DIRS = ((1, 0), (0, 1), (1, 1), (1, -1))


def load_match_dir(out_dir: Path) -> tuple[dict[str, Any], list[dict[str, Any]], bool]:
    """Returns (meta-or-final-report, logged pairs in completion order, is_final)."""
    report_path = out_dir / "report.json"
    meta_path = out_dir / "match_meta.json"
    final = report_path.exists()
    if final:
        meta = json.loads(report_path.read_text(encoding="utf-8"))
    elif meta_path.exists():
        meta = json.loads(meta_path.read_text(encoding="utf-8"))
    else:
        raise FileNotFoundError(f"{out_dir} contains neither report.json nor match_meta.json")

    pairs: list[dict[str, Any]] = []
    games_path = out_dir / "games.jsonl"
    if games_path.exists():
        lines = games_path.read_text(encoding="utf-8").splitlines()
        for i, line in enumerate(lines):
            if not line.strip():
                continue
            try:
                pairs.append(json.loads(line))
            except json.JSONDecodeError:
                if final or i != len(lines) - 1:
                    raise
                # A live match may be mid-write on the final line; ignore it until the next render.
    return meta, pairs, final


def _forms_win(
    owner: dict[tuple[int, int], int],
    x: int,
    y: int,
    color: int,
    rule: str = DEFAULT_RULE,
) -> bool:
    eff_rule = normalize_rule(rule)
    exact_five = eff_rule == "standard" or (eff_rule == "renju" and color == 0)
    for dx, dy in _FIVE_DIRS:
        count = 1
        for sign in (-1, 1):
            xx, yy = x + dx * sign, y + dy * sign
            while owner.get((xx, yy)) == color:
                count += 1
                xx += dx * sign
                yy += dy * sign
        if count == 5 if exact_five else count >= 5:
            return True
    return False


def rejudge_game(
    game: dict[str, Any],
    opening_moves: list[str],
    draw_adj: dict[str, int] | None = None,
    rule: str = DEFAULT_RULE,
    win_adj: dict[str, int] | None = None,
) -> tuple[str | None, list[str]]:
    """Re-plays a recorded game from its raw move list and independently decides the result.

    Returns (winner, problems). The recorded `winner` field is never trusted.
    """
    eff_rule = normalize_rule(rule, context="rejudge rule")
    problems: list[str] = []
    raw = list(game.get("moves") or [])
    if raw[: len(opening_moves)] != list(opening_moves):
        problems.append("move list does not start with the logged opening")
    owner: dict[tuple[int, int], int] = {}
    winner: str | None = None
    no_legal_moves = False
    for ply, token in enumerate(raw):
        try:
            x_s, y_s = token.split(",")
            x, y = int(x_s), int(y_s)
        except (ValueError, AttributeError):
            problems.append(f"ply {ply + 1}: malformed move {token!r}")
            return None, problems
        if not (0 <= x < 15 and 0 <= y < 15):
            problems.append(f"ply {ply + 1}: move {token} is off the 15x15 board")
            return None, problems
        if (x, y) in owner:
            problems.append(f"ply {ply + 1}: move {token} lands on an occupied point")
            return None, problems
        color = ply % 2
        if eff_rule == "renju" and color == 0 and is_renju_forbidden(owner, x, y):
            problems.append(f"ply {ply + 1}: black played Renju forbidden move {token}")
            return None, problems
        owner[(x, y)] = color
        if _forms_win(owner, x, y, color, eff_rule):
            if ply < len(opening_moves):
                problems.append(f"ply {ply + 1}: opening already contains five in a row")
            elif ply != len(raw) - 1:
                problems.append(f"ply {ply + 1}: five in a row but the game continued for {len(raw) - ply - 1} more plies")
            winner = "black" if color == 0 else "white"
            break
        if eff_rule == "renju" and color == 1 and ply + 1 < 225 and not has_renju_black_legal_move(owner):
            if ply < len(opening_moves):
                problems.append(f"ply {ply + 1}: opening leaves Black with zero legal moves")
            elif ply != len(raw) - 1:
                problems.append(
                    f"ply {ply + 1}: Black had zero legal moves but the game continued for {len(raw) - ply - 1} more plies"
                )
            winner = "white"
            no_legal_moves = True
            break

    # Independently simulate win and draw adjudication from logged search telemetry when enabled.
    adj_trigger_ply: int | None = None
    adj_trigger_end: str | None = None
    win_trigger_ply: int | None = None
    win_trigger_end: str | None = None
    win_trigger_side: str | None = None
    if draw_adj is not None or win_adj is not None:
        if draw_adj is not None and len(opening_moves) > draw_adj["max_ply"]:
            problems.append(f"opening exceeds draw cap of {draw_adj['max_ply']} plies")
        draw_run, prev_decisive, adj_trigger_end = step_draw_adjudication(
            len(opening_moves), None, None, 0, draw_adj, 0
        )
        if adj_trigger_end is not None:
            adj_trigger_ply = len(opening_moves)
        win_side: str | None = None
        win_score_run = 0
        win_mate_run = 0
        search = game.get("search")
        engine_plies = len(raw) - len(opening_moves)
        if not isinstance(search, list) or len(search) != engine_plies:
            problems.append("adjudication requires aligned search telemetry")
        else:
            for idx, entry in enumerate(search):
                total_plies = len(opening_moves) + idx + 1
                mover_side = "black" if (total_plies - 1) % 2 == 0 else "white"
                if (not isinstance(entry, dict) or "score" not in entry
                        or (entry["score"] is not None and type(entry["score"]) is not int)
                        or "bound" not in entry or entry["bound"] not in (None, "u", "l")):
                    problems.append(f"ply {total_plies}: invalid score or bound in search telemetry")
                    break
                pv = entry.get("pv")
                if pv is not None and (not isinstance(pv, list) or any(not isinstance(move, str) for move in pv)):
                    problems.append(f"ply {total_plies}: invalid PV in search telemetry")
                    break
                if entry["score"] is not None and (not pv or pv[0] != raw[total_plies - 1]):
                    problems.append(f"ply {total_plies}: score requires a PV starting with the played move")
                    break
                # A five-in-a-row / no-legal-moves on the final move wins before adjudication is checked.
                if (
                    win_trigger_end is not None
                    or adj_trigger_end is not None
                    or (winner is not None and total_plies == len(raw))
                ):
                    break
                win_side, win_score_run, win_mate_run, w_trigger = step_win_adjudication(
                    total_plies,
                    mover_side,
                    entry["score"],
                    entry["bound"],
                    win_side,
                    win_score_run,
                    win_mate_run,
                    win_adj,
                )
                if w_trigger is not None:
                    win_trigger_ply = total_plies
                    win_trigger_end = w_trigger
                    win_trigger_side = win_side
                    break
                draw_run, prev_decisive, trigger = step_draw_adjudication(
                    total_plies, entry["score"], entry["bound"], draw_run, draw_adj, prev_decisive
                )
                if trigger is not None:
                    adj_trigger_ply = total_plies
                    adj_trigger_end = trigger
                    break

    if win_trigger_ply is not None and win_trigger_ply < len(raw):
        problems.append(
            f"ply {win_trigger_ply}: win adjudication ({win_trigger_end}) triggered for {win_trigger_side} "
            f"but game continued to ply {len(raw)}"
        )
    if adj_trigger_ply is not None and adj_trigger_ply < len(raw):
        problems.append(
            f"ply {adj_trigger_ply}: draw adjudication ({adj_trigger_end}) triggered but game continued to ply {len(raw)}"
        )

    if game.get("end") == "time_forfeit":
        if win_trigger_end is not None:
            problems.append("time forfeit recorded after win adjudication")
        if adj_trigger_end is not None:
            problems.append("time forfeit recorded after draw adjudication")
        to_move = "black" if len(raw) % 2 == 0 else "white"
        if winner is not None:
            problems.append("time forfeit recorded although the board already has five in a row")
        if (game.get("forfeit") or {}).get("side") != to_move:
            problems.append(f"time forfeit charged to {(game.get('forfeit') or {}).get('side')!r} but {to_move} was to move")
        winner = "white" if to_move == "black" else "black"
    elif game.get("end") in WIN_ADJUDICATION_ENDS:
        if win_adj is None:
            problems.append(f"terminal reason {game['end']!r} recorded while win adjudication is disabled")
        elif winner is not None:
            problems.append(f"win adjudication {game['end']!r} recorded although the board already has a win")
        elif adj_trigger_end is not None:
            problems.append(f"win adjudication {game['end']!r} recorded after draw adjudication")
        elif win_trigger_ply != len(raw) or win_trigger_end != game["end"]:
            problems.append(
                f"terminal reason {game['end']!r} at ply {len(raw)} does not match simulated trigger "
                f"{win_trigger_end!r} at ply {win_trigger_ply}"
            )
        else:
            winner = win_trigger_side
    elif game.get("end") in DRAW_ADJUDICATION_ENDS:
        if draw_adj is None:
            problems.append(f"terminal reason {game['end']!r} recorded while draw adjudication is disabled")
        elif winner is not None:
            problems.append(f"draw adjudication {game['end']!r} recorded although the board has five in a row")
        elif win_trigger_end is not None:
            problems.append(f"draw adjudication {game['end']!r} recorded after win adjudication")
        elif adj_trigger_ply != len(raw) or adj_trigger_end != game["end"]:
            problems.append(
                f"terminal reason {game['end']!r} at ply {len(raw)} does not match simulated trigger "
                f"{adj_trigger_end!r} at ply {adj_trigger_ply}"
            )
    elif game.get("end") == "no_legal_moves":
        if not no_legal_moves:
            problems.append("terminal reason 'no_legal_moves' recorded although legal moves remain")
        elif win_trigger_end is not None:
            problems.append("no_legal_moves recorded after win adjudication")
        elif adj_trigger_end is not None:
            problems.append("no_legal_moves recorded after draw adjudication")
    elif no_legal_moves:
        problems.append(f"terminal reason {game.get('end')!r} does not match board (no_legal_moves)")
    elif winner is None and len(raw) != 225:
        problems.append(f"game stopped at ply {len(raw)} without five in a row on a non-full board")
    elif game.get("end") is not None and game["end"] != ("five" if winner else "board_full"):
        problems.append(f"terminal reason {game['end']!r} does not match board")
    if game.get("winner") != winner:
        problems.append(f"logged winner {game.get('winner')!r} != re-judged winner {winner!r}")
    if game.get("plies") not in (None, len(raw)):
        problems.append(f"logged plies {game.get('plies')} != {len(raw)} recorded moves")
    return winner, problems


def _stage_database_copies(
    staging_stack: ExitStack,
    side_opts: dict[str, dict[str, Any]],
    expected_hashes: dict[str, Any],
    *,
    prefix: str = "momoku_db_stage_",
) -> list[tuple[str, Path, str]]:
    """Copy active DatabaseFile options into a match/replay-private verified snapshot directory."""
    staged_dir: Path | None = None
    staged: list[tuple[str, Path, str]] = []
    for side, opts in side_opts.items():
        for raw_key in list(opts.keys()):
            if str(raw_key).strip().lower() == "databasefile" and not _is_asset_option_unset(
                "DatabaseFile", opts[raw_key]
            ):
                if staged_dir is None:
                    staged_dir = Path(staging_stack.enter_context(tempfile.TemporaryDirectory(prefix=prefix)))
                src_db = Path(str(opts[raw_key]))
                asset_key = f"{side}_DatabaseFile"
                expected_sha = expected_hashes.get(f"{asset_key}_sha256")
                if not expected_sha:
                    raise ValueError(f"missing recorded SHA-256 for {asset_key}: {src_db}")
                staged_path = staged_dir / f"{side}_database.db"
                shutil.copyfile(src_db, staged_path)
                staged_sha = sha256_file(staged_path)
                if staged_sha != expected_sha:
                    raise ValueError(
                        f"{asset_key} changed while staging verified copy ({staged_sha[:12]} != {expected_sha[:12]}): {src_db}"
                    )
                opts[raw_key] = str(staged_path)
                staged.append((asset_key, staged_path, str(expected_sha)))
    return staged


def _verify_staged_database_copies(staged: list[tuple[str, Path, str]], phase: str = "match") -> list[str]:
    errs: list[str] = []
    for asset_key, staged_path, expected_sha in staged:
        try:
            if not staged_path.is_file():
                errs.append(f"{asset_key} staged copy missing after {phase}: {staged_path}")
            elif sha256_file(staged_path) != expected_sha:
                errs.append(f"{asset_key} staged copy modified during {phase}: {staged_path}")
        except OSError as exc:
            errs.append(f"{asset_key} staged copy unreadable after {phase} ({exc}): {staged_path}")
    return errs


def _resolve_replay_opts(side: str, raw_opts: dict[str, Any], meta: dict[str, Any]) -> dict[str, Any]:
    resolved = dict(raw_opts)
    weight_lookup = {opt.lower(): opt for opt in WEIGHT_ASSET_OPTIONS}
    for raw_key in list(resolved.keys()):
        val = resolved[raw_key]
        option = weight_lookup.get(str(raw_key).strip().lower())
        if option and not _is_asset_option_unset(option, val):
            pinned = meta.get(f"{side}_{option}")
            candidate = Path(str(pinned)) if pinned else Path(str(val))
            if not candidate.is_file():
                raise FileNotFoundError(f"replay {side} {option} file not found: {candidate}")
            resolved[raw_key] = str(candidate.resolve())
    return resolved


def _replay_one(
    game: dict[str, Any],
    cand_black: bool,
    meta: dict[str, Any],
    watchdog: float,
    draw_adj: dict[str, int] | None,
    rule: str = DEFAULT_RULE,
    win_adj: dict[str, int] | None = None,
) -> tuple[list[str], str, str | None]:
    base_bin, cand_bin = Path(meta["base"]), Path(meta["cand"])
    opening = [tuple(map(int, m.split(","))) for m in game["moves"][: game["opening_plies"]]]
    black_bin, white_bin = (cand_bin, base_bin) if cand_black else (base_bin, cand_bin)
    base_opts = _resolve_replay_opts("base", meta["base_options"], meta)
    cand_opts = _resolve_replay_opts("cand", meta["cand_options"], meta)
    black_opts, white_opts = (cand_opts, base_opts) if cand_black else (base_opts, cand_opts)
    replay_nodestime = int(meta.get("nodestime") or 0)
    if meta.get("mode") == "clock" and replay_nodestime > 0:
        tc_raw = meta.get("tc_ms") or [0.0, 0.0]
        replay_tc_ms = (float(tc_raw[0]), float(tc_raw[1]))
        fresh = play_single_game(
            opening, black_bin, white_bin, black_opts, white_opts, "clock", 0, 0, max(watchdog, 300.0),
            tc_ms=replay_tc_ms, draw_adj=draw_adj, rule=rule, win_adj=win_adj, nodestime=replay_nodestime,
        )
    else:
        fresh = play_single_game(
            opening, black_bin, white_bin, black_opts, white_opts, "nodes", meta["nodes"], 0, watchdog,
            draw_adj=draw_adj, rule=rule, win_adj=win_adj,
        )
    return fresh["moves"], fresh["end"], fresh["winner"]


def audit_match_dir(
    out_dir: Path,
    replay: int = 0,
    replay_workers: int = 4,
    watchdog: float = 120.0,
    expected_book: Path | None = None,
) -> dict[str, Any]:
    """Independently re-derives every number of a match from the raw per-game move logs."""
    out_dir = Path(out_dir).resolve()
    meta, pairs, final = load_match_dir(out_dir)
    initial_path = out_dir / "match_meta.json"
    initial = json.loads(initial_path.read_text(encoding="utf-8")) if initial_path.exists() else {}
    checks: list[dict[str, str]] = []

    def add(name: str, status: str, detail: str) -> None:
        checks.append({"name": name, "status": status, "detail": detail})

    rule_errors: list[str] = []
    parsed_rules: dict[str, str] = {}
    for source_name, payload in (("report", meta), ("match_meta", initial)):
        if not payload:
            continue
        try:
            parsed_rules[source_name] = normalize_rule(payload.get("rule"), context=f"{source_name} rule")
        except ValueError as exc:
            if str(exc) not in rule_errors:
                rule_errors.append(str(exc))
    if "report" in parsed_rules and "match_meta" in parsed_rules and parsed_rules["report"] != parsed_rules["match_meta"]:
        rule_errors.append(
            f"report rule {parsed_rules['report']!r} != match_meta rule {parsed_rules['match_meta']!r}"
        )
    # Non-freestyle rules were introduced with momoku-sprt-match-v3; never allow downgrading them to legacy v2.
    is_non_freestyle = any(r != "freestyle" for r in parsed_rules.values())
    ordered = ("momoku-sprt-match-v3" in (meta.get("schema"), initial.get("schema"))) or is_non_freestyle
    match_rule = parsed_rules.get("match_meta") if (ordered and final and "match_meta" in parsed_rules) else parsed_rules.get("report", DEFAULT_RULE)

    if ordered and final:
        # Older v3 headers omitted draw_adjudication / rule (implicitly freestyle).
        required_cfg_keys = set(V3_REQUIRED_CONFIG_KEYS)
        eff_mode = initial.get("mode") or meta.get("mode")
        if eff_mode == "clock":
            required_cfg_keys.update({"tc", "tc_ms", "reference_nps", "nps_probe"})
        elif eff_mode == "nodes":
            required_cfg_keys.add("nodes")
        elif eff_mode == "movetime":
            required_cfg_keys.add("movetime")
        if is_non_freestyle:
            required_cfg_keys.add("rule")
        errors = list(meta.get("run_errors") or [])
        if is_non_freestyle and meta.get("schema") != "momoku-sprt-match-v3":
            errors.append(f"{match_rule} match requires momoku-sprt-match-v3 schema, got {meta.get('schema')!r}")
        if not initial:
            errors.append("missing original match configuration")
        else:
            if is_non_freestyle and initial.get("schema") != "momoku-sprt-match-v3":
                errors.append(f"{match_rule} match_meta requires momoku-sprt-match-v3 schema, got {initial.get('schema')!r}")
            missing_initial = sorted(k for k in required_cfg_keys if k not in initial)
            if missing_initial:
                errors.append(f"original match configuration missing required field(s): {missing_initial}")
            missing_meta = sorted(k for k in required_cfg_keys if k not in meta)
            if missing_meta:
                errors.append(f"final report missing required configuration field(s): {missing_meta}")
            config_keys = initial.keys() | required_cfg_keys | {"draw_adjudication", "win_adjudication", "rule"}
            discrepancies = sorted(key for key in config_keys if meta.get(key) != initial.get(key))
            if discrepancies:
                errors.append(f"configuration changed: {discrepancies}")
            if "min_pairs" in initial and (type(initial.get("min_pairs")) is not int or initial["min_pairs"] < 0):
                errors.append(f"invalid original min_pairs: {initial.get('min_pairs')!r}")
            if "planned_pairs" in initial and (type(initial.get("planned_pairs")) is not int or initial["planned_pairs"] <= 0):
                errors.append(f"invalid original planned_pairs: {initial.get('planned_pairs')!r}")
        extra = out_dir / "unscored.jsonl"
        if extra.exists():
            if sha256_file(extra) != meta.get("unscored_sha256"):
                errors.append("unscored log hash mismatch")
            with extra.open(encoding="utf-8") as f:
                count = 0
                for line in f:
                    pair = json.loads(line)
                    if pair["pair_idx"] < len(pairs) or any(pair[k]["end"] == "time_forfeit"
                            for k in ("game_cand_black", "game_cand_white")):
                        errors.append(f"invalid unscored pair {pair['pair_idx']}")
                    count += 1
                if count != meta.get("unscored_pairs"):
                    errors.append("unscored pair count mismatch")
        elif meta.get("unscored_pairs") or meta.get("unscored_sha256"):
            errors.append("missing unscored log")
        add("run_integrity", "fail" if errors else "pass", "; ".join(errors) or "configuration and run outcomes verified")

    if ordered and final and not pairs:
        add("scored_games", "fail", "no completed pairs")

    for source_name, payload in (("report", meta), ("match_meta", initial)):
        if not payload:
            continue
        src_rule = parsed_rules.get(source_name, match_rule)
        for side_key in ("base_options", "cand_options"):
            try:
                validate_options_for_rule(
                    payload.get(side_key),
                    src_rule,
                    f"{source_name} {side_key}",
                    require_explicit_non_freestyle=True,
                )
            except ValueError as exc:
                if str(exc) not in rule_errors:
                    rule_errors.append(str(exc))
    add(
        "rule_adjudicator",
        "fail" if rule_errors else "pass",
        "; ".join(rule_errors) or f"options match {match_rule} adjudicator",
    )

    # 1. Integrity of the raw log against the frozen summary
    if final and meta.get("games_sha256"):
        actual = sha256_file(out_dir / "games.jsonl")
        if actual == meta["games_sha256"]:
            add("games_log_integrity", "pass", f"games.jsonl sha256 matches report ({actual[:12]})")
        else:
            add("games_log_integrity", "fail", f"games.jsonl sha256 {actual[:12]} != report {meta['games_sha256'][:12]}")
    elif ordered and final:
        add("games_log_integrity", "fail", "missing games digest")
    else:
        add("games_log_integrity", "skip", "match still running or legacy report without games_sha256")

    # 2. Binaries / weights / book still match the hashes recorded at match start
    hashed = [
        ("base", "base_sha256"),
        ("cand", "cand_sha256"),
        ("nnue", "nnue_sha256"),
        ("nnue_black", "nnue_black_sha256"),
        ("nnue_white", "nnue_white_sha256"),
        ("openings", "openings_sha256"),
    ]
    hashed.extend((f"{side}_bridge", f"{side}_bridge_sha256") for side in ("base", "cand"))
    hashed.extend((f"{side}_{option}", f"{side}_{option}_sha256")
                  for side in ("base", "cand") for option in WEIGHT_ASSET_OPTIONS)
    required_id_keys = [("base", "base_sha256"), ("cand", "cand_sha256"), ("openings", "openings_sha256")]
    weight_opt_map = {opt.lower(): opt for opt in WEIGHT_ASSET_OPTIONS}
    top_nnue_path = bool(meta.get("nnue"))
    top_nnue_sha = bool(meta.get("nnue_sha256"))
    top_pair_path = bool(meta.get("nnue_black")) or bool(meta.get("nnue_white"))
    top_pair_sha = bool(meta.get("nnue_black_sha256")) or bool(meta.get("nnue_white_sha256"))
    side_asset_keys_required: set[str] = set()
    db_opt_errors: list[str] = []
    for side_name, side_opts in (("base", meta.get("base_options")), ("cand", meta.get("cand_options"))):
        if not isinstance(side_opts, dict):
            continue
        try:
            side_canon = canonicalize_uci_options(side_opts, f"{side_name}_options")
            db_opt_errors.extend(_validate_database_opts(side_canon, f"{side_name}_options", forbid_database=False))
        except ValueError as exc:
            db_opt_errors.append(str(exc))
        for raw_k, raw_v in side_opts.items():
            opt_name = weight_opt_map.get(str(raw_k).strip().lower())
            if not opt_name or _is_asset_option_unset(opt_name, raw_v):
                continue
            if opt_name == "NNUEFile":
                if not top_nnue_path or str(raw_v) != str(meta.get("nnue")):
                    side_asset_keys_required.add(f"{side_name}_{opt_name}")
            elif opt_name == "NNUEBlackFile":
                if not meta.get("nnue_black") or str(raw_v) != str(meta.get("nnue_black")):
                    side_asset_keys_required.add(f"{side_name}_{opt_name}")
            elif opt_name == "NNUEWhiteFile":
                if not meta.get("nnue_white") or str(raw_v) != str(meta.get("nnue_white")):
                    side_asset_keys_required.add(f"{side_name}_{opt_name}")
            else:
                side_asset_keys_required.add(f"{side_name}_{opt_name}")
    uses_common_nnue = top_nnue_path or top_nnue_sha
    uses_pair_nnue = top_pair_path or top_pair_sha
    if uses_common_nnue:
        required_id_keys.append(("nnue", "nnue_sha256"))
    if uses_pair_nnue:
        required_id_keys.extend([("nnue_black", "nnue_black_sha256"), ("nnue_white", "nnue_white_sha256")])
    missing_identity: list[str] = list(db_opt_errors)
    for err in validate_nnue_report_fields(meta, require_sha_if_path=ordered, context="match report"):
        missing_identity.append(err)
    if ordered:
        for key, sha_key in required_id_keys:
            if not _is_valid_sha256(meta.get(sha_key)):
                if sha_key not in missing_identity:
                    missing_identity.append(sha_key)
        for asset_key in sorted(side_asset_keys_required):
            asset_sha_key = f"{asset_key}_sha256"
            if not meta.get(asset_key) or not _is_valid_sha256(meta.get(asset_sha_key)):
                if asset_sha_key not in missing_identity:
                    missing_identity.append(asset_sha_key)
    present, missing, mismatched, unreadable = [], [], [], []
    verified_keys: set[str] = set()
    for key, sha_key in hashed:
        if not meta.get(key) and not meta.get(sha_key):
            continue
        if meta.get(key) and not _is_valid_sha256(meta.get(sha_key)):
            if sha_key not in missing_identity:
                missing_identity.append(sha_key)
            continue
        if not meta.get(key):
            missing.append(key)
            continue
        path = Path(meta[key])
        try:
            exists = path.exists()
        except OSError as exc:
            unreadable.append(f"{key} ({exc})")
            continue
        if not exists:
            missing.append(key)
            continue
        try:
            actual_sha = sha256_file(path)
        except OSError as exc:
            unreadable.append(f"{key} ({exc})")
            continue
        if actual_sha != meta[sha_key]:
            mismatched.append(key)
        else:
            present.append(key)
            verified_keys.add(key)
    if missing_identity:
        add("artifact_hashes", "fail", f"missing or invalid sha256 identity: {', '.join(missing_identity)}")
    elif unreadable:
        add("artifact_hashes", "fail", f"failed to read recorded files: {', '.join(unreadable)}")
    elif mismatched:
        add("artifact_hashes", "fail", f"files changed since the match: {', '.join(mismatched)}")
    elif present:
        add("artifact_hashes", "pass", f"sha256 verified: {', '.join(present)}" + (f"; not on this host: {', '.join(missing)}" if missing else ""))
    else:
        add("artifact_hashes", "skip", "recorded binaries/book are not available on this host")

    # 3. Opening provenance: the seeded schedule must reproduce every logged opening (no cherry-picking)
    book_path = Path(meta["openings"]) if meta.get("openings") else None
    schedule: list[dict[str, Any]] | None = None
    schedule_errors: list[str] = []
    if expected_book is not None:
        try:
            if not expected_book.is_file():
                schedule_errors.append(f"expected opening book unavailable: {expected_book}")
                book_path = None
            elif sha256_file(expected_book) != meta.get("openings_sha256"):
                schedule_errors.append(f"openings_sha256 does not match expected book {expected_book.name}")
                book_path = None
            else:
                book_path = expected_book
        except OSError as exc:
            schedule_errors.append(f"failed to read expected opening book {expected_book}: {exc}")
            book_path = None
    else:
        try:
            book_missing = not book_path or not book_path.exists()
        except OSError as exc:
            schedule_errors.append(f"failed to inspect opening book {book_path}: {exc}")
            book_path = None
            book_missing = False
        if book_missing and meta.get("openings_sha256"):
            for public in _all_public_opening_books():
                try:
                    if public.is_file() and sha256_file(public) == meta.get("openings_sha256"):
                        book_path = public
                        break
                except OSError:
                    continue
    book_verified = False
    if book_path is not None:
        try:
            book_verified = book_path.exists() and sha256_file(book_path) == meta.get("openings_sha256")
        except OSError as exc:
            schedule_errors.append(f"failed to read opening book {book_path}: {exc}")
    if book_verified and book_path is not None:
        try:
            book_data = json.loads(book_path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as exc:
            schedule_errors.append(f"failed to parse opening book {book_path}: {exc}")
            book_data = None
    else:
        book_data = None
    if book_data is not None:
        raw_book_rule = book_data.get("rule")
        if raw_book_rule is None:
            if expected_book is not None and match_rule != "freestyle":
                schedule_errors.append(
                    f"opening book {book_path.name} must explicitly declare rule={match_rule!r}"
                )
        else:
            try:
                book_rule = normalize_rule(raw_book_rule, context=f"opening book {book_path.name} rule")
                if book_rule != match_rule:
                    schedule_errors.append(
                        f"opening book {book_path.name} declares rule={book_rule!r} != match rule {match_rule!r}"
                    )
            except ValueError as exc:
                schedule_errors.append(str(exc))
        book_openings = list(book_data["openings"])
        raw_seed = meta.get("seed")
        if "seed" not in meta or isinstance(raw_seed, (list, dict, set)) or raw_seed is None:
            schedule_errors.append(f"missing or invalid seed ({raw_seed!r})")
        else:
            try:
                random.Random(raw_seed).shuffle(book_openings)
                schedule = book_openings
            except TypeError:
                schedule_errors.append(f"invalid seed ({raw_seed!r})")
    seen_idx: set[int] = set()
    for pr in pairs:
        idx = pr["pair_idx"]
        if idx in seen_idx:
            schedule_errors.append(f"pair_idx {idx} logged twice")
        seen_idx.add(idx)
        if schedule is not None:
            expected = schedule[idx % len(schedule)]
            if pr["opening_id"] != expected["id"] or list(pr["opening_moves"]) != list(expected["moves"]):
                schedule_errors.append(f"pair_idx {idx}: opening {pr['opening_id']} != seeded schedule {expected['id']}")
    raw_planned_sched = meta.get("planned_pairs")
    if "planned_pairs" in meta:
        if type(raw_planned_sched) is not int or raw_planned_sched <= 0:
            schedule_errors.append(f"invalid planned_pairs ({raw_planned_sched!r})")
        elif any(type(idx) is not int or not 0 <= idx < raw_planned_sched for idx in seen_idx):
            schedule_errors.append("pair index outside planned schedule")
    if schedule_errors:
        add("opening_schedule", "fail", "; ".join(schedule_errors[:5]))
    elif schedule is not None:
        add("opening_schedule", "pass", f"all {len(pairs)} openings match seed {meta['seed']} shuffle of {book_path.name}")
    else:
        add("opening_schedule", "skip", "opening book unavailable on this host; only the duplicate check was performed")

    raw_workers = meta.get("workers")
    if raw_workers is None:
        workers = 1
    elif type(raw_workers) is int and raw_workers > 0:
        workers = raw_workers
    else:
        workers = 1
        add("pair_completeness", "fail", f"invalid workers ({raw_workers!r})")
        raw_workers = None
    if not any(c["name"] == "pair_completeness" for c in checks):
        if ordered:
            count = len(pairs)
            raw_planned = meta.get("planned_pairs")
            if type(raw_planned) is not int or raw_planned <= 0:
                add("pair_completeness", "fail", f"missing or invalid planned_pairs ({raw_planned!r})")
            else:
                planned = int(raw_planned)
                complete = 0 < count <= planned and all(p.get("pair_idx") == i and p.get("seq") == i + 1 for i, p in enumerate(pairs))
                if final and isinstance(meta.get("sprt"), dict) and meta["sprt"].get("status") == "INCONCLUSIVE":
                    complete = complete and count == planned
                add("pair_completeness", "pass" if complete else "fail", f"{count} pairs checked against the scheduled prefix of {planned}")
        elif seen_idx:
            gap_count = max(seen_idx) + 1 - len(seen_idx)
            raw_planned = meta.get("planned_pairs")
            planned = raw_planned if type(raw_planned) is int and raw_planned > 0 else 0
            ran_to_end = final and isinstance(meta.get("sprt"), dict) and meta["sprt"].get("status") == "INCONCLUSIVE" and planned > 0
            if gap_count > max(0, workers - 1) or (ran_to_end and len(seen_idx) != planned):
                add("pair_completeness", "fail", f"{gap_count} scheduled pairs missing from the log")
            else:
                add("pair_completeness", "pass", f"{len(seen_idx)} pairs logged; {gap_count} in-flight pairs dropped at the stop point (<= workers-1)")
        else:
            add("pair_completeness", "skip", "no pairs logged yet")

    # 4. Re-judge every game from raw moves & recompute pentanomial / W-D-L
    pentanomial = [0, 0, 0, 0, 0]
    wins = draws = losses = 0
    game_errors: list[str] = []
    budget_errors: list[str] = []
    telemetry_games = 0
    forfeits: list[str] = []
    nodes_mode = meta.get("mode") == "nodes"
    clock_mode = meta.get("mode") == "clock"
    raw_meta_nodestime = meta.get("nodestime")
    nodestime_val = 0
    if raw_meta_nodestime is not None:
        if isinstance(raw_meta_nodestime, bool) or not isinstance(raw_meta_nodestime, int) or not 0 <= raw_meta_nodestime <= MAX_NODESTIME:
            budget_errors.append(f"invalid nodestime metadata {raw_meta_nodestime!r}")
        else:
            nodestime_val = raw_meta_nodestime
            if nodestime_val > 0 and not clock_mode:
                budget_errors.append(f"nodestime={nodestime_val} requires clock mode")
    tc_base, tc_inc = (meta.get("tc_ms") or [0.0, 0.0])
    limit_ms = movetime_limit_s(int(meta.get("movetime") or 0)) * 1000.0
    draw_config_error = None
    win_config_error = None
    try:
        if not ordered and any(record.get("draw_adjudication") is not None for record in (initial, meta)):
            raise ValueError("legacy match records do not support early draw adjudication")
        draw_adj = normalize_draw_adjudication(meta.get("draw_adjudication"))
        if ordered and final:
            # Re-judge and replay with the rules in force at the start of the match.
            draw_adj = normalize_draw_adjudication(initial.get("draw_adjudication"))
    except (KeyError, TypeError, ValueError) as exc:
        draw_adj = None
        draw_config_error = f"invalid draw_adjudication config: {exc}"
        game_errors.append(draw_config_error)
    try:
        if not ordered and any(record.get("win_adjudication") is not None for record in (initial, meta)):
            raise ValueError("legacy match records do not support early win adjudication")
        win_adj = normalize_win_adjudication(meta.get("win_adjudication"))
        if ordered and final:
            win_adj = normalize_win_adjudication(initial.get("win_adjudication"))
    except (KeyError, TypeError, ValueError) as exc:
        win_adj = None
        win_config_error = f"invalid win_adjudication config: {exc}"
        game_errors.append(win_config_error)
    for pr in pairs:
        pts: list[int] = []
        for key, cand_color in (("game_cand_black", "black"), ("game_cand_white", "white")):
            game = pr[key]
            winner, problems = rejudge_game(
                game, pr["opening_moves"], draw_adj=draw_adj, rule=match_rule, win_adj=win_adj
            )
            if winner is None and len(game["moves"]) == len(pr["opening_moves"]):
                problems.append("scored draw without an engine move after the opening")
            game_errors.extend(f"pair {pr['pair_idx']} {key}: {p}" for p in problems)
            pts.append(cand_points({"winner": winner}, cand_color))
            search = game.get("search")
            if not isinstance(search, list):
                if ordered or search is not None:
                    budget_errors.append(f"pair {pr['pair_idx']} {key}: missing or invalid telemetry")
            else:
                telemetry_games += 1
                if game.get("opening_plies") != len(pr["opening_moves"]) or len(search) != len(game["moves"]) - len(pr["opening_moves"]):
                    budget_errors.append(f"pair {pr['pair_idx']} {key}: telemetry not aligned with engine moves")
                clk = {"black": float(tc_base), "white": float(tc_base)}
                for k, s in enumerate(search):
                    if not isinstance(s, dict):
                        budget_errors.append(f"pair {pr['pair_idx']} {key} move {k + 1}: invalid telemetry")
                        continue
                    for int_field in ("depth", "seldepth", "nodes", "score"):
                        val = s.get(int_field)
                        if val is not None:
                            if type(val) is not int or (int_field != "score" and val < 0):
                                budget_errors.append(f"pair {pr['pair_idx']} {key} move {k + 1}: invalid {int_field} {val!r}")
                    ms_val = s.get("ms")
                    if ordered and (isinstance(ms_val, bool) or not isinstance(ms_val, (int, float)) or not math.isfinite(ms_val) or ms_val < 0):
                        budget_errors.append(f"pair {pr['pair_idx']} {key}: invalid elapsed time")
                        continue
                    if clock_mode:
                        tolerance = (0.00006 * (k + 1) + 0.0002) if ordered else (0.06 * (k + 1) + 0.2)
                        clk_val = s.get("clock")
                        if ordered and (isinstance(clk_val, bool) or not isinstance(clk_val, (int, float)) or not math.isfinite(clk_val)):
                            budget_errors.append(f"pair {pr['pair_idx']} {key}: invalid clock")
                            continue
                        side = "black" if (len(pr["opening_moves"]) + k) % 2 == 0 else "white"
                        if nodestime_val > 0:
                            node_val = s.get("nodes")
                            if type(node_val) is not int or node_val < 0:
                                budget_errors.append(f"pair {pr['pair_idx']} {key} move {k + 1}: missing valid nodes in nodestime mode")
                                continue
                            spent_ms = float(node_val) / float(nodestime_val)
                            vms = s.get("virtual_ms")
                            if vms is not None and (
                                isinstance(vms, bool)
                                or not isinstance(vms, (int, float))
                                or not math.isfinite(float(vms))
                                or not math.isclose(float(vms), spent_ms, rel_tol=0, abs_tol=0.001)
                            ):
                                budget_errors.append(
                                    f"pair {pr['pair_idx']} {key} move {k + 1}: logged virtual_ms {vms!r} != {spent_ms:.4f}"
                                )
                            clk[side] -= spent_ms
                        else:
                            clk[side] -= float(s.get("ms") or 0.0)
                        if clk[side] < -tolerance:
                            budget_errors.append(f"pair {pr['pair_idx']} {key} move {k + 1}: clock below zero but no forfeit called")
                        clk[side] += tc_inc
                        if s.get("clock") is not None and abs(float(s["clock"]) - clk[side]) > tolerance:
                            budget_errors.append(f"pair {pr['pair_idx']} {key} move {k + 1}: logged clock {s['clock']} != replayed {clk[side]:.1f}")
                    if nodes_mode:
                        meta_nodes = meta.get("nodes")
                        node_val = s.get("nodes")
                        if type(meta_nodes) is not int or meta_nodes <= 0:
                            budget_errors.append(f"pair {pr['pair_idx']} {key}: invalid nodes budget {meta_nodes!r}")
                        elif type(node_val) is not int or not 0 <= node_val <= meta_nodes:
                            budget_errors.append(f"pair {pr['pair_idx']} {key} move {k + 1}: nodes {node_val!r} > {meta_nodes}")
                    if meta.get("mode") == "movetime":
                        ms_check = s.get("ms", 0)
                        if isinstance(ms_check, bool) or not isinstance(ms_check, (int, float)) or ms_check > limit_ms:
                            budget_errors.append(f"pair {pr['pair_idx']} {key} move {k + 1}: {ms_check!r} ms > {limit_ms:.0f} ms")
            if game.get("end") == "time_forfeit":
                ff = game.get("forfeit") or {}
                forfeits.append(f"pair {pr['pair_idx']} {key}: {ff.get('side')} flagged ({ff.get('ms')} ms used, {ff.get('clock_before')} ms left)")
                if clock_mode and isinstance(search, list):
                    side = ff.get("side")
                    if side in clk and abs(float(ff.get("clock_before", -1)) - clk[side]) > 0.06 * (len(search) + 1) + 0.2:
                        budget_errors.append(f"pair {pr['pair_idx']} {key}: forfeit clock {ff.get('clock_before')} != replayed {clk[side]:.1f}")
                    if float(ff.get("clock_before", 0)) - float(ff.get("ms", 0)) >= 0:
                        budget_errors.append(f"pair {pr['pair_idx']} {key}: forfeit declared although the clock did not run out")
        pair_bin = pts[0] + pts[1]
        if pair_bin != pr.get("pair_bin"):
            game_errors.append(f"pair {pr['pair_idx']}: logged bin {pr.get('pair_bin')} != re-judged {pair_bin}")
        if (pr["cand_wins"], pr["draws"], pr["cand_losses"]) != (pts.count(2), pts.count(1), pts.count(0)):
            game_errors.append(f"pair {pr['pair_idx']}: incorrect W/D/L")
        pentanomial[pair_bin] += 1
        wins += sum(p == 2 for p in pts)
        draws += sum(p == 1 for p in pts)
        losses += sum(p == 0 for p in pts)
    n_games = 2 * len(pairs)
    if game_errors:
        add("game_rejudge", "fail", f"{len(game_errors)} problems: " + "; ".join(game_errors[:5]))
    else:
        add("game_rejudge", "pass" if pairs else "skip", f"{n_games} games re-played from raw moves: legal, correctly terminated, results match")
    if budget_errors:
        add("search_budget", "fail", f"{len(budget_errors)} violations: " + "; ".join(budget_errors[:5]))
    elif telemetry_games:
        if clock_mode:
            if nodestime_val > 0:
                budget = (
                    f"the {meta.get('tc')} virtual clock (nodestime={nodestime_val} nodes/ms, "
                    f"{tc_base / 1000:.3g}+{tc_inc / 1000:.3g}s), replayed move by move from node counts"
                )
            else:
                budget = f"the {meta.get('tc')} clock (scaled {tc_base / 1000:.3g}+{tc_inc / 1000:.3g}s), replayed move by move"
        else:
            budget = f"nodes <= {meta['nodes']}" if nodes_mode else f"wall time <= {limit_ms:.0f} ms"
        add("search_budget", "pass", f"every engine move in {telemetry_games} games respected {budget}")
    else:
        add("search_budget", "skip", "legacy log without per-move telemetry")

    if clock_mode:
        if forfeits:
            add("time_forfeits", "fail", f"{len(forfeits)} game(s) lost on time (zero-fault policy): " + "; ".join(forfeits[:5]))
        else:
            add("time_forfeits", "pass" if pairs else "skip", f"no time forfeits in {n_games} games")

    # 5. Recompute SPRT statistics & the stopping rule from the re-judged results
    def _is_finite_num(v: Any) -> bool:
        return not isinstance(v, bool) and isinstance(v, (int, float)) and math.isfinite(float(v))

    sprt_param_errors: list[str] = []
    for k in ("elo0", "elo1", "alpha", "beta"):
        if k not in meta or not _is_finite_num(meta.get(k)):
            sprt_param_errors.append(f"missing or invalid {k} ({meta.get(k)!r})")
    raw_min_pairs = meta.get("min_pairs")
    if raw_min_pairs is None:
        min_pairs_int = 0
        if ordered:
            sprt_param_errors.append("missing min_pairs")
    elif type(raw_min_pairs) is int and raw_min_pairs >= 0:
        min_pairs_int = raw_min_pairs
    else:
        min_pairs_int = 0
        sprt_param_errors.append(f"invalid min_pairs ({raw_min_pairs!r})")

    recomputed = None
    if sprt_param_errors:
        add("sprt_recompute", "fail", "; ".join(sprt_param_errors))
        add("stopping_rule", "fail", "cannot verify stopping rule without valid SPRT parameters")
    else:
        elo0, elo1, alpha, beta = float(meta["elo0"]), float(meta["elo1"]), float(meta["alpha"]), float(meta["beta"])
        recomputed = compute_pentanomial_sprt(pentanomial, wins, draws, losses, elo0, elo1, alpha, beta)
        if final:
            rep = meta.get("sprt") if isinstance(meta.get("sprt"), dict) else {}
            expected_status = recomputed.status if recomputed.status != "running" else "INCONCLUSIVE"
            if ordered and recomputed.pairs < min_pairs_int:
                expected_status = "INCONCLUSIVE"
            if ordered and (forfeits or meta.get("run_errors")):
                expected_status = "INVALID"
            diffs = []
            if ordered and (
                rep.get("games") != n_games
                or rep.get("pairs") != len(pairs)
                or meta.get("time_forfeits") != len(forfeits)
                or "min_pairs" not in meta
            ):
                diffs.append("reported sample, min_pairs, or time-forfeit count mismatch")
            if rep.get("pentanomial") != pentanomial or [rep.get("wins"), rep.get("draws"), rep.get("losses")] != [wins, draws, losses]:
                diffs.append(f"counts {rep.get('pentanomial')} vs {pentanomial}")
            for key in ("llr", "elo", "elo_err95", "los", "score", "nelo", "lower_bound", "upper_bound"):
                if not _is_finite_num(rep.get(key)) or not math.isclose(float(rep[key]), float(getattr(recomputed, key)), rel_tol=0, abs_tol=1e-6):
                    diffs.append(f"{key} {rep.get(key)!r} vs {getattr(recomputed, key):.6f}")
            if rep.get("status") != expected_status:
                diffs.append(f"status {rep.get('status')} vs {expected_status}")
            if diffs:
                add("sprt_recompute", "fail", "; ".join(diffs))
            else:
                add("sprt_recompute", "pass", f"LLR {recomputed.llr:+.3f}, Elo {recomputed.elo:+.2f} ± {recomputed.elo_err95:.2f}, status {expected_status} reproduced exactly")
        else:
            add("sprt_recompute", "skip", f"match running: LLR {recomputed.llr:+.3f} after {recomputed.pairs} pairs")

        first_cross = None
        run_p, run_w, run_d, run_l = [0, 0, 0, 0, 0], 0, 0, 0
        for k, pr in enumerate(pairs):
            run_p[pr["pair_bin"]] += 1
            run_w += pr["cand_wins"]
            run_d += pr["draws"]
            run_l += pr["cand_losses"]
            st = compute_pentanomial_sprt(run_p, run_w, run_d, run_l, elo0, elo1, alpha, beta)
            if st.status != "running" and st.pairs >= min_pairs_int:
                first_cross = k + 1
                break
        if first_cross is None:
            add("stopping_rule", "pass" if pairs else "skip", "LLR never crossed a bound; no early stop taken")
        elif ordered:
            add("stopping_rule", "pass" if first_cross == len(pairs) else "fail", f"first crossing at {first_cross}, logged {len(pairs)}")
        elif len(pairs) - first_cross < workers:
            add("stopping_rule", "pass", f"first bound crossing at pair {first_cross}; stopped within the same completion batch")
        else:
            add("stopping_rule", "fail", f"LLR crossed a bound at pair {first_cross} but {len(pairs) - first_cross} more pairs were logged")

    # 6. Optional determinism replay: fixed-node games must be bit-exact reproducible by the hashed binaries
    replayed = 0
    if replay > 0:
        required_verified = {"base", "cand", "openings"} | ({"nnue"} if uses_common_nnue else set()) | side_asset_keys_required
        artifacts_ok = (
            "artifact_hashes" in {c["name"] for c in checks if c["status"] == "pass"}
            and not missing
            and not missing_identity
            and not mismatched
            and required_verified.issubset(verified_keys)
        )
        if not (nodes_mode or (clock_mode and nodestime_val > 0)):
            add("determinism_replay", "skip", "only fixed-node or nodestime matches are deterministic")
        elif draw_config_error or win_config_error:
            add("determinism_replay", "skip", draw_config_error or win_config_error)
        elif not artifacts_ok:
            add("determinism_replay", "skip", "binaries / weights / book not all present with verified sha256")
        else:
            pool_items = [(pr, key == "game_cand_black", pr[key]) for pr in pairs for key in ("game_cand_black", "game_cand_white")]
            sample = random.Random(20261201).sample(pool_items, min(replay, len(pool_items)))
            game_mismatches: list[str] = []
            asset_errors: list[str] = []
            games_attempted = 0
            games_matched = 0
            with ExitStack() as replay_stack:
                replay_meta = dict(meta)
                staged_replay_dbs: list[tuple[str, Path, str]] = []
                try:
                    replay_base_opts = _resolve_replay_opts("base", meta["base_options"], meta)
                    replay_cand_opts = _resolve_replay_opts("cand", meta["cand_options"], meta)
                    staged_replay_dbs = _stage_database_copies(
                        replay_stack,
                        {"base": replay_base_opts, "cand": replay_cand_opts},
                        meta,
                        prefix="momoku_replay_db_",
                    )
                    replay_meta["base_options"] = replay_base_opts
                    replay_meta["cand_options"] = replay_cand_opts
                    for asset_key, staged_path, _sha in staged_replay_dbs:
                        replay_meta[asset_key] = str(staged_path)
                except (OSError, ValueError) as exc:
                    asset_errors.append(f"replay database staging failed: {exc}")

                if not asset_errors:
                    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, replay_workers)) as pool:
                        if match_rule == "freestyle" and win_adj is None:
                            futs = {
                                pool.submit(_replay_one, g, cb, replay_meta, watchdog, draw_adj): (pr, cb, g)
                                for pr, cb, g in sample
                            }
                        elif win_adj is None:
                            futs = {
                                pool.submit(_replay_one, g, cb, replay_meta, watchdog, draw_adj, rule=match_rule): (pr, cb, g)
                                for pr, cb, g in sample
                            }
                        else:
                            futs = {
                                pool.submit(
                                    _replay_one, g, cb, replay_meta, watchdog, draw_adj, rule=match_rule, win_adj=win_adj
                                ): (pr, cb, g)
                                for pr, cb, g in sample
                            }
                        for fut in concurrent.futures.as_completed(futs):
                            pr, cb, g = futs[fut]
                            label = f"pair {pr['pair_idx']} cand-{'black' if cb else 'white'}"
                            games_attempted += 1
                            try:
                                replay_res = fut.result()
                                moves, end = replay_res[0], replay_res[1]
                                has_replay_winner = len(replay_res) >= 3
                                replay_winner = replay_res[2] if has_replay_winner else None
                            except Exception as exc:
                                game_mismatches.append(f"{label}: replay failed: {exc}")
                                continue
                            replayed += 1
                            if moves != g["moves"]:
                                div = next((i for i, (a, b) in enumerate(zip(moves, g["moves"])) if a != b), min(len(moves), len(g["moves"])))
                                game_mismatches.append(f"{label} diverges at ply {div + 1}")
                            elif (ordered or draw_adj is not None or win_adj is not None or "end" in g) and end != g.get("end"):
                                game_mismatches.append(f"{label}: logged end {g.get('end')!r}, replayed {end!r}")
                            elif has_replay_winner and (ordered or win_adj is not None or "winner" in g) and replay_winner != g.get("winner"):
                                game_mismatches.append(
                                    f"{label}: logged winner {g.get('winner')!r}, replayed {replay_winner!r}"
                                )
                            else:
                                games_matched += 1
                    asset_errors.extend(_verify_staged_database_copies(staged_replay_dbs, phase="replay"))
            if asset_errors or game_mismatches:
                detail_parts: list[str] = []
                if games_attempted == 0 and asset_errors:
                    detail_parts.append(f"replay not started (0/{len(sample)} games attempted)")
                elif game_mismatches:
                    detail_parts.append(
                        f"{len(game_mismatches)}/{len(sample)} games not reproduced "
                        f"({games_matched}/{games_attempted} attempted matched)"
                    )
                else:
                    detail_parts.append(
                        f"{games_matched}/{len(sample)} games matched, but replay asset verification failed"
                    )
                if asset_errors:
                    detail_parts.append("asset errors: " + "; ".join(asset_errors[:3]))
                if game_mismatches:
                    detail_parts.append("game mismatches: " + "; ".join(game_mismatches[:5]))
                add("determinism_replay", "fail", "; ".join(detail_parts))
            else:
                add("determinism_replay", "pass",
                    f"{replayed} sampled games reproduced with matching moves and recorded end reasons")

    failed = [c for c in checks if c["status"] == "fail"]
    passed = [c for c in checks if c["status"] == "pass"]
    status = "FAIL" if failed else ("PASS" if final else "PARTIAL")
    summary = (
        f"{len(passed)} passed, {len(failed)} failed, {len(checks) - len(passed) - len(failed)} skipped; "
        f"{n_games} games re-judged" + (f", {replayed} replayed" if replayed else "")
    )
    return {
        "schema": "momoku-match-audit-v1",
        "status": status,
        "summary": summary,
        "audited_at": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "audit_host": platform.node(),
        "games_sha256": sha256_file(out_dir / "games.jsonl") if (out_dir / "games.jsonl").exists() else None,
        "games_replayed": replayed,
        "checks": checks,
        "recomputed": dataclasses.asdict(recomputed) if recomputed is not None else None,
    }


def _compact_game(game: dict[str, Any], cand_black: bool) -> dict[str, Any]:
    search = game.get("search")
    return {
        "cb": cand_black,
        "w": {"black": "b", "white": "w"}.get(game.get("winner")),
        "op": game.get("opening_plies", 0),
        "e": game.get("end"),
        "ff": game.get("forfeit"),
        "mv": [list(map(int, m.split(","))) for m in game["moves"]],
        "s": None
        if not isinstance(search, list) or not all(isinstance(s, dict) for s in search)
        else [
            [
                s.get("depth"), s.get("seldepth"), s.get("score"), s.get("bound"), s.get("nodes"), s.get("ms"),
                " ".join(map(str, s["pv"])) if isinstance(s.get("pv"), list) else "", s.get("clock"),
            ]
            for s in search
        ],
    }


def render_match_html(out_dir: Path) -> Path:
    """Writes a self-contained interactive report.html (charts + 15x15 replay) next to games.jsonl."""
    out_dir = Path(out_dir).resolve()
    meta, pairs, final = load_match_dir(out_dir)
    elo0, elo1, alpha, beta = meta["elo0"], meta["elo1"], meta["alpha"], meta["beta"]

    trajectory = []
    pent, w, d, l = [0, 0, 0, 0, 0], 0, 0, 0
    stats = compute_pentanomial_sprt(pent, w, d, l, elo0, elo1, alpha, beta)
    for pr in pairs:
        pent[pr["pair_bin"]] += 1
        w += pr["cand_wins"]
        d += pr["draws"]
        l += pr["cand_losses"]
        stats = compute_pentanomial_sprt(pent, w, d, l, elo0, elo1, alpha, beta)
        trajectory.append([stats.pairs, round(stats.llr, 4), round(stats.elo, 3), round(stats.elo_err95, 3)])

    audit = None
    audit_path = out_dir / "audit.json"
    if final and audit_path.exists():
        audit = json.loads(audit_path.read_text(encoding="utf-8"))

    anomalies = summarize_match_anomalies(pairs, tc_ms=meta.get("tc_ms"))
    anoms_compact = {
        "high_count": anomalies["high_count"],
        "warn_count": anomalies["warn_count"],
        "total_warnings": anomalies["total_warnings"],
        "kind_counts": anomalies["kind_counts"],
        "warnings": anomalies["warnings"],
        "game_events": [{k: v for k, v in e.items() if k != "moves"} for e in anomalies["game_events"]],
    }
    flagged_pairs: dict[int, int] = {}
    for ev in anomalies["game_events"]:
        pidx = int(ev.get("pair_idx", -1))
        sev_rank = 2 if ev.get("severity") == "high" else 1
        if sev_rank > flagged_pairs.get(pidx, 0):
            flagged_pairs[pidx] = sev_rank

    data = {
        "generated_at": time.strftime("%Y-%m-%d %H:%M:%S"),
        "live": not final,
        "dir": str(out_dir),
        "meta": {k: v for k, v in meta.items() if k not in ("sprt", "anomalies")},
        "sprt": meta["sprt"] if final else dataclasses.asdict(stats),
        "trajectory": trajectory,
        "audit": audit,
        "anomalies": anoms_compact,
        "pairs": [
            {
                "idx": pr["pair_idx"],
                "seq": pr.get("seq", k + 1),
                "id": pr["opening_id"],
                "bin": pr["pair_bin"],
                "t": pr.get("elapsed_s"),
                "anom": flagged_pairs.get(int(pr["pair_idx"]), 0),
                "g": [_compact_game(pr["game_cand_black"], True), _compact_game(pr["game_cand_white"], False)],
            }
            for k, pr in enumerate(pairs)
        ],
    }
    payload = json.dumps(data, separators=(",", ":"), ensure_ascii=False).replace("</", "<\\/")
    html = REPORT_TEMPLATE.read_text(encoding="utf-8").replace(REPORT_DATA_PLACEHOLDER, payload)
    target = out_dir / "report.html"
    tmp = out_dir / f".report.{os.getpid()}.html.tmp"
    tmp.write_text(html, encoding="utf-8")
    os.replace(tmp, target)
    return target


def _print_audit(audit: dict[str, Any]) -> None:
    icons = {"pass": "PASS", "fail": "FAIL", "skip": "skip"}
    print(f"\n=== Match audit: {audit['status']} ===")
    for c in audit["checks"]:
        print(f"  [{icons[c['status']]:>4}] {c['name']:<20} {c['detail']}")
    print(f"  -> {audit['summary']}")


def cmd_verify_games(args: argparse.Namespace) -> int:
    out_dir = Path(args.dir).resolve()
    audit = audit_match_dir(out_dir, replay=args.replay, replay_workers=args.workers, watchdog=args.watchdog)
    _print_audit(audit)
    try:
        meta_v, pairs, _ = load_match_dir(out_dir)
        _print_anomalies(summarize_match_anomalies(pairs, tc_ms=meta_v.get("tc_ms")))
    except Exception:
        pass
    if not args.no_write and (out_dir / "report.json").exists():
        (out_dir / "audit.json").write_text(json.dumps(audit, indent=2) + "\n", encoding="utf-8")
        print(f"  audit.json + report.html refreshed: {render_match_html(out_dir)}")
    return 0 if audit["status"] == "PASS" else 1


def cmd_render_report(args: argparse.Namespace) -> int:
    path = render_match_html(Path(args.dir))
    print(f"Interactive report: {path}")
    return 0


# ---------------------------------------------------------------------------
# Built-in SPSA Parameter Tuner (Stockfish-style)
# ---------------------------------------------------------------------------


def query_tuneparams(binary: Path, rule: str = DEFAULT_RULE) -> list[dict[str, Any]]:
    eff_rule = normalize_rule(rule, context="tuneparams rule")
    eng = UciEngine(binary, timeout=15.0)
    try:
        if eff_rule != "freestyle":
            eng.configure({"Rule": eff_rule})
        eng.send("tuneparams")
        line = eng._lines.get(timeout=5.0)[0]
        assert line is not None
        return json.loads(line)
    finally:
        eng.close()


def check_disjoint_openings(openings: list[dict[str, Any]], other: Path) -> None:
    def position_key(op: dict[str, Any]):
        return d4_canonical_key([tuple(map(int, move.split(","))) for move in op["moves"]])

    excluded = {position_key(op) for op in json.loads(other.read_text(encoding="utf-8"))["openings"]}
    if any(position_key(op) in excluded for op in openings):
        raise ValueError(f"opening set overlaps {other.name} under board symmetries")


def cmd_spsa(args: argparse.Namespace) -> int:
    engine_bin = Path(args.engine).resolve()
    rule = normalize_rule(getattr(args, "rule", DEFAULT_RULE), context="--rule")
    nnue, nnue_black, nnue_white = resolve_nnue_args(
        rule,
        nnue=getattr(args, "nnue", None),
        nnue_black=getattr(args, "nnue_black", None),
        nnue_white=getattr(args, "nnue_white", None),
        no_nnue=bool(getattr(args, "no_nnue", False)),
        auto_default=True,
    )
    use_nnue = (nnue is not None or (nnue_black is not None and nnue_white is not None)) and not args.no_nnue
    book_style = normalize_book_style(getattr(args, "book_style", DEFAULT_BOOK_STYLE), context="--book-style")
    openings_path = (
        Path(args.openings).resolve()
        if args.openings
        else default_openings_for_rule("stc", rule, book_style=book_style)
    )
    draw_adj = resolve_draw_adjudication(args)
    win_adj = resolve_win_adjudication(args)
    openings = load_match_openings(openings_path, draw_adj, rule=rule)

    held_out_books: list[Path] = []
    seen_held_out: set[Path] = set()
    for cand_book in (
        *_all_held_out_ltc_books(),
        *(find_private_openings(r) for r in SUPPORTED_RULES),
    ):
        if cand_book and cand_book.is_file():
            resolved_book = cand_book.resolve()
            if resolved_book not in seen_held_out:
                seen_held_out.add(resolved_book)
                held_out_books.append(resolved_book)
    for held_out in held_out_books:
        check_disjoint_openings(openings, held_out)
    if min(args.iterations, args.pairs_per_iter, args.workers) < 1:
        raise ValueError("SPSA requires positive iterations, pairs and workers")
    fixed_opts = parse_kv_options(args.fixed_opt or [])
    reject_rule_in_opts(fixed_opts, "SPSA --fixed-opt")
    reject_nodestime_in_opts(fixed_opts, "SPSA --fixed-opt")
    fixed_canon = canonicalize_uci_options(fixed_opts, "SPSA --fixed-opt")
    reserved_spsa = {"threads", "hash"} | {o.lower() for o in WEIGHT_ASSET_OPTIONS} | DATABASE_OPTION_NAMES
    for kl, (orig_k, _) in fixed_canon.items():
        if kl in reserved_spsa:
            raise ValueError(
                f"SPSA --fixed-opt must not override reserved option {orig_k!r}; "
                "use dedicated flags (--hash-mb / --nnue / --no-nnue)"
            )
    nodestime = parse_nodestime(getattr(args, "nodestime", 0), use_nnue=use_nnue, context="--nodestime")
    tc_arg = getattr(args, "tc", None)
    mode = getattr(args, "mode", None) or ("clock" if (nodestime > 0 or tc_arg) else "nodes")
    if nodestime > 0 and mode != "clock":
        raise ValueError(f"--nodestime={nodestime} requires --mode clock (got --mode {mode})")
    all_params = query_tuneparams(engine_bin, rule=rule)
    by_name = {p["name"]: p for p in all_params}
    nnue_policy_disabled = any(
        k.lower() == "nnuepolicyweight" and str(v).strip().lstrip("-").isdigit() and int(str(v).strip()) <= 0
        for k, v in fixed_opts.items()
    )

    def _scope_ok(entry: dict[str, Any]) -> bool:
        scope = str(entry.get("scope") or "shared").strip().lower()
        group = str(entry.get("group") or entry["category"]).strip().lower()
        if scope == "fixed":
            return False
        if scope == "clock" and mode != "clock":
            return False
        if scope == "classical" and use_nnue:
            return False
        if scope == "nnue" and not use_nnue:
            return False
        if nnue_policy_disabled and group == "policy_lmr":
            return False
        return True

    def _assert_scope_ok(entry: dict[str, Any]) -> None:
        if _scope_ok(entry):
            return
        scope = str(entry.get("scope") or "shared").strip().lower()
        group = str(entry.get("group") or entry["category"]).strip().lower()
        if scope == "clock":
            raise ValueError(
                f"Parameter {entry['name']!r} has scope='clock' and is inactive in "
                f"mode={mode!r}; pass --mode clock (optionally with --nodestime auto)"
            )
        if nnue_policy_disabled and group == "policy_lmr":
            raise ValueError(
                f"Parameter {entry['name']!r} belongs to group='policy_lmr' which is inactive when NNUEPolicyWeight=0"
            )
        raise ValueError(
            f"Parameter {entry['name']!r} has scope={scope!r} and is not eligible for "
            f"{'NNUE' if use_nnue else 'classical'} SPSA"
        )

    selectors_used = sum(bool(x) for x in (args.params, getattr(args, "group", None), args.category))
    if selectors_used > 1:
        raise ValueError("Specify at most one of --params, --group, or --category")

    if args.params:
        selected_names = [x.strip() for x in args.params.split(",") if x.strip()]
        if not selected_names:
            raise ValueError("--params must list at least one parameter name")
        for name in selected_names:
            if name not in by_name:
                raise ValueError(f"Unknown tunable parameter '{name}'. Available: {sorted(by_name)}")
            _assert_scope_ok(by_name[name])
        tuned_defs = [by_name[n] for n in selected_names]
    elif getattr(args, "group", None):
        if not all("group" in p and "scope" in p for p in all_params):
            raise ValueError(
                "SPSA --group requires 'group' and 'scope' metadata in engine tuneparams JSON; "
                "rebuild engine or pass --params"
            )
        groups = [g.strip().lower() for g in args.group.split(",") if g.strip()]
        if not groups:
            raise ValueError("--group must list at least one tune group name")
        known_groups = {str(p.get("group") or p["category"]).lower() for p in all_params}
        tuned_defs = []
        seen_names: set[str] = set()
        for g in groups:
            if g not in known_groups:
                raise ValueError(
                    f"Unknown tune group {g!r}. Available: {sorted(x for x in known_groups if x != 'fixed')}"
                )
            matched = [p for p in all_params if str(p.get("group") or p["category"]).lower() == g]
            eligible = [p for p in matched if _scope_ok(p)]
            if not eligible:
                _assert_scope_ok(matched[0])
            for p in eligible:
                if p["name"] not in seen_names:
                    seen_names.add(p["name"])
                    tuned_defs.append(p)
    elif args.category:
        cats = {c.strip().lower() for c in args.category.split(",") if c.strip()}
        if not cats:
            raise ValueError("--category must list at least one category name")
        tuned_defs = [
            p for p in all_params if _scope_ok(p) and ("all" in cats or str(p["category"]).lower() in cats)
        ]
        if not tuned_defs:
            raise ValueError(f"No eligible tunable params matched categories {cats}")
    else:
        tuned_defs = [p for p in all_params if _scope_ok(p) and p["category"] in ("pruning", "ordering")]

    common_opts: dict[str, str | int] = {"Threads": 1, "Hash": args.hash_mb}
    if rule != "freestyle":
        common_opts["Rule"] = rule
    if use_nnue:
        common_opts.update(nnue_uci_options(nnue, nnue_black, nnue_white))
    common_opts.update(fixed_opts)
    if str(common_opts["Threads"]) != "1":
        raise ValueError("SPSA requires Threads=1")

    tc_nominal: str | None = None
    tc_ms: tuple[float, float] | None = None
    tc_scale = 1.0
    watchdog = float(args.watchdog)
    if not math.isfinite(watchdog) or watchdog <= 0:
        raise ValueError("watchdog must be finite and positive")
    if mode == "clock":
        tc_nominal = tc_arg or PRESETS["stc"]["tc"]
        base_ms, inc_ms = parse_tc(tc_nominal)
        probe_clock_support(engine_bin, common_opts)
        if nodestime > 0:
            probe_nodestime_support(engine_bin, common_opts, nodestime)
        elif not getattr(args, "no_tc_scaling", False):
            ref_nps = REFERENCE_NPS["nnue" if use_nnue else "classical"]
            print(f"[spsa] measuring base NPS ({rule}) with {args.workers} concurrent bench runs...", flush=True)
            nps_probe = measure_concurrent_nps(
                engine_bin,
                nnue if use_nnue else None,
                args.workers,
                rule=rule,
                nnue_black=nnue_black if use_nnue else None,
                nnue_white=nnue_white if use_nnue else None,
            )
            if ref_nps > 0:
                tc_scale = ref_nps / max(1, nps_probe["median_nps"])
        tc_ms = (base_ms * tc_scale, inc_ms * tc_scale)
        if not all(math.isfinite(v) for v in tc_ms) or tc_ms[0] < 1:
            raise ValueError("invalid scaled clock")
        watchdog = max(watchdog, tc_ms[0] / 1000.0 * 1.5 + 30.0)
        if nodestime > 0:
            watchdog = max(watchdog, 300.0)

    theta = {p["name"]: float(fixed_opts.get(p["name"], p["default"])) for p in tuned_defs}
    out_dir = Path(args.output).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    hist_path = out_dir / "spsa_history.jsonl"

    rng = random.Random(args.seed)
    A = max(10.0, 0.1 * args.iterations)
    alpha_exp = 0.602
    gamma_exp = 0.101

    if mode == "clock":
        budget_desc = (
            f"tc={tc_nominal}, nodestime={nodestime} ({nodestime * 1000:,} virtual NPS)"
            if nodestime > 0
            else f"tc={tc_nominal} (scaled x{tc_scale:.3f})"
        )
    elif mode == "nodes":
        budget_desc = str(args.nodes)
    else:
        budget_desc = f"{args.movetime}ms"
    print(
        f"[spsa:{rule}] tuning {len(tuned_defs)} params over {args.iterations} iters "
        f"({args.pairs_per_iter} pairs/iter, mode={mode}, budget={budget_desc})",
        flush=True,
    )
    print("  params:", ", ".join(f"{p['name']}={int(theta[p['name']])}[{p['min']}..{p['max']}]" for p in tuned_defs), flush=True)

    with hist_path.open("w", encoding="utf-8") as hist_f:
        for k in range(1, args.iterations + 1):
            ak_scale = ((A + 1.0) / (A + k)) ** alpha_exp
            ck_scale = 1.0 / (k ** gamma_exp)

            delta = {p["name"]: rng.choice((-1.0, 1.0)) for p in tuned_defs}
            plus_opts = dict(common_opts)
            minus_opts = dict(common_opts)

            for p in tuned_defs:
                name = p["name"]
                c_i = max(1.0, p["step"] * ck_scale)
                v_plus = int(round(min(max(theta[name] + c_i * delta[name], p["min"]), p["max"])))
                v_minus = int(round(min(max(theta[name] - c_i * delta[name], p["min"]), p["max"])))
                if v_plus == v_minus:
                    step_dir = 1 if delta[name] > 0 else -1
                    v_plus = int(min(max(round(theta[name]) + step_dir, p["min"]), p["max"]))
                    v_minus = int(min(max(round(theta[name]) - step_dir, p["min"]), p["max"]))
                plus_opts[name] = v_plus
                minus_opts[name] = v_minus

            batch_openings = rng.sample(openings, k=min(args.pairs_per_iter, len(openings)))
            pair_kwargs = {"nodestime": nodestime} if nodestime > 0 else {}
            with concurrent.futures.ThreadPoolExecutor(max_workers=args.workers) as pool:
                futs = [
                    pool.submit(
                        play_opening_pair,
                        idx,
                        op,
                        engine_bin,
                        engine_bin,
                        minus_opts,  # base = theta-
                        plus_opts,   # cand = theta+
                        mode,
                        args.nodes,
                        args.movetime,
                        watchdog,
                        tc_ms,
                        draw_adj,
                        rule,
                        win_adj,
                        **pair_kwargs,
                    )
                    for idx, op in enumerate(batch_openings)
                ]
                results = [f.result() for f in futs]

            forfeit_details: list[str] = []
            for r in results:
                for gkey in ("game_cand_black", "game_cand_white"):
                    g = r[gkey]
                    if g.get("forfeit") or g.get("end") == "time_forfeit":
                        forfeit_details.append(
                            f"opening={r['opening_id']} {gkey} forfeit={g.get('forfeit')!r}"
                        )
            if forfeit_details:
                msg = (
                    f"[spsa:{rule}] ABORTED at iter {k}/{args.iterations}: "
                    f"{len(forfeit_details)} time forfeit(s) detected (zero-fault policy): "
                    + "; ".join(forfeit_details[:4])
                )
                print(msg, file=sys.stderr, flush=True)
                hist_f.write(
                    json.dumps(
                        {
                            "iter": k,
                            "status": "aborted_time_forfeit",
                            "forfeits": len(forfeit_details),
                            "details": forfeit_details[:4],
                        }
                    )
                    + "\n"
                )
                hist_f.flush()
                return 1

            wins = sum(r["cand_wins"] for r in results)
            losses = sum(r["cand_losses"] for r in results)
            draws = sum(r["draws"] for r in results)
            total_games = wins + draws + losses
            # Normalized score diff in [-1, +1]
            diff = (wins - losses) / max(1, total_games)

            for p in tuned_defs:
                name = p["name"]
                # Step proportional to parameter's natural step scale
                step_size = args.lr * p["step"] * ak_scale * diff / delta[name]
                theta[name] = min(max(theta[name] + step_size, float(p["min"])), float(p["max"]))

            rounded = {p["name"]: int(round(theta[p["name"]])) for p in tuned_defs}
            row = {
                "iter": k,
                "wins": wins,
                "draws": draws,
                "losses": losses,
                "diff": round(diff, 4),
                "theta": rounded,
            }
            hist_f.write(json.dumps(row) + "\n")
            hist_f.flush()
            print(
                f"  iter {k:3d}/{args.iterations}: plus vs minus W/D/L={wins}/{draws}/{losses} diff={diff:+.3f} "
                + " ".join(f"{n}={v}" for n, v in list(rounded.items())[:6]),
                flush=True,
            )

    best_params = {p["name"]: int(round(theta[p["name"]])) for p in tuned_defs}

    def quote_path(path: Path) -> str:
        if os.name == "nt":  # The generated command is pasted into PowerShell.
            return "'" + str(path).replace("'", "''") + "'"
        return shlex.quote(str(path))

    def quote_arg(val: Any) -> str:
        text = str(val)
        if os.name == "nt":
            if re.fullmatch(r"[A-Za-z0-9_./:=+-]+", text):
                return text
            return "'" + text.replace("'", "''") + "'"
        return shlex.quote(text)

    base_opt_flags = [f"--base-opt {quote_arg(f'{k}={v}')}" for k, v in fixed_opts.items()]
    cand_effective_opts: dict[str, Any] = {**fixed_opts, **best_params}
    cand_opt_flags = [f"--cand-opt {quote_arg(f'{k}={v}')}" for k, v in cand_effective_opts.items()]
    opt_flags = " ".join(base_opt_flags + cand_opt_flags)
    interpreter = quote_path(Path(sys.executable))
    if os.name == "nt":
        interpreter = "& " + interpreter
    validate_cmd = (
        f"{interpreter} {quote_path(Path(__file__).resolve())} match --preset ltc --mode clock "
        + (f"--rule {rule} " if rule != "freestyle" else "")
        + f"--hash-mb {args.hash_mb} "
        + f"--base {quote_path(engine_bin)} --cand {quote_path(engine_bin)}"
        + (f" {opt_flags}" if opt_flags else "")
    )
    if use_nnue and nnue_black and nnue_white:
        validate_cmd += f" --nnue-black {quote_path(nnue_black)} --nnue-white {quote_path(nnue_white)}"
    elif use_nnue and nnue:
        validate_cmd += f" --nnue {quote_path(nnue)}"
    else:
        validate_cmd += " --no-nnue"
    if draw_adj is None:
        validate_cmd += " --no-draw-adjudication"
    elif draw_adj != DEFAULT_DRAW_ADJUDICATION:
        validate_cmd += (
            f" --draw-min-ply {draw_adj['min_ply']}"
            f" --draw-consec-plies {draw_adj['consec_plies']}"
            f" --draw-max-cp {draw_adj['max_cp']}"
            f" --draw-max-ply {draw_adj['max_ply']}"
            f" --draw-grace-cp {draw_adj.get('grace_cp', 0)}"
            f" --draw-grace-max-ply {draw_adj.get('grace_max_ply', draw_adj['max_ply'])}"
        )

    if win_adj is None:
        validate_cmd += " --no-win-adjudication"
    elif win_adj != DEFAULT_WIN_ADJUDICATION:
        validate_cmd += (
            f" --win-min-ply {win_adj['min_ply']}"
            f" --win-consec-plies {win_adj['consec_plies']}"
            f" --win-min-cp {win_adj['min_cp']}"
            f" --win-mate-consec-plies {win_adj['mate_consec_plies']}"
        )

    summary = {
        "schema": "momoku-spsa-v1",
        "git_rev": git_rev_short(),
        "rule": rule,
        "mode": mode,
        **({"tc": tc_nominal, "tc_ms": list(tc_ms), "tc_scale": round(tc_scale, 4)} if mode == "clock" and tc_ms else {}),
        **({"nodestime": nodestime} if nodestime > 0 else {}),
        "engine": str(engine_bin),
        "hash_mb": args.hash_mb,
        "nnue": str(nnue) if (nnue and use_nnue) else None,
        **(
            {"nnue_black": str(nnue_black), "nnue_white": str(nnue_white)}
            if (use_nnue and nnue_black and nnue_white)
            else {}
        ),
        "iterations": args.iterations,
        "pairs_per_iter": args.pairs_per_iter,
        "draw_adjudication": draw_adj,
        "win_adjudication": win_adj,
        "fixed_options": fixed_opts,
        "best_params": best_params,
        "validate_ltc_command": validate_cmd,
    }
    (out_dir / "best_params.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print("\n=== SPSA Complete ===")
    print(json.dumps(summary, indent=2))
    return 0


# ---------------------------------------------------------------------------
# Maintainer Tools: Private Blind Book Generator & Authoritative PR Reviewer
# ---------------------------------------------------------------------------


def cmd_make_private_book(args: argparse.Namespace) -> int:
    engine_bin = Path(args.engine).resolve()
    rule = normalize_rule(getattr(args, "rule", DEFAULT_RULE), context="--rule")
    nnue, nnue_black, nnue_white = resolve_nnue_args(
        rule,
        nnue=getattr(args, "nnue", None),
        nnue_black=getattr(args, "nnue_black", None),
        nnue_white=getattr(args, "nnue_white", None),
        no_nnue=bool(getattr(args, "no_nnue", False)),
        auto_default=True,
    )
    default_out = {
        "freestyle": DEFAULT_PRIVATE_OPENINGS,
        "standard": DEFAULT_STANDARD_PRIVATE_OPENINGS,
        "renju": DEFAULT_RENJU_PRIVATE_OPENINGS,
    }[rule]
    out_path = Path(args.output).resolve() if args.output else default_out.resolve()
    if REPO_ROOT in out_path.parents:
        raise ValueError(f"Private blind book must live OUTSIDE the git repo (got {out_path})")

    seen: set[Any] = set()
    for pub in _all_public_opening_books():
        if pub.is_file():
            data = json.loads(pub.read_text(encoding="utf-8"))
            for item in data["openings"]:
                coords = [tuple(map(int, m.split(","))) for m in item["moves"]]
                seen.add(d4_canonical_key(coords))

    rng = random.Random(args.seed)
    outer_ring = [(x, y) for x in range(1, 14) for y in range(1, 14) if max(abs(x - 7), abs(y - 7)) >= 3]
    candidates: list[list[tuple[int, int]]] = []
    cand_keys = set(seen)
    while len(candidates) < args.pool_size:
        ply = rng.choice([2, 3, 4, 5, 6])
        moves: list[tuple[int, int]] = []
        used: set[tuple[int, int]] = set()
        first = rng.choice(outer_ring) if rng.random() < 0.72 else (rng.randint(4, 10), rng.randint(4, 10))
        moves.append(first)
        used.add(first)
        for k in range(1, ply):
            if k % 2 == 1 and rng.random() < 0.5:
                nx, ny = rng.randint(4, 10), rng.randint(4, 10)
                if (nx, ny) not in used:
                    moves.append((nx, ny))
                    used.add((nx, ny))
                    continue
            ax, ay = rng.choice(moves)
            for _ in range(30):
                nx, ny = ax + rng.randint(-4, 4), ay + rng.randint(-4, 4)
                if 0 <= nx <= 14 and 0 <= ny <= 14 and (nx, ny) not in used:
                    moves.append((nx, ny))
                    used.add((nx, ny))
                    break
        if len(moves) != ply or is_rule_win(moves, rule):
            continue
        if rule == "renju":
            cand_owner: dict[tuple[int, int], int] = {}
            bad_renju = False
            for idx_m, (mx, my) in enumerate(moves):
                if idx_m % 2 == 0 and is_renju_forbidden(cand_owner, mx, my):
                    bad_renju = True
                    break
                cand_owner[(mx, my)] = idx_m % 2
            if bad_renju or (len(moves) % 2 == 0 and not has_renju_black_legal_move(cand_owner)):
                continue
        key = d4_canonical_key(moves)
        if key in cand_keys:
            continue
        cand_keys.add(key)
        candidates.append(moves)

    def eval_batch(batch: list[list[tuple[int, int]]]) -> list[tuple[list[tuple[int, int]], int]]:
        eng = UciEngine(engine_bin, timeout=60.0)
        try:
            opts: dict[str, str | int] = {"Threads": 1, "Hash": 16}
            if rule != "freestyle":
                opts["Rule"] = rule
            opts.update(nnue_uci_options(nnue, nnue_black, nnue_white))
            eng.configure(opts)
            kept: list[tuple[list[tuple[int, int]], int]] = []
            for mlist in batch:
                eng.send("ucinewgame")
                mstr = " ".join(f"{x},{y}" for x, y in mlist)
                eng.send(f"position startpos moves {mstr}")
                eng.send(f"go nodes {args.screen_nodes}")
                lines = eng.wait("bestmove ")
                score = None
                for ln in lines:
                    ws = ln.split()
                    if "cp" in ws:
                        score = int(ws[ws.index("cp") + 1])
                if score is not None and abs(score) <= args.max_abs_cp:
                    kept.append((mlist, score))
            return kept
        finally:
            eng.close()

    chunk_size = max(1, (len(candidates) + args.workers - 1) // args.workers)
    chunks = [candidates[i : i + chunk_size] for i in range(0, len(candidates), chunk_size)]
    balanced: list[tuple[list[tuple[int, int]], int]] = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.workers) as pool:
        for res in pool.map(eval_batch, chunks):
            balanced.extend(res)

    if len(balanced) < args.count:
        raise RuntimeError(f"Only found {len(balanced)} balanced openings (< {args.count}); increase --pool-size")

    balanced.sort(key=lambda item: (abs(item[1]), item[0]))
    picked = balanced[: args.count]
    random.Random(args.seed + 1).shuffle(picked)

    items = [
        {
            "id": f"private-blind-{idx:03d}-{len(moves)}ply",
            "moves": [f"{x},{y}" for x, y in moves],
            "screen_score_cp": score,
            "source": "maintainer-private-blind-screen",
        }
        for idx, (moves, score) in enumerate(picked, 1)
    ]

    out_path.parent.mkdir(parents=True, exist_ok=True)
    payload = {
        "schema": "momoku-opening-book-v1",
        "board_size": 15,
        "rule": rule,
        "coordinate_system": "gomocup-zero-based",
        "description": f"Maintainer-only private blind-test {rule} opening book (D4-disjoint from public STC and LTC books).",
        "count": len(items),
        "openings": items,
    }
    out_path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
    print(f"Generated private blind-test book: {out_path} ({len(items)} openings, sha256:{sha256_file(out_path)[:12]})")
    return 0


def _build_worktree(worktree: Path, preset: str, jobs: int, run_tests: bool, nnue: Path | None = None) -> Path:
    cmake = find_cmake()
    ctest = find_ctest(cmake)
    cfg_cmd = [cmake, "--preset", preset, "-C", str(VERIFY_CMAKE_INIT)]
    if "nnue" in preset:
        rapfi_root = (REPO_ROOT.parent / "third_party" / "rapfi" / "Rapfi").resolve()
        # Older comparison revisions still build the external Rapfi sources.
        if not (worktree / "src" / "nnue" / "network.h").exists() and rapfi_root.is_dir():
            cfg_cmd.append(f"-DRAPFI_ROOT={rapfi_root}")
    if nnue is not None:
        cfg_cmd.append(f"-DMOMOKU_NNUE_TEST_WEIGHT={nnue}")
    subprocess.run(cfg_cmd, cwd=worktree, check=True)
    subprocess.run([cmake, "--build", "--preset", f"{preset}-build", "-j", str(jobs)], cwd=worktree, check=True)
    configuration = build_configuration(worktree, preset)
    if run_tests:
        run_build_tests(ctest, worktree, preset, configuration)
    return built_engine_path(worktree, preset, configuration)


def build_configuration(worktree: Path, preset: str) -> str:
    presets = json.loads((worktree / "CMakePresets.json").read_text(encoding="utf-8"))["buildPresets"]
    selected = next(p for p in presets if p["name"] == f"{preset}-build")
    if selected.get("configuration"):
        return selected["configuration"]
    cache = (worktree / "build" / "cmake" / preset / "CMakeCache.txt").read_text(encoding="utf-8")
    match = re.search(r"^CMAKE_BUILD_TYPE:STRING=(.*)$", cache, re.M)
    if not match:
        raise ValueError(f"missing configuration for {preset}-build")
    return match[1].strip()


def run_build_tests(ctest: str, worktree: Path, preset: str, configuration: str) -> None:
    build_dir = worktree / "build" / "cmake" / preset
    subprocess.run([ctest, "--test-dir", str(build_dir), "-C", configuration, "--output-on-failure"],
                   cwd=worktree, check=True)


def verification_weight(record: dict[str, Any], weight: Path | None) -> Path | None:
    """Use the configured engine capability, including historical classical builds."""
    return weight if record["engine_isa"] != "disabled" else None


def verify_bench_identity(record: dict[str, Any], bench: dict[str, Any], *, enabled: bool) -> None:
    info = str(bench.get("nnue_info", ""))
    match = re.fullmatch(r"(yes|no) \(([^ )]+)(?: [^\n]*)?\)", info)
    expected = NNUE_ISA_NAMES.get(record.get("engine_isa"))
    if not expected or not match or match[2] != expected or match[1] != ("yes" if enabled else "no"):
        raise ValueError(f"Engine NNUE mode/ISA differs from build record: expected "
                         f"{'yes' if enabled else 'no'} ({expected}), got {info!r}")
    rec_rule_raw = record.get("rule")
    if rec_rule_raw is not None:
        rec_rule = normalize_rule(rec_rule_raw, context="build record rule")
        b_rule_raw = bench.get("rule")
        if b_rule_raw is None:
            if rec_rule != "freestyle":
                raise ValueError(f"bench output missing rule for {rec_rule} verification")
        else:
            b_rule = normalize_rule(b_rule_raw, context="bench rule")
            if b_rule != rec_rule:
                raise ValueError(f"bench rule {b_rule!r} differs from build record rule {rec_rule!r}")


_UNSET = object()


def validate_verify_record(
    record: dict[str, Any],
    *,
    expected_rule: str | None = None,
    expected_nnue_sha256: Any = _UNSET,
    expected_nnue_black_sha256: Any = _UNSET,
    expected_nnue_white_sha256: Any = _UNSET,
    expected_commit: str | None = None,
    require_checks: bool = True,
    require_asan: bool = True,
    context: str = "verify",
) -> tuple[list[str], list[str]]:
    """Validate correctness checks, rule consistency, and weight identity of a verify record.

    Returns `(hard_errors, incomplete_errors)` so callers can block on explicit failures/mismatches
    while distinguishing missing optional evidence when appropriate.
    """
    hard_errors: list[str] = []
    incomplete_errors: list[str] = []
    checks = record.get("checks")
    if isinstance(checks, dict):
        failed_checks = sorted(k for k, v in checks.items() if v == "FAIL")
        if failed_checks:
            hard_errors.append(f"{context}: verification check(s) FAILED ({', '.join(failed_checks)})")
        req_keys = ("build", "ctest", "protocol_smoke", "asan_ubsan") if require_asan else ("build", "ctest", "protocol_smoke")
        unpassed = [k for k in req_keys if checks.get(k) != "PASS"]
        if unpassed and require_checks:
            incomplete_errors.append(f"{context}: incomplete verification check(s) ({', '.join(unpassed)})")
    elif require_checks:
        incomplete_errors.append(f"{context}: missing verification checks")

    if expected_commit is not None and record.get("git_commit") is not None:
        if record.get("git_commit") != expected_commit:
            hard_errors.append(f"{context}: git_commit {record.get('git_commit')!r} != expected {expected_commit!r}")

    rec_rule_raw = record.get("rule")
    rec_rule: str | None = None
    if rec_rule_raw is not None:
        try:
            rec_rule = normalize_rule(rec_rule_raw, context=f"{context} rule")
        except ValueError as exc:
            hard_errors.append(str(exc))

    target_rule: str | None = None
    if expected_rule is not None:
        target_rule = normalize_rule(expected_rule, context=f"{context} expected rule")
        if rec_rule_raw is None:
            if target_rule != "freestyle":
                hard_errors.append(f"{context}: missing rule for {target_rule} verification")
        elif rec_rule is not None and rec_rule != target_rule:
            hard_errors.append(f"{context}: rule {rec_rule!r} differs from expected {target_rule!r}")

    eff_rule = target_rule or rec_rule or DEFAULT_RULE
    expect_any_nnue = (
        expected_nnue_sha256 not in (_UNSET, None)
        or expected_nnue_black_sha256 not in (_UNSET, None)
        or expected_nnue_white_sha256 not in (_UNSET, None)
    )
    if require_checks and not isinstance(record.get("bench_classical"), dict):
        incomplete_errors.append(f"{context}: missing bench_classical summary")
    if require_checks and expect_any_nnue and not isinstance(record.get("bench_nnue"), dict):
        incomplete_errors.append(f"{context}: missing bench_nnue summary")
    for bench_key in ("bench_classical", "bench_nnue"):
        bench_obj = record.get(bench_key)
        if not isinstance(bench_obj, dict):
            continue
        b_rule_raw = bench_obj.get("rule")
        if b_rule_raw is None:
            if eff_rule != "freestyle":
                hard_errors.append(f"{context}: {bench_key} missing rule for {eff_rule} verification")
        else:
            try:
                b_rule = normalize_rule(b_rule_raw, context=f"{context} {bench_key} rule")
                if b_rule != eff_rule:
                    hard_errors.append(f"{context}: {bench_key} rule {b_rule!r} != {eff_rule!r}")
            except ValueError as exc:
                hard_errors.append(str(exc))

    if (
        expected_nnue_sha256 is not _UNSET
        or expected_nnue_black_sha256 is not _UNSET
        or expected_nnue_white_sha256 is not _UNSET
    ):
        exp_single = None if expected_nnue_sha256 is _UNSET else expected_nnue_sha256
        exp_black = None if expected_nnue_black_sha256 is _UNSET else expected_nnue_black_sha256
        exp_white = None if expected_nnue_white_sha256 is _UNSET else expected_nnue_white_sha256
        if exp_black is not None or exp_white is not None:
            if (
                record.get("nnue_sha256") is not None
                or record.get("nnue_black_sha256") != exp_black
                or record.get("nnue_white_sha256") != exp_white
            ):
                hard_errors.append(f"{context}: verified dual NNUE digests differ from match NNUE digests")
        else:
            if (
                "nnue_sha256" not in record
                or record.get("nnue_sha256") != exp_single
                or record.get("nnue_black_sha256") is not None
                or record.get("nnue_white_sha256") is not None
            ):
                hard_errors.append(f"{context}: verified NNUE digest differs from match NNUE digest")

    return hard_errors, incomplete_errors


def build_record(
    worktree: Path,
    preset: str,
    binary: Path,
    weight: Path | None,
    *,
    rule: str = DEFAULT_RULE,
    nnue_black: Path | None = None,
    nnue_white: Path | None = None,
) -> dict[str, Any]:
    eff_rule = normalize_rule(rule, context="build record rule")
    build = worktree / "build" / "cmake" / preset
    configuration = build_configuration(worktree, preset)
    cache = dict(re.findall(r"^([A-Za-z_0-9]+):[A-Z_]+=(.*)$", (build / "CMakeCache.txt").read_text(encoding="utf-8"), re.M))
    # The compiler identification is generator-independent, including Ninja Multi-Config builds.
    version = cache["MOMOKU_VERIFY_CMAKE_VERSION"]
    compiler = (build / "CMakeFiles" / version / "CMakeCXXCompiler.cmake").read_text(encoding="utf-8")
    toolchain = dict(re.findall(r'^set\((CMAKE_CXX_COMPILER_(?:ID|VERSION|ARCHITECTURE_ID)) "([^"]*)"\)', compiler, re.M))
    if not toolchain.get("CMAKE_CXX_COMPILER_ID") or not toolchain.get("CMAKE_CXX_COMPILER_VERSION"):
        raise ValueError(f"cannot identify compiler for {preset}")
    settings = {key: cache.get(key, "") for key in (
        "MOMOKU_ENABLE_IPO", "MOMOKU_ENABLE_NATIVE", "MOMOKU_ENABLE_SANITIZERS", "CMAKE_GENERATOR_PLATFORM",
        "CMAKE_CXX_FLAGS", "CMAKE_EXE_LINKER_FLAGS", "CMAKE_SHARED_LINKER_FLAGS",
        *(f"{name}_{configuration.upper()}" for name in ("CMAKE_CXX_FLAGS", "CMAKE_EXE_LINKER_FLAGS", "CMAKE_SHARED_LINKER_FLAGS")),
    )}
    revision = git_rev_short(worktree)
    # Current builds always link NNUE. The old optional flag is read only for
    # provenance of historical baselines that predate static NNUE linking.
    has_nnue = (cache.get("MOMOKU_NNUE_STATIC_LINK") == "ON"
                or cache.get("MOMOKU_RAPFI_NNUE", "").upper() in ("ON", "TRUE", "YES", "Y", "1"))
    isa = cache.get("MOMOKU_NNUE_ISA") if has_nnue else "disabled"
    # An older checkout does not clear a newer checkout's INTERNAL cache keys.
    # Explicit targets must therefore ignore any stale native resolution.
    if isa == "native":
        isa = cache.get("MOMOKU_NNUE_RESOLVED_ISA")
        if isa not in NNUE_ISA_NAMES or isa == "disabled":
            raise ValueError("native NNUE build has no valid resolved ISA")
    rec: dict[str, Any] = {
        "rule": eff_rule,
        "git_rev": revision,
        "git_commit": subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=worktree, text=True).strip()
                      if revision != "unknown" else None,
        "configuration": configuration,
        "build_settings": {**toolchain, **settings},
        "engine_isa": isa,
        "nnue_static_link": cache.get("MOMOKU_NNUE_STATIC_LINK") == "ON",
        "engine_binary": str(binary), "engine_sha256": sha256_file(binary), "engine_bridge_sha256": bridge_hash(binary),
        "nnue_sha256": sha256_file(weight) if has_nnue and weight else None,
    }
    if has_nnue and nnue_black and nnue_white:
        rec["nnue_black_sha256"] = sha256_file(nnue_black)
        rec["nnue_white_sha256"] = sha256_file(nnue_white)
    return rec


def built_engine_path(worktree: Path, preset: str, configuration: str | None = None) -> Path:
    if configuration is None:
        configuration = build_configuration(worktree, preset)
    build_dir = worktree / "build" / "cmake" / preset
    marker = build_dir / f"engine-path-{configuration}.txt"
    if marker.exists():
        exe = Path(marker.read_text(encoding="utf-8").strip())
        if not exe.is_file():
            raise FileNotFoundError(exe)
        return exe
    if any(build_dir.glob("engine-path-*.txt")):
        raise FileNotFoundError(marker)
    # Older base revisions predate that marker. Resolve their output layout
    # from their own cache; other presets may have newer binaries in build/.
    cache = (build_dir / "CMakeCache.txt").read_text(encoding="utf-8")
    version = re.search(r"^CMAKE_PROJECT_VERSION:STATIC=(.+)$", cache, re.M)[1]
    isa = re.search(r"^MOMOKU_NNUE_ISA:STRING=(.+)$", cache, re.M)
    nnue = "nnue" in preset
    output = worktree / "build"
    if nnue:
        output /= "nnue"
        if isa and isa[1] != "SSE":
            output /= isa[1]
    if configuration not in ("Debug", "Release"):
        raise ValueError(f"no target marker for legacy configuration {configuration}")
    suffix = configuration.lower()
    name = f"momok_{version}_{'nnue' if nnue else 'alpha'}_{suffix}"
    exe = output / suffix / (name + (".exe" if os.name == "nt" else ""))
    if not exe.is_file():
        raise FileNotFoundError(exe)
    return exe


def evaluate_review_verdict(
    guardrail_errors: list[str],
    bench_ab: dict[str, Any] | None,
    match_report: dict[str, Any] | None,
    min_perf_gain_pct: float = 1.5,
) -> tuple[str, str]:
    if guardrail_errors:
        return "BLOCKED_GUARDRAIL", "Guardrail violation(s) detected; do not merge."
    if match_report:
        audit = match_report.get("audit") or {}
        if audit.get("status") != "PASS":
            return "BLOCKED_AUDIT_FAIL", f"Independent games.jsonl audit did not pass: {audit.get('summary', '')}"
        status = match_report["sprt"]["status"]
        elo = match_report["sprt"]["elo"]
        llr = match_report["sprt"]["llr"]
        if status == "H1_ACCEPTED":
            return "APPROVE_SPRT_PASS", f"Authoritative Pentanomial SPRT PASSED (Elo {elo:+.2f}, LLR {llr:+.3f})."
        if status == "H0_REJECTED":
            return "REJECT_SPRT_FAIL", f"Authoritative Pentanomial SPRT FAILED (Elo {elo:+.2f}, LLR {llr:+.3f})."
        return "NEEDS_MANUAL_REVIEW", f"Authoritative SPRT INCONCLUSIVE (Elo {elo:+.2f}, LLR {llr:+.3f})."
    if bench_ab and bench_ab.get("non_functional_identical"):
        delta = float(bench_ab["median_delta_pct"])
        if delta >= min_perf_gain_pct:
            return "APPROVE_NFC_PERF", f"Identical bench signature (NFC) with {delta:+.2f}% median NPS gain."
        if delta <= -min_perf_gain_pct:
            return "REJECT_NFC_SLOWDOWN", f"Identical bench signature (NFC) but regressed speed by {delta:+.2f}%."
        return "NEEDS_MANUAL_REVIEW", f"Identical bench signature (NFC), speed delta {delta:+.2f}% (refactor/cleanup)."
    return "NEEDS_MANUAL_REVIEW", "No SPRT match was executed."


def cmd_review_pr(args: argparse.Namespace) -> int:
    import tempfile

    if not args.pr and not args.cand_ref and not (args.base_bin and args.cand_bin):
        raise ValueError("Provide --pr <NUM>, --cand-ref <REF>, or both --base-bin and --cand-bin")

    rule = normalize_rule(getattr(args, "rule", DEFAULT_RULE), context="--rule")
    nnue, nnue_black, nnue_white = resolve_nnue_args(
        rule,
        nnue=getattr(args, "nnue", None),
        nnue_black=getattr(args, "nnue_black", None),
        nnue_white=getattr(args, "nnue_white", None),
        no_nnue=bool(getattr(args, "no_nnue", False)),
        auto_default=True,
    )
    if nnue is not None and not nnue.is_file():
        raise FileNotFoundError(f"NNUE weight: {nnue}")
    if nnue_black is not None and not nnue_black.is_file():
        raise FileNotFoundError(f"NNUE black weight: {nnue_black}")
    if nnue_white is not None and not nnue_white.is_file():
        raise FileNotFoundError(f"NNUE white weight: {nnue_white}")
    private_book = Path(args.openings).resolve() if args.openings else find_private_openings(rule)
    book_used: Path | None = None
    book_kind = "NONE_CONFIGURED"
    if private_book:
        book_used = private_book
        book_kind = "PRIVATE_BLIND"
        blind = load_match_openings(private_book, None, rule=rule, require_explicit_non_freestyle=True)
        for public in _all_public_opening_books():
            if public.is_file():
                check_disjoint_openings(blind, public)
    else:
        try:
            book_used = default_openings_for_rule("ltc", rule)
            book_kind = "PUBLIC_LTC_FALLBACK"
        except FileNotFoundError:
            book_used = None
            book_kind = "NONE_CONFIGURED"

    out_dir = Path(args.output).resolve() if args.output else Path(tempfile.mkdtemp(prefix="momoku-review-"))
    out_dir.mkdir(parents=True, exist_ok=True)

    base_ref = args.base_ref
    cand_ref = args.cand_ref
    pr_meta: dict[str, Any] = {}

    if bool(args.base_bin) != bool(args.cand_bin):
        raise ValueError("provide both --base-bin and --cand-bin")
    if args.pr:
        pr_info = subprocess.check_output(
            ["gh", "api", f"repos/{{owner}}/{{repo}}/pulls/{args.pr}"], cwd=REPO_ROOT, text=True,
        )
        info = json.loads(pr_info)
        pr_meta = {"number": info["number"], "title": info["title"], "author": {"login": info["user"]["login"]},
                   "url": info["html_url"], "baseRefName": info["base"]["ref"], "headRefOid": info["head"]["sha"]}
        subprocess.run(["git", "fetch", "origin", info["base"]["ref"], f"pull/{args.pr}/head"], cwd=REPO_ROOT, check=True)
        base_ref = args.base_ref or info["base"]["sha"]
        cand_ref = info["head"]["sha"]
    else:
        base_ref = base_ref or "origin/master"

    # Guardrail diff audit
    changed_files: list[str] = []
    guardrail_errors: list[str] = []
    warnings: list[str] = []
    if cand_ref:
        base_sha = subprocess.check_output(["git", "rev-parse", base_ref], cwd=REPO_ROOT, text=True).strip()
        cand_sha = subprocess.check_output(["git", "rev-parse", cand_ref], cwd=REPO_ROOT, text=True).strip()
        changed_files = [
            f.strip()
            for f in subprocess.check_output(["git", "diff", "--name-only", f"{base_sha}..{cand_sha}"], cwd=REPO_ROOT, text=True).splitlines()
            if f.strip()
        ]
        if "VERSION" in changed_files:
            guardrail_errors.append("PR modifies VERSION.")
        for f in changed_files:
            if f.startswith("bench/openings/"):
                guardrail_errors.append(f"PR modifies frozen opening book: {f}")
            if f.startswith("tests/"):
                warnings.append(f"PR modifies test file (verify no assertions were weakened): {f}")
    else:
        base_sha = cand_sha = "prebuilt"

    wt_root = Path(tempfile.mkdtemp(prefix="momoku-wt-"))
    base_wt = wt_root / "base"
    cand_wt = wt_root / "cand"
    created_worktrees: list[Path] = []
    try:
        if args.base_bin and args.cand_bin:
            base_bin = Path(args.base_bin).resolve()
            cand_bin = Path(args.cand_bin).resolve()
            base_record = json.loads(args.base_verify_report.read_text(encoding="utf-8")) if args.base_verify_report else {}
            cand_record = json.loads(args.verify_report.read_text(encoding="utf-8")) if args.verify_report else {}
            ctest_status = "SKIPPED (prebuilt binaries)"
        else:
            preset = args.preset or default_preset(True)
            print(f"[review-pr] Creating isolated worktrees: base={base_sha[:10]} cand={cand_sha[:10]}", flush=True)
            subprocess.run(["git", "worktree", "add", "--detach", str(base_wt), base_sha], cwd=REPO_ROOT, check=True)
            created_worktrees.append(base_wt)
            subprocess.run(["git", "worktree", "add", "--detach", str(cand_wt), cand_sha], cwd=REPO_ROOT, check=True)
            created_worktrees.append(cand_wt)

            ctest_nnue = _resolve_ctest_freestyle_weight(rule, nnue, nnue_black=nnue_black, nnue_white=nnue_white)
            print(f"[review-pr:{rule}] Building baseline ({preset})...", flush=True)
            base_bin = _build_worktree(base_wt, preset, args.jobs, run_tests=False, nnue=ctest_nnue)
            print(f"[review-pr:{rule}] Building & testing candidate ({preset})...", flush=True)
            cand_bin = _build_worktree(cand_wt, preset, args.jobs, run_tests=True, nnue=ctest_nnue)
            base_record = build_record(
                base_wt, preset, base_bin, nnue, rule=rule, nnue_black=nnue_black, nnue_white=nnue_white
            )
            cand_record = build_record(
                cand_wt, preset, cand_bin, nnue, rule=rule, nnue_black=nnue_black, nnue_white=nnue_white
            )
            base_weight = verification_weight(base_record, nnue)
            cand_weight = verification_weight(cand_record, nnue)
            base_weight_b = verification_weight(base_record, nnue_black)
            cand_weight_b = verification_weight(cand_record, nnue_black)
            base_weight_w = verification_weight(base_record, nnue_white)
            cand_weight_w = verification_weight(cand_record, nnue_white)
            if (base_weight, base_weight_b, base_weight_w) != (cand_weight, cand_weight_b, cand_weight_w):
                raise ValueError("NNUE capability differs between base and candidate; use --no-nnue "
                                 "for a classical comparison or select a preset supporting NNUE on both")
            nnue, nnue_black, nnue_white = cand_weight, cand_weight_b, cand_weight_w
            run_protocol_smoke(cand_bin, cand_weight, rule=rule, nnue_black=cand_weight_b, nnue_white=cand_weight_w)
            ctest_status = "PASS (ctest + protocol_smoke)"

        # Paired A/B bench
        ab_json = out_dir / "bench_ab.json"
        ab_args = argparse.Namespace(
            base=str(base_bin),
            cand=str(cand_bin),
            rule=rule,
            rounds=args.bench_rounds,
            depth=args.bench_depth,
            nodes=None,
            nnue=str(nnue) if (nnue and not args.no_nnue) else None,
            nnue_black=str(nnue_black) if (nnue_black and not args.no_nnue) else None,
            nnue_white=str(nnue_white) if (nnue_white and not args.no_nnue) else None,
            cpu=args.cpu,
            output=str(ab_json),
        )
        cmd_bench_ab(ab_args)
        bench_ab = json.loads(ab_json.read_text(encoding="utf-8"))

        # Run authoritative Pentanomial SPRT unless pure NFC and --skip-nfc-match
        match_report = None
        if not (bench_ab["non_functional_identical"] and not args.force_match):
            if book_used is None:
                book_used = default_openings_for_rule("ltc", rule)
                book_kind = "PUBLIC_LTC_FALLBACK"
            match_dir = out_dir / "match"
            match_args = argparse.Namespace(
                base=str(base_bin),
                cand=str(cand_bin),
                preset=args.preset_match,
                rule=rule,
                mode=args.mode,
                nodes=args.nodes,
                movetime=args.movetime,
                elo0=args.elo0,
                elo1=args.elo1,
                alpha=0.05,
                beta=0.05,
                max_pairs=args.max_pairs,
                min_pairs=args.min_pairs,
                openings=str(book_used),
                nnue=str(nnue) if (nnue and not args.no_nnue) else None,
                nnue_black=str(nnue_black) if (nnue_black and not args.no_nnue) else None,
                nnue_white=str(nnue_white) if (nnue_white and not args.no_nnue) else None,
                # Preserve the resolved mode: a legacy classical build may have
                # discarded an environment weight even without --no-nnue.
                no_nnue=(nnue is None and (nnue_black is None or nnue_white is None)),
                hash_mb=args.hash_mb,
                workers=args.workers,
                watchdog=120.0,
                seed=args.seed,
                base_opt=args.base_opt,
                cand_opt=args.cand_opt,
                no_draw_adjudication=getattr(args, "no_draw_adjudication", False),
                draw_min_ply=getattr(args, "draw_min_ply", DEFAULT_DRAW_ADJUDICATION["min_ply"]),
                draw_consec_plies=getattr(args, "draw_consec_plies", DEFAULT_DRAW_ADJUDICATION["consec_plies"]),
                draw_max_cp=getattr(args, "draw_max_cp", DEFAULT_DRAW_ADJUDICATION["max_cp"]),
                draw_max_ply=getattr(args, "draw_max_ply", DEFAULT_DRAW_ADJUDICATION["max_ply"]),
                draw_grace_cp=getattr(args, "draw_grace_cp", DEFAULT_DRAW_ADJUDICATION["grace_cp"]),
                draw_grace_max_ply=getattr(args, "draw_grace_max_ply", None),
                no_win_adjudication=getattr(args, "no_win_adjudication", False),
                win_min_ply=getattr(args, "win_min_ply", DEFAULT_WIN_ADJUDICATION["min_ply"]),
                win_consec_plies=getattr(args, "win_consec_plies", DEFAULT_WIN_ADJUDICATION["consec_plies"]),
                win_min_cp=getattr(args, "win_min_cp", DEFAULT_WIN_ADJUDICATION["min_cp"]),
                win_mate_consec_plies=getattr(
                    args, "win_mate_consec_plies", DEFAULT_WIN_ADJUDICATION["mate_consec_plies"]
                ),
                output=str(match_dir),
            )
            cmd_match(match_args)
            match_report = json.loads((match_dir / "report.json").read_text(encoding="utf-8"))
            audit_file = match_dir / "audit.json"
            if audit_file.exists():
                match_report["audit"] = json.loads(audit_file.read_text(encoding="utf-8"))
        elif bench_ab["non_functional_identical"]:
            print("[review-pr] Identical deterministic bench signature (NFC); skipping Elo match.", flush=True)

        verdict, reason = evaluate_review_verdict(guardrail_errors, bench_ab, match_report)
        if match_report and verdict == "APPROVE_SPRT_PASS":
            issues = gate_configuration(match_report, args.preset_match, book_used, expected_rule=rule)
            if not private_book or args.preset_match not in ("ltc", "vltc", "simplify"):
                issues.append("authoritative review requires a private LTC or simplify gate")
            if issues:
                verdict, reason = "NEEDS_MANUAL_REVIEW", "; ".join(issues)

        bench_errors = check_bench_evidence(bench_ab, base_record, cand_record, base_sha, cand_sha,
                                            verdict == "APPROVE_NFC_PERF", args.isa_comparison)
        if bench_errors and not verdict.startswith("BLOCKED"):
            verdict, reason = "NEEDS_MANUAL_REVIEW", "; ".join(bench_errors)

        if args.base_bin and args.cand_bin:
            expected_nnue_digest = bench_ab.get("nnue_sha256")
            expected_nnue_b = bench_ab.get("nnue_black_sha256")
            expected_nnue_w = bench_ab.get("nnue_white_sha256")
            verify_hard: list[str] = []
            verify_incomplete: list[str] = []
            if cand_record:
                h_err, inc_err = validate_verify_record(
                    cand_record,
                    expected_rule=rule,
                    expected_nnue_sha256=expected_nnue_digest,
                    expected_nnue_black_sha256=expected_nnue_b,
                    expected_nnue_white_sha256=expected_nnue_w,
                    require_checks=True,
                    require_asan=True,
                    context="cand verify",
                )
                verify_hard.extend(h_err)
                verify_incomplete.extend(inc_err)
            else:
                verify_incomplete.append("cand verify: missing --verify-report for prebuilt candidate")
            if base_record:
                h_err, inc_err = validate_verify_record(
                    base_record,
                    expected_rule=rule,
                    expected_nnue_sha256=expected_nnue_digest,
                    expected_nnue_black_sha256=expected_nnue_b,
                    expected_nnue_white_sha256=expected_nnue_w,
                    require_checks=True,
                    require_asan=False,
                    context="base verify",
                )
                verify_hard.extend(h_err)
                verify_incomplete.extend(inc_err)
            if verify_hard:
                verdict, reason = "BLOCKED_VERIFY_FAIL", "; ".join(verify_hard)
            elif verify_incomplete and verdict.startswith("APPROVE"):
                verdict, reason = "NEEDS_MANUAL_REVIEW", "; ".join(verify_incomplete)

        lines = [
            f"## Maintainer Authoritative Review — `{verdict}`",
            "",
            f"- **Decision**: **{verdict}** — {reason}",
        ]
        if pr_meta:
            lines.append(f"- **PR**: #{pr_meta['number']} ({pr_meta['title']}) by `@{pr_meta['author']['login']}`")
        lines.extend(
            [
                f"- **Base / Cand SHA**: `{base_sha[:12]}` vs `{cand_sha[:12]}`",
                f"- **Verification Host**: `{platform.node()}` ({platform.system()}, {os.cpu_count()} logical CPUs)",
                f"- **Candidate Tests**: `{ctest_status}`",
                f"- **Opening Book**: `{book_used.name}` (`{book_kind}`, `sha256:{sha256_file(book_used)[:12]}`)"
                if book_used is not None
                else f"- **Opening Book**: _not used (pure NFC speed review; `{book_kind}`)_",
                f"- **Paired Bench-AB ({bench_ab['rounds']} rounds, depth={bench_ab['depth']})**: "
                f"median `{bench_ab['median_delta_pct']:+.2f}%` "
                f"(base `{bench_ab['base_median_nps']:,}` vs cand `{bench_ab['cand_median_nps']:,}` NPS, "
                f"NFC identical: `{'YES' if bench_ab['non_functional_identical'] else 'NO'}`)",
            ]
        )
        if guardrail_errors:
            lines.append("- **Guardrail Errors**:")
            for e in guardrail_errors:
                lines.append(f"  - ❌ {e}")
        if warnings:
            lines.append("- **Review Warnings**:")
            for w in warnings:
                lines.append(f"  - ⚠️ {w}")
        if match_report:
            lines.append("")
            lines.append(render_pr_match_markdown(match_report).rstrip())
            if match_report.get("audit"):
                a = match_report["audit"]
                lines.append(f"- **Independent audit (`verify-games`)**: `{a['status']}` — {a['summary']}")
            lines.append(
                f"- **Interactive report**: `{match_dir / 'report.html'}` (LLR/Elo curves + 15x15 replay of every game; "
                "maintainers may attach it to the PR)"
            )

        review_md = "\n".join(lines) + "\n"
        (out_dir / "review.md").write_text(review_md, encoding="utf-8")
        (out_dir / "review.json").write_text(
            json.dumps(
                {
                    "schema": "momoku-maintainer-review-v1",
                    "verdict": verdict,
                    "reason": reason,
                    "pr": pr_meta,
                    "base_sha": base_sha,
                    "cand_sha": cand_sha,
                    "changed_files": changed_files,
                    "guardrail_errors": guardrail_errors,
                    "warnings": warnings,
                    "book_kind": book_kind,
                    "bench_ab": bench_ab,
                    "match": match_report,
                },
                indent=2,
            )
            + "\n",
            encoding="utf-8",
        )
        print("\n" + review_md)
        print(f"Saved review artifacts to {out_dir}")

        if args.comment and args.pr:
            subprocess.run(
                ["gh", "pr", "comment", str(args.pr), "--body-file", str(out_dir / "review.md")],
                cwd=REPO_ROOT,
                check=True,
            )
            print(f"Posted review comment to PR #{args.pr}")

        return 0 if verdict.startswith("APPROVE") or verdict == "NEEDS_MANUAL_REVIEW" else 1
    finally:
        for wt in created_worktrees:
            subprocess.run(["git", "worktree", "remove", "--force", str(wt)], cwd=REPO_ROOT, check=False)
        shutil.rmtree(wt_root, ignore_errors=True)


# ---------------------------------------------------------------------------
# PR Guardrail Check & Stockfish-style PR Body Generator
# ---------------------------------------------------------------------------


def check_bench_evidence(ab: dict[str, Any], base: dict[str, Any], cand: dict[str, Any],
                         base_commit: str, cand_commit: str, performance_gate: bool,
                         isa_comparison: list[str] | None = None) -> list[str]:
    errors = []
    ab_rule: str | None = None
    try:
        ab_rule = normalize_rule(ab.get("rule"), context="bench-ab rule")
    except ValueError as exc:
        errors.append(str(exc))
    weight = ab.get("nnue_sha256")
    weight_key = nnue_digest_key(ab)
    hash_pattern = r"[0-9a-f]{64}"
    nnue_errs = validate_nnue_report_fields(ab, require_sha_if_path=True, context="bench-ab")
    if "nnue_sha256" not in ab or nnue_errs:
        errors.append("missing or inconsistent benchmark weight identity")
    has_weight = weight_key != ("none",)
    expected_mode = "yes" if has_weight else "no"
    try:
        derived = summarize_bench_pairs(ab.get("samples"))
    except (KeyError, TypeError, ValueError) as exc:
        return errors + [f"insufficient bench evidence: {exc}"]
    if ab_rule is not None:
        for i, sample in enumerate(ab["samples"], 1):
            for side in ("base", "cand"):
                s_rule = sample[side].get("rule")
                if s_rule is None:
                    if ab_rule != "freestyle":
                        errors.append(f"{side} round {i}: missing rule for {ab_rule} bench-ab")
                        break
                elif str(s_rule).strip().lower() != ab_rule:
                    errors.append(f"{side} round {i}: rule {s_rule!r} differs from bench-ab rule {ab_rule!r}")
                    break
    isa_names = NNUE_ISA_NAMES
    for side, record, commit in (("base", base, base_commit), ("cand", cand, cand_commit)):
        if not record:
            errors.append(f"insufficient evidence: missing {side} verification record")
            continue
        if ab_rule is not None:
            rec_rule = record.get("rule")
            if rec_rule is None:
                if ab_rule != "freestyle":
                    errors.append(f"{side} verification record missing rule for {ab_rule} bench-ab")
            elif str(rec_rule).strip().lower() != ab_rule:
                errors.append(f"{side} verification rule {rec_rule!r} differs from bench-ab rule {ab_rule!r}")
        short = record.get("git_rev") or ""
        if (not re.fullmatch(r"[0-9a-f]{7,40}", short) or not commit.startswith(short)
                or record.get("git_commit") != commit):
            errors.append(f"{side} verification is not for the specified clean commit")
        digest = ab.get(f"{side}_sha256")
        if not re.fullmatch(hash_pattern, str(digest)) or digest != record.get("engine_sha256"):
            errors.append(f"{side} executable differs from verified build")
        bridge = record.get("engine_bridge_sha256")
        isa = record.get("engine_isa")
        requires_bridge = isa != "disabled" and record.get("nnue_static_link") is not True
        if (f"{side}_bridge_sha256" not in ab or "engine_bridge_sha256" not in record
                or ab[f"{side}_bridge_sha256"] != bridge or (requires_bridge and not re.fullmatch(hash_pattern, str(bridge)))):
            errors.append(f"missing or mismatched {side} bridge provenance")
        if "nnue_sha256" not in record or weight_key != nnue_digest_key(record):
            errors.append(f"{side} verification and benchmark weights differ")
        if isa not in isa_names or not record.get("configuration") or not record.get("build_settings"):
            errors.append(f"missing {side} build configuration or ISA")
            continue
        for i, sample in enumerate(ab["samples"], 1):
            info = str(sample[side].get("nnue_info", ""))
            match = re.fullmatch(r"(yes|no) \(([^ )]+)(?: [^\n]*)?\)", info)
            if not match or match[1] != expected_mode or match[2] != isa_names[isa]:
                errors.append(f"{side} round {i}: NNUE mode or ISA differs from verification")
                break
    if base and cand:
        if base.get("configuration") != cand.get("configuration") or base.get("build_settings") != cand.get("build_settings"):
            errors.append("base and candidate build configurations/toolchains differ")
        isas = [base.get("engine_isa"), cand.get("engine_isa")]
        if isa_comparison is not None:
            if not has_weight or isa_comparison != isas or isas[0] == isas[1]:
                errors.append("declared ISA comparison differs from verified NNUE builds")
        # A historical classical-only build can be compared with an unloaded
        # NNUE build. Every sample still has to match its own verified ISA and
        # the classical mode above; compiler/settings checks remain unchanged.
        elif isas[0] != isas[1] and not (not has_weight and "disabled" in isas):
            errors.append("different ISA builds require --isa-comparison BASE_ISA CAND_ISA")
    for key, value in derived.items():
        if ab.get(key) != value:
            errors.append(f"bench summary disagrees with paired samples: {key}")
    if performance_gate and (derived["rounds"] < 9 or not derived["non_functional_identical"]
                             or derived["median_delta_pct"] < 1.5):
        errors.append("performance gate requires 9+ matching rounds and median gain >= 1.5%")
    return errors


def _verify_frozen_gate_book(
    book: Path,
    base_ref: str,
    rule: str,
    *,
    allow_unfrozen: bool = False,
) -> list[str]:
    """Verify an official gate opening book's rule tag, size, D4 uniqueness, and frozen git provenance."""
    errors: list[str] = []
    if not book.is_file():
        return [f"opening book does not exist: {book}"]
    if not allow_unfrozen:
        try:
            rel_posix = book.resolve().relative_to(REPO_ROOT.resolve()).as_posix()
        except ValueError:
            errors.append(f"opening book {book} is outside repository and not frozen in {base_ref}")
            rel_posix = None
        if rel_posix is not None:
            proc = subprocess.run(
                ["git", "show", f"{base_ref}:{rel_posix}"],
                cwd=REPO_ROOT,
                capture_output=True,
            )
            if proc.returncode != 0:
                errors.append(
                    f"opening book {rel_posix} is not frozen in {base_ref} "
                    f"(official {rule} gates require maintainer-frozen opening books)"
                )
            else:
                disk_norm = book.read_bytes().replace(b"\r\n", b"\n")
                blob_norm = proc.stdout.replace(b"\r\n", b"\n")
                if disk_norm != blob_norm:
                    errors.append(f"opening book {rel_posix} differs from frozen version in {base_ref}")
    try:
        openings = load_match_openings(book, None, rule=rule, require_explicit_non_freestyle=True)
    except (OSError, ValueError, KeyError, TypeError, json.JSONDecodeError) as exc:
        errors.append(str(exc))
        return errors
    if len(openings) < MIN_OFFICIAL_BOOK_OPENINGS:
        errors.append(
            f"opening book {book.name} has only {len(openings)} openings "
            f"(< {MIN_OFFICIAL_BOOK_OPENINGS} required for official gates)"
        )
    keys: set[Any] = set()
    for op in openings:
        key = d4_canonical_key([tuple(map(int, move.split(","))) for move in op["moves"]])
        if key in keys:
            errors.append(f"opening book {book.name} contains duplicate D4 openings")
            break
        keys.add(key)
    return errors


def cmd_pr_check(args: argparse.Namespace) -> int:
    base_ref = args.base_ref
    diff_files = subprocess.check_output(
        ["git", "diff", "--name-only", base_ref], cwd=REPO_ROOT, text=True
    ).splitlines()
    diff_files = [f.strip() for f in diff_files if f.strip()]

    violations: list[str] = []
    if "VERSION" in diff_files and not args.allow_version:
        violations.append("VERSION was modified (normal tuning/feature PRs must not bump VERSION).")
    for f in diff_files:
        if f.startswith("bench/openings/") and not args.allow_openings:
            violations.append(f"Frozen opening book modified: {f} (PRs must not alter verification openings).")

    sections: list[str] = [
        "## Summary",
        args.summary or "_Describe the single, attributable change and hypothesis here._",
        "",
        f"- **Branch / Commit**: `{git_rev_short()}` (against `{base_ref}`)",
        f"- **Changed files**: `{', '.join(diff_files) if diff_files else '(none)'}`",
        "",
    ]

    vr: dict[str, Any] = {}
    if args.verify_report:
        vr = json.loads(Path(args.verify_report).read_text(encoding="utf-8"))
        head_commit_vr = subprocess.check_output(
            ["git", "rev-parse", "--verify", "HEAD^{commit}"], cwd=REPO_ROOT, text=True
        ).strip()
        vr_hard, vr_incomplete = validate_verify_record(
            vr,
            expected_commit=head_commit_vr,
            require_checks=True,
            require_asan=True,
            context="verify",
        )
        if vr_hard or vr_incomplete:
            violations.append(
                "correctness / sanitizer verification incomplete or failed"
                + (f": {'; '.join(vr_hard + vr_incomplete)}" if (vr_hard or vr_incomplete) else "")
            )
        sections.append("## Correctness & Bench")
        sections.append(f"- **Checks**: `{vr.get('checks')}`")
        if "bench_nnue" in vr:
            bn = vr["bench_nnue"]
            sections.append(f"- **NNUE Bench**: `nodes={bn['nodes']}`, `nps={bn['nps']:,}`, `sig={bn['signature']}` (`{bn['nnue_info']}`)")
        if "bench_classical" in vr:
            bc = vr["bench_classical"]
            sections.append(f"- **Classical Bench**: `nodes={bc['nodes']}`, `nps={bc['nps']:,}`, `sig={bc['signature']}`")
        sections.append("")

    if args.bench_ab_report:
        ab = json.loads(Path(args.bench_ab_report).read_text(encoding="utf-8"))
        base_verify = json.loads(args.base_verify_report.read_text(encoding="utf-8")) if args.base_verify_report else {}
        base_commit, head = (
            subprocess.check_output(["git", "rev-parse", "--verify", f"{ref}^{{commit}}"], cwd=REPO_ROOT, text=True).strip()
            for ref in (base_ref, "HEAD")
        )
        errors = check_bench_evidence(ab, base_verify, vr if args.verify_report else {}, base_commit, head,
                                      not (args.stc_report or args.ltc_report), args.isa_comparison)
        if base_verify:
            bv_hard, bv_incomplete = validate_verify_record(
                base_verify,
                expected_rule=ab.get("rule"),
                expected_nnue_sha256=ab.get("nnue_sha256"),
                expected_nnue_black_sha256=ab.get("nnue_black_sha256"),
                expected_nnue_white_sha256=ab.get("nnue_white_sha256"),
                expected_commit=base_commit,
                require_checks=True,
                require_asan=False,
                context="base verify",
            )
            errors.extend(bv_hard + bv_incomplete)
        if args.verify_report:
            cv_hard, cv_incomplete = validate_verify_record(
                vr,
                expected_rule=ab.get("rule"),
                expected_nnue_sha256=ab.get("nnue_sha256"),
                expected_nnue_black_sha256=ab.get("nnue_black_sha256"),
                expected_nnue_white_sha256=ab.get("nnue_white_sha256"),
                expected_commit=head,
                require_checks=True,
                require_asan=True,
                context="cand verify",
            )
            errors.extend(cv_hard + cv_incomplete)
        if git_rev_short().endswith("-dirty"):
            errors.append("candidate working tree is dirty")
        violations.extend(errors)
        if errors:
            sections.append("Paired A/B speed evidence rejected: " + "; ".join(errors))
            sections.append("")
        else:
            sections.append("## Paired A/B Speedup Benchmark")
            sections.append(f"- **Verified builds**: `{base_verify['git_commit'][:12]}` ({base_verify['configuration']}, "
                            f"{base_verify['engine_isa']}) vs `{vr['git_commit'][:12]}` ({vr['configuration']}, {vr['engine_isa']})")
            sections.append(
                f"- **Median NPS delta**: `{ab['median_delta_pct']:+.2f}%` "
                f"(base `{ab['base_median_nps']:,}` vs cand `{ab['cand_median_nps']:,}`, "
                f"range `[{ab['min_delta_pct']:+.2f}%, {ab['max_delta_pct']:+.2f}%]` over {ab['rounds']} alternating rounds)"
            )
            sections.append(
                f"- **Non-functional identical bench**: `{'YES' if ab['non_functional_identical'] else 'NO'}` "
                f"(base `{ab['base_signature']}` vs cand `{ab['cand_signature']}`)"
            )
            sections.append("")

    stage_reports = []
    gate_book_styles: dict[str, str] = {}
    for label, path in (("STC", args.stc_report), ("LTC", args.ltc_report)):
        if path:
            report_path = Path(path)
            if report_path.resolve() != (report_path.parent / "report.json").resolve():
                violations.append(f"{label}: supply the canonical report.json next to games.jsonl")
                continue
            mr = json.loads(report_path.read_text(encoding="utf-8"))
            stage_reports.append(mr)
            for sha_key in ("base_sha256", "cand_sha256"):
                if not _is_valid_sha256(mr.get(sha_key)):
                    violations.append(f"{label}: missing or invalid {sha_key}")
            if args.verify_report and mr.get("cand_sha256") != vr.get("engine_sha256"):
                violations.append(f"{label}: candidate differs from verified binary")
            if args.bench_ab_report and any(mr.get(k) != ab.get(k) for k in ("base_sha256", "cand_sha256")):
                violations.append(f"{label}: match binaries differ from bench")
            if args.bench_ab_report and str(mr.get("rule") or DEFAULT_RULE).strip().lower() != str(ab.get("rule") or DEFAULT_RULE).strip().lower():
                violations.append(f"{label}: match rule differs from bench-ab")
            if label == "LTC" and not args.stc_report and mr.get("preset") == "simplify":
                preset = "simplify"
            elif label == "LTC" and mr.get("preset") == "vltc":
                preset = "vltc"
            else:
                preset = label.lower()
            mr_rule: str | None = None
            expected_book: Path | None = None
            try:
                mr_rule = normalize_rule(mr.get("rule"), context=f"{label} rule")
                if args.verify_report:
                    vr_match_hard, vr_match_incomplete = validate_verify_record(
                        vr,
                        expected_rule=mr_rule,
                        expected_nnue_sha256=mr.get("nnue_sha256"),
                        expected_nnue_black_sha256=mr.get("nnue_black_sha256"),
                        expected_nnue_white_sha256=mr.get("nnue_white_sha256"),
                        require_checks=True,
                        require_asan=False,
                        context=f"{label} verify",
                    )
                    violations.extend(vr_match_hard + vr_match_incomplete)
                gate_book_style = resolve_gate_book_style(mr, preset, mr_rule)
                gate_book_styles[label] = gate_book_style
                expected_book = default_openings_for_rule(preset, mr_rule, book_style=gate_book_style)
                issues = gate_configuration(mr, preset, expected_book, args.legacy_clock_base, expected_rule=mr_rule)
                # Official match gates ALWAYS require maintainer-frozen opening books from base_ref;
                # --allow-openings only permits opening-book maintenance PRs to edit bench/openings/.
                issues.extend(
                    _verify_frozen_gate_book(
                        expected_book, base_ref, mr_rule, allow_unfrozen=False
                    )
                )
                other_preset = "ltc" if preset == "stc" else "stc"
                try:
                    paired_book = default_openings_for_rule(other_preset, mr_rule, book_style=gate_book_style)
                except FileNotFoundError:
                    paired_book = None
                if paired_book is not None and paired_book.is_file():
                    if expected_book.resolve() == paired_book.resolve():
                        issues.append(f"{expected_book.name} must not alias {paired_book.name}")
                    else:
                        try:
                            cur_openings = load_match_openings(expected_book, None, rule=mr_rule)
                            check_disjoint_openings(cur_openings, paired_book)
                        except (OSError, ValueError, KeyError, TypeError, json.JSONDecodeError) as exc:
                            issues.append(f"STC/LTC opening book isolation failed: {exc}")
            except (ValueError, FileNotFoundError) as exc:
                issues = [str(exc)]
            if mr["sprt"]["status"] != "H1_ACCEPTED":
                issues.append("SPRT did not pass")
            violations.extend(f"{label}: {issue}" for issue in issues)
            sections.append(render_pr_match_markdown(mr).rstrip())
            audit = (
                audit_match_dir(report_path.parent, expected_book=expected_book)
                if (report_path.parent / "games.jsonl").exists()
                else None
            )
            if audit is None:
                violations.append(f"{label}: games.jsonl missing next to {report_path.name}; the match cannot be audited.")
            else:
                sections.append(f"- **Independent audit (`verify-games`)**: `{audit['status']}` — {audit['summary']}")
                check_status = {c["name"]: c["status"] for c in audit["checks"]}
                required_checks = [
                    "rule_adjudicator",
                    "opening_schedule",
                    "pair_completeness",
                    "game_rejudge",
                    "sprt_recompute",
                    "stopping_rule",
                ]
                if (mr_rule is not None and mr_rule != "freestyle") or mr.get("schema") == "momoku-sprt-match-v3":
                    required_checks.extend(["run_integrity", "games_log_integrity", "search_budget"])
                    if mr.get("mode") == "clock":
                        required_checks.append("time_forfeits")
                unpassed_required = [name for name in required_checks if check_status.get(name) != "pass"]
                if audit["status"] != "PASS" or unpassed_required:
                    failed = [c for c in audit["checks"] if c["status"] == "fail"]
                    sections.extend(f"  - `{c['name']}` — {c['detail']}" for c in failed)
                    detail_names = sorted({c["name"] for c in failed} | set(unpassed_required))
                    violations.append(f"{label}: games.jsonl audit FAILED ({', '.join(detail_names)}).")
            sections.append(
                "- **Interactive report**: attach `report.html` from the match directory (LLR/Elo curves + replay of every game)."
            )
            sections.append("")

    if len(stage_reports) == 2:
        for key in (
            "base_sha256",
            "cand_sha256",
            "base_bridge_sha256",
            "cand_bridge_sha256",
            "nnue_sha256",
            "nnue_black_sha256",
            "nnue_white_sha256",
            "base_EvalFile_sha256",
            "cand_EvalFile_sha256",
            "base_PolicyFile_sha256",
            "cand_PolicyFile_sha256",
            "base_DatabaseFile_sha256",
            "cand_DatabaseFile_sha256",
            "base_options",
            "cand_options",
        ):
            if stage_reports[0].get(key) != stage_reports[1].get(key):
                violations.append(f"STC and LTC disagree on {key}")
        if str(stage_reports[0].get("rule") or DEFAULT_RULE).strip().lower() != str(stage_reports[1].get("rule") or DEFAULT_RULE).strip().lower():
            violations.append("STC and LTC disagree on rule")
        if len(gate_book_styles) == 2 and len(set(gate_book_styles.values())) > 1:
            violations.append(
                f"STC and LTC disagree on opening book style ({gate_book_styles})"
            )

    body = "\n".join(sections) + "\n"
    if args.output:
        out_path = Path(args.output)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(body, encoding="utf-8")
        print(f"Wrote PR body to {out_path}")
    else:
        print(body)

    if violations:
        print("PR GUARDRAIL VIOLATIONS:", file=sys.stderr)
        for v in violations:
            print(f"  - {v}", file=sys.stderr)
        return 1
    return 0


# ---------------------------------------------------------------------------
# CLI entrypoint
# ---------------------------------------------------------------------------


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(dest="cmd", required=True)

    pv = sub.add_parser("verify", help="Build, run unit/NNUE tests, protocol smoke, bench, and optional ASan")
    pv.add_argument("--worktree", type=Path, help="Build and verify this checkout, recording its commit and product hashes")
    pv.add_argument("--preset", help="CMake configure preset (auto-detected if omitted)")
    pv.add_argument("--rule", choices=SUPPORTED_RULES, default=DEFAULT_RULE, help="Rule for protocol smoke and deterministic bench")
    pv.add_argument("--nnue", help="Path to Rapfi Mix9SVQ weight file")
    pv.add_argument("--nnue-black", default=None, help="Path to Black-perspective NNUE weight file (dual-weight rules such as renju)")
    pv.add_argument("--nnue-white", default=None, help="Path to White-perspective NNUE weight file (dual-weight rules such as renju)")
    pv.add_argument("--jobs", type=int, default=min(16, available_cpus()))
    pv.add_argument("--bench-depth", type=int, default=12)
    pv.add_argument("--asan", action="store_true", help="Also build & test linux-asan (ASan+UBSan)")
    pv.add_argument("--skip-format", action="store_true")
    pv.add_argument("--strict-format", action="store_true")
    pv.add_argument("--output", help="Write JSON verify report to path")
    pv.set_defaults(func=cmd_verify)

    pb = sub.add_parser("bench", help="Run Stockfish-style deterministic builtin bench")
    pb.add_argument("--engine", required=True)
    pb.add_argument("--rule", choices=SUPPORTED_RULES, default=DEFAULT_RULE)
    pb.add_argument("--depth", type=int, default=12)
    pb.add_argument("--nodes", type=int, default=None)
    pb.add_argument("--nnue", default=None, help="Explicit NNUE weight path (omit for classical eval; does not auto-load env weights)")
    pb.add_argument("--nnue-black", default=None, help="Explicit Black-perspective NNUE weight path (paired with --nnue-white)")
    pb.add_argument("--nnue-white", default=None, help="Explicit White-perspective NNUE weight path (paired with --nnue-black)")
    pb.add_argument("--cpu", type=int, default=None)
    pb.set_defaults(func=cmd_bench)

    pab = sub.add_parser("bench-ab", help="Alternating paired A/B NPS benchmark")
    pab.add_argument("--base", required=True)
    pab.add_argument("--cand", required=True)
    pab.add_argument("--rule", choices=SUPPORTED_RULES, default=DEFAULT_RULE)
    pab.add_argument("--rounds", type=int, default=9)
    pab.add_argument("--depth", type=int, default=14)
    pab.add_argument("--nodes", type=int, default=None)
    pab.add_argument("--nnue", default=None, help="Explicit NNUE weight path (omit for classical eval; does not auto-load env weights)")
    pab.add_argument("--nnue-black", default=None, help="Explicit Black-perspective NNUE weight path (paired with --nnue-white)")
    pab.add_argument("--nnue-white", default=None, help="Explicit White-perspective NNUE weight path (paired with --nnue-black)")
    pab.add_argument("--cpu", type=int, default=None)
    pab.add_argument("--output", default=None)
    pab.set_defaults(func=cmd_bench_ab)

    pm = sub.add_parser("match", help="Run parallel color-swapped Pentanomial SPRT match")
    pm.add_argument("--base", required=True, help="Baseline engine binary")
    pm.add_argument("--cand", default=None, help="Candidate engine binary (defaults to --base for option-only tests)")
    pm.add_argument("--preset", choices=sorted(PRESETS.keys()), default="stc")
    pm.add_argument("--rule", choices=SUPPORTED_RULES, default=DEFAULT_RULE, help="Game rule (freestyle, standard, or renju)")
    pm.add_argument(
        "--mode",
        choices=("clock", "nodes", "movetime"),
        default="clock",
        help="clock = fishtest-style BASE+INC game clock (default); nodes = fixed nodes/move (deterministic); movetime = fixed ms/move",
    )
    pm.add_argument("--tc", default=None, help="Game clock BASE+INC in seconds (default: preset, e.g. stc 20+0.2, ltc 60+0.6, vltc 180+1.8)")
    pm.add_argument(
        "--nodestime",
        default="0",
        help="Stockfish-style nodes-as-time for --mode clock: N nodes per virtual ms (1..10000), 'auto' (450 NNUE / 1280 classical), or 0 for real wall-clock",
    )
    pm.add_argument("--no-tc-scaling", action="store_true", help="Use the nominal TC without NPS-based scaling")
    pm.add_argument("--nodes", type=int, default=None)
    pm.add_argument("--movetime", type=int, default=None)
    pm.add_argument("--elo0", type=float, default=None)
    pm.add_argument("--elo1", type=float, default=None)
    pm.add_argument("--alpha", type=float, default=None)
    pm.add_argument("--beta", type=float, default=None)
    pm.add_argument("--max-pairs", type=int, default=None)
    pm.add_argument("--min-pairs", type=int, default=12, help="Minimum pairs before SPRT early stopping")
    pm.add_argument("--openings", default=None)
    pm.add_argument(
        "--book-style",
        choices=SUPPORTED_BOOK_STYLES,
        default=DEFAULT_BOOK_STYLE,
        help="Default opening book style when --openings is omitted (balanced or uho)",
    )
    pm.add_argument("--nnue", default=None)
    pm.add_argument("--nnue-black", default=None, help="Black-perspective NNUE weight path (paired with --nnue-white)")
    pm.add_argument("--nnue-white", default=None, help="White-perspective NNUE weight path (paired with --nnue-black)")
    pm.add_argument("--no-nnue", action="store_true", help="Disable NNUE even if default weight exists")
    pm.add_argument("--hash-mb", type=int, default=32)
    pm.add_argument("--workers", type=int, default=max(1, min(16, available_cpus() // 2)))
    pm.add_argument("--watchdog", type=float, default=120.0)
    pm.add_argument("--seed", type=int, default=20261130)
    pm.add_argument("--base-opt", action="append", help="Extra UCI option for base (KEY=VALUE)")
    pm.add_argument("--cand-opt", action="append", help="Extra UCI option for candidate (KEY=VALUE)")
    pm.add_argument(
        "--output",
        default=None,
        help="Directory for games.jsonl, report.json, audit.json, pr_report.md and final interactive report.html",
    )
    def add_draw_adjudication_args(parser: argparse.ArgumentParser) -> None:
        parser.add_argument(
            "--no-draw-adjudication",
            action="store_true",
            help="Disable score+ply draw adjudication and play draws to a full 225-stone board",
        )
        parser.add_argument(
            "--draw-min-ply",
            type=int,
            default=DEFAULT_DRAW_ADJUDICATION["min_ply"],
            help=f"Earliest ply for score-based draw adjudication (default: {DEFAULT_DRAW_ADJUDICATION['min_ply']})",
        )
        parser.add_argument(
            "--draw-consec-plies",
            type=int,
            default=DEFAULT_DRAW_ADJUDICATION["consec_plies"],
            help=f"Consecutive exact-score plies within --draw-max-cp to adjudicate draw (default: {DEFAULT_DRAW_ADJUDICATION['consec_plies']})",
        )
        parser.add_argument(
            "--draw-max-cp",
            type=int,
            default=DEFAULT_DRAW_ADJUDICATION["max_cp"],
            help=f"Maximum |score| in cp for score-based draw adjudication (default: {DEFAULT_DRAW_ADJUDICATION['max_cp']})",
        )
        parser.add_argument(
            "--draw-max-ply",
            type=int,
            default=DEFAULT_DRAW_ADJUDICATION["max_ply"],
            help=f"Soft ply cap for non-decisive draw adjudication (default: {DEFAULT_DRAW_ADJUDICATION['max_ply']})",
        )
        parser.add_argument(
            "--draw-grace-cp",
            type=int,
            default=DEFAULT_DRAW_ADJUDICATION["grace_cp"],
            help=(
                "Defer ply-cap draw when confirmed |score| >= this cp threshold up to --draw-grace-max-ply "
                f"(default: {DEFAULT_DRAW_ADJUDICATION['grace_cp']}; 0 disables non-mate eval grace)"
            ),
        )
        parser.add_argument(
            "--draw-grace-max-ply",
            type=int,
            default=None,
            help=(
                "Hard ply ceiling for non-mate decisive grace deferral "
                f"(default: min(225, max({DEFAULT_DRAW_ADJUDICATION['grace_max_ply']}, --draw-max-ply + 40)); "
                "set equal to --draw-max-ply to disable all ply-cap grace)"
            ),
        )
        parser.add_argument(
            "--no-win-adjudication",
            action="store_true",
            help="Disable two-sided decisive score/mate win adjudication and play wins to five-in-a-row",
        )
        parser.add_argument(
            "--win-min-ply",
            type=int,
            default=DEFAULT_WIN_ADJUDICATION["min_ply"],
            help=f"Earliest ply for score-based win adjudication (default: {DEFAULT_WIN_ADJUDICATION['min_ply']})",
        )
        parser.add_argument(
            "--win-consec-plies",
            type=int,
            default=DEFAULT_WIN_ADJUDICATION["consec_plies"],
            help=(
                "Consecutive confirmed plies agreeing on the same winner >= --win-min-cp "
                f"(default: {DEFAULT_WIN_ADJUDICATION['consec_plies']})"
            ),
        )
        parser.add_argument(
            "--win-min-cp",
            type=int,
            default=DEFAULT_WIN_ADJUDICATION["min_cp"],
            help=f"Minimum confirmed |score| in cp for score-based win adjudication (default: {DEFAULT_WIN_ADJUDICATION['min_cp']})",
        )
        parser.add_argument(
            "--win-mate-consec-plies",
            type=int,
            default=DEFAULT_WIN_ADJUDICATION["mate_consec_plies"],
            help=(
                "Consecutive plies confirming proven mate (|score| >= 30000) for the same winner "
                f"(default: {DEFAULT_WIN_ADJUDICATION['mate_consec_plies']}; 0 disables mate shortcut)"
            ),
        )

    pm.add_argument("--live-report", action="store_true", help="Refresh HTML in a separate process during play")
    add_draw_adjudication_args(pm)
    pm.set_defaults(func=cmd_match)

    pvg = sub.add_parser("verify-games", help="Independently re-judge a match from raw games.jsonl and recompute SPRT")
    pvg.add_argument("--dir", required=True, help="Match output directory (games.jsonl + report.json)")
    pvg.add_argument("--replay", type=int, default=0, help="Re-play N sampled fixed-node games with the hashed binaries")
    pvg.add_argument("--workers", type=int, default=max(1, min(16, available_cpus() // 2)))
    pvg.add_argument("--watchdog", type=float, default=120.0)
    pvg.add_argument("--no-write", action="store_true", help="Do not write audit.json / refresh report.html")
    pvg.set_defaults(func=cmd_verify_games)

    prr = sub.add_parser("render-report", help="(Re)generate the interactive report.html for a match directory")
    prr.add_argument("--dir", required=True)
    prr.set_defaults(func=cmd_render_report)

    ps = sub.add_parser("spsa", help="Run SPSA parameter tuning on STC opening book")
    ps.add_argument("--engine", required=True)
    ps.add_argument("--rule", choices=SUPPORTED_RULES, default=DEFAULT_RULE, help="Game rule (freestyle, standard, or renju)")
    ps.add_argument("--nnue", default=None)
    ps.add_argument("--nnue-black", default=None)
    ps.add_argument("--nnue-white", default=None)
    ps.add_argument("--no-nnue", action="store_true")
    ps.add_argument("--openings", default=None)
    ps.add_argument(
        "--book-style",
        choices=SUPPORTED_BOOK_STYLES,
        default=DEFAULT_BOOK_STYLE,
        help="Default STC opening book style when --openings is omitted (balanced or uho)",
    )
    ps.add_argument("--params", default=None, help="Comma-separated parameter names to tune")
    ps.add_argument(
        "--group",
        default=None,
        help="Comma-separated orthogonal tune groups: policy_lmr,forward_pruning,singular,ordering,time,aspiration,scale,discrete,classical (time requires --mode clock or --nodestime)",
    )
    ps.add_argument("--category", default=None, help="Comma-separated legacy categories: nnue,pruning,ordering,aspiration,time,all")
    ps.add_argument("--fixed-opt", action="append", help="Fixed UCI options (KEY=VALUE)")
    ps.add_argument(
        "--mode",
        choices=("clock", "nodes", "movetime"),
        default=None,
        help="Budget mode (default: clock if --nodestime/--tc is set, else nodes)",
    )
    ps.add_argument("--tc", default=None, help="Game clock BASE+INC in seconds when --mode clock (default: 20+0.2)")
    ps.add_argument(
        "--nodestime",
        default="0",
        help="Stockfish-style nodes-as-time for --mode clock: N nodes per virtual ms (1..10000), 'auto' (450 NNUE / 1280 classical), or 0 for wall-clock",
    )
    ps.add_argument("--no-tc-scaling", action="store_true", help="Use the nominal TC without NPS-based scaling (real clock mode)")
    ps.add_argument("--nodes", type=int, default=8_000)
    ps.add_argument("--movetime", type=int, default=80)
    ps.add_argument("--iterations", type=int, default=40)
    ps.add_argument("--pairs-per-iter", type=int, default=8)
    ps.add_argument("--lr", type=float, default=1.0, help="SPSA learning rate multiplier")
    ps.add_argument("--hash-mb", type=int, default=16)
    ps.add_argument("--workers", type=int, default=max(1, min(16, available_cpus() // 2)))
    ps.add_argument("--watchdog", type=float, default=120.0)
    ps.add_argument("--seed", type=int, default=20261130)
    ps.add_argument("--output", required=True)
    add_draw_adjudication_args(ps)
    ps.set_defaults(func=cmd_spsa)

    pp = sub.add_parser("pr-check", help="Check PR guardrails and generate Stockfish-style PR body")
    pp.add_argument("--base-ref", default="origin/master")
    pp.add_argument("--summary", default=None)
    pp.add_argument("--verify-report", default=None)
    pp.add_argument("--legacy-clock-base", type=Path, help="Trusted base binary to re-probe legacy simplify reports without capability metadata")
    pp.add_argument("--bench-ab-report", default=None)
    pp.add_argument("--stc-report", default=None)
    pp.add_argument("--ltc-report", default=None)
    pp.add_argument("--output", default=None)
    pp.add_argument("--allow-version", action="store_true")
    pp.add_argument("--allow-openings", action="store_true")
    pp.add_argument("--base-verify-report", type=Path, help="Verification record for the exact base commit")
    pp.add_argument("--isa-comparison", nargs=2, metavar=("BASE_ISA", "CAND_ISA"),
                    choices=("SSE", "AVX2", "AVX2VNNI", "AVX2VNNIINT8", "AVX512", "AVX512VNNI",
                             "NEON", "NEON_DOTPROD", "NEON_I8MM", "SCALAR"),
                    help="Declare an intentional NNUE ISA-only comparison")
    pp.set_defaults(func=cmd_pr_check)

    pmb = sub.add_parser("make-private-book", help="Generate maintainer-only private blind-test opening book outside repo")
    pmb.add_argument("--engine", required=True)
    pmb.add_argument("--rule", choices=SUPPORTED_RULES, default=DEFAULT_RULE)
    pmb.add_argument("--nnue", default=None)
    pmb.add_argument("--nnue-black", default=None)
    pmb.add_argument("--nnue-white", default=None)
    pmb.add_argument("--no-nnue", action="store_true")
    pmb.add_argument("--output", default=None)
    pmb.add_argument("--count", type=int, default=256)
    pmb.add_argument("--pool-size", type=int, default=12000)
    pmb.add_argument("--screen-nodes", type=int, default=4000)
    pmb.add_argument("--max-abs-cp", type=int, default=60)
    pmb.add_argument("--workers", type=int, default=max(1, min(32, available_cpus())))
    pmb.add_argument("--seed", type=int, default=20261201)
    pmb.set_defaults(func=cmd_make_private_book)

    pr = sub.add_parser("review-pr", help="Maintainer authoritative PR review using isolated worktrees and private blind book")
    pr.add_argument("--pr", type=int, default=None, help="GitHub PR number (fetched via gh + git)")
    pr.add_argument("--base-ref", default=None, help="Base git ref (defaults to PR base or origin/master)")
    pr.add_argument("--cand-ref", default=None, help="Candidate git ref (alternative to --pr)")
    pr.add_argument("--base-bin", default=None, help="Prebuilt baseline binary (skips worktree build)")
    pr.add_argument("--cand-bin", default=None, help="Prebuilt candidate binary (skips worktree build)")
    pr.add_argument("--preset", default=None, help="CMake build preset (default: linux-nnue-avx2 / nnue-avx2)")
    pr.add_argument("--preset-match", choices=sorted(PRESETS.keys()), default="ltc")
    pr.add_argument("--rule", choices=SUPPORTED_RULES, default=DEFAULT_RULE)
    pr.add_argument("--mode", choices=("clock", "nodes", "movetime"), default="clock")
    pr.add_argument("--nodes", type=int, default=None)
    pr.add_argument("--movetime", type=int, default=None)
    pr.add_argument("--elo0", type=float, default=None)
    pr.add_argument("--elo1", type=float, default=None)
    pr.add_argument("--max-pairs", type=int, default=None)
    pr.add_argument("--min-pairs", type=int, default=16)
    pr.add_argument("--openings", default=None, help="Private blind book path (auto-detects MOMOKU_PRIVATE_OPENINGS)")
    pr.add_argument("--nnue", default=None)
    pr.add_argument("--nnue-black", default=None)
    pr.add_argument("--nnue-white", default=None)
    pr.add_argument("--no-nnue", action="store_true")
    pr.add_argument("--hash-mb", type=int, default=32)
    pr.add_argument("--jobs", type=int, default=min(16, available_cpus()))
    pr.add_argument("--workers", type=int, default=max(1, min(16, available_cpus() // 2)))
    pr.add_argument("--bench-rounds", type=int, default=9)
    pr.add_argument("--bench-depth", type=int, default=14)
    pr.add_argument("--cpu", type=int, default=None)
    pr.add_argument("--seed", type=int, default=20261201)
    pr.add_argument("--base-opt", action="append")
    pr.add_argument("--cand-opt", action="append")
    pr.add_argument("--force-match", action="store_true", help="Run SPRT match even if bench signature is identical")
    pr.add_argument("--comment", action="store_true", help="Post review.md directly to GitHub PR via gh pr comment")
    pr.add_argument("--output", default=None)
    pr.add_argument("--base-verify-report", type=Path, help="Verification record for the exact base commit")
    pr.add_argument("--isa-comparison", nargs=2, metavar=("BASE_ISA", "CAND_ISA"),
                    choices=("SSE", "AVX2", "AVX2VNNI", "AVX2VNNIINT8", "AVX512", "AVX512VNNI",
                             "NEON", "NEON_DOTPROD", "NEON_I8MM", "SCALAR"),
                    help="Declare an intentional NNUE ISA-only comparison")
    pr.add_argument("--verify-report", type=Path, help="Candidate verification record for prebuilt binaries")
    add_draw_adjudication_args(pr)
    pr.set_defaults(func=cmd_review_pr)

    return p


def main() -> int:
    parser = build_parser()
    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
