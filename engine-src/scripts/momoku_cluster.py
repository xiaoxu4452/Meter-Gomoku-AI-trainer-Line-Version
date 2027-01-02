#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
#
# Copyright (C) 2024-2026 Momoku contributors
#
# This file is part of Momoku.
"""Momoku cross-platform distributed evaluation & tournament cluster.

Lightweight Coordinator + Multi-platform Worker (Linux / Windows / macOS) using
only the Python 3.9+ standard library (HTTP + SQLite WAL + live HTML dashboard).

Key capabilities:
- Distributed Pentanomial SPRT (incremental ordered-prefix scoring, drain-on-bound
  fault accounting, lease-epoch fencing, zero-fault rule)
- Distributed Multi-Version Tournaments (Round-Robin / Gauntlet, Bradley-Terry Elo,
  N x N crosstable)
- Immutable Git commit pinning at job creation
- Heterogeneous CPU fairness via per-worker Fishtest/OpenBench single-core NPS scaling
- Multi-thread job scheduling (`slots = max_threads // job_threads`) with strict option checks
- Spot-VM fault tolerance via lease TTL renewal from claim time & automatic task requeue
- Safe-by-default loopback binding (`127.0.0.1`), mandatory Bearer token on non-loopback hosts
"""

from __future__ import annotations

import argparse
import collections
from contextlib import contextmanager
import concurrent.futures
import dataclasses
import hashlib
import hmac
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import ipaddress
import json
import math
import os
from pathlib import Path
import platform
import queue
import random
import re
import secrets
import shutil
import signal
import socket
import sqlite3
import subprocess
import sys
import threading
import time
from typing import Any, Iterator
from urllib import error as urlerror
from urllib import parse as urlparse
from urllib import request as urlrequest

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import momoku_tune as mt  # noqa: E402

DASHBOARD_TEMPLATE = SCRIPT_DIR / "cluster_dashboard_template.html"
DEFAULT_WORKER_STALE_S = 90.0
DEFAULT_HEARTBEAT_RECLAIM_S = 180.0
DEFAULT_LEASE_TTL_S = 600.0
DEFAULT_HEARTBEAT_S = 20.0
DEFAULT_DRAINING_POLICY = "strict"
VALID_DRAINING_POLICIES = ("strict", "elastic")
VALID_TRUST_LEVELS = ("trusted", "community")
COMMUNITY_FAULT_QUARANTINE_THRESHOLD = 5
TOURNAMENT_PRIOR = 1e-4
ANOMALY_SUMMARY_VERSION = 3
COORDINATOR_PROTOCOL_VERSION = 2
LEGACY_REFERENCE_NPS = {"nnue": 218_000, "classical": 1_016_000}
COORDINATOR_CAPABILITIES = (
    "standard_rule",
    "renju_rule",
    "pinned_reference_nps",
    "async_spsa",
    "pipelines",
    "only_job_id",
    "win_adjudication",
    "spsa_fishtest",
    "pause_resume",
    "elastic_draining",
    "worker_auth_roles",
    "contributor_keys",
    "weight_artifacts",
    "weight_upload",
    "cand_nnue",
    "nodestime",
)
WORKER_CAPABILITIES = (
    "draw_grace",
    "standard_rule",
    "renju_rule",
    "pinned_reference_nps",
    "async_spsa",
    "win_adjudication",
    "pause_resume",
    "cand_nnue",
    "nodestime",
)
MAX_WEIGHT_ARTIFACT_BYTES = 128 * 1024 * 1024


def required_capability_for_rule(rule: str) -> str | None:
    eff = mt.normalize_rule(rule, context="capability rule")
    if eff == "freestyle":
        return None
    if eff == "standard":
        return "standard_rule"
    if eff == "renju":
        return "renju_rule"
    return f"{eff}_rule"
FULL_COMMIT_RE = re.compile(r"^[0-9a-fA-F]{40}$")
SHA256_RE = re.compile(r"^[0-9a-fA-F]{64}$")
COORD_RE = re.compile(r"^(?:[0-9]|1[0-4]),(?:[0-9]|1[0-4])$")


def utc_now() -> float:
    return time.time()


def utc_iso(ts: float | None = None) -> str:
    return time.strftime("%Y-%m-%d %H:%M:%S UTC", time.gmtime(ts if ts is not None else time.time()))


def normalize_draining_policy(raw: Any, *, default: str = DEFAULT_DRAINING_POLICY) -> str:
    if raw is None or str(raw).strip() == "":
        return default
    val = str(raw).strip().lower()
    if val not in VALID_DRAINING_POLICIES:
        raise ValueError(f"unsupported draining_policy {raw!r}; expected one of {VALID_DRAINING_POLICIES}")
    return val


def normalize_trust_level(raw: Any, *, default: str = "trusted") -> str:
    if raw is None or str(raw).strip() == "":
        return default
    val = str(raw).strip().lower()
    if val not in VALID_TRUST_LEVELS:
        raise ValueError(f"unsupported trust_level {raw!r}; expected one of {VALID_TRUST_LEVELS}")
    return val


def apply_low_process_priority() -> str:
    """Lower current process scheduling priority so volunteer workers stay desktop-friendly."""
    if sys.platform == "win32":
        try:
            import ctypes

            handle = ctypes.windll.kernel32.GetCurrentProcess()
            below_normal = 0x00004000
            if ctypes.windll.kernel32.SetPriorityClass(handle, below_normal):
                return "BELOW_NORMAL"
        except Exception:
            return "unchanged"
        return "unchanged"
    try:
        os.nice(10)
        return "nice+10"
    except Exception:
        return "unchanged"


def make_job_id(prefix: str) -> str:
    stamp = time.strftime("%m%d-%H%M%S", time.gmtime())
    suffix = hashlib.sha256(f"{time.time_ns()}-{random.random()}".encode()).hexdigest()[:4]
    return f"{prefix}-{stamp}-{suffix}"


def default_worker_preset() -> str:
    if sys.platform == "win32":
        return "native"
    return "linux-native"


def is_loopback_host(host: str) -> bool:
    h = host.strip().lower()
    if h in ("localhost", "127.0.0.1", "::1"):
        return True
    try:
        return ipaddress.ip_address(h).is_loopback
    except ValueError:
        return False


def normalize_server_url(server_url: str) -> str:
    p = urlparse.urlparse(server_url.strip())
    scheme = (p.scheme or "http").lower()
    host = (p.hostname or "").lower()
    port = p.port or (443 if scheme == "https" else 80)
    path = p.path.rstrip("/")
    return f"{scheme}://{host}:{port}{path}"


class HTTPClientError(RuntimeError):
    def __init__(self, status_code: int, message: str, body: str = ""):
        super().__init__(message)
        self.status_code = int(status_code)
        self.body = body


class JobNotFoundError(KeyError):
    """Raised when a referenced job_id does not exist in ClusterStore."""


class WorkerNotFoundError(KeyError):
    """Raised when a referenced worker_id does not exist in ClusterStore."""


class KeyNotFoundError(KeyError):
    """Raised when a referenced contributor key_id does not exist in ClusterStore."""


class WorkerActiveError(RuntimeError):
    """Raised when refusing to delete an online worker or one with active leased tasks."""


class JobActiveError(RuntimeError):
    """Raised when refusing to delete an active job or one with active leased tasks."""


class WeightUploadDisabledError(RuntimeError):
    """Raised when POST /api/artifacts/weights is called without a configured --weights-dir."""


def _coerce_uci_value(v: str) -> str | int:
    if re.fullmatch(r"-?\d+", v):
        return int(v)
    return v


def parse_kv_list(items: list[str] | None) -> list[tuple[str, str]]:
    """Parse KEY=VALUE items into raw (key, value) string pairs preserving duplicates."""
    out: list[tuple[str, str]] = []
    for raw in items or []:
        if "=" not in raw:
            raise ValueError(f"invalid KEY=VALUE option: {raw!r}")
        k, v = raw.split("=", 1)
        k_clean, v_clean = mt.validate_uci_option_entry(k.strip(), v.strip(), "CLI option")
        out.append((k_clean, v_clean))
    return out


def parse_kv_pairs(items: list[str] | None) -> dict[str, str | int]:
    out: dict[str, str | int] = {}
    seen_ci: dict[str, tuple[str, str]] = {}
    for k, v in parse_kv_list(items):
        kl = k.lower()
        if kl in seen_ci:
            prev_k, prev_v = seen_ci[kl]
            raise ValueError(
                f"duplicate option key {k!r}={v!r} (previously set as {prev_k!r}={prev_v!r})"
            )
        seen_ci[kl] = (k, v)
        out[k] = _coerce_uci_value(v)
    return out


def sanitize_and_validate_threads(
    opts: dict[str, Any] | None,
    expected_threads: int,
    context: str,
    *,
    expected_hash_mb: int | None = None,
) -> dict[str, str | int]:
    """Ensure extra UCI options are well-formed and Threads / (optional) Hash do not conflict."""
    mt.validate_uci_options_map(opts, context)
    clean: dict[str, str | int] = {}
    for k, v in (opts or {}).items():
        kl = str(k).strip().lower()
        if kl == "threads":
            if isinstance(v, bool):
                raise ValueError(f"{context}: invalid Threads option value {v!r}")
            try:
                parsed = int(v)
            except (TypeError, ValueError) as exc:
                raise ValueError(f"{context}: invalid Threads option value {v!r}") from exc
            if parsed != expected_threads:
                raise ValueError(
                    f"{context}: option {k}={parsed} conflicts with declared threads={expected_threads}"
                )
            continue
        if kl == "hash" and expected_hash_mb is not None:
            if isinstance(v, bool):
                raise ValueError(f"{context}: invalid Hash option value {v!r}")
            try:
                parsed_h = int(v)
            except (TypeError, ValueError) as exc:
                raise ValueError(f"{context}: invalid Hash option value {v!r}") from exc
            if parsed_h != expected_hash_mb:
                raise ValueError(
                    f"{context}: option {k}={parsed_h} conflicts with declared hash_mb={expected_hash_mb}"
                )
            continue
        clean[str(k)] = v
    return clean


def normalize_allowed_sha256(raw: Any, context: str) -> dict[str, list[str]]:
    """Normalize allowed SHA-256 digests for an explicit external binary into {platform_key: [sha256, ...]}."""
    if raw is None:
        raise ValueError(f"{context}: external engine requires non-empty allowed_sha256")
    out: dict[str, list[str]] = {}

    def add_digest(plat_key: str, digest: Any) -> None:
        d = str(digest).strip().lower()
        if not SHA256_RE.fullmatch(d):
            raise ValueError(f"{context}: invalid SHA-256 digest {digest!r} for platform {plat_key!r}")
        pk = plat_key.strip() or "*"
        lst = out.setdefault(pk, [])
        if d not in lst:
            lst.append(d)

    if isinstance(raw, str):
        add_digest("*", raw)
    elif isinstance(raw, (list, tuple, set)):
        for item in raw:
            s = str(item).strip()
            if "=" in s:
                pk, d = s.split("=", 1)
                add_digest(pk, d)
            else:
                add_digest("*", s)
    elif isinstance(raw, dict):
        for pk, val in raw.items():
            if isinstance(val, (list, tuple, set)):
                for d in val:
                    add_digest(str(pk), d)
            else:
                add_digest(str(pk), val)
    else:
        raise ValueError(f"{context}: unsupported allowed_sha256 format {type(raw).__name__}")

    if not out:
        raise ValueError(f"{context}: external engine requires at least one allowed SHA-256 digest")
    return out


def is_allowed_external_sha256(
    allowed_map: dict[str, list[str]] | None, actual_sha256: str, worker_platform: str | None = None
) -> bool:
    if not allowed_map or not SHA256_RE.fullmatch(actual_sha256):
        return False
    digest = actual_sha256.lower()
    allowed: set[str] = set()
    if "*" in allowed_map:
        allowed.update(d.lower() for d in allowed_map["*"])
    if worker_platform:
        for pk, digests in allowed_map.items():
            if pk.lower() == worker_platform.lower():
                allowed.update(d.lower() for d in digests)
    return digest in allowed


def parse_participant_spec(spec: str) -> dict[str, Any]:
    """Parse 'label|git_ref[|k=v,k2=v2]' into a participant descriptor.

    For explicit external binaries, include `sha256=<64-hex>` or `sha256:<Platform/Arch>=<64-hex>`.
    """
    parts = [p.strip() for p in spec.split("|")]
    if len(parts) < 2 or len(parts) > 3 or not parts[0] or not parts[1]:
        raise ValueError(f"invalid participant {spec!r}; expected 'label|ref' or 'label|ref|Threads=4,Hash=64'")
    label, ref = parts[0], parts[1]
    raw_pairs: list[tuple[str, str]] = []
    if len(parts) == 3 and parts[2]:
        raw_pairs = parse_kv_list([tok for tok in parts[2].split(",") if tok.strip()])
    threads_values: list[int] = []
    clean_opts: dict[str, str | int] = {}
    seen_opt_ci: dict[str, tuple[str, str]] = {}
    ext_digests: dict[str, list[str]] = {}
    for k, v in raw_pairs:
        kl = k.lower()
        if kl == "threads":
            try:
                parsed = int(v)
            except ValueError as exc:
                raise ValueError(f"participant {label!r}: invalid Threads value {v!r}") from exc
            if parsed < 1:
                raise ValueError(f"participant {label!r}: Threads must be >= 1, got {parsed}")
            threads_values.append(parsed)
        elif kl == "sha256" or kl.startswith("sha256:"):
            pk = "*" if kl == "sha256" else k.split(":", 1)[1].strip()
            # Keep raw string so all-digit SHA-256 digests with leading zeroes are never coerced to int!
            ext_digests.setdefault(pk, []).append(v)
        else:
            if kl in seen_opt_ci:
                prev_k, prev_v = seen_opt_ci[kl]
                raise ValueError(
                    f"participant {label!r}: duplicate option {k!r}={v!r} "
                    f"(previously set as {prev_k!r}={prev_v!r})"
                )
            seen_opt_ci[kl] = (k, v)
            clean_opts[k] = _coerce_uci_value(v)
    if len(set(threads_values)) > 1:
        raise ValueError(f"participant {label!r}: conflicting Threads values {threads_values}")
    threads = threads_values[0] if threads_values else 1
    out: dict[str, Any] = {"label": label, "ref": ref, "threads": threads, "opts": clean_opts}
    if ext_digests:
        out["kind"] = "external"
        out["allowed_sha256"] = normalize_allowed_sha256(ext_digests, f"participant {label!r}")
    return out


def resolve_git_commit(
    ref: str, repo_dir: Path | None = None, *, require_local_object: bool = True
) -> str | None:
    """Resolve a git ref/branch/tag/SHA to a full 40-char commit hash.

    When `require_local_object=True` (default), verifies that the commit object
    actually exists in `repo_dir` even when `ref` is already a 40-char hex SHA.
    """
    ref_s = ref.strip()
    if not ref_s:
        return None
    repo = (repo_dir or REPO_ROOT).resolve()
    if repo.is_dir():
        proc = subprocess.run(
            ["git", "-C", str(repo), "rev-parse", "--verify", "--quiet", f"{ref_s}^{{commit}}"],
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
            check=False,
        )
        if proc.returncode == 0:
            sha = proc.stdout.strip().lower()
            if FULL_COMMIT_RE.fullmatch(sha):
                return sha
    if not require_local_object and FULL_COMMIT_RE.fullmatch(ref_s):
        return ref_s.lower()
    return None


def normalize_engine_spec(
    *,
    ref: str,
    commit: str | None,
    kind: str | None,
    allowed_sha256: Any,
    context: str,
    repo_dir: Path,
) -> tuple[str, str | None, dict[str, list[str]] | None]:
    """Validate and pin either a `git` engine (mandatory 40-char commit) or `external` engine (mandatory SHA-256)."""
    ref_s = str(ref).strip()
    if not ref_s:
        raise ValueError(f"{context}: engine ref is required")
    eff_kind = str(kind).strip().lower() if kind is not None else ("external" if allowed_sha256 is not None else "git")
    if eff_kind not in ("git", "external"):
        raise ValueError(f"{context}: unsupported engine kind {eff_kind!r}; expected 'git' or 'external'")

    if eff_kind == "external":
        if commit:
            raise ValueError(f"{context}: external engine cannot specify a git commit")
        norm_sha = normalize_allowed_sha256(allowed_sha256, context)
        return "external", None, norm_sha

    if allowed_sha256 is not None:
        raise ValueError(f"{context}: git engine cannot specify allowed_sha256 (set kind='external' for external binaries)")

    if commit is not None and str(commit).strip():
        c_str = str(commit).strip()
        if not FULL_COMMIT_RE.fullmatch(c_str):
            raise ValueError(f"{context}: pinned commit must be a 40-char hex SHA, got {c_str!r}")
        return "git", c_str.lower(), None

    resolved = resolve_git_commit(ref_s, repo_dir, require_local_object=True)
    if resolved is None and FULL_COMMIT_RE.fullmatch(ref_s):
        resolved = ref_s.lower()
    if not resolved:
        raise ValueError(
            f"{context}: cannot resolve git ref {ref_s!r} to a 40-char commit SHA in {repo_dir}; "
            "pass a valid git ref/40-char commit or declare an explicit external engine with allowed_sha256"
        )
    return "git", resolved, None


def verify_reported_engine_identity(
    *,
    engine_kind: str,
    pinned_commit: str | None,
    allowed_sha256: dict[str, list[str]] | None,
    label: str,
    reported_source: Any,
    reported_sha256: Any,
    worker_platform: str | None,
    context: str,
) -> None:
    """Verify that a worker's reported binary source & SHA-256 strictly match the job's pinned version."""
    src = str(reported_source or "").strip()
    sha = str(reported_sha256 or "").strip().lower()
    if not SHA256_RE.fullmatch(sha):
        raise ValueError(f"{context}: missing or invalid binary sha256 {reported_sha256!r}")
    if engine_kind == "git":
        if not pinned_commit or not FULL_COMMIT_RE.fullmatch(pinned_commit):
            raise ValueError(f"{context}: git job missing pinned commit")
        expected_src = f"git:{pinned_commit.lower()}"
        if src != expected_src:
            raise ValueError(f"{context}: reported source {src!r} does not match pinned {expected_src!r}")
        return
    if engine_kind == "external":
        expected_src = f"external:{label}:{sha[:12]}"
        if src != expected_src:
            raise ValueError(f"{context}: reported source {src!r} does not match expected {expected_src!r}")
        if not is_allowed_external_sha256(allowed_sha256, sha, worker_platform):
            raise ValueError(
                f"{context}: external binary sha256 {sha} is not allowed for platform {worker_platform!r}"
            )
        return
    raise ValueError(f"{context}: unknown engine kind {engine_kind!r}")


CLASSICAL_NNUE_VALUES = {"", "<internal>", "none", "off"}
NNUE_FILE_OPTION_NAMES = frozenset({"nnuefile", "nnueblackfile", "nnuewhitefile"})


def reject_nnue_file_in_opts(opts: dict[str, Any] | None, context: str) -> None:
    """Fishtest/OpenBench rule: forbid overriding match-wide weight/rule options inside per-side UCI options.

    Evaluation mode and NNUE weight SHA-256 are pinned once at job creation (`use_nnue` + `nnue_sha256`),
    and game rule is a match-wide invariant rather than a per-side engine option.
    """
    mt.validate_uci_options_map(opts, context)
    for k in (opts or {}).keys():
        lk = str(k).strip().lower()
        if lk in NNUE_FILE_OPTION_NAMES:
            raise ValueError(
                f"{context}: overriding {k} via extra UCI options is forbidden; "
                "pin weights at job creation via --nnue-sha256 / --nnue "
                "(or --nnue-black-sha256 + --nnue-white-sha256) or use --no-nnue for classical"
            )
        if lk == "rule":
            rules_csv = ",".join(mt.SUPPORTED_RULES)
            raise ValueError(
                f"{context}: overriding {k} via per-side extra UCI options is forbidden; "
                f"pass top-level --rule {{{rules_csv}}} at job creation instead"
            )
        if lk in mt.DATABASE_OPTION_NAMES:
            raise ValueError(
                f"{context}: overriding database option {k} via per-side extra UCI options is forbidden in cluster jobs"
            )


def find_forbidden_database_opts_in_job_cfg(job_kind: str, cfg: dict[str, Any]) -> list[str]:
    """Return any forbidden per-side Database* UCI options embedded in a cluster job config."""
    if not isinstance(cfg, dict):
        return []
    found: list[str] = []
    sides: list[tuple[str, Any]] = []
    if job_kind == "sprt":
        sides.append(("base_opts", cfg.get("base_opts")))
        sides.append(("cand_opts", cfg.get("cand_opts")))
    elif job_kind == "spsa":
        sides.append(("base_opts", cfg.get("base_opts")))
        for p in cfg.get("params") or []:
            if isinstance(p, dict) and isinstance(p.get("name"), str):
                if p["name"].strip().lower() in mt.DATABASE_OPTION_NAMES:
                    found.append(f"spsa.params.{p['name']}")
    else:
        for p in cfg.get("participants") or []:
            if isinstance(p, dict):
                sides.append((f"participant {p.get('label', '?')!r} opts", p.get("opts")))
    for label, opts in sides:
        if not isinstance(opts, dict):
            continue
        for k in opts.keys():
            lk = str(k).strip().lower()
            if lk in mt.DATABASE_OPTION_NAMES:
                found.append(f"{label}.{k}")
    return found


def normalize_job_nnue_pins(
    use_nnue: bool,
    nnue_sha256_raw: Any = None,
    nnue_black_sha256_raw: Any = None,
    nnue_white_sha256_raw: Any = None,
) -> tuple[str | None, str | None, str | None]:
    """Enforce Fishtest/OpenBench immutable upfront NNUE pinning (single or dual black/white) at job creation."""
    has_single = nnue_sha256_raw is not None and str(nnue_sha256_raw).strip() != ""
    has_black = nnue_black_sha256_raw is not None and str(nnue_black_sha256_raw).strip() != ""
    has_white = nnue_white_sha256_raw is not None and str(nnue_white_sha256_raw).strip() != ""
    if not use_nnue:
        if has_single or has_black or has_white:
            raise ValueError(
                "cannot specify nnue_sha256 / nnue_black_sha256 / nnue_white_sha256 on a classical (--no-nnue) job"
            )
        return None, None, None
    if has_single and (has_black or has_white):
        raise ValueError("cannot combine nnue_sha256 with nnue_black_sha256 / nnue_white_sha256")
    if has_black != has_white:
        raise ValueError("both nnue_black_sha256 and nnue_white_sha256 must be specified together")
    if has_black and has_white:
        b_dig = str(nnue_black_sha256_raw).strip().lower()
        w_dig = str(nnue_white_sha256_raw).strip().lower()
        if not SHA256_RE.fullmatch(b_dig):
            raise ValueError(f"invalid nnue_black_sha256: {nnue_black_sha256_raw!r}")
        if not SHA256_RE.fullmatch(w_dig):
            raise ValueError(f"invalid nnue_white_sha256: {nnue_white_sha256_raw!r}")
        return None, b_dig, w_dig
    if not has_single:
        raise ValueError(
            "NNUE jobs must pin nnue_sha256 (or nnue_black_sha256 + nnue_white_sha256) at job creation "
            "(pass --nnue-sha256 / --nnue PATH, or --nnue-black / --nnue-white)"
        )
    digest = str(nnue_sha256_raw).strip().lower()
    if not SHA256_RE.fullmatch(digest):
        raise ValueError(f"invalid nnue_sha256: {nnue_sha256_raw!r}")
    return digest, None, None


def reject_unresolved_cand_nnue_paths(spec: dict[str, Any], context: str) -> None:
    """Reject unresolved client-side cand_nnue* path fields on POST /api/jobs to prevent silent downgrade."""
    for field in ("cand_nnue", "cand_nnue_black", "cand_nnue_white"):
        if field in spec and spec.get(field) is not None:
            raise ValueError(
                f"{context}: unresolved client weight path field {field!r} is not accepted by Coordinator; "
                f"upgrade submit client and pass {field}_sha256"
            )


def normalize_job_cand_nnue_pins(
    use_nnue: bool,
    *,
    base_sha256: str | None = None,
    base_black_sha256: str | None = None,
    base_white_sha256: str | None = None,
    cand_nnue_sha256_raw: Any = None,
    cand_nnue_black_sha256_raw: Any = None,
    cand_nnue_white_sha256_raw: Any = None,
) -> tuple[str | None, str | None, str | None]:
    """Validate optional per-side candidate NNUE pin(s) for SPRT weight A/B comparison.

    Returns `(None, None, None)` when candidate weights are omitted or identical to base weights,
    keeping single-weight jobs 100% compatible with pre-upgrade workers.
    """
    for field_name, raw_val in (
        ("cand_nnue_sha256", cand_nnue_sha256_raw),
        ("cand_nnue_black_sha256", cand_nnue_black_sha256_raw),
        ("cand_nnue_white_sha256", cand_nnue_white_sha256_raw),
    ):
        if raw_val is not None and str(raw_val).strip() == "":
            raise ValueError(f"{field_name} cannot be empty/blank")
    has_single = cand_nnue_sha256_raw is not None
    has_black = cand_nnue_black_sha256_raw is not None
    has_white = cand_nnue_white_sha256_raw is not None
    if not (has_single or has_black or has_white):
        return None, None, None
    if not use_nnue:
        raise ValueError(
            "cannot specify cand_nnue_sha256 / cand_nnue_black_sha256 / cand_nnue_white_sha256 "
            "on a classical (--no-nnue) job"
        )
    if has_single and (has_black or has_white):
        raise ValueError("cannot combine cand_nnue_sha256 with cand_nnue_black_sha256 / cand_nnue_white_sha256")
    if has_black != has_white:
        raise ValueError("both cand_nnue_black_sha256 and cand_nnue_white_sha256 must be specified together")

    base_is_dual = bool(base_black_sha256 or base_white_sha256)
    if base_is_dual:
        if has_single:
            raise ValueError(
                "cannot specify single cand_nnue_sha256 when base uses dual black/white NNUE weights"
            )
        cb = str(cand_nnue_black_sha256_raw).strip().lower()
        cw = str(cand_nnue_white_sha256_raw).strip().lower()
        if not SHA256_RE.fullmatch(cb):
            raise ValueError(f"invalid cand_nnue_black_sha256: {cand_nnue_black_sha256_raw!r}")
        if not SHA256_RE.fullmatch(cw):
            raise ValueError(f"invalid cand_nnue_white_sha256: {cand_nnue_white_sha256_raw!r}")
        if cb == (base_black_sha256 or "").lower() and cw == (base_white_sha256 or "").lower():
            return None, None, None
        return None, cb, cw

    if has_black or has_white:
        raise ValueError(
            "cannot specify dual cand_nnue_black_sha256 / cand_nnue_white_sha256 when base uses single NNUE weight"
        )
    cs = str(cand_nnue_sha256_raw).strip().lower()
    if not SHA256_RE.fullmatch(cs):
        raise ValueError(f"invalid cand_nnue_sha256: {cand_nnue_sha256_raw!r}")
    if cs == (base_sha256 or "").lower():
        return None, None, None
    return cs, None, None


def verify_reported_nnue_identity(
    *,
    use_nnue: bool,
    required_sha256: str | None,
    base_mode: Any,
    base_sha256: Any,
    cand_mode: Any,
    cand_sha256: Any,
    context: str,
    required_black_sha256: str | None = None,
    required_white_sha256: str | None = None,
    required_cand_sha256: str | None = None,
    required_cand_black_sha256: str | None = None,
    required_cand_white_sha256: str | None = None,
    base_black_sha256: Any = None,
    base_white_sha256: Any = None,
    cand_black_sha256: Any = None,
    cand_white_sha256: Any = None,
) -> None:
    """Verify both sides' effective NNUE mode & digest(s) strictly match the immutable job config."""
    bm = str(base_mode or "").strip().lower()
    cm = str(cand_mode or "").strip().lower()
    bs = str(base_sha256).strip().lower() if base_sha256 is not None else None
    cs = str(cand_sha256).strip().lower() if cand_sha256 is not None else None
    bbs = str(base_black_sha256).strip().lower() if base_black_sha256 is not None else None
    bws = str(base_white_sha256).strip().lower() if base_white_sha256 is not None else None
    cbs = str(cand_black_sha256).strip().lower() if cand_black_sha256 is not None else None
    cws = str(cand_white_sha256).strip().lower() if cand_white_sha256 is not None else None

    if not use_nnue:
        if (
            bm != "classical"
            or cm != "classical"
            or any(x is not None for x in (bs, cs, bbs, bws, cbs, cws))
        ):
            raise ValueError(
                f"{context}: classical job requires base/cand classical with no NNUE digest, "
                f"got base=({bm!r}, {bs!r}, {bbs!r}, {bws!r}), cand=({cm!r}, {cs!r}, {cbs!r}, {cws!r})"
            )
        return

    if bm != "nnue" or cm != "nnue":
        raise ValueError(
            f"{context}: NNUE job requires both sides in nnue mode, got base={bm!r}, cand={cm!r}"
        )

    is_dual = bool(required_black_sha256 or required_white_sha256)
    if is_dual:
        if required_sha256 is not None or not required_black_sha256 or not required_white_sha256:
            raise ValueError(
                f"{context}: malformed dual-weight job pin "
                f"(single={required_sha256!r}, black={required_black_sha256!r}, white={required_white_sha256!r})"
            )
        if required_cand_sha256 is not None or bool(required_cand_black_sha256) != bool(required_cand_white_sha256):
            raise ValueError(
                f"{context}: malformed dual-weight candidate pin "
                f"(single={required_cand_sha256!r}, black={required_cand_black_sha256!r}, white={required_cand_white_sha256!r})"
            )
        if bs is not None or cs is not None:
            raise ValueError(
                f"{context}: dual-weight NNUE job forbids single-weight sha256 fields, got base={bs!r}, cand={cs!r}"
            )
        for lbl, dig in (("base_black", bbs), ("base_white", bws), ("cand_black", cbs), ("cand_white", cws)):
            if not dig or not SHA256_RE.fullmatch(dig):
                raise ValueError(f"{context}: dual-weight NNUE job requires valid 64-char SHA-256 for {lbl}, got {dig!r}")
        exp_base_b = required_black_sha256.lower()
        exp_base_w = required_white_sha256.lower()
        exp_cand_b = required_cand_black_sha256.lower() if required_cand_black_sha256 else exp_base_b
        exp_cand_w = required_cand_white_sha256.lower() if required_cand_white_sha256 else exp_base_w
        if bbs != exp_base_b or bws != exp_base_w:
            raise ValueError(
                f"{context}: reported base dual NNUE ({bbs}, {bws}) != job pinned ({exp_base_b}, {exp_base_w})"
            )
        if cbs != exp_cand_b or cws != exp_cand_w:
            raise ValueError(
                f"{context}: reported cand dual NNUE ({cbs}, {cws}) != job pinned ({exp_cand_b}, {exp_cand_w})"
            )
        return

    if required_cand_black_sha256 is not None or required_cand_white_sha256 is not None:
        raise ValueError(
            f"{context}: single-weight job forbids dual candidate pin "
            f"(black={required_cand_black_sha256!r}, white={required_cand_white_sha256!r})"
        )
    if any(x is not None for x in (bbs, bws, cbs, cws)):
        raise ValueError(
            f"{context}: single-weight NNUE job forbids dual-weight sha256 fields, "
            f"got base=({bbs!r}, {bws!r}), cand=({cbs!r}, {cws!r})"
        )
    if not bs or not SHA256_RE.fullmatch(bs) or not cs or not SHA256_RE.fullmatch(cs):
        raise ValueError(
            f"{context}: NNUE job requires valid 64-char SHA-256 for both sides, got base={bs!r}, cand={cs!r}"
        )
    if not required_sha256:
        raise ValueError(f"{context}: NNUE job missing pinned required_sha256")
    exp_base = required_sha256.lower()
    exp_cand = required_cand_sha256.lower() if required_cand_sha256 else exp_base
    if required_cand_sha256 is None and bs != cs:
        raise ValueError(f"{context}: base NNUE sha256 {bs} != cand NNUE sha256 {cs}")
    if bs != exp_base:
        raise ValueError(
            f"{context}: reported base NNUE sha256 {bs} != job pinned {exp_base!r}"
        )
    if cs != exp_cand:
        raise ValueError(
            f"{context}: reported cand NNUE sha256 {cs} != job pinned {exp_cand!r}"
        )


def verify_reported_rule_identity(
    *,
    expected_rule: str,
    reported_rule: Any,
    context: str,
) -> None:
    """Verify a submitted task result's rule matches the job's immutable rule."""
    exp = mt.normalize_rule(expected_rule, context=f"{context} expected rule")
    if reported_rule is None or str(reported_rule).strip() == "":
        if exp == "freestyle":
            return  # Backward compatibility with pre-multi-rule Freestyle workers.
        raise ValueError(f"{context}: {exp} job requires reported rule={exp!r}, got {reported_rule!r}")
    rep = mt.normalize_rule(reported_rule, context=f"{context} reported rule")
    if rep != exp:
        raise ValueError(f"{context}: reported rule {rep!r} != job rule {exp!r}")


def verify_reported_win_adjudication_identity(
    *,
    expected_win_adj: dict[str, int] | None,
    reported_win_adj: Any,
    context: str,
) -> None:
    """Verify a submitted task result's win_adjudication matches the job's immutable config."""
    exp = mt.normalize_win_adjudication(expected_win_adj)
    if exp is None:
        return  # Backward compatibility with historical / disabled win_adjudication jobs.
    if reported_win_adj is None:
        raise ValueError(f"{context}: win-adjudicated job requires reported win_adjudication={exp!r}, got None")
    rep = mt.normalize_win_adjudication(reported_win_adj)
    if rep != exp:
        raise ValueError(f"{context}: reported win_adjudication {rep!r} != job win_adjudication {exp!r}")


def verify_reported_nodestime_identity(
    *,
    expected_nodestime: int,
    res: dict[str, Any],
    context: str,
) -> None:
    """Bidirectionally verify virtual-clock vs wall-clock budget identity on a submitted result."""
    got_nt = res.get("nodestime")
    if expected_nodestime > 0:
        if not is_exact_int(got_nt) or int(got_nt) != expected_nodestime:
            raise ValueError(
                f"{context}: reported nodestime={got_nt!r} != job nodestime={expected_nodestime}"
            )
        rep_scale = res.get("tc_scale")
        if rep_scale is not None:
            if (
                isinstance(rep_scale, bool)
                or not isinstance(rep_scale, (int, float))
                or not math.isfinite(float(rep_scale))
                or not math.isclose(float(rep_scale), 1.0, rel_tol=0.0, abs_tol=1e-4)
            ):
                raise ValueError(
                    f"{context}: nodestime={expected_nodestime} job requires tc_scale==1.0, got {rep_scale!r}"
                )
        rep_wnps = res.get("worker_nps")
        if rep_wnps is not None and (not is_exact_int(rep_wnps) or int(rep_wnps) != 0):
            raise ValueError(
                f"{context}: nodestime={expected_nodestime} job forbids wall-clock worker_nps={rep_wnps!r}"
            )
        if res.get("reference_nps") is not None:
            raise ValueError(
                f"{context}: nodestime={expected_nodestime} job forbids wall-clock reference_nps={res.get('reference_nps')!r}"
            )
    else:
        if got_nt is not None and (not is_exact_int(got_nt) or int(got_nt) != 0):
            raise ValueError(
                f"{context}: non-nodestime job forbids reported nodestime={got_nt!r}"
            )


def _normalize_and_collect_followup_caps(
    fu: Any,
    *,
    use_nnue: bool,
    parent_no_tc_scaling: bool,
    context: str,
    extra_caps: list[str],
) -> dict[str, Any] | None:
    """Recursively validate/normalize follow_up nodestime on a fresh copy & collect required capabilities."""
    if fu is None:
        return None
    if not isinstance(fu, dict):
        raise ValueError(f"{context} must be a JSON object")
    out = dict(fu)
    fu_nt = mt.parse_nodestime(out.get("nodestime"), use_nnue=use_nnue, context=f"{context}.nodestime")
    fu_mode = str(out.get("mode") or "clock").strip().lower()
    if fu_mode not in ("clock", "movetime", "nodes"):
        raise ValueError(f"{context}: unsupported mode {fu_mode!r}")
    if fu_nt > 0:
        if fu_mode != "clock":
            raise ValueError(f"{context}: nodestime={fu_nt} requires mode='clock' (got {fu_mode!r})")
        out["nodestime"] = fu_nt
        if "nodestime" not in extra_caps:
            extra_caps.append("nodestime")
    elif fu_mode == "clock" and not parent_no_tc_scaling:
        if "pinned_reference_nps" not in extra_caps:
            extra_caps.append("pinned_reference_nps")
    if out.get("follow_up") is not None:
        out["follow_up"] = _normalize_and_collect_followup_caps(
            out["follow_up"],
            use_nnue=use_nnue,
            parent_no_tc_scaling=parent_no_tc_scaling,
            context=f"{context}.follow_up",
            extra_caps=extra_caps,
        )
    return out


def _require_positive_int(val: Any, name: str) -> int:
    if isinstance(val, bool):
        raise ValueError(f"{name} must be a positive integer, got {val!r}")
    try:
        parsed = int(val)
    except (TypeError, ValueError) as exc:
        raise ValueError(f"{name} must be a positive integer, got {val!r}") from exc
    if parsed < 1:
        raise ValueError(f"{name} must be >= 1, got {parsed}")
    return parsed


def _require_finite_float(val: Any, name: str) -> float:
    if isinstance(val, bool):
        raise ValueError(f"{name} must be a finite number, got {val!r}")
    try:
        parsed = float(val)
    except (TypeError, ValueError) as exc:
        raise ValueError(f"{name} must be a finite number, got {val!r}") from exc
    if not math.isfinite(parsed):
        raise ValueError(f"{name} must be finite, got {val!r}")
    return parsed


def is_exact_int(val: Any) -> bool:
    return isinstance(val, int) and not isinstance(val, bool)


def validate_task_result_record(res: Any) -> dict[str, Any]:
    """Strictly validate one submitted pair result before any SQLite mutation."""
    if not isinstance(res, dict):
        raise ValueError("each submitted result must be a JSON object")
    if not is_exact_int(res.get("task_idx")) or res["task_idx"] < 0:
        raise ValueError(f"invalid task_idx: {res.get('task_idx')!r}")
    if not is_exact_int(res.get("lease_epoch")) or res["lease_epoch"] < 1:
        raise ValueError(f"task {res['task_idx']}: missing or invalid lease_epoch")

    fault = res.get("fault")
    if fault is not None:
        if not isinstance(fault, str) or not fault.strip():
            raise ValueError(f"task {res['task_idx']}: fault must be a non-empty string")
        return res

    for field in ("wins", "draws", "losses", "pair_bin"):
        if field not in res or not is_exact_int(res[field]):
            raise ValueError(f"task {res['task_idx']}: missing or non-integer field {field!r}")
    wins = int(res["wins"])
    draws = int(res["draws"])
    losses = int(res["losses"])
    pair_bin = int(res["pair_bin"])
    if wins < 0 or draws < 0 or losses < 0:
        raise ValueError(f"task {res['task_idx']}: negative W/D/L ({wins}/{draws}/{losses})")
    if wins + draws + losses != 2:
        raise ValueError(f"task {res['task_idx']}: W+D+L must equal 2, got {wins}+{draws}+{losses}")
    expected_bin = 2 * wins + draws
    if pair_bin != expected_bin:
        raise ValueError(f"task {res['task_idx']}: pair_bin={pair_bin} != 2*wins+draws ({expected_bin})")
    forfeit = res.get("forfeit")
    if forfeit is not None and not isinstance(forfeit, (dict, str)):
        raise ValueError(f"task {res['task_idx']}: invalid forfeit field")
    anomalies = res.get("anomalies")
    if anomalies is not None:
        if not isinstance(anomalies, list) or len(anomalies) > 8:
            raise ValueError(f"task {res['task_idx']}: anomalies must be a list of at most 8 items")
        for ev in anomalies:
            if not isinstance(ev, dict):
                raise ValueError(f"task {res['task_idx']}: each anomaly item must be a JSON object")
            if not isinstance(ev.get("kind"), str) or not ev["kind"] or len(ev["kind"]) > 64:
                raise ValueError(f"task {res['task_idx']}: anomaly missing or invalid kind")
            if any(ord(ch) < 32 or ord(ch) == 127 for ch in ev["kind"]):
                raise ValueError(f"task {res['task_idx']}: anomaly kind contains control characters")
            if ev.get("severity") not in ("high", "warn"):
                raise ValueError(f"task {res['task_idx']}: invalid anomaly severity {ev.get('severity')!r}")
            if ev.get("game") not in ("a", "b"):
                raise ValueError(f"task {res['task_idx']}: invalid anomaly game {ev.get('game')!r}")
            if ev.get("side") not in ("black", "white"):
                raise ValueError(f"task {res['task_idx']}: invalid anomaly side {ev.get('side')!r}")
            for ply_key in ("ply", "prev_ply"):
                val = ev.get(ply_key)
                if val is not None and (not is_exact_int(val) or not 1 <= int(val) <= 225):
                    raise ValueError(f"task {res['task_idx']}: invalid anomaly {ply_key} {val!r}")
            for cp_key in ("prev_cp", "cur_cp", "swing_cp"):
                val = ev.get(cp_key)
                if val is not None and not is_exact_int(val):
                    raise ValueError(f"task {res['task_idx']}: invalid anomaly {cp_key} {val!r}")
            clk_val = ev.get("clock_ms")
            if clk_val is not None and (
                isinstance(clk_val, bool)
                or not isinstance(clk_val, (int, float))
                or not math.isfinite(float(clk_val))
                or float(clk_val) < 0.0
            ):
                raise ValueError(f"task {res['task_idx']}: invalid anomaly clock_ms {clk_val!r}")
            for coord_key in ("move", "cur_move"):
                mv_val = ev.get(coord_key)
                if mv_val is None or mv_val == "":
                    continue
                if not isinstance(mv_val, str) or not COORD_RE.fullmatch(mv_val):
                    raise ValueError(f"task {res['task_idx']}: invalid anomaly {coord_key} {mv_val!r}")
            end_val = ev.get("end")
            if end_val is not None and (
                not isinstance(end_val, str)
                or len(end_val) > 64
                or any(ord(ch) < 32 or ord(ch) == 127 for ch in end_val)
            ):
                raise ValueError(f"task {res['task_idx']}: invalid anomaly end {end_val!r}")
    for mv_key in ("anomaly_moves_a", "anomaly_moves_b"):
        mvs = res.get(mv_key)
        if mvs is not None:
            if (
                not isinstance(mvs, list)
                or len(mvs) > 225
                or not all(isinstance(x, str) and COORD_RE.fullmatch(x) for x in mvs)
                or len(set(mvs)) != len(mvs)
            ):
                raise ValueError(f"task {res['task_idx']}: invalid {mv_key}")
    return res


def validate_spsa_result_record(res: Any) -> dict[str, Any]:
    """Strictly validate one submitted asynchronous SPSA micro-batch result."""
    if not isinstance(res, dict):
        raise ValueError("each submitted SPSA result must be a JSON object")
    if not is_exact_int(res.get("task_idx")) or res["task_idx"] < 0:
        raise ValueError(f"invalid task_idx: {res.get('task_idx')!r}")
    if not is_exact_int(res.get("lease_epoch")) or res["lease_epoch"] < 1:
        raise ValueError(f"task {res['task_idx']}: missing or invalid lease_epoch")
    fault = res.get("fault")
    if fault is not None:
        if not isinstance(fault, str) or not fault.strip():
            raise ValueError(f"task {res['task_idx']}: fault must be a non-empty string")
        return res
    for field in ("spsa_pairs", "wins", "draws", "losses"):
        if field not in res or not is_exact_int(res[field]):
            raise ValueError(f"task {res['task_idx']}: missing or non-integer field {field!r}")
    pairs = int(res["spsa_pairs"])
    wins = int(res["wins"])
    draws = int(res["draws"])
    losses = int(res["losses"])
    if pairs < 1 or wins < 0 or draws < 0 or losses < 0:
        raise ValueError(f"task {res['task_idx']}: invalid SPSA counts pairs={pairs} W/D/L={wins}/{draws}/{losses}")
    if wins + draws + losses != 2 * pairs:
        raise ValueError(
            f"task {res['task_idx']}: SPSA W+D+L must equal 2*pairs ({2 * pairs}), got {wins}+{draws}+{losses}"
        )
    forfeit = res.get("forfeit")
    if forfeit is not None and not isinstance(forfeit, (dict, str)):
        raise ValueError(f"task {res['task_idx']}: invalid forfeit field")
    return res


# ---------------------------------------------------------------------------
# Async SPSA Parameter Catalog & Webhook Notifier
# ---------------------------------------------------------------------------

_SEARCH_PARAM_ENTRY_RE = re.compile(
    r'\{\s*"([A-Za-z0-9_]+)"\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*(\d+)\s*,\s*&SearchParams::([A-Za-z0-9_]+)\s*,\s*"([A-Za-z0-9_]+)"(?:\s*,\s*"([A-Za-z0-9_]+)"\s*,\s*"([A-Za-z0-9_]+)")?\s*\}'
)
_SEARCH_PARAM_ASSIGN_RE = re.compile(r"\bp\.([A-Za-z0-9_]+)\s*=\s*(-?\d+)\s*;")
_FORBIDDEN_SPSA_PARAM_NAMES = frozenset(
    {
        "threads",
        "hash",
        "rule",
        "nodestime",
        "nnuefile",
        "nnueblackfile",
        "nnuewhitefile",
        "evalfile",
        "policyfile",
        *mt.DATABASE_OPTION_NAMES,
    }
)


def _extract_brace_function_body(src: str, fn_name: str) -> str:
    m = re.search(rf"\b{re.escape(fn_name)}\s*\([^)]*\)[^{{]*\{{", src)
    if not m:
        return ""
    start = m.end()
    depth = 1
    i = start
    while i < len(src) and depth > 0:
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
        i += 1
    return src[start : max(start, i - 1)]


def load_tunable_params_from_source(repo_dir: Path, rule: str = mt.DEFAULT_RULE) -> list[dict[str, Any]]:
    """Parse tunable SearchParams catalog directly from src/search_params.h without needing a compiled binary."""
    eff_rule = mt.normalize_rule(rule, context="SPSA rule")
    hdr = Path(repo_dir) / "src" / "search_params.h"
    if not hdr.is_file():
        raise FileNotFoundError(f"search_params.h not found under repo {repo_dir}")
    src = hdr.read_text(encoding="utf-8", errors="replace")
    rule_overrides: dict[str, int] = {}
    if eff_rule == "standard":
        body = _extract_brace_function_body(src, "makeStandardDefaultSearchParams")
        for fm in _SEARCH_PARAM_ASSIGN_RE.finditer(body):
            rule_overrides[fm.group(1)] = int(fm.group(2))
    elif eff_rule == "renju":
        body = _extract_brace_function_body(src, "makeRenjuDefaultSearchParams")
        for fm in _SEARCH_PARAM_ASSIGN_RE.finditer(body):
            rule_overrides[fm.group(1)] = int(fm.group(2))

    params: list[dict[str, Any]] = []
    seen: set[str] = set()
    for m in _SEARCH_PARAM_ENTRY_RE.finditer(src):
        name = m.group(1)
        if name in seen:
            continue
        seen.add(name)
        default_val = int(m.group(2))
        lo = int(m.group(3))
        hi = int(m.group(4))
        step = int(m.group(5))
        field_name = m.group(6)
        category = m.group(7)
        has_meta = bool(m.group(8) and m.group(9))
        group = m.group(8) or category
        scope = m.group(9) or "shared"
        if field_name in rule_overrides:
            default_val = rule_overrides[field_name]
        params.append(
            {
                "name": name,
                "field": field_name,
                "default": default_val,
                "initial": default_val,
                "min": lo,
                "max": hi,
                "step": max(1, step),
                "category": category,
                "group": group,
                "scope": scope,
                "_has_group_meta": has_meta,
            }
        )
    if not params:
        raise ValueError(f"no tunable parameters parsed from {hdr}")
    return params


def parse_param_spec(raw: str) -> dict[str, Any]:
    """Parse 'Name=Init:Min:Max:Step' into a validated SPSA parameter descriptor."""
    text = str(raw or "").strip()
    if "=" not in text:
        raise ValueError(f"invalid --param-spec {raw!r}; expected Name=Init:Min:Max:Step")
    name, rhs = text.split("=", 1)
    name = name.strip()
    parts = [p.strip() for p in rhs.split(":")]
    if not name or len(parts) != 4:
        raise ValueError(f"invalid --param-spec {raw!r}; expected Name=Init:Min:Max:Step")
    init_v = float(parts[0])
    lo = float(parts[1])
    hi = float(parts[2])
    step = float(parts[3])
    return normalize_spsa_params([{"name": name, "initial": init_v, "min": lo, "max": hi, "step": step}])[0]


def normalize_spsa_params(raw_params: Any) -> list[dict[str, Any]]:
    if not isinstance(raw_params, list) or not raw_params:
        raise ValueError("SPSA requires a non-empty list of parameter specs")
    out: list[dict[str, Any]] = []
    seen_ci: set[str] = set()
    for idx, item in enumerate(raw_params):
        if not isinstance(item, dict):
            raise ValueError(f"SPSA param[{idx}] must be an object")
        name = str(item.get("name") or "").strip()
        if not name or not re.fullmatch(r"[A-Za-z0-9_]+", name):
            raise ValueError(f"SPSA param[{idx}]: invalid parameter name {name!r}")
        if name.lower() in _FORBIDDEN_SPSA_PARAM_NAMES:
            raise ValueError(f"SPSA param {name!r} is a reserved/forbidden engine option")
        if name.lower() in seen_ci:
            raise ValueError(f"duplicate SPSA parameter {name!r}")
        seen_ci.add(name.lower())
        lo = _require_finite_float(item.get("min"), f"param {name} min")
        hi = _require_finite_float(item.get("max"), f"param {name} max")
        if lo >= hi:
            raise ValueError(f"SPSA param {name!r}: min ({lo}) must be < max ({hi})")
        init_raw = item.get("initial", item.get("default"))
        init_v = _require_finite_float(init_raw, f"param {name} initial")
        if not (lo <= init_v <= hi):
            raise ValueError(f"SPSA param {name!r}: initial ({init_v}) outside [{lo}, {hi}]")
        step = _require_finite_float(item.get("step"), f"param {name} step")
        if step <= 0.0:
            raise ValueError(f"SPSA param {name!r}: step ({step}) must be > 0")
        out.append(
            {
                "name": name,
                "field": str(item.get("field") or ""),
                "initial": init_v,
                "min": lo,
                "max": hi,
                "step": step,
                "category": str(item.get("category") or "custom"),
                "group": str(item.get("group") or item.get("category") or "custom"),
                "scope": str(item.get("scope") or "shared"),
            }
        )
    return out


def validate_spsa_openings_not_held_out(
    openings_spec: str,
    openings_path: Path,
    rule: str,
    raw_openings: list[dict[str, Any]] | None = None,
) -> None:
    """Anti-gaming guardrail: block held-out LTC / blind-review books by path AND D4-symmetric content."""
    low_spec = openings_spec.strip().lower()
    low_name = openings_path.name.lower()
    if low_spec in (
        "ltc",
        "ltc_validate",
        "ltc_validate_256",
        "ltc_standard",
        "ltc_standard_256",
        "ltc_renju",
        "ltc_renju_256",
        "ltc_uho",
        "ltc_uho_freestyle",
        "ltc_uho_renju",
    ):
        raise ValueError(f"SPSA tuning must NEVER use held-out LTC book ({openings_spec!r}); use STC book instead")
    if "ltc" in low_name or "blind_review" in low_name:
        raise ValueError(f"SPSA tuning must NEVER use held-out/blind book ({openings_path.name!r}); use STC book instead")
    held_out_books: list[Path] = []
    seen_held_out: set[Path] = set()
    for cand_book in (
        *mt._all_held_out_ltc_books(),
        *(mt.find_private_openings(r) for r in mt.SUPPORTED_RULES),
    ):
        if cand_book and cand_book.is_file():
            resolved_book = cand_book.resolve()
            if resolved_book not in seen_held_out:
                seen_held_out.add(resolved_book)
                held_out_books.append(resolved_book)
    resolved_src = openings_path.resolve()
    for held_out in held_out_books:
        if resolved_src == held_out:
            raise ValueError(f"SPSA tuning must NEVER use held-out book ({held_out.name})")
    if raw_openings is None:
        raw_openings = mt.load_match_openings(openings_path, None, rule=rule)
    for held_out in held_out_books:
        mt.check_disjoint_openings(raw_openings, held_out)


def normalize_spsa_schedule(
    spec: dict[str, Any], *, context: str = "SPSA"
) -> tuple[str, float, float | None, float | None]:
    """Validate and resolve (schedule, c_mult, r_end, lr) identically across CLI, batch, and Coordinator."""
    raw_schedule = spec.get("schedule")
    raw_cm = spec.get("c_mult")
    raw_r_end = spec.get("r_end")
    raw_lr = spec.get("lr")
    if raw_schedule is None:
        # Preserve legacy behavior when explicit `lr` is supplied without `schedule`/`r_end`/`c_mult`.
        if raw_lr is not None and raw_r_end is None and raw_cm is None:
            schedule = "legacy"
        else:
            schedule = "fishtest"
    else:
        schedule = str(raw_schedule).strip().lower()
    if schedule not in ("fishtest", "legacy"):
        raise ValueError(f"{context}: unsupported SPSA schedule {schedule!r}; expected 'fishtest' or 'legacy'")

    c_mult = _require_finite_float(1.0 if raw_cm is None else raw_cm, f"{context} c_mult")
    if c_mult <= 0.0:
        raise ValueError(f"{context}: c_mult must be > 0, got {c_mult}")

    if schedule == "fishtest":
        if raw_lr is not None:
            raise ValueError(f"{context}: fishtest schedule uses r_end (not lr); pass r_end or schedule='legacy'")
        r_end: float | None = _require_finite_float(0.005 if raw_r_end is None else raw_r_end, f"{context} r_end")
        if r_end <= 0.0:
            raise ValueError(f"{context}: r_end must be > 0, got {r_end}")
        lr: float | None = None
    else:
        if raw_r_end is not None:
            raise ValueError(f"{context}: legacy schedule uses lr (not r_end); pass lr or schedule='fishtest'")
        lr = _require_finite_float(0.20 if raw_lr is None else raw_lr, f"{context} lr")
        if lr <= 0.0:
            raise ValueError(f"{context}: lr must be > 0, got {lr}")
        r_end = None
    return schedule, c_mult, r_end, lr


_SHUTDOWN_ABORT_CODES = r"(?:-15|-2|143|130|-1073741510|3221225786)"
_SHUTDOWN_ENGINE_ABORT_RE = re.compile(
    rf"^(?:engine terminated with code {_SHUTDOWN_ABORT_CODES}|engine exited unexpectedly \({_SHUTDOWN_ABORT_CODES}\)):"
)


def _is_shutdown_engine_abort(exc: BaseException) -> bool:
    """Return True ONLY for clean child-engine SIGTERM/SIGINT/CTRL-C aborts (never real crashes/illegal moves/forfeits)."""
    return isinstance(exc, RuntimeError) and bool(_SHUTDOWN_ENGINE_ABORT_RE.match(str(exc).strip()))


def build_spsa_cpp_snippet(
    rule: str,
    param_defs: list[dict[str, Any]],
    avg_int: dict[str, int],
    param_stats: dict[str, dict[str, Any]] | None = None,
) -> str:
    fn_hint = {
        "freestyle": "SearchParams defaults (src/search_params.h)",
        "standard": "makeStandardDefaultSearchParams() (src/search_params.h)",
        "renju": "makeRenjuDefaultSearchParams() (src/search_params.h)",
    }.get(rule, f"SearchParams ({rule})")
    lines: list[str] = [f"// Converged Polyak-Ruppert SPSA defaults -> {fn_hint}"]
    for p in param_defs:
        name = p["name"]
        init_i = int(round(float(p["initial"])))
        cur_i = int(avg_int.get(name, init_i))
        if cur_i == init_i:
            continue
        default_field = re.sub(r"^([A-Z]+)(?=[A-Z][a-z]|$)", lambda m: m.group(1).lower(), name)
        if default_field == name:
            default_field = name[0].lower() + name[1:]
        field = p.get("field") or default_field
        st = param_stats.get(name) if isinstance(param_stats, dict) else None
        if isinstance(st, dict):
            t_v = float(st.get("t_stat", 0.0))
            z_v = float(st.get("drift_z", 0.0))
            tag = "" if st.get("significant") else " [low-SNR]"
            lines.append(f"p.{field} = {cur_i}; // was {init_i} (t={t_v:+.2f}, z={z_v:+.2f}sigma){tag}")
        else:
            lines.append(f"p.{field} = {cur_i}; // was {init_i}")
    if len(lines) == 1:
        lines.append("// (all parameters remained at initial defaults)")
    return "\n".join(lines)


class ClusterNotifier:
    """Non-blocking background webhook dispatcher for job completion & fleet-idle alerts."""

    def __init__(self, webhook_url: str | None, fmt: str = "generic", timeout_s: float = 5.0):
        self.webhook_url = (webhook_url or "").strip()
        self.fmt = (fmt or "generic").strip().lower()
        if self.fmt not in ("generic", "feishu", "dingtalk"):
            raise ValueError(f"unsupported notify format {fmt!r}; expected generic, feishu, or dingtalk")
        self.timeout_s = max(1.0, float(timeout_s))
        self._q: queue.Queue[dict[str, Any] | None] = queue.Queue(maxsize=256)
        self._thread: threading.Thread | None = None
        if self.webhook_url:
            self._thread = threading.Thread(target=self._loop, name="cluster-notifier", daemon=True)
            self._thread.start()

    def emit(self, event: str, title: str, message: str, payload: dict[str, Any] | None = None) -> None:
        if not self.webhook_url:
            return
        item = {
            "event": event,
            "title": title,
            "message": message,
            "time": utc_iso(),
            "payload": payload or {},
        }
        try:
            self._q.put_nowait(item)
        except queue.Full:
            pass

    def close(self) -> None:
        if self._thread is None:
            return
        try:
            self._q.put_nowait(None)
        except queue.Full:
            pass
        self._thread.join(timeout=2.0)

    def _format_body(self, item: dict[str, Any]) -> dict[str, Any]:
        text = f"[Momoku Cluster] {item['title']}\n{item['message']}"
        if self.fmt == "feishu":
            return {"msg_type": "text", "content": {"text": text}}
        if self.fmt == "dingtalk":
            return {"msgtype": "text", "text": {"content": text}}
        return item

    def _loop(self) -> None:
        while True:
            item = self._q.get()
            if item is None:
                return
            try:
                raw = json.dumps(self._format_body(item), ensure_ascii=False).encode("utf-8")
                req = urlrequest.Request(
                    self.webhook_url,
                    data=raw,
                    method="POST",
                    headers={"Content-Type": "application/json; charset=utf-8"},
                )
                with urlrequest.urlopen(req, timeout=self.timeout_s):
                    pass
            except Exception as exc:
                print(f"[cluster:notify] webhook failed ({item.get('event')}): {exc}", file=sys.stderr, flush=True)


def resolve_openings_file(spec: str, rule: str = mt.DEFAULT_RULE) -> Path:
    eff_rule = mt.normalize_rule(rule, context="openings rule")
    low = spec.strip().lower()
    if low in ("stc", "stc_tune", "stc_tune_256"):
        return mt.default_openings_for_rule("stc", eff_rule)
    if low in ("ltc", "ltc_validate", "ltc_validate_256"):
        return mt.default_openings_for_rule("ltc", eff_rule)
    if low in ("stc_standard", "stc_standard_256"):
        return mt.default_openings_for_rule("stc", "standard")
    if low in ("ltc_standard", "ltc_standard_256"):
        return mt.default_openings_for_rule("ltc", "standard")
    if low in ("stc_renju", "stc_renju_256"):
        return mt.default_openings_for_rule("stc", "renju")
    if low in ("ltc_renju", "ltc_renju_256"):
        return mt.default_openings_for_rule("ltc", "renju")
    if low == "stc_uho":
        return mt.default_openings_for_rule("stc", eff_rule, book_style="uho")
    if low == "ltc_uho":
        return mt.default_openings_for_rule("ltc", eff_rule, book_style="uho")
    if low == "stc_uho_freestyle":
        return mt.default_openings_for_rule("stc", "freestyle", book_style="uho")
    if low == "ltc_uho_freestyle":
        return mt.default_openings_for_rule("ltc", "freestyle", book_style="uho")
    if low == "stc_uho_renju":
        return mt.default_openings_for_rule("stc", "renju", book_style="uho")
    if low == "ltc_uho_renju":
        return mt.default_openings_for_rule("ltc", "renju", book_style="uho")
    p = Path(spec).expanduser().resolve()
    if not p.is_file():
        raise FileNotFoundError(f"openings file not found: {p}")
    return p


def load_and_schedule_openings(
    openings_path: Path,
    count: int,
    seed: int,
    mode: str,
    draw_adj: dict[str, int] | None,
    rule: str = mt.DEFAULT_RULE,
    *,
    deterministic_cap: bool = False,
) -> tuple[list[dict[str, Any]], str]:
    """Read an opening book once, hashing and validating the exact bytes used to schedule tasks."""
    raw_bytes = openings_path.read_bytes()
    digest = hashlib.sha256(raw_bytes).hexdigest()
    data = json.loads(raw_bytes.decode("utf-8"))
    openings = mt.load_match_openings_from_data(data, openings_path.name, draw_adj, rule=rule)
    rng = random.Random(seed)
    rng.shuffle(openings)
    if count > len(openings):
        if mode == "nodes" or deterministic_cap:
            return openings, digest
        return (openings * ((count // len(openings)) + 1))[:count], digest
    return openings[:count], digest


def format_budget_label(cfg: dict[str, Any]) -> str:
    mode = cfg["mode"]
    if mode == "clock":
        nt = int(cfg.get("nodestime") or 0)
        if nt > 0:
            return f"clock {cfg['tc']} (nodestime={nt})"
        return f"clock {cfg['tc']}"
    if mode == "nodes":
        return f"{int(cfg['nodes']):,} nodes"
    return f"{int(cfg['movetime'])} ms/move"


def compute_bradley_terry(
    participants: list[dict[str, Any]], matchups: list[dict[str, Any]]
) -> list[dict[str, Any]]:
    """Compute regularized Bradley-Terry MLE Elo ratings and approximate 95% error bars.

    Anchored so participant 0 sits at 0.0 Elo (when >= 1 participant).
    """
    n = len(participants)
    if n == 0:
        return []

    wins = [0] * n
    draws = [0] * n
    losses = [0] * n
    games = [0] * n
    w_mat = [[0.0] * n for _ in range(n)]
    n_mat = [[0.0] * n for _ in range(n)]

    for m in matchups:
        i, j = int(m["p1"]), int(m["p2"])
        g = int(m["games"])
        if g <= 0:
            continue
        w1, d, w2 = int(m["p1_wins"]), int(m["draws"]), int(m["p2_wins"])
        wins[i] += w1
        draws[i] += d
        losses[i] += w2
        games[i] += g
        wins[j] += w2
        draws[j] += d
        losses[j] += w1
        games[j] += g
        s1 = w1 + 0.5 * d
        s2 = w2 + 0.5 * d
        w_mat[i][j] += s1
        w_mat[j][i] += s2
        n_mat[i][j] += g
        n_mat[j][i] += g

    strength = [1.0] * n
    for _ in range(200):
        max_rel = 0.0
        new_s = [1.0] * n
        for i in range(n):
            num = 0.0
            den = 0.0
            for j in range(n):
                if i == j:
                    continue
                nij = n_mat[i][j] + 2.0 * TOURNAMENT_PRIOR
                wij = w_mat[i][j] + TOURNAMENT_PRIOR
                num += wij
                den += nij / (strength[i] + strength[j])
            new_s[i] = num / max(den, 1e-12)
        gmean = math.exp(sum(math.log(max(x, 1e-12)) for x in new_s) / n)
        new_s = [x / gmean for x in new_s]
        for i in range(n):
            rel = abs(new_s[i] - strength[i]) / max(strength[i], 1e-12)
            if rel > max_rel:
                max_rel = rel
        strength = new_s
        if max_rel < 1e-9:
            break

    scale = 400.0 / math.log(10.0)
    log_s = [math.log(max(x, 1e-12)) for x in strength]
    anchor = log_s[0]
    elos = [(ls - anchor) * scale for ls in log_s]

    err95: list[float] = []
    for i in range(n):
        info = 0.0
        for j in range(n):
            if i == j or n_mat[i][j] <= 0:
                continue
            p_ij = strength[i] / (strength[i] + strength[j])
            info += n_mat[i][j] * p_ij * (1.0 - p_ij)
        if info > 1e-6:
            se_elo = scale / math.sqrt(info)
            err95.append(min(999.9, 1.95996398454 * se_elo))
        else:
            err95.append(0.0)

    rankings = []
    for i, p in enumerate(participants):
        sc = (wins[i] + 0.5 * draws[i]) / games[i] if games[i] > 0 else 0.5
        rankings.append(
            {
                "idx": i,
                "label": p["label"],
                "ref": p.get("commit") or p["ref"],
                "display_ref": p["ref"],
                "threads": int(p.get("threads", 1)),
                "opts": p.get("opts", {}),
                "elo": round(elos[i], 2),
                "err95": round(err95[i], 2),
                "score": round(sc, 6),
                "wins": wins[i],
                "draws": draws[i],
                "losses": losses[i],
                "games": games[i],
            }
        )
    rankings.sort(key=lambda r: (-r["elo"], -r["score"], r["idx"]))
    return rankings


def _short_label(ref: Any) -> str:
    s = str(ref or "")
    return s[:7] if len(s) == 40 and all(c in "0123456789abcdefABCDEF" for c in s) else s


def analyze_cluster_job_anomalies(
    kind: str,
    cfg: dict[str, Any],
    summary: dict[str, Any],
    task_rows: list[Any],
    *,
    worker_names: dict[str, str] | None = None,
    max_events: int = 50,
) -> dict[str, Any]:
    """Analyze done tasks of a cluster SPRT or Tournament job for tactical & statistical warnings.

    Works both with per-game tactical anomalies reported by workers (`res["anomalies"]`) and
    retroactively on historical DB rows containing only pair-level summaries.
    """
    is_tour = kind == "tournament"
    participants = cfg.get("participants") or [] if is_tour else []
    matchup_map: dict[int, tuple[int, int]] = {}
    if is_tour:
        for m in cfg.get("matchups") or []:
            matchup_map[int(m["matchup_id"])] = (int(m["p1"]), int(m["p2"]))

    elo_by_idx: dict[int, float] = {}
    games_by_idx: dict[int, int] = {}
    top_indices: set[int] = set()
    if is_tour:
        rks = summary.get("rankings") or []
        for rank_pos, r in enumerate(rks):
            idx = int(r["idx"])
            elo_by_idx[idx] = float(r.get("elo", 0.0))
            games_by_idx[idx] = int(r.get("games", 0))
            if rank_pos < 3:
                top_indices.add(idx)

    cand_default = _short_label(cfg.get("cand_ref") or "cand")
    base_default = _short_label(cfg.get("base_ref") or "base")

    op_ply_cache: dict[str, int] = {}
    op_moves_cache: dict[str, list[str]] = {}
    opening_stats: dict[str, list[int]] = {}  # oid -> [games, fast_five, min_plies]
    # Tournament: (participant_idx, oid) -> [fast_losses, fast_losses_vs_weaker, min_plies]
    tour_fast_loss: dict[tuple[int, str], list[int]] = {}
    severe_upsets: list[dict[str, Any]] = []
    color_diffs: list[float] = []
    kind_counts: dict[str, int] = {}
    kind_engine_counts: dict[str, dict[str, int]] = {}
    engine_high_counts: dict[str, int] = {}
    role_high_counts: dict[str, int] = {"cand": 0, "base": 0}
    game_events: list[dict[str, Any]] = []
    worker_eff_nps: dict[str, list[float]] = {}
    low_clock_thresholds: list[float] = []
    nominal_tc_ms: tuple[float, float] | None = None
    if cfg.get("mode") == "clock" and isinstance(cfg.get("tc"), str) and cfg["tc"].strip():
        try:
            nominal_tc_ms = mt.parse_tc(cfg["tc"])
        except Exception:
            nominal_tc_ms = None
    total_games = 0
    draw_ply_games = 0

    for row in task_rows:
        rj_s = row["result_json"]
        if not rj_s:
            continue
        res = json.loads(rj_s) if isinstance(rj_s, str) else rj_s
        if not isinstance(res, dict) or res.get("fault"):
            continue
        tidx = int(row["task_idx"])
        mid = int(row["matchup_id"])
        oid = str(row["opening_id"])
        if oid not in op_ply_cache:
            try:
                om = json.loads(row["opening_moves_json"])
                op_ply_cache[oid] = len(om) if isinstance(om, list) else 0
                op_moves_cache[oid] = om if isinstance(om, list) else []
            except Exception:
                op_ply_cache[oid] = 0
                op_moves_cache[oid] = []
        op_plies = op_ply_cache[oid]

        if is_tour and mid in matchup_map:
            p1_idx, p2_idx = matchup_map[mid]
            cand_lbl = str(participants[p1_idx]["label"])
            base_lbl = str(participants[p2_idx]["label"])
        else:
            p1_idx, p2_idx = -1, -1
            cand_lbl, base_lbl = cand_default, base_default

        # Worker effective NPS tracking (wall-clock mode with TC scaling enabled; skip nodestime)
        if cfg.get("mode") == "clock" and not cfg.get("no_tc_scaling", False) and not int(cfg.get("nodestime") or 0):
            wid = str(res.get("worker_id") or "")
            tc_sc = res.get("tc_scale")
            n_a, n_b = res.get("avg_nps_a"), res.get("avg_nps_b")
            if wid and isinstance(tc_sc, (int, float)) and tc_sc > 0:
                vals = [float(x) for x in (n_a, n_b) if isinstance(x, (int, float)) and x > 0]
                if vals:
                    worker_eff_nps.setdefault(wid, []).append((sum(vals) / len(vals)) * float(tc_sc))

        # Per-game summary stats (works retroactively on existing DBs)
        op_entry = opening_stats.setdefault(oid, [0, 0, 999])
        plies_a, end_a = res.get("plies_a"), res.get("end_a")
        plies_b, end_b = res.get("plies_b"), res.get("end_b")

        cand_b_pts: float | None = None
        cand_w_pts: float | None = None
        for g_tag, plies, end in (("a", plies_a, end_a), ("b", plies_b, end_b)):
            if end is None and plies is None:
                continue
            total_games += 1
            op_entry[0] += 1
            if end == "draw_adjudicated_ply":
                draw_ply_games += 1
            is_five = end == "five" and isinstance(plies, int) and not isinstance(plies, bool)
            if is_five:
                black_won = (plies % 2) == 1
                cand_won = black_won if g_tag == "a" else (not black_won)
                if g_tag == "a":
                    cand_b_pts = 1.0 if cand_won else 0.0
                else:
                    cand_w_pts = 1.0 if cand_won else 0.0

                if plies <= mt.ANOMALY_FAST_FIVE_MAX_PLIES and (plies - op_plies) <= mt.ANOMALY_FAST_FIVE_MAX_SEARCH_PLIES:
                    op_entry[1] += 1
                    if plies < op_entry[2]:
                        op_entry[2] = plies

                if is_tour and p1_idx >= 0 and p2_idx >= 0:
                    loser_idx = p2_idx if cand_won else p1_idx
                    winner_idx = p1_idx if cand_won else p2_idx
                    elo_gap = elo_by_idx.get(loser_idx, 0.0) - elo_by_idx.get(winner_idx, 0.0)
                    if plies <= 30 and (plies - op_plies) <= 22:
                        fl = tour_fast_loss.setdefault((loser_idx, oid), [0, 0, 999])
                        fl[0] += 1
                        if elo_gap >= 50.0:
                            fl[1] += 1
                        if plies < fl[2]:
                            fl[2] = plies
                    if (
                        plies <= mt.ANOMALY_FAST_FIVE_MAX_PLIES
                        and elo_gap >= 250.0
                        and games_by_idx.get(loser_idx, 0) >= 40
                        and games_by_idx.get(winner_idx, 0) >= 40
                    ):
                        severe_upsets.append(
                            {
                                "kind": "fast_upset",
                                "elo_gap": round(elo_gap, 1),
                                "strong": str(participants[loser_idx]["label"]),
                                "weak": str(participants[winner_idx]["label"]),
                                "opening_id": oid,
                                "plies": plies,
                                "task_idx": tidx,
                            }
                        )
            elif end == "no_legal_moves":
                # Renju zugzwang: Black has no legal non-forbidden move, so White wins.
                cand_won = g_tag == "b"
                if g_tag == "a":
                    cand_b_pts = 1.0 if cand_won else 0.0
                else:
                    cand_w_pts = 1.0 if cand_won else 0.0
            elif end in mt.WIN_ADJUDICATION_ENDS:
                win_col = res.get("winner_a" if g_tag == "a" else "winner_b")
                if win_col in ("black", "white"):
                    cand_won = (win_col == "black") if g_tag == "a" else (win_col == "white")
                    if g_tag == "a":
                        cand_b_pts = 1.0 if cand_won else 0.0
                    else:
                        cand_w_pts = 1.0 if cand_won else 0.0
            elif end in ("draw_adjudicated_score", "draw_adjudicated_ply", "board_full"):
                if g_tag == "a":
                    cand_b_pts = 0.5
                else:
                    cand_w_pts = 0.5

        if not is_tour and cand_b_pts is not None and cand_w_pts is not None:
            color_diffs.append(cand_b_pts - cand_w_pts)

        # Tournament 0-2 sweep upset check (stronger lost both games by >= 200 Elo)
        if is_tour and p1_idx >= 0 and p2_idx >= 0:
            if games_by_idx.get(p1_idx, 0) >= 40 and games_by_idx.get(p2_idx, 0) >= 40:
                diff = elo_by_idx.get(p1_idx, 0.0) - elo_by_idx.get(p2_idx, 0.0)
                if diff >= 200.0 and int(res.get("losses", 0)) == 2:
                    severe_upsets.append(
                        {
                            "kind": "sweep_0_2",
                            "elo_gap": round(diff, 1),
                            "strong": cand_lbl,
                            "weak": base_lbl,
                            "opening_id": oid,
                            "plies": min(x for x in (plies_a, plies_b) if isinstance(x, int))
                            if any(isinstance(x, int) for x in (plies_a, plies_b))
                            else None,
                            "task_idx": tidx,
                        }
                    )
                elif diff <= -200.0 and int(res.get("wins", 0)) == 2:
                    severe_upsets.append(
                        {
                            "kind": "sweep_0_2",
                            "elo_gap": round(-diff, 1),
                            "strong": base_lbl,
                            "weak": cand_lbl,
                            "opening_id": oid,
                            "plies": min(x for x in (plies_a, plies_b) if isinstance(x, int))
                            if any(isinstance(x, int) for x in (plies_a, plies_b))
                            else None,
                            "task_idx": tidx,
                        }
                    )

        # Per-game tactical anomalies submitted by worker
        raw_anoms = res.get("anomalies")
        if isinstance(raw_anoms, list):
            for ev in raw_anoms:
                if not isinstance(ev, dict):
                    continue
                k = str(ev.get("kind") or "")
                if k == "phantom_win" and mt.is_ply_cap_truncated_mate(
                    ev.get("end"), ev.get("prev_ply"), ev.get("prev_cp"), ev.get("ply")
                ):
                    continue
                if k in ("blunder_to_mate", "deep_blunder_to_mate", "eval_cliff") and ev.get("prev_depth") == 1:
                    continue
                if k == "eval_cliff" and ev.get("cur_depth") == 1:
                    continue
                if k == "low_clock":
                    row_tc_ms: tuple[float, float] | None = None
                    if nominal_tc_ms is not None:
                        raw_sc = res.get("tc_scale")
                        sc = (
                            float(raw_sc)
                            if isinstance(raw_sc, (int, float))
                            and not isinstance(raw_sc, bool)
                            and math.isfinite(float(raw_sc))
                            and float(raw_sc) > 0.0
                            else 1.0
                        )
                        row_tc_ms = (nominal_tc_ms[0] * sc, nominal_tc_ms[1] * sc)
                    row_lc_thresh = mt.low_clock_threshold_ms(row_tc_ms)
                    clk_v = ev.get("clock_ms")
                    if (
                        isinstance(clk_v, (int, float))
                        and not isinstance(clk_v, bool)
                        and float(clk_v) >= row_lc_thresh
                    ):
                        continue
                    low_clock_thresholds.append(row_lc_thresh)
                sev = str(ev.get("severity") or "warn")
                if k in ("blunder_to_mate", "deep_blunder_to_mate") and (
                    isinstance(ev.get("prev_cp"), int)
                    and not isinstance(ev.get("prev_cp"), bool)
                    and isinstance(ev.get("cur_cp"), int)
                    and not isinstance(ev.get("cur_cp"), bool)
                ):
                    reclass = mt.classify_blunder_to_mate(
                        ev.get("prev_cp"), ev.get("cur_cp"), ev.get("prev_ply"), ev.get("ply")
                    )
                    if reclass is None:
                        continue
                    k, sev = reclass
                g_tag = str(ev.get("game") or "a")
                side = str(ev.get("side") or "black")
                is_cand = (side == "black") if g_tag == "a" else (side == "white")
                eng_lbl = cand_lbl if is_cand else base_lbl
                role = "cand" if is_cand else "base"

                kind_counts[k] = kind_counts.get(k, 0) + 1
                ke = kind_engine_counts.setdefault(k, {})
                ke[eng_lbl] = ke.get(eng_lbl, 0) + 1
                if sev == "high":
                    engine_high_counts[eng_lbl] = engine_high_counts.get(eng_lbl, 0) + 1
                    role_high_counts[role] = role_high_counts.get(role, 0) + 1

                rec = dict(ev)
                rec["kind"] = k
                rec["severity"] = sev
                rec["task_idx"] = tidx
                rec["pair_idx"] = int(row["pair_idx"])
                rec["matchup_id"] = mid
                rec["opening_id"] = oid
                rec["engine"] = eng_lbl
                rec["role"] = role
                rec["matchup"] = f"{cand_lbl} vs {base_lbl}"
                mv_key = "anomaly_moves_a" if g_tag == "a" else "anomaly_moves_b"
                if isinstance(res.get(mv_key), list):
                    rec["moves"] = res[mv_key]
                game_events.append(rec)

    game_events.sort(
        key=lambda e: (
            0 if e.get("severity") == "high" else 1,
            mt._ANOMALY_KIND_RANK.get(str(e.get("kind")), 99),
            -abs(e.get("swing_cp") or 0),
            int(e.get("task_idx", 0)),
        )
    )
    game_events = game_events[:max_events]

    warnings: list[dict[str, Any]] = []

    # 1. Tactical per-game alerts
    for k, title in (
        ("mate_flip", "正负杀反转 (Mate Flip)"),
        ("phantom_win", "虚报必胜未赢 (Phantom Win)"),
        ("blunder_to_mate", "优势/均势突遭绝杀 (Blunder to Mate)"),
    ):
        cnt = kind_counts.get(k, 0)
        if cnt > 0:
            by_eng = kind_engine_counts.get(k, {})
            eng_txt = ", ".join(f"{el}: {c}" for el, c in sorted(by_eng.items(), key=lambda x: -x[1])[:4])
            warnings.append(
                {
                    "code": k,
                    "severity": "high",
                    "title": title,
                    "count": cnt,
                    "detail": f"检测到 {cnt} 起 {k}（{eng_txt}），疑似存在战术搜索/剪枝/着法生成盲区。",
                }
            )

    if not is_tour:
        ch, bh = role_high_counts["cand"], role_high_counts["base"]
        if ch >= bh + 3 and ch >= max(3, bh * 2):
            warnings.append(
                {
                    "code": "asymmetric_blunders",
                    "severity": "high",
                    "title": f"{cand_default} 战术漏杀显著偏多",
                    "count": ch,
                    "detail": f"{cand_default} 触发 {ch} 次高危战术异常，显著高于 {base_default} 的 {bh} 次。",
                }
            )
    elif engine_high_counts:
        all_labels = [str(p["label"]) for p in participants]
        for lbl in engine_high_counts:
            if lbl not in all_labels:
                all_labels.append(lbl)
        ranked = sorted(
            ((engine_high_counts.get(lbl, 0), lbl) for lbl in all_labels),
            key=lambda x: (-x[0], x[1]),
        )
        top_cnt, top_eng = ranked[0]
        second_cnt = ranked[1][0] if len(ranked) >= 2 else 0
        vals = sorted(c for c, _ in ranked)
        mid_i = len(vals) // 2
        med = float(vals[mid_i]) if len(vals) % 2 == 1 else (vals[mid_i - 1] + vals[mid_i]) / 2.0
        if top_cnt >= 4 and top_cnt >= second_cnt + 3 and top_cnt >= max(4.0, med * 2.0):
            warnings.append(
                {
                    "code": "asymmetric_blunders",
                    "severity": "high",
                    "title": f"{top_eng} 高危战术异常集中",
                    "count": top_cnt,
                    "detail": f"版本 {top_eng} 触发 {top_cnt} 次高危战术异常（显著高于其他参赛版本），建议重点复盘。",
                }
            )

    deep_cnt = kind_counts.get("deep_blunder_to_mate", 0)
    if deep_cnt > 0:
        by_eng = kind_engine_counts.get("deep_blunder_to_mate", {})
        eng_txt = ", ".join(f"{el}: {c}" for el, c in sorted(by_eng.items(), key=lambda x: -x[1])[:4])
        warnings.append(
            {
                "code": "deep_blunder_to_mate",
                "severity": "warn",
                "title": "长 VCT 地平线被杀 (Deep Blunder to Mate)",
                "count": deep_cnt,
                "detail": (
                    f"检测到 {deep_cnt} 起 deep_blunder_to_mate（{eng_txt}），"
                    f"属 > {mt.ANOMALY_HIGH_MATE_PLIES} 步长杀地平线跳变。"
                ),
            }
        )

    cliff_cnt = kind_counts.get("eval_cliff", 0)
    if cliff_cnt > 0:
        warnings.append(
            {
                "code": "eval_cliff",
                "severity": "warn",
                "title": "评估大幅反转跳变 (Eval Cliff)",
                "count": cliff_cnt,
                "detail": f"检测到 {cliff_cnt} 起单步跨零下跌 >= {mt.ANOMALY_EVAL_SWING_CP} cp 的评估断崖。",
            }
        )

    lc_cnt = kind_counts.get("low_clock", 0)
    if lc_cnt >= 3 or (total_games >= 20 and lc_cnt / total_games >= 0.02):
        if low_clock_thresholds:
            t_lo = round(min(low_clock_thresholds), 1)
            t_hi = round(max(low_clock_thresholds), 1)
            thresh_txt = f"{t_lo:g}" if abs(t_hi - t_lo) < 0.1 else f"{t_lo:g}~{t_hi:g}"
        else:
            thresh_txt = f"{int(mt.ANOMALY_LOW_CLOCK_MS)}"
        warnings.append(
            {
                "code": "low_clock",
                "severity": "warn",
                "title": "残局低时风险 (Low Clock)",
                "count": lc_cnt,
                "detail": f"{lc_cnt} 局剩余时间曾跌破 {thresh_txt} ms，存在超时判负风险。",
            }
        )

    # 2. Opening fast-five concentration
    fast_ops = []
    for oid, (g_cnt, ff_cnt, min_p) in opening_stats.items():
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
                "detail": f"{len(fast_ops)} 个开局频繁在 <= {mt.ANOMALY_FAST_FIVE_MAX_PLIES} 手内速决：{top_txt}。",
                "openings": [
                    {"opening_id": oid, "fast_five": ff, "games": g, "min_plies": mp, "moves": op_moves_cache.get(oid, [])}
                    for ff, g, mp, oid in fast_ops[:5]
                ],
            }
        )

    # 3. Tournament fast-loss cluster on top participants
    if is_tour and tour_fast_loss:
        clusters = []
        for (p_idx, oid), (fl_cnt, fl_weaker, min_p) in tour_fast_loss.items():
            if games_by_idx.get(p_idx, 0) < 20:
                continue
            if (p_idx in top_indices and fl_cnt >= 4) or fl_weaker >= 3:
                clusters.append((fl_cnt, fl_weaker, min_p, str(participants[p_idx]["label"]), oid))
        clusters.sort(reverse=True)
        if clusters:
            top_txt = ", ".join(
                f"{lbl} 在 {oid} 速败 {fl} 局(最短{mp}手, 负弱版{fw}局)"
                for fl, fw, mp, lbl, oid in clusters[:4]
            )
            sev = "high" if any(c[0] >= 5 and c[1] >= 3 for c in clusters) else "warn"
            warnings.append(
                {
                    "code": "fast_loss_cluster",
                    "severity": sev,
                    "title": "高排名版本单开局集中速败",
                    "count": len(clusters),
                    "detail": f"检测到强版本在单一开局重复速败：{top_txt}。",
                }
            )

    # 4. Tournament severe upsets
    if is_tour and severe_upsets:
        severe_upsets.sort(key=lambda u: (-u["elo_gap"], u.get("plies") or 999))
        top_txt = ", ".join(
            f"{u['strong']} vs {u['weak']} (差{u['elo_gap']:.0f} Elo, {u['opening_id']}"
            + (", 0-2)" if u["kind"] == "sweep_0_2" else f", {u['plies']}手速败)")
            for u in severe_upsets[:4]
        )
        warnings.append(
            {
                "code": "severe_upset",
                "severity": "warn",
                "title": "大 Elo 差异常爆冷",
                "count": len(severe_upsets),
                "detail": f"共 {len(severe_upsets)} 起极端爆冷（>=200 Elo 0-2 横扫或 >=250 Elo <=28 手速败）：{top_txt}。",
            }
        )

    # 5. SPRT color asymmetry
    if not is_tour and len(color_diffs) >= mt.ANOMALY_COLOR_ASYM_MIN_PAIRS:
        n = len(color_diffs)
        mean_d = sum(color_diffs) / n
        var_d = sum((x - mean_d) ** 2 for x in color_diffs) / max(1, n - 1)
        se_d = math.sqrt(var_d / n) if var_d > 0 else 0.0
        z = (abs(mean_d) / se_d) if se_d > 1e-9 else (99.9 if abs(mean_d) > 0 else 0.0)
        if z >= mt.ANOMALY_COLOR_ASYM_Z and abs(mean_d) >= mt.ANOMALY_COLOR_ASYM_MIN_DIFF:
            stronger = "执黑" if mean_d > 0 else "执白"
            warnings.append(
                {
                    "code": "color_asymmetry",
                    "severity": "warn",
                    "title": "先后手战绩异常不对称",
                    "count": 1,
                    "detail": (
                        f"{cand_default} {stronger}得分率偏高 {abs(mean_d) * 100:.1f}% "
                        f"(z={z:.2f}, n={n} 对)，请排查黑白视角/符号逻辑。"
                    ),
                }
            )

    # 6. High draw-by-ply-cap rate
    if total_games >= 40 and draw_ply_games / total_games > mt.ANOMALY_HIGH_DRAW_PLY_RATE:
        rate = draw_ply_games / total_games * 100.0
        warnings.append(
            {
                "code": "high_draw_ply_cap",
                "severity": "warn",
                "title": "步数上限判和比例偏高",
                "count": draw_ply_games,
                "detail": f"{draw_ply_games}/{total_games} 局 ({rate:.1f}%) 触及最大步数判和，可能存在评估尺度漂移。",
            }
        )

    # 7. Multi-worker effective NPS skew after TC scaling
    eligible_w = {
        wid: sum(vals) / len(vals)
        for wid, vals in worker_eff_nps.items()
        if len(vals) >= 10
    }
    if len(eligible_w) >= 2:
        hi_wid, hi_val = max(eligible_w.items(), key=lambda kv: kv[1])
        lo_wid, lo_val = min(eligible_w.items(), key=lambda kv: kv[1])
        if lo_val > 0 and hi_val / lo_val > 1.8:
            wn = worker_names or {}
            warnings.append(
                {
                    "code": "worker_nps_skew",
                    "severity": "warn",
                    "title": "多节点等效速度偏差较大",
                    "count": len(eligible_w),
                    "detail": (
                        f"TC 缩放后节点等效 NPS 差距达 {hi_val / lo_val:.2f}x"
                        f"（{wn.get(hi_wid, hi_wid)} {int(hi_val):,} vs {wn.get(lo_wid, lo_wid)} {int(lo_val):,}），"
                        "可能存在降频或探针偏差。"
                    ),
                }
            )

    warnings.sort(key=lambda w: (0 if w["severity"] == "high" else 1, -int(w.get("count", 0)), w["code"]))
    high_n = sum(1 for w in warnings if w["severity"] == "high")
    warn_n = sum(1 for w in warnings if w["severity"] == "warn")
    return {
        "high_count": high_n,
        "warn_count": warn_n,
        "total_warnings": len(warnings),
        "kind_counts": kind_counts,
        "warnings": warnings,
        "game_events": game_events,
    }


# ---------------------------------------------------------------------------
# Coordinator Persistent Store (SQLite WAL + Explicit Atomic Transactions)
# ---------------------------------------------------------------------------

SCHEMA_SQL = """
PRAGMA journal_mode=WAL;
PRAGMA synchronous=NORMAL;
PRAGMA busy_timeout=10000;

CREATE TABLE IF NOT EXISTS workers (
    worker_id TEXT PRIMARY KEY,
    name TEXT NOT NULL,
    platform TEXT NOT NULL,
    arch TEXT NOT NULL,
    isa TEXT NOT NULL DEFAULT '',
    cpu_count INTEGER NOT NULL DEFAULT 1,
    max_threads INTEGER NOT NULL DEFAULT 1,
    slots INTEGER NOT NULL DEFAULT 1,
    busy_slots INTEGER NOT NULL DEFAULT 0,
    current_job_id TEXT,
    last_nps INTEGER NOT NULL DEFAULT 0,
    pairs_done INTEGER NOT NULL DEFAULT 0,
    last_seen REAL NOT NULL,
    status TEXT NOT NULL DEFAULT 'online',
    contributor TEXT NOT NULL DEFAULT '',
    compute_seconds REAL NOT NULL DEFAULT 0.0,
    trust_level TEXT NOT NULL DEFAULT 'trusted',
    fault_count INTEGER NOT NULL DEFAULT 0,
    consec_faults INTEGER NOT NULL DEFAULT 0,
    capabilities_json TEXT,
    nnue_sha256s_json TEXT,
    local_bin_digests_json TEXT
);

CREATE TABLE IF NOT EXISTS jobs (
    job_id TEXT PRIMARY KEY,
    name TEXT NOT NULL,
    kind TEXT NOT NULL,
    status TEXT NOT NULL,
    priority INTEGER NOT NULL DEFAULT 0,
    required_threads INTEGER NOT NULL DEFAULT 1,
    created_at REAL NOT NULL,
    started_at REAL,
    finished_at REAL,
    config_json TEXT NOT NULL,
    summary_json TEXT NOT NULL,
    fault_reason TEXT,
    pending_decision TEXT,
    draining_since REAL,
    paused_at REAL,
    active_seconds REAL NOT NULL DEFAULT 0.0,
    last_active_at REAL
);

CREATE TABLE IF NOT EXISTS tasks (
    job_id TEXT NOT NULL,
    task_idx INTEGER NOT NULL,
    matchup_id INTEGER NOT NULL DEFAULT 0,
    pair_idx INTEGER NOT NULL,
    opening_id TEXT NOT NULL,
    opening_moves_json TEXT NOT NULL,
    state TEXT NOT NULL DEFAULT 'pending',
    lease_worker TEXT,
    lease_epoch INTEGER NOT NULL DEFAULT 0,
    lease_expires_at REAL,
    attempts INTEGER NOT NULL DEFAULT 0,
    result_json TEXT,
    completed_at REAL,
    PRIMARY KEY (job_id, task_idx)
);

CREATE INDEX IF NOT EXISTS idx_tasks_claim ON tasks (job_id, state, task_idx);
CREATE INDEX IF NOT EXISTS idx_tasks_completed ON tasks (completed_at);

CREATE TABLE IF NOT EXISTS job_trajectory (
    job_id TEXT NOT NULL,
    prefix_pairs INTEGER NOT NULL,
    llr REAL NOT NULL,
    elo REAL NOT NULL,
    elo_err95 REAL NOT NULL,
    PRIMARY KEY (job_id, prefix_pairs)
);

CREATE TABLE IF NOT EXISTS task_leases (
    job_id TEXT NOT NULL,
    task_idx INTEGER NOT NULL,
    lease_epoch INTEGER NOT NULL,
    worker_id TEXT NOT NULL,
    issued_at REAL NOT NULL,
    state TEXT NOT NULL DEFAULT 'open',
    settled_at REAL,
    trust_level TEXT NOT NULL DEFAULT 'trusted',
    contributor TEXT NOT NULL DEFAULT '',
    PRIMARY KEY (job_id, task_idx, lease_epoch)
);

CREATE TABLE IF NOT EXISTS spsa_updates (
    job_id TEXT NOT NULL,
    update_idx INTEGER NOT NULL,
    task_idx INTEGER NOT NULL,
    completed_at REAL NOT NULL,
    pairs INTEGER NOT NULL,
    wins INTEGER NOT NULL,
    draws INTEGER NOT NULL,
    losses INTEGER NOT NULL,
    diff REAL NOT NULL,
    theta_json TEXT NOT NULL,
    avg_json TEXT NOT NULL,
    PRIMARY KEY (job_id, update_idx)
);

CREATE TABLE IF NOT EXISTS cluster_meta (
    key TEXT PRIMARY KEY,
    value TEXT NOT NULL
);

CREATE TABLE IF NOT EXISTS deleted_jobs (
    job_id TEXT PRIMARY KEY,
    deleted_at REAL NOT NULL
);

CREATE TABLE IF NOT EXISTS contributor_keys (
    key_id TEXT PRIMARY KEY,
    key_hash TEXT NOT NULL UNIQUE,
    contributor TEXT NOT NULL,
    trust_level TEXT NOT NULL DEFAULT 'trusted',
    enabled INTEGER NOT NULL DEFAULT 1,
    created_at REAL NOT NULL,
    revoked_at REAL,
    last_used_at REAL
);
"""


class ClusterStore:
    def __init__(
        self,
        db_path: Path,
        repo_dir: Path | None = None,
        *,
        notifier: ClusterNotifier | None = None,
        heartbeat_reclaim_s: float = DEFAULT_HEARTBEAT_RECLAIM_S,
        draining_policy: str = DEFAULT_DRAINING_POLICY,
        weights_dirs: list[Path] | None = None,
    ):
        self.db_path = db_path
        self.repo_dir = (repo_dir or REPO_ROOT).resolve()
        self.notifier = notifier
        self.heartbeat_reclaim_s = max(0.0, float(heartbeat_reclaim_s))
        self.draining_policy = normalize_draining_policy(draining_policy, default=DEFAULT_DRAINING_POLICY)
        self._weights_lock = threading.RLock()
        self._weights_dirs: list[Path] = []
        self._weight_artifacts: dict[str, dict[str, Any]] = {}
        self._index_weight_artifacts(weights_dirs or [])
        self._pending_notifications: list[tuple[str, str, str, dict[str, Any]]] = []
        db_path.parent.mkdir(parents=True, exist_ok=True)
        self._lock = threading.RLock()
        # isolation_level=None puts sqlite3 in explicit transaction control so
        # no read query can ever implicitly commit a partial write transaction.
        self.conn = sqlite3.connect(str(db_path), check_same_thread=False, isolation_level=None)
        self.conn.row_factory = sqlite3.Row
        with self._lock:
            self.conn.executescript(SCHEMA_SQL)
            self._migrate_schema_locked()

    def _index_weight_artifacts(self, dirs: list[Path]) -> None:
        resolved_dirs: list[Path] = []
        indexed: dict[str, dict[str, Any]] = {}
        for raw_dir in dirs:
            d = Path(raw_dir).expanduser().resolve()
            if not d.is_dir():
                raise FileNotFoundError(f"weights directory not found: {d}")
            resolved_dirs.append(d)
            for p in sorted(d.iterdir()):
                if not p.is_file():
                    continue
                if not (p.name.endswith(".bin.lz4") or p.name.endswith(".bin")):
                    continue
                sha = mt.sha256_file(p).lower()
                indexed.setdefault(
                    sha,
                    {
                        "sha256": sha,
                        "filename": p.name,
                        "path": p,
                        "size_bytes": int(p.stat().st_size),
                    },
                )
        with self._weights_lock:
            self._weights_dirs = resolved_dirs
            self._weight_artifacts = indexed

    def list_weight_artifacts(self) -> list[dict[str, Any]]:
        out: list[dict[str, Any]] = []
        with self._weights_lock:
            items = sorted(self._weight_artifacts.items())
        for _, info in items:
            p = info["path"]
            if p.is_file():
                out.append(
                    {
                        "sha256": info["sha256"],
                        "filename": info["filename"],
                        "size_bytes": info["size_bytes"],
                    }
                )
        return out

    def get_weight_artifact(self, sha256: str) -> dict[str, Any] | None:
        norm = str(sha256 or "").strip().lower()
        if not SHA256_RE.fullmatch(norm):
            return None
        with self._weights_lock:
            info = self._weight_artifacts.get(norm)
        if not info or not info["path"].is_file():
            return None
        return info

    def register_weight_artifact(
        self,
        *,
        filename: str,
        data: bytes,
        expected_sha256: str | None = None,
    ) -> dict[str, Any]:
        """Store an admin-uploaded NNUE weight file atomically in the primary --weights-dir."""
        with self._weights_lock:
            if not self._weights_dirs:
                raise WeightUploadDisabledError(
                    "Coordinator was not started with --weights-dir; weight upload is disabled"
                )
            dst_dir = self._weights_dirs[0]

        raw_name = str(filename or "").strip()
        if (
            not raw_name
            or "/" in raw_name
            or "\\" in raw_name
            or "\x00" in raw_name
            or ".." in raw_name
            or raw_name.startswith(".")
        ):
            raise ValueError(f"invalid weight filename: {filename!r}")
        if raw_name.endswith(".bin.lz4"):
            suffix = ".bin.lz4"
            raw_stem = raw_name[:-len(suffix)]
        elif raw_name.endswith(".bin"):
            suffix = ".bin"
            raw_stem = raw_name[:-len(suffix)]
        else:
            raise ValueError(f"weight filename must end with .bin.lz4 or .bin, got {filename!r}")
        if not data:
            raise ValueError("weight artifact body must be non-empty")
        if len(data) > MAX_WEIGHT_ARTIFACT_BYTES:
            raise ValueError(f"weight artifact exceeds max size ({MAX_WEIGHT_ARTIFACT_BYTES} bytes)")

        sha = hashlib.sha256(data).hexdigest().lower()
        if expected_sha256 is not None and str(expected_sha256).strip() != "":
            exp = str(expected_sha256).strip().lower()
            if not SHA256_RE.fullmatch(exp):
                raise ValueError(f"invalid X-Content-SHA256 header: {expected_sha256!r}")
            if exp != sha:
                raise ValueError(f"uploaded weight SHA-256 mismatch: header={exp} != actual={sha}")

        clean_stem = "".join(ch if (ch.isascii() and (ch.isalnum() or ch in "._-")) else "_" for ch in raw_stem).strip("._-")
        if not clean_stem:
            clean_stem = sha[:16]
        safe_name = f"{clean_stem}{suffix}"

        with self._weights_lock:
            existing = self._weight_artifacts.get(sha)
            if existing is not None:
                ep: Path = existing["path"]
                if ep.is_file() and mt.sha256_file(ep).lower() == sha:
                    return {
                        "sha256": sha,
                        "filename": existing["filename"],
                        "size_bytes": existing["size_bytes"],
                        "already_present": True,
                    }

            dst_dir.mkdir(parents=True, exist_ok=True)
            target = dst_dir / safe_name
            if target.exists():
                if target.is_file() and mt.sha256_file(target).lower() == sha:
                    info = {
                        "sha256": sha,
                        "filename": target.name,
                        "path": target,
                        "size_bytes": int(target.stat().st_size),
                    }
                    self._weight_artifacts[sha] = info
                    return {
                        "sha256": sha,
                        "filename": info["filename"],
                        "size_bytes": info["size_bytes"],
                        "already_present": True,
                    }
                target = dst_dir / f"{clean_stem}_{sha[:12]}{suffix}"
                if target.exists() and not (target.is_file() and mt.sha256_file(target).lower() == sha):
                    target = dst_dir / f"{sha}{suffix}"

            tmp_path = dst_dir / f".upload.{sha}.{os.getpid()}.{threading.get_ident()}.tmp"
            try:
                with tmp_path.open("wb") as fh:
                    fh.write(data)
                    fh.flush()
                    os.fsync(fh.fileno())
                os.replace(tmp_path, target)
            finally:
                try:
                    if tmp_path.exists():
                        tmp_path.unlink()
                except OSError:
                    pass

            info = {
                "sha256": sha,
                "filename": target.name,
                "path": target,
                "size_bytes": len(data),
            }
            self._weight_artifacts[sha] = info
            return {
                "sha256": sha,
                "filename": info["filename"],
                "size_bytes": info["size_bytes"],
                "already_present": False,
            }

    def _migrate_schema_locked(self) -> None:
        now = utc_now()
        with self._tx():
            job_cols = {r["name"] for r in self.conn.execute("PRAGMA table_info(jobs)").fetchall()}
            if "pending_decision" not in job_cols:
                self.conn.execute("ALTER TABLE jobs ADD COLUMN pending_decision TEXT")
            if "draining_since" not in job_cols:
                self.conn.execute("ALTER TABLE jobs ADD COLUMN draining_since REAL")
            if "paused_at" not in job_cols:
                self.conn.execute("ALTER TABLE jobs ADD COLUMN paused_at REAL")
            if "active_seconds" not in job_cols:
                self.conn.execute("ALTER TABLE jobs ADD COLUMN active_seconds REAL NOT NULL DEFAULT 0.0")
            if "last_active_at" not in job_cols:
                self.conn.execute("ALTER TABLE jobs ADD COLUMN last_active_at REAL")
            worker_cols = {r["name"] for r in self.conn.execute("PRAGMA table_info(workers)").fetchall()}
            if "contributor" not in worker_cols:
                self.conn.execute("ALTER TABLE workers ADD COLUMN contributor TEXT NOT NULL DEFAULT ''")
            if "compute_seconds" not in worker_cols:
                self.conn.execute("ALTER TABLE workers ADD COLUMN compute_seconds REAL NOT NULL DEFAULT 0.0")
            if "trust_level" not in worker_cols:
                self.conn.execute("ALTER TABLE workers ADD COLUMN trust_level TEXT NOT NULL DEFAULT 'trusted'")
            if "fault_count" not in worker_cols:
                self.conn.execute("ALTER TABLE workers ADD COLUMN fault_count INTEGER NOT NULL DEFAULT 0")
            if "consec_faults" not in worker_cols:
                self.conn.execute("ALTER TABLE workers ADD COLUMN consec_faults INTEGER NOT NULL DEFAULT 0")
            if "capabilities_json" not in worker_cols:
                self.conn.execute("ALTER TABLE workers ADD COLUMN capabilities_json TEXT")
            if "nnue_sha256s_json" not in worker_cols:
                self.conn.execute("ALTER TABLE workers ADD COLUMN nnue_sha256s_json TEXT")
            if "local_bin_digests_json" not in worker_cols:
                self.conn.execute("ALTER TABLE workers ADD COLUMN local_bin_digests_json TEXT")
            # Backfill draining_since for any job already in 'draining' from an older DB schema
            self.conn.execute(
                "UPDATE jobs SET draining_since = COALESCE(started_at, created_at, ?) "
                "WHERE status = 'draining' AND draining_since IS NULL",
                (now,),
            )
            task_cols = {r["name"] for r in self.conn.execute("PRAGMA table_info(tasks)").fetchall()}
            if "lease_epoch" not in task_cols:
                self.conn.execute("ALTER TABLE tasks ADD COLUMN lease_epoch INTEGER NOT NULL DEFAULT 0")
                self.conn.execute("UPDATE tasks SET lease_epoch = attempts WHERE lease_epoch = 0 AND attempts > 0")
            if "payload_json" not in task_cols:
                self.conn.execute("ALTER TABLE tasks ADD COLUMN payload_json TEXT")
            lease_cols = {r["name"] for r in self.conn.execute("PRAGMA table_info(task_leases)").fetchall()}
            if "trust_level" not in lease_cols:
                self.conn.execute("ALTER TABLE task_leases ADD COLUMN trust_level TEXT NOT NULL DEFAULT 'trusted'")
            if "contributor" not in lease_cols:
                self.conn.execute("ALTER TABLE task_leases ADD COLUMN contributor TEXT NOT NULL DEFAULT ''")
            if "state" not in lease_cols:
                self.conn.execute("ALTER TABLE task_leases ADD COLUMN state TEXT NOT NULL DEFAULT 'open'")
                self.conn.execute("ALTER TABLE task_leases ADD COLUMN settled_at REAL")
                # Classify every existing lease row accurately against current `tasks` state & epoch:
                # - matching done epoch -> 'settled'
                # - matching leased epoch -> stays 'open'
                # - older superseded epoch (or pending/cancelled task) -> 'expired' (unreconciled!)
                self.conn.execute(
                    """
                    UPDATE task_leases
                    SET state='settled',
                        settled_at=COALESCE(
                            (SELECT t.completed_at FROM tasks t
                             WHERE t.job_id=task_leases.job_id AND t.task_idx=task_leases.task_idx
                               AND t.lease_epoch=task_leases.lease_epoch AND t.state='done'),
                            issued_at
                        )
                    WHERE EXISTS (
                        SELECT 1 FROM tasks t
                        WHERE t.job_id=task_leases.job_id AND t.task_idx=task_leases.task_idx
                          AND t.lease_epoch=task_leases.lease_epoch AND t.state='done'
                    )
                    """
                )
                self.conn.execute(
                    """
                    UPDATE task_leases
                    SET state='expired'
                    WHERE state='open' AND NOT EXISTS (
                        SELECT 1 FROM tasks t
                        WHERE t.job_id=task_leases.job_id AND t.task_idx=task_leases.task_idx
                          AND t.lease_epoch=task_leases.lease_epoch AND t.state='leased'
                    )
                    """
                )
            self.conn.execute(
                """
                INSERT OR IGNORE INTO task_leases (job_id, task_idx, lease_epoch, worker_id, issued_at, state, settled_at)
                SELECT job_id, task_idx, lease_epoch, lease_worker, COALESCE(completed_at, 0.0),
                       CASE WHEN state='done' THEN 'settled' ELSE 'open' END,
                       completed_at
                FROM tasks
                WHERE lease_worker IS NOT NULL AND lease_epoch > 0 AND state IN ('done', 'leased')
                """
            )
            # Older coordinators pinned the effective digest in config_json at claim time,
            # potentially before the first result. Also accept older summary/result evidence.
            legacy_jobs = self.conn.execute(
                "SELECT job_id, status, config_json, summary_json FROM jobs"
            ).fetchall()
            for jrow in legacy_jobs:
                jid = jrow["job_id"]
                try:
                    jcfg = json.loads(jrow["config_json"])
                except Exception:
                    continue
                if "effective_nnue_sha256" in jcfg:
                    # The previous format permitted a local NNUEFile for each player.
                    # The pinned digest now selects that same network on every worker.
                    options = [jcfg.get("base_opts"), jcfg.get("cand_opts")]
                    options.extend(p.get("opts") for p in jcfg.get("participants", []))
                    changed = False
                    for opts in options:
                        for name in list(opts or {}):
                            if name.strip().lower() in NNUE_FILE_OPTION_NAMES:
                                del opts[name]
                                changed = True
                    if changed:
                        self.conn.execute("UPDATE jobs SET config_json=? WHERE job_id=?", (json.dumps(jcfg), jid))
                if not bool(jcfg.get("use_nnue", True)):
                    continue
                cur_sha = (jcfg.get("nnue_sha256") or "").strip().lower()
                cur_b_sha = (jcfg.get("nnue_black_sha256") or "").strip().lower()
                cur_w_sha = (jcfg.get("nnue_white_sha256") or "").strip().lower()
                if cur_sha and SHA256_RE.fullmatch(cur_sha) and not cur_b_sha and not cur_w_sha:
                    continue
                if (
                    not cur_sha
                    and cur_b_sha
                    and cur_w_sha
                    and SHA256_RE.fullmatch(cur_b_sha)
                    and SHA256_RE.fullmatch(cur_w_sha)
                ):
                    continue
                migrated_sha = (jcfg.get("effective_nnue_sha256") or "").strip().lower()
                if not SHA256_RE.fullmatch(migrated_sha):
                    try:
                        jsum = json.loads(jrow["summary_json"])
                        eff = (jsum.get("effective_nnue_sha256") or "").strip().lower()
                    except (ValueError, AttributeError, TypeError):
                        eff = ""
                    migrated_sha = eff if SHA256_RE.fullmatch(eff) else None
                if not migrated_sha:
                    done_rows = self.conn.execute(
                        "SELECT result_json FROM tasks WHERE job_id=? AND state='done' AND result_json IS NOT NULL",
                        (jid,),
                    ).fetchall()
                    seen_digests: set[str] = set()
                    for dr in done_rows:
                        try:
                            rj = json.loads(dr["result_json"])
                        except Exception:
                            continue
                        if rj.get("fault") or rj.get("forfeit"):
                            continue
                        b_sha = (rj.get("base_nnue_sha256") or "").strip().lower()
                        c_sha = (rj.get("cand_nnue_sha256") or "").strip().lower()
                        if b_sha and b_sha == c_sha and SHA256_RE.fullmatch(b_sha):
                            seen_digests.add(b_sha)
                        else:
                            seen_digests.clear()
                            break
                    if len(seen_digests) == 1:
                        migrated_sha = next(iter(seen_digests))
                if migrated_sha:
                    jcfg["nnue_sha256"] = migrated_sha
                    self.conn.execute(
                        "UPDATE jobs SET config_json=? WHERE job_id=?",
                        (json.dumps(jcfg), jid),
                    )
                elif jrow["status"] in ("queued", "running", "draining"):
                    reason = (
                        "legacy NNUE job had no pinned nnue_sha256 before upgrade; "
                        "re-submit with --nnue or --nnue-sha256"
                    )
                    self.conn.execute(
                        "UPDATE jobs SET status='INVALID', fault_reason=?, finished_at=? WHERE job_id=?",
                        (reason, now, jid),
                    )
                    self.conn.execute(
                        "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                        "WHERE job_id=? AND state IN ('pending', 'leased')",
                        (jid,),
                    )
            self.conn.execute(
                """
                CREATE TRIGGER IF NOT EXISTS trg_jobs_reject_deleted_job_id
                BEFORE INSERT ON jobs
                WHEN EXISTS (SELECT 1 FROM deleted_jobs d WHERE d.job_id = NEW.job_id)
                BEGIN
                    SELECT RAISE(ABORT, 'job_id was previously deleted and cannot be reused');
                END
                """
            )
            # DB-level rollback guard (R2-P1-6 / R3-P2-2 / R3-P2-3): even if an older Coordinator binary
            # opens this DB, SQLite itself aborts committing any rule-less/mismatched scored result to
            # a non-freestyle job, while still allowing verified fault/forfeit records to invalidate jobs.
            self._has_non_freestyle_trigger = False
            self._has_win_adjudication_trigger = False
            self._has_spsa_fishtest_trigger = False
            self._has_nodestime_trigger = False
            self._has_cand_nnue_trigger = False
            try:
                self.conn.execute("SELECT json_extract('{\"a\":1}', '$.a')").fetchone()
                self.conn.execute("DROP TRIGGER IF EXISTS trg_tasks_require_non_freestyle_rule_result")
                self.conn.execute(
                    """
                    CREATE TRIGGER trg_tasks_require_non_freestyle_rule_result
                    BEFORE UPDATE OF state, result_json ON tasks
                    WHEN NEW.state = 'done'
                     AND NEW.result_json IS NOT NULL
                     AND json_extract(NEW.result_json, '$.fault') IS NULL
                     AND json_extract(NEW.result_json, '$.forfeit') IS NULL
                     AND EXISTS (
                         SELECT 1 FROM jobs j
                         WHERE j.job_id = NEW.job_id
                           AND json_extract(j.config_json, '$.rule') IS NOT NULL
                           AND lower(trim(CAST(json_extract(j.config_json, '$.rule') AS TEXT))) != 'freestyle'
                           AND lower(trim(COALESCE(CAST(json_extract(NEW.result_json, '$.rule') AS TEXT), '')))
                               != lower(trim(CAST(json_extract(j.config_json, '$.rule') AS TEXT)))
                     )
                    BEGIN
                        SELECT RAISE(ABORT, 'non-freestyle task result missing or mismatched rule (upgrade Coordinator)');
                    END
                    """
                )
                self._has_non_freestyle_trigger = True
                self.conn.execute("DROP TRIGGER IF EXISTS trg_tasks_require_win_adjudication_result")
                self.conn.execute(
                    """
                    CREATE TRIGGER trg_tasks_require_win_adjudication_result
                    BEFORE UPDATE OF state, result_json ON tasks
                    WHEN NEW.state = 'done'
                     AND NEW.result_json IS NOT NULL
                     AND json_extract(NEW.result_json, '$.fault') IS NULL
                     AND json_extract(NEW.result_json, '$.forfeit') IS NULL
                     AND EXISTS (
                         SELECT 1 FROM jobs j
                         WHERE j.job_id = NEW.job_id
                           AND json_extract(j.config_json, '$.win_adjudication') IS NOT NULL
                           AND (
                               json_type(NEW.result_json, '$.win_adjudication') IS NOT 'object'
                               OR json_extract(NEW.result_json, '$.win_adjudication.min_ply')
                                  IS NOT json_extract(j.config_json, '$.win_adjudication.min_ply')
                               OR json_extract(NEW.result_json, '$.win_adjudication.consec_plies')
                                  IS NOT json_extract(j.config_json, '$.win_adjudication.consec_plies')
                               OR json_extract(NEW.result_json, '$.win_adjudication.min_cp')
                                  IS NOT json_extract(j.config_json, '$.win_adjudication.min_cp')
                               OR json_extract(NEW.result_json, '$.win_adjudication.mate_consec_plies')
                                  IS NOT json_extract(j.config_json, '$.win_adjudication.mate_consec_plies')
                           )
                     )
                    BEGIN
                        SELECT RAISE(ABORT, 'win-adjudicated task result missing or mismatched win_adjudication (upgrade Coordinator)');
                    END
                    """
                )
                self._has_win_adjudication_trigger = True
                self.conn.execute("DROP TRIGGER IF EXISTS trg_tasks_require_spsa_fishtest_payload")
                self.conn.execute(
                    """
                    CREATE TRIGGER trg_tasks_require_spsa_fishtest_payload
                    BEFORE UPDATE OF payload_json ON tasks
                    WHEN NEW.payload_json IS NOT NULL
                     AND EXISTS (
                         SELECT 1 FROM jobs j
                         WHERE j.job_id = NEW.job_id
                           AND j.kind = 'spsa'
                           AND (
                               lower(trim(COALESCE(CAST(json_extract(j.config_json, '$.schedule') AS TEXT), 'legacy'))) = 'fishtest'
                               OR COALESCE(CAST(json_extract(j.config_json, '$.c_mult') AS REAL), 1.0) != 1.0
                           )
                           AND (
                               lower(trim(COALESCE(CAST(json_extract(NEW.payload_json, '$.schedule') AS TEXT), '')))
                                   != lower(trim(COALESCE(CAST(json_extract(j.config_json, '$.schedule') AS TEXT), 'legacy')))
                               OR json_extract(NEW.payload_json, '$.c_mult') IS NULL
                               OR ABS(CAST(json_extract(NEW.payload_json, '$.c_mult') AS REAL)
                                      - COALESCE(CAST(json_extract(j.config_json, '$.c_mult') AS REAL), 1.0)) > 1e-9
                           )
                     )
                    BEGIN
                        SELECT RAISE(ABORT, 'SPSA fishtest/c_mult task payload requires upgraded Coordinator');
                    END
                    """
                )
                self.conn.execute("DROP TRIGGER IF EXISTS trg_jobs_require_spsa_fishtest_summary")
                self.conn.execute(
                    """
                    CREATE TRIGGER trg_jobs_require_spsa_fishtest_summary
                    BEFORE UPDATE OF summary_json ON jobs
                    WHEN NEW.kind = 'spsa'
                     AND (
                         lower(trim(COALESCE(CAST(json_extract(NEW.config_json, '$.schedule') AS TEXT), 'legacy'))) = 'fishtest'
                         OR COALESCE(CAST(json_extract(NEW.config_json, '$.c_mult') AS REAL), 1.0) != 1.0
                     )
                     AND COALESCE(CAST(json_extract(NEW.summary_json, '$.updates_done') AS INTEGER), 0)
                         > COALESCE(CAST(json_extract(OLD.summary_json, '$.updates_done') AS INTEGER), 0)
                     AND (
                         json_extract(NEW.summary_json, '$.spsa_schedule_applied_update') IS NULL
                         OR CAST(json_extract(NEW.summary_json, '$.spsa_schedule_applied_update') AS INTEGER)
                            != CAST(json_extract(NEW.summary_json, '$.updates_done') AS INTEGER)
                     )
                    BEGIN
                        SELECT RAISE(ABORT, 'SPSA fishtest/c_mult summary update requires upgraded Coordinator');
                    END
                    """
                )
                self._has_spsa_fishtest_trigger = True
                self.conn.execute("DROP TRIGGER IF EXISTS trg_tasks_require_nodestime_result")
                self.conn.execute(
                    """
                    CREATE TRIGGER trg_tasks_require_nodestime_result
                    BEFORE UPDATE OF state, result_json ON tasks
                    WHEN NEW.state = 'done'
                     AND NEW.result_json IS NOT NULL
                     AND json_extract(NEW.result_json, '$.fault') IS NULL
                     AND json_extract(NEW.result_json, '$.forfeit') IS NULL
                     AND EXISTS (
                         SELECT 1 FROM jobs j
                         WHERE j.job_id = NEW.job_id
                           AND (
                               (
                                   COALESCE(CAST(json_extract(j.config_json, '$.nodestime') AS INTEGER), 0) > 0
                                   AND (
                                       json_type(NEW.result_json, '$.nodestime') IS NOT 'integer'
                                       OR CAST(json_extract(NEW.result_json, '$.nodestime') AS INTEGER)
                                          != CAST(json_extract(j.config_json, '$.nodestime') AS INTEGER)
                                       OR (
                                           json_extract(NEW.result_json, '$.tc_scale') IS NOT NULL
                                           AND (
                                               json_type(NEW.result_json, '$.tc_scale') NOT IN ('integer', 'real')
                                               OR ABS(CAST(json_extract(NEW.result_json, '$.tc_scale') AS REAL) - 1.0) > 1e-4
                                           )
                                       )
                                       OR COALESCE(CAST(json_extract(NEW.result_json, '$.worker_nps') AS INTEGER), 0) != 0
                                       OR json_extract(NEW.result_json, '$.reference_nps') IS NOT NULL
                                   )
                               )
                               OR (
                                   COALESCE(CAST(json_extract(j.config_json, '$.nodestime') AS INTEGER), 0) = 0
                                   AND json_extract(NEW.result_json, '$.nodestime') IS NOT NULL
                                   AND (
                                       json_type(NEW.result_json, '$.nodestime') IS NOT 'integer'
                                       OR CAST(json_extract(NEW.result_json, '$.nodestime') AS INTEGER) != 0
                                   )
                               )
                           )
                     )
                    BEGIN
                        SELECT RAISE(ABORT, 'nodestime task result missing or mismatched budget identity (upgrade Coordinator)');
                    END
                    """
                )
                self.conn.execute("DROP TRIGGER IF EXISTS trg_jobs_protect_nodestime_config")
                self.conn.execute(
                    """
                    CREATE TRIGGER trg_jobs_protect_nodestime_config
                    BEFORE UPDATE OF config_json ON jobs
                    WHEN COALESCE(CAST(json_extract(OLD.config_json, '$.nodestime') AS INTEGER), 0) > 0
                     AND (
                         json_extract(NEW.config_json, '$.reference_nps') IS NOT NULL
                         OR COALESCE(CAST(json_extract(NEW.config_json, '$.nodestime') AS INTEGER), 0)
                            != COALESCE(CAST(json_extract(OLD.config_json, '$.nodestime') AS INTEGER), 0)
                     )
                    BEGIN
                        SELECT RAISE(ABORT, 'nodestime job config cannot be downgraded or backfilled with wall-clock reference_nps');
                    END
                    """
                )
                self.conn.execute("DROP TRIGGER IF EXISTS trg_jobs_require_followup_nodestime_match")
                self.conn.execute(
                    """
                    CREATE TRIGGER trg_jobs_require_followup_nodestime_match
                    BEFORE INSERT ON jobs
                    WHEN json_extract(NEW.config_json, '$.parent_job_id') IS NOT NULL
                     AND EXISTS (
                         SELECT 1 FROM jobs p
                         WHERE p.job_id = CAST(json_extract(NEW.config_json, '$.parent_job_id') AS TEXT)
                           AND COALESCE(CAST(json_extract(p.config_json, '$.follow_up.nodestime') AS INTEGER), 0) > 0
                           AND (
                               json_type(NEW.config_json, '$.nodestime') IS NOT 'integer'
                               OR CAST(json_extract(NEW.config_json, '$.nodestime') AS INTEGER)
                                  != CAST(json_extract(p.config_json, '$.follow_up.nodestime') AS INTEGER)
                               OR json_extract(NEW.config_json, '$.reference_nps') IS NOT NULL
                           )
                     )
                    BEGIN
                        SELECT RAISE(ABORT, 'follow-up job missing or mismatched parent follow_up.nodestime (upgrade Coordinator)');
                    END
                    """
                )
                self._has_nodestime_trigger = True
                self.conn.execute("DROP TRIGGER IF EXISTS trg_tasks_require_cand_nnue_result")
                self.conn.execute(
                    """
                    CREATE TRIGGER trg_tasks_require_cand_nnue_result
                    BEFORE UPDATE OF state, result_json ON tasks
                    WHEN NEW.state = 'done'
                     AND NEW.result_json IS NOT NULL
                     AND NOT (
                         COALESCE(json_type(NEW.result_json, '$.fault'), '') = 'text'
                         AND LENGTH(TRIM(COALESCE(CAST(json_extract(NEW.result_json, '$.fault') AS TEXT), ''))) > 0
                     )
                     AND NOT (
                         (
                             COALESCE(json_type(NEW.result_json, '$.forfeit'), '') = 'text'
                             AND LENGTH(TRIM(COALESCE(CAST(json_extract(NEW.result_json, '$.forfeit') AS TEXT), ''))) > 0
                         )
                         OR (
                             COALESCE(json_type(NEW.result_json, '$.forfeit'), '') = 'object'
                             AND COALESCE(CAST(json_extract(NEW.result_json, '$.forfeit') AS TEXT), '{}') != '{}'
                         )
                     )
                     AND EXISTS (
                         SELECT 1 FROM jobs j
                         WHERE j.job_id = NEW.job_id
                           AND (
                               (
                                   json_extract(j.config_json, '$.cand_nnue_sha256') IS NOT NULL
                                   AND (
                                       LOWER(COALESCE(CAST(json_extract(NEW.result_json, '$.base_nnue_sha256') AS TEXT), ''))
                                           != LOWER(COALESCE(CAST(json_extract(j.config_json, '$.nnue_sha256') AS TEXT), ''))
                                       OR LOWER(COALESCE(CAST(json_extract(NEW.result_json, '$.cand_nnue_sha256') AS TEXT), ''))
                                           != LOWER(COALESCE(CAST(json_extract(j.config_json, '$.cand_nnue_sha256') AS TEXT), ''))
                                   )
                               )
                               OR (
                                   (
                                       json_extract(j.config_json, '$.cand_nnue_black_sha256') IS NOT NULL
                                       OR json_extract(j.config_json, '$.cand_nnue_white_sha256') IS NOT NULL
                                   )
                                   AND (
                                       LOWER(COALESCE(CAST(json_extract(NEW.result_json, '$.base_nnue_black_sha256') AS TEXT), ''))
                                           != LOWER(COALESCE(CAST(json_extract(j.config_json, '$.nnue_black_sha256') AS TEXT), ''))
                                       OR LOWER(COALESCE(CAST(json_extract(NEW.result_json, '$.base_nnue_white_sha256') AS TEXT), ''))
                                           != LOWER(COALESCE(CAST(json_extract(j.config_json, '$.nnue_white_sha256') AS TEXT), ''))
                                       OR LOWER(COALESCE(CAST(json_extract(NEW.result_json, '$.cand_nnue_black_sha256') AS TEXT), ''))
                                           != LOWER(COALESCE(CAST(json_extract(j.config_json, '$.cand_nnue_black_sha256') AS TEXT), ''))
                                       OR LOWER(COALESCE(CAST(json_extract(NEW.result_json, '$.cand_nnue_white_sha256') AS TEXT), ''))
                                           != LOWER(COALESCE(CAST(json_extract(j.config_json, '$.cand_nnue_white_sha256') AS TEXT), ''))
                                   )
                               )
                           )
                     )
                    BEGIN
                        SELECT RAISE(ABORT, 'cand_nnue task result missing or mismatched NNUE weight identity (upgrade Coordinator)');
                    END
                    """
                )
                self.conn.execute("DROP TRIGGER IF EXISTS trg_jobs_require_followup_cand_nnue_match")
                self.conn.execute(
                    """
                    CREATE TRIGGER trg_jobs_require_followup_cand_nnue_match
                    BEFORE INSERT ON jobs
                    WHEN json_extract(NEW.config_json, '$.parent_job_id') IS NOT NULL
                     AND EXISTS (
                         SELECT 1 FROM jobs p
                         WHERE p.job_id = CAST(json_extract(NEW.config_json, '$.parent_job_id') AS TEXT)
                           AND (
                               (
                                   json_extract(p.config_json, '$.cand_nnue_sha256') IS NOT NULL
                                   AND LOWER(COALESCE(CAST(json_extract(NEW.config_json, '$.cand_nnue_sha256') AS TEXT), ''))
                                       != LOWER(CAST(json_extract(p.config_json, '$.cand_nnue_sha256') AS TEXT))
                               )
                               OR (
                                   (
                                       json_extract(p.config_json, '$.cand_nnue_black_sha256') IS NOT NULL
                                       OR json_extract(p.config_json, '$.cand_nnue_white_sha256') IS NOT NULL
                                   )
                                   AND (
                                       LOWER(COALESCE(CAST(json_extract(NEW.config_json, '$.cand_nnue_black_sha256') AS TEXT), ''))
                                           != LOWER(CAST(json_extract(p.config_json, '$.cand_nnue_black_sha256') AS TEXT))
                                       OR LOWER(COALESCE(CAST(json_extract(NEW.config_json, '$.cand_nnue_white_sha256') AS TEXT), ''))
                                           != LOWER(COALESCE(CAST(json_extract(p.config_json, '$.cand_nnue_white_sha256') AS TEXT), ''))
                                   )
                               )
                           )
                     )
                    BEGIN
                        SELECT RAISE(ABORT, 'follow-up job missing or mismatched parent cand_nnue weight pins');
                    END
                    """
                )
                self._has_cand_nnue_trigger = True
            except sqlite3.OperationalError:
                self._has_non_freestyle_trigger = False
                self._has_win_adjudication_trigger = False
                self._has_spsa_fishtest_trigger = False
                self._has_nodestime_trigger = False
                self._has_cand_nnue_trigger = False
            cur_user_ver = int(self.conn.execute("PRAGMA user_version").fetchone()[0])
            if self._has_non_freestyle_trigger and cur_user_ver < COORDINATOR_PROTOCOL_VERSION:
                self.conn.execute(f"PRAGMA user_version = {int(COORDINATOR_PROTOCOL_VERSION)}")

            # Defense-in-depth startup audit: invalidate any non-freestyle job containing completed
            # non-fault tasks without verified matching rule identity (including NULL / malformed rows),
            # and invalidate any pre-upgrade job carrying forbidden per-side Database* UCI options.
            db_opt_audit_jobs = self.conn.execute(
                "SELECT job_id, kind, status, config_json FROM jobs WHERE status != 'INVALID'"
            ).fetchall()
            for drow in db_opt_audit_jobs:
                jid = drow["job_id"]
                try:
                    dcfg = json.loads(drow["config_json"])
                except Exception:
                    continue
                bad_db_opts = find_forbidden_database_opts_in_job_cfg(drow["kind"], dcfg)
                if bad_db_opts:
                    reason = (
                        "legacy cluster job carries forbidden database UCI option(s): "
                        + ", ".join(bad_db_opts[:5])
                    )
                    self.conn.execute(
                        "UPDATE jobs SET status='INVALID', fault_reason=?, finished_at=? WHERE job_id=?",
                        (reason, now, jid),
                    )
                    self.conn.execute(
                        "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                        "WHERE job_id=? AND state IN ('pending', 'leased')",
                        (jid,),
                    )

            rule_audit_jobs = self.conn.execute(
                "SELECT job_id, status, config_json FROM jobs WHERE status != 'INVALID'"
            ).fetchall()
            for rrow in rule_audit_jobs:
                jid = rrow["job_id"]
                try:
                    rcfg = json.loads(rrow["config_json"])
                    jrule = mt.normalize_rule(rcfg.get("rule"), context="job rule")
                except Exception:
                    continue
                if jrule == "freestyle":
                    continue
                done_rule_rows = self.conn.execute(
                    "SELECT task_idx, result_json FROM tasks WHERE job_id=? AND state='done'",
                    (jid,),
                ).fetchall()
                bad_tasks: list[int] = []
                for dr in done_rule_rows:
                    if dr["result_json"] is None:
                        bad_tasks.append(int(dr["task_idx"]))
                        if len(bad_tasks) >= 5:
                            break
                        continue
                    try:
                        rj = json.loads(dr["result_json"])
                    except Exception:
                        bad_tasks.append(int(dr["task_idx"]))
                        if len(bad_tasks) >= 5:
                            break
                        continue
                    if not isinstance(rj, dict):
                        bad_tasks.append(int(dr["task_idx"]))
                        if len(bad_tasks) >= 5:
                            break
                        continue
                    if rj.get("fault") or rj.get("forfeit"):
                        continue
                    try:
                        verify_reported_rule_identity(
                            expected_rule=jrule,
                            reported_rule=rj.get("rule"),
                            context=f"task {dr['task_idx']}",
                        )
                    except ValueError:
                        bad_tasks.append(int(dr["task_idx"]))
                        if len(bad_tasks) >= 5:
                            break
                if bad_tasks:
                    reason = (
                        f"non-freestyle ({jrule}) job contains completed task(s) without verified rule identity "
                        f"(tasks {bad_tasks}; possible Coordinator rollback)"
                    )
                    self.conn.execute(
                        "UPDATE jobs SET status='INVALID', fault_reason=?, finished_at=? WHERE job_id=?",
                        (reason, now, jid),
                    )
                    self.conn.execute(
                        "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                        "WHERE job_id=? AND state IN ('pending', 'leased')",
                        (jid,),
                    )

            win_adj_audit_jobs = self.conn.execute(
                "SELECT job_id, status, config_json FROM jobs WHERE status != 'INVALID'"
            ).fetchall()
            cfg_by_jid: dict[str, dict[str, Any]] = {}
            for row_all in self.conn.execute("SELECT job_id, config_json FROM jobs").fetchall():
                try:
                    parsed_cfg = json.loads(row_all["config_json"])
                    if isinstance(parsed_cfg, dict):
                        cfg_by_jid[row_all["job_id"]] = parsed_cfg
                except Exception:
                    continue
            for wrow in win_adj_audit_jobs:
                jid = wrow["job_id"]
                try:
                    wcfg = json.loads(wrow["config_json"])
                    jwin_adj = mt.normalize_win_adjudication(wcfg.get("win_adjudication"))
                except Exception:
                    continue
                parent_jid = wcfg.get("parent_job_id")
                if isinstance(parent_jid, str) and parent_jid in cfg_by_jid:
                    try:
                        pwin_adj = mt.normalize_win_adjudication(cfg_by_jid[parent_jid].get("win_adjudication"))
                    except Exception:
                        pwin_adj = None
                    if pwin_adj is not None and jwin_adj != pwin_adj:
                        reason = (
                            f"follow-up job win_adjudication ({jwin_adj!r}) != parent {parent_jid} "
                            f"win_adjudication ({pwin_adj!r}; possible Coordinator rollback)"
                        )
                        self.conn.execute(
                            "UPDATE jobs SET status='INVALID', fault_reason=?, finished_at=? WHERE job_id=?",
                            (reason, now, jid),
                        )
                        self.conn.execute(
                            "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                            "WHERE job_id=? AND state IN ('pending', 'leased')",
                            (jid,),
                        )
                        continue
                if jwin_adj is None:
                    continue
                done_win_rows = self.conn.execute(
                    "SELECT task_idx, result_json FROM tasks WHERE job_id=? AND state='done'",
                    (jid,),
                ).fetchall()
                bad_win_tasks: list[int] = []
                for dr in done_win_rows:
                    if dr["result_json"] is None:
                        bad_win_tasks.append(int(dr["task_idx"]))
                        if len(bad_win_tasks) >= 5:
                            break
                        continue
                    try:
                        rj = json.loads(dr["result_json"])
                    except Exception:
                        bad_win_tasks.append(int(dr["task_idx"]))
                        if len(bad_win_tasks) >= 5:
                            break
                        continue
                    if not isinstance(rj, dict):
                        bad_win_tasks.append(int(dr["task_idx"]))
                        if len(bad_win_tasks) >= 5:
                            break
                        continue
                    if rj.get("fault") or rj.get("forfeit"):
                        continue
                    try:
                        verify_reported_win_adjudication_identity(
                            expected_win_adj=jwin_adj,
                            reported_win_adj=rj.get("win_adjudication"),
                            context=f"task {dr['task_idx']}",
                        )
                    except ValueError:
                        bad_win_tasks.append(int(dr["task_idx"]))
                        if len(bad_win_tasks) >= 5:
                            break
                if bad_win_tasks:
                    reason = (
                        f"win-adjudicated job contains completed task(s) without verified win_adjudication identity "
                        f"(tasks {bad_win_tasks}; possible Coordinator rollback)"
                    )
                    self.conn.execute(
                        "UPDATE jobs SET status='INVALID', fault_reason=?, finished_at=? WHERE job_id=?",
                        (reason, now, jid),
                    )
                    self.conn.execute(
                        "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                        "WHERE job_id=? AND state IN ('pending', 'leased')",
                        (jid,),
                    )
            # Backfill legacy pre-upgrade clock jobs missing `reference_nps` with
            # LEGACY_REFERENCE_NPS so upgrading the Coordinator/Workers never changes
            # an in-flight job's effective node budget mid-run.
            # First run defense-in-depth startup audit for nodestime budget consistency
            # (catches any contamination if DB was opened by a downgraded Coordinator).
            nt_audit_jobs = self.conn.execute(
                "SELECT job_id, status, config_json FROM jobs WHERE status != 'INVALID'"
            ).fetchall()
            for nrow in nt_audit_jobs:
                jid = nrow["job_id"]
                try:
                    ncfg = json.loads(nrow["config_json"])
                    if not isinstance(ncfg, dict):
                        continue
                    jnt = int(ncfg.get("nodestime") or 0)
                except Exception:
                    continue
                parent_jid = ncfg.get("parent_job_id")
                if isinstance(parent_jid, str) and parent_jid in cfg_by_jid:
                    pfu = cfg_by_jid[parent_jid].get("follow_up")
                    pfu_nt = int(pfu.get("nodestime") or 0) if isinstance(pfu, dict) else 0
                    if pfu_nt > 0 and (jnt != pfu_nt or ncfg.get("reference_nps") is not None):
                        reason = (
                            f"follow-up job nodestime={jnt} (reference_nps={ncfg.get('reference_nps')!r}) != "
                            f"parent {parent_jid} follow_up.nodestime={pfu_nt} (possible Coordinator rollback)"
                        )
                        self.conn.execute(
                            "UPDATE jobs SET status='INVALID', fault_reason=?, finished_at=? WHERE job_id=?",
                            (reason, now, jid),
                        )
                        self.conn.execute(
                            "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                            "WHERE job_id=? AND state IN ('pending', 'leased')",
                            (jid,),
                        )
                        continue
                if jnt > 0 and ncfg.get("reference_nps") is not None:
                    reason = (
                        f"nodestime={jnt} job carries conflicting wall-clock reference_nps="
                        f"{ncfg.get('reference_nps')!r} (possible Coordinator rollback)"
                    )
                    self.conn.execute(
                        "UPDATE jobs SET status='INVALID', fault_reason=?, finished_at=? WHERE job_id=?",
                        (reason, now, jid),
                    )
                    self.conn.execute(
                        "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                        "WHERE job_id=? AND state IN ('pending', 'leased')",
                        (jid,),
                    )
                    continue
                done_nt_rows = self.conn.execute(
                    "SELECT task_idx, result_json FROM tasks WHERE job_id=? AND state='done'",
                    (jid,),
                ).fetchall()
                bad_nt_tasks: list[int] = []
                for dr in done_nt_rows:
                    if dr["result_json"] is None:
                        if jnt > 0:
                            bad_nt_tasks.append(int(dr["task_idx"]))
                            if len(bad_nt_tasks) >= 5:
                                break
                        continue
                    try:
                        rj = json.loads(dr["result_json"])
                    except Exception:
                        if jnt > 0:
                            bad_nt_tasks.append(int(dr["task_idx"]))
                            if len(bad_nt_tasks) >= 5:
                                break
                        continue
                    if not isinstance(rj, dict):
                        if jnt > 0:
                            bad_nt_tasks.append(int(dr["task_idx"]))
                            if len(bad_nt_tasks) >= 5:
                                break
                        continue
                    if rj.get("fault") or rj.get("forfeit"):
                        continue
                    try:
                        verify_reported_nodestime_identity(
                            expected_nodestime=jnt,
                            res=rj,
                            context=f"task {dr['task_idx']}",
                        )
                    except ValueError:
                        bad_nt_tasks.append(int(dr["task_idx"]))
                        if len(bad_nt_tasks) >= 5:
                            break
                if bad_nt_tasks:
                    reason = (
                        f"job (nodestime={jnt}) contains completed task(s) with mismatched nodestime budget identity "
                        f"(tasks {bad_nt_tasks}; possible Coordinator rollback)"
                    )
                    self.conn.execute(
                        "UPDATE jobs SET status='INVALID', fault_reason=?, finished_at=? WHERE job_id=?",
                        (reason, now, jid),
                    )
                    self.conn.execute(
                        "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                        "WHERE job_id=? AND state IN ('pending', 'leased')",
                        (jid,),
                    )

            for brow in self.conn.execute("SELECT job_id, config_json FROM jobs").fetchall():
                try:
                    bcfg = json.loads(brow["config_json"])
                except Exception:
                    continue
                if (
                    isinstance(bcfg, dict)
                    and bcfg.get("mode") == "clock"
                    and not bcfg.get("no_tc_scaling", False)
                    and not int(bcfg.get("nodestime") or 0)
                    and bcfg.get("reference_nps") is None
                ):
                    bcfg["reference_nps"] = int(
                        LEGACY_REFERENCE_NPS["nnue" if bcfg.get("use_nnue", True) else "classical"]
                    )
                    legacy_epochs: dict[str, set[int]] = {}
                    for r in self.conn.execute(
                        "SELECT task_idx, lease_epoch FROM task_leases "
                        "WHERE job_id=? AND state IN ('open', 'expired') AND lease_epoch > 0",
                        (brow["job_id"],),
                    ).fetchall():
                        legacy_epochs.setdefault(str(int(r["task_idx"])), set()).add(int(r["lease_epoch"]))
                    for r in self.conn.execute(
                        "SELECT task_idx, lease_epoch FROM tasks "
                        "WHERE job_id=? AND state IN ('leased', 'pending') AND lease_epoch > 0",
                        (brow["job_id"],),
                    ).fetchall():
                        legacy_epochs.setdefault(str(int(r["task_idx"])), set()).add(int(r["lease_epoch"]))
                    if legacy_epochs:
                        bcfg["legacy_in_flight_leases"] = {
                            k: sorted(v) for k, v in legacy_epochs.items()
                        }
                    self.conn.execute(
                        "UPDATE jobs SET config_json=? WHERE job_id=?",
                        (json.dumps(bcfg), brow["job_id"]),
                    )
            # Backfill or refresh anomaly_summary once for pre-upgrade jobs whose cached
            # classification predates ANOMALY_SUMMARY_VERSION so /api/overview stays in
            # sync with get_job_detail() without re-scanning tasks on subsequent restarts.
            backfill_jobs = self.conn.execute(
                "SELECT job_id, kind, config_json, summary_json FROM jobs"
            ).fetchall()
            for brow in backfill_jobs:
                try:
                    bsum = json.loads(brow["summary_json"])
                    bcfg = json.loads(brow["config_json"])
                except Exception:
                    continue
                if not isinstance(bsum, dict) or (
                    "anomaly_summary" in bsum
                    and bsum.get("anomaly_summary_version") == ANOMALY_SUMMARY_VERSION
                ):
                    continue
                done_rows = self.conn.execute(
                    "SELECT task_idx, matchup_id, pair_idx, opening_id, opening_moves_json, result_json "
                    "FROM tasks WHERE job_id=? AND state='done'",
                    (brow["job_id"],),
                ).fetchall()
                if not done_rows:
                    if "anomaly_summary" in bsum:
                        bsum["anomaly_summary"] = {"high": 0, "warn": 0}
                        bsum["anomaly_summary_version"] = ANOMALY_SUMMARY_VERSION
                        self.conn.execute(
                            "UPDATE jobs SET summary_json=? WHERE job_id=?",
                            (json.dumps(bsum), brow["job_id"]),
                        )
                    continue
                banoms = analyze_cluster_job_anomalies(str(brow["kind"]), bcfg, bsum, done_rows)
                bsum["anomaly_summary"] = {"high": banoms["high_count"], "warn": banoms["warn_count"]}
                bsum["anomaly_summary_version"] = ANOMALY_SUMMARY_VERSION
                self.conn.execute(
                    "UPDATE jobs SET summary_json=? WHERE job_id=?",
                    (json.dumps(bsum), brow["job_id"]),
                )

    @contextmanager
    def _tx(self) -> Iterator[None]:
        pending: list[tuple[str, str, str, dict[str, Any]]] = []
        with self._lock:
            self.conn.execute("BEGIN IMMEDIATE")
            try:
                yield
                self.conn.execute("COMMIT")
                if self._pending_notifications:
                    pending = list(self._pending_notifications)
                    self._pending_notifications.clear()
            except Exception:
                self._pending_notifications.clear()
                if self.conn.in_transaction:
                    self.conn.execute("ROLLBACK")
                raise
        if pending and self.notifier is not None:
            for ev, title, msg, payload in pending:
                self.notifier.emit(ev, title, msg, payload)

    def close(self) -> None:
        with self._lock:
            self.conn.close()
        if self.notifier is not None:
            self.notifier.close()

    def _queue_notification_locked(
        self, event: str, title: str, message: str, payload: dict[str, Any] | None = None
    ) -> None:
        if self.notifier is not None:
            self._pending_notifications.append((event, title, message, payload or {}))

    def _flush_notifications(self) -> None:
        with self._lock:
            if not self._pending_notifications:
                return
            items = list(self._pending_notifications)
            self._pending_notifications.clear()
        if self.notifier is None:
            return
        for ev, title, msg, payload in items:
            self.notifier.emit(ev, title, msg, payload)

    def _get_meta_locked(self, key: str) -> str | None:
        row = self.conn.execute("SELECT value FROM cluster_meta WHERE key=?", (key,)).fetchone()
        return str(row["value"]) if row else None

    def _set_meta_locked(self, key: str, value: str | None) -> None:
        if value is None:
            self.conn.execute("DELETE FROM cluster_meta WHERE key=?", (key,))
        else:
            self.conn.execute(
                "INSERT INTO cluster_meta (key, value) VALUES (?, ?) "
                "ON CONFLICT(key) DO UPDATE SET value=excluded.value",
                (key, value),
            )

    def _effective_draining_policy(self, cfg: dict[str, Any]) -> str:
        raw = cfg.get("draining_policy")
        if raw is not None and str(raw).strip() != "":
            try:
                return normalize_draining_policy(raw, default=self.draining_policy)
            except ValueError:
                return self.draining_policy
        return self.draining_policy

    def _tick_job_active_time_locked(
        self,
        job_id: str,
        now: float,
        *,
        force_stop: bool = False,
        stop_at: float | None = None,
    ) -> float:
        """Advance accumulated active compute seconds only while the job holds active non-expired leases."""
        row = self.conn.execute(
            "SELECT status, active_seconds, last_active_at FROM jobs WHERE job_id=?",
            (job_id,),
        ).fetchone()
        if not row:
            return 0.0
        cur_active = max(0.0, float(row["active_seconds"] or 0.0))
        last_at = float(row["last_active_at"]) if row["last_active_at"] is not None else None
        st = str(row["status"])
        has_active_lease = False
        if not force_stop and st in ("running", "draining"):
            cnt_row = self.conn.execute(
                "SELECT COUNT(*) AS c FROM tasks WHERE job_id=? AND state='leased' "
                "AND (lease_expires_at IS NULL OR lease_expires_at >= ?)",
                (job_id, now),
            ).fetchone()
            has_active_lease = int(cnt_row["c"]) > 0

        if has_active_lease:
            if last_at is not None and now > last_at:
                cur_active += now - last_at
            self.conn.execute(
                "UPDATE jobs SET active_seconds=?, last_active_at=? WHERE job_id=?",
                (cur_active, now, job_id),
            )
        else:
            if last_at is not None:
                end_ts = min(now, float(stop_at)) if stop_at is not None else now
                if end_ts > last_at:
                    cur_active += end_ts - last_at
                self.conn.execute(
                    "UPDATE jobs SET active_seconds=?, last_active_at=NULL WHERE job_id=?",
                    (cur_active, job_id),
                )
        return cur_active

    # -- Contributor Keys --

    def create_contributor_key(self, contributor: str, trust_level: str = "trusted") -> dict[str, Any]:
        clean_contrib = str(contributor or "").strip()
        if not clean_contrib or len(clean_contrib) > 64:
            raise ValueError("contributor name must be 1..64 non-whitespace characters")
        tl = normalize_trust_level(trust_level, default="trusted")
        now = utc_now()
        key_id = f"key-{time.strftime('%m%d-%H%M%S', time.gmtime(now))}-{secrets.token_hex(3)}"
        raw_token = f"mk_{secrets.token_urlsafe(24)}"
        key_hash = hashlib.sha256(raw_token.encode("utf-8")).hexdigest()
        with self._tx():
            self.conn.execute(
                """
                INSERT INTO contributor_keys (key_id, key_hash, contributor, trust_level, enabled, created_at)
                VALUES (?, ?, ?, ?, 1, ?)
                """,
                (key_id, key_hash, clean_contrib, tl, now),
            )
        return {
            "key_id": key_id,
            "token": raw_token,
            "contributor": clean_contrib,
            "trust_level": tl,
            "enabled": True,
            "created_at": utc_iso(now),
        }

    def list_contributor_keys(self) -> list[dict[str, Any]]:
        with self._tx():
            rows = self.conn.execute(
                "SELECT key_id, contributor, trust_level, enabled, created_at, revoked_at, last_used_at "
                "FROM contributor_keys ORDER BY created_at DESC"
            ).fetchall()
        out: list[dict[str, Any]] = []
        for r in rows:
            out.append(
                {
                    "key_id": str(r["key_id"]),
                    "contributor": str(r["contributor"]),
                    "trust_level": str(r["trust_level"]),
                    "enabled": bool(r["enabled"]),
                    "created_at": utc_iso(r["created_at"]),
                    "revoked_at": utc_iso(r["revoked_at"]) if r["revoked_at"] is not None else None,
                    "last_used_at": utc_iso(r["last_used_at"]) if r["last_used_at"] is not None else None,
                }
            )
        return out

    def revoke_contributor_key(self, key_id: str) -> dict[str, Any]:
        kid = str(key_id or "").strip()
        if not kid:
            raise ValueError("key_id is required")
        now = utc_now()
        with self._tx():
            row = self.conn.execute(
                "SELECT key_id, contributor, trust_level, enabled FROM contributor_keys WHERE key_id=?",
                (kid,),
            ).fetchone()
            if not row:
                raise KeyNotFoundError(f"contributor key not found: {kid}")
            self.conn.execute(
                "UPDATE contributor_keys SET enabled=0, revoked_at=COALESCE(revoked_at, ?) WHERE key_id=?",
                (now, kid),
            )
            return {
                "key_id": kid,
                "contributor": str(row["contributor"]),
                "trust_level": str(row["trust_level"]),
                "enabled": False,
                "revoked_at": utc_iso(now),
            }

    def authenticate_contributor_key(self, raw_token: str) -> dict[str, Any] | None:
        if not raw_token:
            return None
        key_hash = hashlib.sha256(raw_token.encode("utf-8")).hexdigest()
        now = utc_now()
        with self._tx():
            row = self.conn.execute(
                "SELECT key_id, contributor, trust_level, enabled FROM contributor_keys WHERE key_hash=?",
                (key_hash,),
            ).fetchone()
            if not row or not int(row["enabled"]):
                return None
            self.conn.execute(
                "UPDATE contributor_keys SET last_used_at=? WHERE key_id=?",
                (now, row["key_id"]),
            )
            return {
                "key_id": str(row["key_id"]),
                "contributor": str(row["contributor"]),
                "trust_level": normalize_trust_level(row["trust_level"], default="trusted"),
            }

    def _update_fleet_idle_locked(self, now: float) -> dict[str, Any]:
        active_cnt = int(
            self.conn.execute(
                "SELECT COUNT(*) AS c FROM jobs WHERE status IN ('running', 'queued', 'draining')"
            ).fetchone()["c"]
        )
        running_cnt = int(
            self.conn.execute(
                "SELECT COUNT(*) AS c FROM jobs WHERE status IN ('running', 'draining')"
            ).fetchone()["c"]
        )
        paused_cnt = int(
            self.conn.execute(
                "SELECT COUNT(*) AS c FROM jobs WHERE status = 'paused'"
            ).fetchone()["c"]
        )
        paused_in_flight = int(
            self.conn.execute(
                "SELECT COUNT(*) AS c FROM tasks t JOIN jobs j ON j.job_id = t.job_id "
                "WHERE j.status = 'paused' AND t.state = 'leased' "
                "  AND (t.lease_expires_at IS NULL OR t.lease_expires_at >= ?)",
                (now,),
            ).fetchone()["c"]
        )
        total_jobs = int(self.conn.execute("SELECT COUNT(*) AS c FROM jobs").fetchone()["c"])
        online_rows = self.conn.execute(
            "SELECT slots, busy_slots FROM workers WHERE last_seen >= ?", (now - DEFAULT_WORKER_STALE_S,)
        ).fetchall()
        online_w = len(online_rows)
        total_slots = sum(int(r["slots"]) for r in online_rows)
        busy_slots = sum(int(r["busy_slots"]) for r in online_rows)
        util_pct = round(100.0 * busy_slots / max(1, total_slots), 1) if total_slots > 0 else 0.0
        waiting_cpu_jobs = 0
        if active_cnt > 0 and online_w == 0:
            leased_active = int(
                self.conn.execute(
                    "SELECT COUNT(DISTINCT j.job_id) AS c FROM jobs j "
                    "JOIN tasks t ON t.job_id = j.job_id "
                    "WHERE j.status IN ('running', 'queued', 'draining') "
                    "  AND t.state='leased' AND (t.lease_expires_at IS NULL OR t.lease_expires_at >= ?)",
                    (now,),
                ).fetchone()["c"]
            )
            waiting_cpu_jobs = max(0, active_cnt - leased_active)

        if active_cnt > 0 or paused_in_flight > 0:
            self._set_meta_locked("fleet_idle_since", None)
            self._set_meta_locked("fleet_idle_notified", None)
            state = "BUSY" if (running_cnt > 0 or paused_in_flight > 0) else "QUEUED"
            return {
                "state": state,
                "idle_since": None,
                "idle_seconds": 0.0,
                "online_workers": online_w,
                "total_slots": total_slots,
                "busy_slots": busy_slots,
                "utilization_pct": util_pct,
                "paused_jobs": paused_cnt,
                "waiting_cpu_jobs": waiting_cpu_jobs,
                "waiting_for_cpu": bool(waiting_cpu_jobs > 0 and online_w == 0),
            }

        idle_since_raw = self._get_meta_locked("fleet_idle_since")
        if idle_since_raw is None:
            idle_since = now
            if total_jobs > 0:
                self._set_meta_locked("fleet_idle_since", f"{now:.3f}")
        else:
            try:
                idle_since = float(idle_since_raw)
            except ValueError:
                idle_since = now
                self._set_meta_locked("fleet_idle_since", f"{now:.3f}")

        idle_s = max(0.0, now - idle_since) if total_jobs > 0 else 0.0
        if total_jobs > 0 and online_w > 0:
            notified_raw = self._get_meta_locked("fleet_idle_notified")
            if notified_raw != f"{idle_since:.3f}":
                self._set_meta_locked("fleet_idle_notified", f"{idle_since:.3f}")
                self._queue_notification_locked(
                    "FLEET_ALL_IDLE",
                    "全部队列任务已完成 — 算力节点已空闲",
                    f"当前队列已清空（0 运行/排队任务），仍有 {online_w} 台在线节点（共 {total_slots} 槽位）处于空闲状态。",
                    {
                        "online_workers": online_w,
                        "total_slots": total_slots,
                        "idle_since": utc_iso(idle_since),
                    },
                )
        return {
            "state": "ALL_IDLE",
            "idle_since": utc_iso(idle_since) if total_jobs > 0 else None,
            "idle_seconds": round(idle_s, 1),
            "online_workers": online_w,
            "total_slots": total_slots,
            "busy_slots": busy_slots,
            "utilization_pct": util_pct,
            "paused_jobs": paused_cnt,
            "waiting_cpu_jobs": 0,
            "waiting_for_cpu": False,
        }

    # -- Workers --

    def upsert_worker_heartbeat(
        self,
        payload: dict[str, Any],
        *,
        auth_contributor: str | None = None,
        auth_trust_level: str | None = None,
    ) -> dict[str, Any]:
        now = utc_now()
        wid = str(payload["worker_id"]).strip()
        if not wid:
            raise ValueError("worker_id is required")
        name = str(payload.get("name") or wid)
        contributor = (auth_contributor or str(payload.get("contributor") or "").strip() or name)[:64]
        trust_level = normalize_trust_level(auth_trust_level, default="trusted")
        plat = str(payload.get("platform") or "unknown")
        arch = str(payload.get("arch") or "unknown")
        isa = str(payload.get("isa") or "")
        cpu_count = max(1, int(payload.get("cpu_count", 1)))
        max_threads = max(1, int(payload.get("max_threads", cpu_count)))
        slots = max(1, int(payload.get("slots", 1)))
        busy_slots = max(0, int(payload.get("busy_slots", 0)))
        current_job_id = payload.get("current_job_id")
        last_nps = max(0, int(payload.get("last_nps", 0)))
        lease_ttl = max(30.0, float(payload.get("lease_ttl_s", DEFAULT_LEASE_TTL_S)))
        active_tasks = payload.get("active_tasks") or []  # [job_id, task_idx, lease_epoch]
        raw_caps = payload.get("capabilities")
        caps_json = (
            json.dumps(sorted({str(c) for c in raw_caps if c}))
            if isinstance(raw_caps, list)
            else None
        )
        raw_shas = payload.get("nnue_sha256s")
        shas_json: str | None = None
        if isinstance(raw_shas, list):
            shas_json = json.dumps(sorted({str(s).strip().lower() for s in raw_shas if s}))
        elif payload.get("nnue_sha256"):
            shas_json = json.dumps([str(payload["nnue_sha256"]).strip().lower()])
        elif payload.get("has_nnue") is False:
            shas_json = json.dumps([])
        raw_lbd = payload.get("local_bin_digests")
        lbd_json: str | None = None
        if isinstance(raw_lbd, dict):
            lbd_json = json.dumps({str(k): str(v).strip().lower() for k, v in raw_lbd.items() if k and v})
        status = "busy" if busy_slots > 0 else "online"

        with self._tx():
            if auth_contributor:
                existing_w = self.conn.execute(
                    "SELECT contributor FROM workers WHERE worker_id=?", (wid,)
                ).fetchone()
                if existing_w is not None:
                    prev_c = str(existing_w["contributor"] or "").strip()
                    if prev_c and prev_c != auth_contributor:
                        raise PermissionError(
                            f"worker_id {wid!r} is bound to contributor {prev_c!r}, not {auth_contributor!r}"
                        )
            persisted_job_id: str | None = None
            cur_job_status: str | None = None
            if current_job_id is not None and str(current_job_id) != "":
                cur_jid_str = str(current_job_id)
                cur_row = self.conn.execute("SELECT status FROM jobs WHERE job_id=?", (cur_jid_str,)).fetchone()
                if cur_row is not None:
                    persisted_job_id = cur_jid_str
                    cur_job_status = str(cur_row["status"])
            self.conn.execute(
                """
                INSERT INTO workers (worker_id, name, platform, arch, isa, cpu_count, max_threads,
                                     slots, busy_slots, current_job_id, last_nps, pairs_done, last_seen, status,
                                     contributor, compute_seconds, trust_level, fault_count, consec_faults,
                                     capabilities_json, nnue_sha256s_json, local_bin_digests_json)
                VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 0, ?, ?, ?, 0.0, ?, 0, 0, ?, ?, ?)
                ON CONFLICT(worker_id) DO UPDATE SET
                    name=excluded.name,
                    platform=excluded.platform,
                    arch=excluded.arch,
                    isa=CASE WHEN excluded.isa != '' THEN excluded.isa ELSE workers.isa END,
                    cpu_count=excluded.cpu_count,
                    max_threads=excluded.max_threads,
                    slots=excluded.slots,
                    busy_slots=excluded.busy_slots,
                    current_job_id=excluded.current_job_id,
                    last_nps=CASE WHEN excluded.last_nps > 0 THEN excluded.last_nps ELSE workers.last_nps END,
                    last_seen=excluded.last_seen,
                    status=excluded.status,
                    contributor=CASE WHEN excluded.contributor != '' THEN excluded.contributor ELSE workers.contributor END,
                    trust_level=excluded.trust_level,
                    capabilities_json=COALESCE(excluded.capabilities_json, workers.capabilities_json),
                    nnue_sha256s_json=COALESCE(excluded.nnue_sha256s_json, workers.nnue_sha256s_json),
                    local_bin_digests_json=COALESCE(excluded.local_bin_digests_json, workers.local_bin_digests_json)
                """,
                (wid, name, plat, arch, isa, cpu_count, max_threads, slots, busy_slots,
                 persisted_job_id, last_nps, now, status, contributor, trust_level, caps_json, shas_json, lbd_json),
            )
            cancel_jobs: set[str] = set()
            pause_jobs: set[str] = set()
            checked_jobs: dict[str, tuple[str, float]] = {}
            renewed_jobs: set[str] = set()
            for item in active_tasks:
                if not isinstance(item, (list, tuple)) or len(item) not in (2, 3):
                    continue
                jid, tidx = str(item[0]), int(item[1])
                epoch = int(item[2]) if len(item) == 3 else None
                if jid not in checked_jobs:
                    row = self.conn.execute("SELECT status, config_json FROM jobs WHERE job_id=?", (jid,)).fetchone()
                    if row:
                        try:
                            jcfg = json.loads(row["config_json"])
                            jttl = max(30.0, float(jcfg.get("lease_ttl_s", DEFAULT_LEASE_TTL_S)))
                        except Exception:
                            jttl = DEFAULT_LEASE_TTL_S
                        checked_jobs[jid] = (row["status"], jttl)
                    else:
                        checked_jobs[jid] = ("CANCELLED", DEFAULT_LEASE_TTL_S)
                st, job_ttl = checked_jobs[jid]
                if st in ("running", "draining", "paused"):
                    # Keep renewing active leases during running, draining, AND paused (so in-flight pairs finish cleanly!).
                    if epoch is not None:
                        self.conn.execute(
                            "UPDATE tasks SET lease_expires_at=? "
                            "WHERE job_id=? AND task_idx=? AND state='leased' AND lease_worker=? AND lease_epoch=?",
                            (now + job_ttl, jid, tidx, wid, epoch),
                        )
                    else:
                        self.conn.execute(
                            "UPDATE tasks SET lease_expires_at=? "
                            "WHERE job_id=? AND task_idx=? AND state='leased' AND lease_worker=?",
                            (now + job_ttl, jid, tidx, wid),
                        )
                    if st == "paused":
                        pause_jobs.add(jid)
                    else:
                        renewed_jobs.add(jid)
                else:
                    cancel_jobs.add(jid)
            if current_job_id and str(current_job_id) not in checked_jobs:
                if cur_job_status == "paused":
                    pause_jobs.add(str(current_job_id))
                elif cur_job_status not in ("running", "draining"):
                    cancel_jobs.add(str(current_job_id))
            for rjid in renewed_jobs:
                self._tick_job_active_time_locked(rjid, now)
        return {
            "ok": True,
            "server_time": now,
            "cancel_jobs": sorted(cancel_jobs),
            "pause_jobs": sorted(pause_jobs),
            "weight_artifacts_count": len(self.list_weight_artifacts()),
        }

    def delete_worker(self, worker_id: str) -> dict[str, Any]:
        wid = str(worker_id or "").strip()
        if not wid:
            raise ValueError("worker_id is required")
        now = utc_now()
        with self._tx():
            self._reclaim_expired_locked(now)
            row = self.conn.execute(
                "SELECT worker_id, name, last_seen FROM workers WHERE worker_id=?", (wid,)
            ).fetchone()
            if not row:
                raise WorkerNotFoundError(f"worker not found: {wid}")
            age = max(0.0, now - float(row["last_seen"]))
            if age <= DEFAULT_WORKER_STALE_S:
                raise WorkerActiveError(
                    f"worker {wid!r} is still online (last seen {age:.0f}s ago); "
                    "stop it and wait until heartbeat times out before deleting"
                )
            leased = int(
                self.conn.execute(
                    "SELECT COUNT(*) AS c FROM tasks WHERE state='leased' AND lease_worker=?",
                    (wid,),
                ).fetchone()["c"]
            )
            if leased > 0:
                raise WorkerActiveError(
                    f"worker {wid!r} still holds {leased} active leased task(s); "
                    "wait for lease expiration before deleting"
                )
            self.conn.execute("DELETE FROM workers WHERE worker_id=?", (wid,))
            return {"deleted": True, "worker_id": wid, "name": row["name"]}

    def prune_offline_workers(self) -> dict[str, Any]:
        now = utc_now()
        with self._tx():
            self._reclaim_expired_locked(now)
            leased_by_w = {
                str(r["lease_worker"]): int(r["c"])
                for r in self.conn.execute(
                    "SELECT lease_worker, COUNT(*) AS c FROM tasks "
                    "WHERE state='leased' AND lease_worker IS NOT NULL GROUP BY lease_worker"
                ).fetchall()
            }
            rows = self.conn.execute("SELECT worker_id, last_seen FROM workers").fetchall()
            deleted_ids: list[str] = []
            skipped_leased = 0
            for r in rows:
                wid = str(r["worker_id"])
                age = max(0.0, now - float(r["last_seen"]))
                if age <= DEFAULT_WORKER_STALE_S:
                    continue
                if leased_by_w.get(wid, 0) > 0:
                    skipped_leased += 1
                    continue
                deleted_ids.append(wid)
            if deleted_ids:
                self.conn.executemany("DELETE FROM workers WHERE worker_id=?", [(wid,) for wid in deleted_ids])
            return {
                "deleted": len(deleted_ids),
                "worker_ids": sorted(deleted_ids),
                "skipped_leased": skipped_leased,
            }

    # -- Job Creation & Pipelines --

    def _normalize_follow_up_spec(
        self, raw: Any, *, parent_kind: str, rule: str, use_nnue: bool = True
    ) -> dict[str, Any] | None:
        if raw is None:
            return None
        if not isinstance(raw, dict):
            raise ValueError("follow_up must be a JSON object")
        f_kind = str(raw.get("kind") or "sprt").strip().lower()
        if f_kind != "sprt":
            raise ValueError(f"unsupported follow_up kind {f_kind!r}; expected 'sprt'")
        preset = str(raw.get("preset") or ("ltc" if parent_kind == "sprt" else "stc")).strip().lower()
        if preset not in mt.PRESETS:
            raise ValueError(f"unsupported follow_up preset {preset!r}; expected one of {sorted(mt.PRESETS)}")
        preset_cfg = mt.PRESETS[preset]
        elo0 = _require_finite_float(preset_cfg["elo0"] if raw.get("elo0") is None else raw["elo0"], "follow_up.elo0")
        elo1 = _require_finite_float(preset_cfg["elo1"] if raw.get("elo1") is None else raw["elo1"], "follow_up.elo1")
        if elo0 >= elo1:
            raise ValueError(f"follow_up SPRT requires elo0 < elo1, got elo0={elo0}, elo1={elo1}")
        max_pairs = (
            _require_positive_int(raw["max_pairs"], "follow_up.max_pairs")
            if raw.get("max_pairs") is not None
            else None
        )
        min_pairs = (
            _require_positive_int(raw["min_pairs"], "follow_up.min_pairs")
            if raw.get("min_pairs") is not None
            else None
        )
        mode = str(raw.get("mode") or "clock").strip().lower()
        if mode not in ("clock", "movetime", "nodes"):
            raise ValueError(f"unsupported follow_up mode {mode!r}")
        tc = str(raw["tc"]) if raw.get("tc") else None
        if mode == "clock" and tc is not None:
            mt.parse_tc(tc)
        fu_nodestime = mt.parse_nodestime(raw.get("nodestime"), use_nnue=use_nnue, context="follow_up.nodestime")
        if fu_nodestime > 0 and mode != "clock":
            raise ValueError(f"follow_up.nodestime={fu_nodestime} requires follow_up mode='clock' (got {mode!r})")
        if fu_nodestime > 0 and not getattr(self, "_has_nodestime_trigger", False):
            raise RuntimeError("SQLite JSON1 support is required to create nodestime follow_up jobs")
        openings_spec = str(raw.get("openings") or ("ltc" if preset in ("ltc", "vltc", "simplify") else "stc"))
        # Fail fast if target opening book does not exist or fails rule/format validation on coordinator.
        fu_openings_path = resolve_openings_file(openings_spec, rule=rule)
        mt.load_match_openings(fu_openings_path, None, rule=rule)
        priority_delta = int(raw.get("priority_delta", 1))
        nested_raw = raw.get("follow_up")
        nested = (
            self._normalize_follow_up_spec(nested_raw, parent_kind="sprt", rule=rule, use_nnue=use_nnue)
            if nested_raw is not None
            else None
        )
        out: dict[str, Any] = {
            "kind": "sprt",
            "preset": preset,
            "mode": mode,
            "tc": tc,
            **({"nodestime": fu_nodestime} if fu_nodestime > 0 else {}),
            "elo0": elo0,
            "elo1": elo1,
            "max_pairs": max_pairs,
            "min_pairs": min_pairs,
            "openings": openings_spec,
            "priority_delta": priority_delta,
            "name": str(raw["name"]).strip() if raw.get("name") else None,
            "nodes": _require_positive_int(raw["nodes"], "follow_up.nodes") if raw.get("nodes") is not None else None,
            "movetime": (
                _require_positive_int(raw["movetime"], "follow_up.movetime")
                if raw.get("movetime") is not None
                else None
            ),
        }
        if nested is not None:
            out["follow_up"] = nested
        return out

    def _prepare_sprt_job(self, spec: dict[str, Any]) -> tuple[str, str, int, int, dict[str, Any], dict[str, Any], list[dict[str, Any]], dict[str, Any]]:
        preset = str(spec.get("preset") or "stc")
        if preset not in mt.PRESETS:
            raise ValueError(f"unsupported preset {preset!r}; expected one of {sorted(mt.PRESETS)}")
        preset_cfg = mt.PRESETS[preset]
        mode = str(spec.get("mode") or "clock")
        if mode not in ("clock", "movetime", "nodes"):
            raise ValueError(f"unsupported mode {mode!r}; expected 'clock', 'movetime', or 'nodes'")
        tc = str(spec.get("tc") or preset_cfg["tc"])
        if mode == "clock":
            mt.parse_tc(tc)
        elo0 = _require_finite_float(preset_cfg["elo0"] if spec.get("elo0") is None else spec["elo0"], "elo0")
        elo1 = _require_finite_float(preset_cfg["elo1"] if spec.get("elo1") is None else spec["elo1"], "elo1")
        if elo0 >= elo1:
            raise ValueError(f"SPRT requires elo0 < elo1, got elo0={elo0}, elo1={elo1}")
        alpha = _require_finite_float(preset_cfg["alpha"] if spec.get("alpha") is None else spec["alpha"], "alpha")
        beta = _require_finite_float(preset_cfg["beta"] if spec.get("beta") is None else spec["beta"], "beta")
        if not (0.0 < alpha < 1.0) or not (0.0 < beta < 1.0) or (alpha + beta >= 1.0):
            raise ValueError(f"SPRT requires 0 < alpha, beta < 1 and alpha + beta < 1, got alpha={alpha}, beta={beta}")
        max_pairs = _require_positive_int(
            preset_cfg["max_pairs"] if spec.get("max_pairs") is None else spec["max_pairs"], "max_pairs"
        )
        min_pairs = _require_positive_int(20 if spec.get("min_pairs") is None else spec["min_pairs"], "min_pairs")
        threads = _require_positive_int(1 if spec.get("threads") is None else spec["threads"], "threads")
        hash_mb = _require_positive_int(32 if spec.get("hash_mb") is None else spec["hash_mb"], "hash_mb")
        seed = int(spec.get("seed", 42))
        batch_size = _require_positive_int(2 if spec.get("batch_size") is None else spec["batch_size"], "batch_size")
        nodes = _require_positive_int(preset_cfg["nodes"] if spec.get("nodes") is None else spec["nodes"], "nodes")
        movetime = _require_positive_int(
            preset_cfg["movetime"] if spec.get("movetime") is None else spec["movetime"], "movetime"
        )
        watchdog_s = _require_finite_float(60.0 if spec.get("watchdog_s") is None else spec["watchdog_s"], "watchdog_s")
        if watchdog_s <= 0.0:
            raise ValueError(f"watchdog_s must be > 0, got {watchdog_s}")
        lease_ttl_s = _require_finite_float(
            DEFAULT_LEASE_TTL_S if spec.get("lease_ttl_s") is None else spec["lease_ttl_s"], "lease_ttl_s"
        )
        if lease_ttl_s < 30.0:
            raise ValueError(f"lease_ttl_s must be >= 30.0, got {lease_ttl_s}")
        rule = mt.normalize_rule(spec.get("rule"), context="SPRT rule")
        if rule != "freestyle" and not getattr(self, "_has_non_freestyle_trigger", False):
            raise RuntimeError("SQLite JSON1 support is required to create non-freestyle jobs")
        use_nnue = not bool(spec.get("no_nnue", False))
        nodestime = mt.parse_nodestime(spec.get("nodestime"), use_nnue=use_nnue, context="SPRT nodestime")
        if nodestime > 0 and mode != "clock":
            raise ValueError(f"SPRT nodestime={nodestime} requires mode='clock' (got mode={mode!r})")
        if nodestime > 0 and not getattr(self, "_has_nodestime_trigger", False):
            raise RuntimeError("SQLite JSON1 support is required to create nodestime jobs")
        reject_unresolved_cand_nnue_paths(spec, "SPRT")
        nnue_sha256, nnue_black_sha256, nnue_white_sha256 = normalize_job_nnue_pins(
            use_nnue,
            spec.get("nnue_sha256"),
            spec.get("nnue_black_sha256"),
            spec.get("nnue_white_sha256"),
        )
        cand_nnue_sha256, cand_nnue_black_sha256, cand_nnue_white_sha256 = normalize_job_cand_nnue_pins(
            use_nnue,
            base_sha256=nnue_sha256,
            base_black_sha256=nnue_black_sha256,
            base_white_sha256=nnue_white_sha256,
            cand_nnue_sha256_raw=spec.get("cand_nnue_sha256"),
            cand_nnue_black_sha256_raw=spec.get("cand_nnue_black_sha256"),
            cand_nnue_white_sha256_raw=spec.get("cand_nnue_white_sha256"),
        )
        if (cand_nnue_sha256 or cand_nnue_black_sha256 or cand_nnue_white_sha256) and not getattr(
            self, "_has_cand_nnue_trigger", False
        ):
            raise RuntimeError("SQLite JSON1 support is required to create per-side candidate NNUE jobs")

        base_opts = sanitize_and_validate_threads(
            spec.get("base_opts"), threads, "SPRT base_opts", expected_hash_mb=hash_mb
        )
        cand_opts = sanitize_and_validate_threads(
            spec.get("cand_opts"), threads, "SPRT cand_opts", expected_hash_mb=hash_mb
        )
        reject_nnue_file_in_opts(base_opts, "SPRT base_opts")
        reject_nnue_file_in_opts(cand_opts, "SPRT cand_opts")
        mt.reject_nodestime_in_opts(base_opts, "SPRT base_opts")
        mt.reject_nodestime_in_opts(cand_opts, "SPRT cand_opts")

        base_ref = str(spec["base_ref"]).strip()
        cand_ref = str(spec["cand_ref"]).strip()
        base_kind, base_commit, base_allowed_sha = normalize_engine_spec(
            ref=base_ref,
            commit=spec.get("base_commit"),
            kind=spec.get("base_kind"),
            allowed_sha256=spec.get("base_allowed_sha256"),
            context="SPRT base",
            repo_dir=self.repo_dir,
        )
        cand_kind, cand_commit, cand_allowed_sha = normalize_engine_spec(
            ref=cand_ref,
            commit=spec.get("cand_commit"),
            kind=spec.get("cand_kind"),
            allowed_sha256=spec.get("cand_allowed_sha256"),
            context="SPRT cand",
            repo_dir=self.repo_dir,
        )

        draw_adj = None if spec.get("no_draw_adjudication") else mt.normalize_draw_adjudication(spec.get("draw_adjudication"))
        win_adj = None if spec.get("no_win_adjudication") else mt.normalize_win_adjudication(spec.get("win_adjudication"))
        if win_adj is not None and not getattr(self, "_has_win_adjudication_trigger", False):
            raise RuntimeError("SQLite JSON1 support is required to create win-adjudicated jobs")
        openings_spec = str(spec.get("openings") or ("ltc" if preset in ("ltc", "vltc", "simplify") else "stc"))
        openings_path = resolve_openings_file(openings_spec, rule=rule)
        scheduled, openings_sha256 = load_and_schedule_openings(
            openings_path,
            max_pairs,
            seed,
            mode,
            draw_adj,
            rule=rule,
            deterministic_cap=(mode == "clock" and nodestime > 0 and threads == 1),
        )
        max_pairs = len(scheduled)
        follow_up = self._normalize_follow_up_spec(spec.get("follow_up"), parent_kind="sprt", rule=rule, use_nnue=use_nnue)

        job_id = str(spec.get("job_id") or make_job_id("sprt"))
        name = str(spec.get("name") or f"{cand_ref} vs {base_ref} ({preset.upper()})")
        priority = int(spec.get("priority", 0))
        cfg: dict[str, Any] = {
            "preset": preset,
            "rule": rule,
            "base_kind": base_kind,
            "base_ref": base_ref,
            "base_commit": base_commit,
            "base_allowed_sha256": base_allowed_sha,
            "cand_kind": cand_kind,
            "cand_ref": cand_ref,
            "cand_commit": cand_commit,
            "cand_allowed_sha256": cand_allowed_sha,
            "base_opts": base_opts,
            "cand_opts": cand_opts,
            "mode": mode,
            "tc": tc if mode == "clock" else None,
            **({"nodestime": nodestime} if nodestime > 0 else {}),
            "nodes": nodes,
            "movetime": movetime,
            "no_tc_scaling": bool(spec.get("no_tc_scaling", False)),
            **(
                {"reference_nps": int(mt.REFERENCE_NPS["nnue" if use_nnue else "classical"])}
                if mode == "clock" and nodestime == 0 and not bool(spec.get("no_tc_scaling", False))
                else {}
            ),
            "threads": threads,
            "hash_mb": hash_mb,
            "use_nnue": use_nnue,
            "nnue_sha256": nnue_sha256,
            **(
                {"nnue_black_sha256": nnue_black_sha256, "nnue_white_sha256": nnue_white_sha256}
                if nnue_black_sha256 is not None and nnue_white_sha256 is not None
                else {}
            ),
            **({"cand_nnue_sha256": cand_nnue_sha256} if cand_nnue_sha256 is not None else {}),
            **(
                {
                    "cand_nnue_black_sha256": cand_nnue_black_sha256,
                    "cand_nnue_white_sha256": cand_nnue_white_sha256,
                }
                if cand_nnue_black_sha256 is not None and cand_nnue_white_sha256 is not None
                else {}
            ),
            "elo0": elo0,
            "elo1": elo1,
            "alpha": alpha,
            "beta": beta,
            "min_pairs": min_pairs,
            "max_pairs": max_pairs,
            "seed": seed,
            "batch_size": batch_size,
            "watchdog_s": watchdog_s,
            "lease_ttl_s": lease_ttl_s,
            "openings_name": openings_path.name,
            "openings_sha256": openings_sha256,
            "draw_adjudication": draw_adj,
            "win_adjudication": win_adj,
            **(
                {"draining_policy": normalize_draining_policy(spec.get("draining_policy"))}
                if spec.get("draining_policy") not in (None, "")
                else {}
            ),
            **({"follow_up": follow_up} if follow_up is not None else {}),
            **({"parent_job_id": str(spec["parent_job_id"])} if spec.get("parent_job_id") else {}),
        }
        empty_sprt = dataclasses.asdict(mt.compute_pentanomial_sprt([0, 0, 0, 0, 0], 0, 0, 0, elo0, elo1, alpha, beta))
        summary = {
            "sprt": empty_sprt,
            "prefix_pairs": 0,
            "prefix_frozen": False,
            "scored_pentanomial": [0, 0, 0, 0, 0],
            "scored_wins": 0,
            "scored_draws": 0,
            "scored_losses": 0,
        }
        meta_resp = {
            "job_id": job_id,
            "name": name,
            "kind": "sprt",
            "preset": preset,
            "rule": rule,
            "tc": cfg["tc"],
            "elo0": elo0,
            "elo1": elo1,
            "max_pairs": max_pairs,
            "reference_nps": cfg.get("reference_nps"),
            "total_tasks": max_pairs,
            "base_kind": base_kind,
            "base_commit": base_commit,
            "cand_kind": cand_kind,
            "cand_commit": cand_commit,
            **({"cand_nnue_sha256": cand_nnue_sha256} if cand_nnue_sha256 is not None else {}),
            **(
                {
                    "cand_nnue_black_sha256": cand_nnue_black_sha256,
                    "cand_nnue_white_sha256": cand_nnue_white_sha256,
                }
                if cand_nnue_black_sha256 is not None and cand_nnue_white_sha256 is not None
                else {}
            ),
            "draining_policy": self._effective_draining_policy(cfg),
        }
        return job_id, name, priority, threads, cfg, summary, scheduled, meta_resp

    def _ensure_job_id_not_deleted_locked(self, job_id: str) -> None:
        if self.conn.execute("SELECT 1 FROM deleted_jobs WHERE job_id=?", (job_id,)).fetchone():
            raise sqlite3.IntegrityError(f"job_id {job_id!r} was previously deleted and cannot be reused")

    def _insert_sprt_job_locked(
        self,
        job_id: str,
        name: str,
        priority: int,
        threads: int,
        cfg: dict[str, Any],
        summary: dict[str, Any],
        scheduled: list[dict[str, Any]],
        now: float,
    ) -> None:
        self._ensure_job_id_not_deleted_locked(job_id)
        self.conn.execute(
            """
            INSERT INTO jobs (job_id, name, kind, status, priority, required_threads,
                              created_at, config_json, summary_json)
            VALUES (?, ?, 'sprt', 'queued', ?, ?, ?, ?, ?)
            """,
            (job_id, name, priority, threads, now, json.dumps(cfg), json.dumps(summary)),
        )
        self.conn.executemany(
            """
            INSERT INTO tasks (job_id, task_idx, matchup_id, pair_idx, opening_id, opening_moves_json, state)
            VALUES (?, ?, 0, ?, ?, ?, 'pending')
            """,
            [(job_id, idx, idx, op["id"], json.dumps(op["moves"])) for idx, op in enumerate(scheduled)],
        )
        self._set_meta_locked("fleet_idle_since", None)
        self._set_meta_locked("fleet_idle_notified", None)

    def create_sprt_job(self, spec: dict[str, Any]) -> dict[str, Any]:
        job_id, name, priority, threads, cfg, summary, scheduled, meta_resp = self._prepare_sprt_job(spec)
        now = utc_now()
        with self._tx():
            self._insert_sprt_job_locked(job_id, name, priority, threads, cfg, summary, scheduled, now)
        return meta_resp

    def create_spsa_job(self, spec: dict[str, Any]) -> dict[str, Any]:
        rule = mt.normalize_rule(spec.get("rule"), context="SPSA rule")
        if rule != "freestyle" and not getattr(self, "_has_non_freestyle_trigger", False):
            raise RuntimeError("SQLite JSON1 support is required to create non-freestyle jobs")
        mode = str(spec.get("mode") or "movetime").strip().lower()
        if mode not in ("clock", "movetime", "nodes"):
            raise ValueError(f"unsupported SPSA mode {mode!r}; expected 'clock', 'movetime', or 'nodes'")
        tc = str(spec.get("tc") or "10+0.1")
        if mode == "clock":
            mt.parse_tc(tc)
        nodes = _require_positive_int(20_000 if spec.get("nodes") is None else spec["nodes"], "nodes")
        movetime = _require_positive_int(150 if spec.get("movetime") is None else spec["movetime"], "movetime")
        threads = _require_positive_int(1 if spec.get("threads") is None else spec["threads"], "threads")
        if threads != 1:
            raise ValueError(f"SPSA requires threads=1, got {threads}")
        hash_mb = _require_positive_int(16 if spec.get("hash_mb") is None else spec["hash_mb"], "hash_mb")
        seed = int(spec.get("seed", 42))
        pairs_per_batch = _require_positive_int(
            2 if spec.get("pairs_per_batch") is None else spec["pairs_per_batch"], "pairs_per_batch"
        )
        if pairs_per_batch > 64:
            raise ValueError(f"SPSA pairs_per_batch must be <= 64, got {pairs_per_batch}")
        total_pairs_raw = spec.get("total_pairs")
        if total_pairs_raw is not None:
            total_pairs = _require_positive_int(total_pairs_raw, "total_pairs")
            total_batches = max(1, math.ceil(total_pairs / pairs_per_batch))
        else:
            total_batches = _require_positive_int(
                2000 if spec.get("total_batches") is None else spec["total_batches"], "total_batches"
            )
            total_pairs = total_batches * pairs_per_batch

        schedule, c_mult, r_end, lr = normalize_spsa_schedule(spec, context="SPSA")
        if (schedule == "fishtest" or c_mult != 1.0) and not getattr(self, "_has_spsa_fishtest_trigger", False):
            raise RuntimeError("SQLite JSON1 support is required to create fishtest/c_mult SPSA jobs")
        alpha_exp = _require_finite_float(0.602 if spec.get("alpha_exp") is None else spec["alpha_exp"], "alpha_exp")
        gamma_exp = _require_finite_float(0.101 if spec.get("gamma_exp") is None else spec["gamma_exp"], "gamma_exp")
        if alpha_exp <= 0.0 or gamma_exp <= 0.0:
            raise ValueError("SPSA alpha_exp and gamma_exp must be > 0")
        a_const = _require_finite_float(
            max(10.0, 0.1 * total_batches) if spec.get("A") is None else spec["A"], "A"
        )
        if a_const < 0.0:
            raise ValueError(f"SPSA A must be >= 0, got {a_const}")
        tail_frac = _require_finite_float(0.25 if spec.get("tail_frac") is None else spec["tail_frac"], "tail_frac")
        if not (0.0 < tail_frac <= 1.0):
            raise ValueError(f"SPSA tail_frac must be in (0, 1], got {tail_frac}")

        watchdog_s = _require_finite_float(60.0 if spec.get("watchdog_s") is None else spec["watchdog_s"], "watchdog_s")
        if watchdog_s <= 0.0:
            raise ValueError(f"watchdog_s must be > 0, got {watchdog_s}")
        lease_ttl_s = _require_finite_float(
            DEFAULT_LEASE_TTL_S if spec.get("lease_ttl_s") is None else spec["lease_ttl_s"], "lease_ttl_s"
        )
        if lease_ttl_s < 30.0:
            raise ValueError(f"lease_ttl_s must be >= 30.0, got {lease_ttl_s}")
        batch_size = _require_positive_int(1 if spec.get("batch_size") is None else spec["batch_size"], "batch_size")

        use_nnue = not bool(spec.get("no_nnue", False))
        nodestime = mt.parse_nodestime(spec.get("nodestime"), use_nnue=use_nnue, context="SPSA nodestime")
        if nodestime > 0 and mode != "clock":
            raise ValueError(f"SPSA nodestime={nodestime} requires mode='clock' (got mode={mode!r})")
        if nodestime > 0 and not getattr(self, "_has_nodestime_trigger", False):
            raise RuntimeError("SQLite JSON1 support is required to create nodestime jobs")
        reject_unresolved_cand_nnue_paths(spec, "SPSA")
        if any(spec.get(k) is not None for k in ("cand_nnue_sha256", "cand_nnue_black_sha256", "cand_nnue_white_sha256")):
            raise ValueError("SPSA jobs do not support cand_nnue_* (both +/- perturbations share one NNUE weight)")
        nnue_sha256, nnue_black_sha256, nnue_white_sha256 = normalize_job_nnue_pins(
            use_nnue,
            spec.get("nnue_sha256"),
            spec.get("nnue_black_sha256"),
            spec.get("nnue_white_sha256"),
        )
        base_opts = sanitize_and_validate_threads(
            spec.get("base_opts"), threads, "SPSA base_opts", expected_hash_mb=hash_mb
        )
        reject_nnue_file_in_opts(base_opts, "SPSA base_opts")
        mt.reject_nodestime_in_opts(base_opts, "SPSA base_opts")

        engine_ref = str(spec.get("engine_ref") or spec.get("base_ref") or "").strip()
        if not engine_ref:
            raise ValueError("SPSA requires engine_ref")
        engine_kind, engine_commit, engine_allowed_sha = normalize_engine_spec(
            ref=engine_ref,
            commit=spec.get("engine_commit") or spec.get("base_commit"),
            kind=spec.get("engine_kind") or spec.get("base_kind"),
            allowed_sha256=spec.get("engine_allowed_sha256") or spec.get("base_allowed_sha256"),
            context="SPSA engine",
            repo_dir=self.repo_dir,
        )

        params = normalize_spsa_params(spec.get("params"))
        # Prevent conflicting fixed base_opts overriding a tuned SPSA parameter.
        base_ci = {k.lower(): k for k in base_opts}
        for p in params:
            if p["name"].lower() in base_ci:
                raise ValueError(
                    f"SPSA parameter {p['name']!r} cannot also be pinned in base_opts ({base_ci[p['name'].lower()]!r})"
                )

        draw_adj = None if spec.get("no_draw_adjudication") else mt.normalize_draw_adjudication(spec.get("draw_adjudication"))
        win_adj = None if spec.get("no_win_adjudication") else mt.normalize_win_adjudication(spec.get("win_adjudication"))
        if win_adj is not None and not getattr(self, "_has_win_adjudication_trigger", False):
            raise RuntimeError("SQLite JSON1 support is required to create win-adjudicated jobs")
        openings_spec = str(spec.get("openings") or "stc")
        openings_path = resolve_openings_file(openings_spec, rule=rule)
        raw_openings = mt.load_match_openings(openings_path, draw_adj, rule=rule)
        validate_spsa_openings_not_held_out(openings_spec, openings_path, rule, raw_openings=raw_openings)
        # Always allow wrap-around for large SPSA pair budgets on STC book.
        scheduled, openings_sha256 = load_and_schedule_openings(
            openings_path, total_pairs, seed, "clock" if mode == "clock" else "movetime", draw_adj, rule=rule
        )
        if len(scheduled) < total_pairs:
            scheduled = (scheduled * ((total_pairs // max(1, len(scheduled))) + 1))[:total_pairs]

        follow_up = self._normalize_follow_up_spec(spec.get("follow_up"), parent_kind="spsa", rule=rule, use_nnue=use_nnue)
        job_id = str(spec.get("job_id") or make_job_id("spsa"))
        name = str(spec.get("name") or f"SPSA {rule} {len(params)}p ({engine_ref})")
        priority = int(spec.get("priority", 0))
        tail_count = max(1, min(total_batches, int(round(total_batches * tail_frac))))
        tail_start_update = total_batches - tail_count + 1

        cfg: dict[str, Any] = {
            "rule": rule,
            "engine_kind": engine_kind,
            "engine_ref": engine_ref,
            "engine_commit": engine_commit,
            "engine_allowed_sha256": engine_allowed_sha,
            "base_opts": base_opts,
            "params": params,
            "mode": mode,
            "tc": tc if mode == "clock" else None,
            **({"nodestime": nodestime} if nodestime > 0 else {}),
            "nodes": nodes,
            "movetime": movetime,
            "no_tc_scaling": bool(spec.get("no_tc_scaling", False)),
            **(
                {"reference_nps": int(mt.REFERENCE_NPS["nnue" if use_nnue else "classical"])}
                if (mode == "clock" and nodestime == 0 and not bool(spec.get("no_tc_scaling", False)))
                else {}
            ),
            "threads": threads,
            "hash_mb": hash_mb,
            "use_nnue": use_nnue,
            "nnue_sha256": nnue_sha256,
            **(
                {"nnue_black_sha256": nnue_black_sha256, "nnue_white_sha256": nnue_white_sha256}
                if nnue_black_sha256 is not None and nnue_white_sha256 is not None
                else {}
            ),
            "pairs_per_batch": pairs_per_batch,
            "total_batches": total_batches,
            "total_pairs": total_pairs,
            "schedule": schedule,
            "c_mult": c_mult,
            **({"r_end": r_end} if r_end is not None else {}),
            **({"lr": lr} if lr is not None else {}),
            "alpha_exp": alpha_exp,
            "gamma_exp": gamma_exp,
            "A": a_const,
            "tail_frac": tail_frac,
            "tail_start_update": tail_start_update,
            "seed": seed,
            "batch_size": batch_size,
            "watchdog_s": watchdog_s,
            "lease_ttl_s": lease_ttl_s,
            "openings_name": openings_path.name,
            "openings_sha256": openings_sha256,
            "draw_adjudication": draw_adj,
            "win_adjudication": win_adj,
            **(
                {"draining_policy": normalize_draining_policy(spec.get("draining_policy"))}
                if spec.get("draining_policy") not in (None, "")
                else {}
            ),
            **({"follow_up": follow_up} if follow_up is not None else {}),
        }
        theta_init = {p["name"]: float(p["initial"]) for p in params}
        theta_int = {p["name"]: int(round(float(p["initial"]))) for p in params}
        summary: dict[str, Any] = {
            "updates_done": 0,
            "total_batches": total_batches,
            "pairs_done": 0,
            "total_pairs": total_pairs,
            "total_wins": 0,
            "total_draws": 0,
            "total_losses": 0,
            "theta": theta_init,
            "theta_int": theta_int,
            "avg_tail_sum": {p["name"]: 0.0 for p in params},
            "avg_tail_sq_sum": {p["name"]: 0.0 for p in params},
            "avg_tail_count": 0,
            "avg_tail_int": dict(theta_int),
            "std_tail": {p["name"]: 0.0 for p in params},
            "sig_sum": {p["name"]: 0.0 for p in params},
            "sig_sq_sum": {p["name"]: 0.0 for p in params},
            "noise_var_sum": {p["name"]: 0.0 for p in params},
            "param_stats": {},
            "cpp_snippet": build_spsa_cpp_snippet(rule, params, theta_int),
        }

        task_rows: list[tuple[str, int, int, str, str]] = []
        for bidx in range(total_batches):
            b_start = bidx * pairs_per_batch
            b_end = min(total_pairs, b_start + pairs_per_batch)
            b_ops = scheduled[b_start:b_end]
            b_json = json.dumps([{"id": op["id"], "moves": op["moves"]} for op in b_ops])
            task_rows.append((job_id, bidx, b_start, f"spsa-b{bidx:05d}", b_json))

        now = utc_now()
        with self._tx():
            self._ensure_job_id_not_deleted_locked(job_id)
            self.conn.execute(
                """
                INSERT INTO jobs (job_id, name, kind, status, priority, required_threads,
                                  created_at, config_json, summary_json)
                VALUES (?, ?, 'spsa', 'queued', ?, ?, ?, ?, ?)
                """,
                (job_id, name, priority, threads, now, json.dumps(cfg), json.dumps(summary)),
            )
            self.conn.executemany(
                """
                INSERT INTO tasks (job_id, task_idx, matchup_id, pair_idx, opening_id, opening_moves_json, state)
                VALUES (?, ?, 0, ?, ?, ?, 'pending')
                """,
                task_rows,
            )
            self._set_meta_locked("fleet_idle_since", None)
            self._set_meta_locked("fleet_idle_notified", None)
        return {
            "job_id": job_id,
            "name": name,
            "kind": "spsa",
            "rule": rule,
            "params": len(params),
            "total_batches": total_batches,
            "total_pairs": total_pairs,
            "engine_kind": engine_kind,
            "engine_commit": engine_commit,
            "draining_policy": self._effective_draining_policy(cfg),
        }

    def _build_spsa_task_payload(
        self, cfg: dict[str, Any], summary: dict[str, Any], task_idx: int, lease_epoch: int
    ) -> dict[str, Any]:
        params = cfg["params"]
        theta = summary["theta"]
        k = int(summary.get("updates_done", 0)) + 1
        total_batches = max(1, int(cfg.get("total_batches", 1)))
        schedule = str(cfg.get("schedule") or "legacy").strip().lower()
        c_mult = float(cfg.get("c_mult", 1.0))
        gamma_exp = float(cfg.get("gamma_exp", 0.101))
        if schedule == "fishtest":
            k_eff = min(max(1, k), total_batches)
            ck_scale = (float(total_batches) / float(k_eff)) ** gamma_exp
        else:
            ck_scale = 1.0 / (float(k) ** gamma_exp)
        rng = random.Random(f"{cfg.get('seed', 42)}:{task_idx}:{lease_epoch}")
        delta: dict[str, float] = {}
        plus_opts: dict[str, int] = {}
        minus_opts: dict[str, int] = {}
        for p in params:
            name = p["name"]
            d = rng.choice((-1.0, 1.0))
            delta[name] = d
            lo = float(p["min"])
            hi = float(p["max"])
            raw_c = float(p["step"]) * c_mult * ck_scale
            if schedule == "fishtest":
                max_c = max(1.0, 0.45 * (hi - lo))
                c_i = min(max_c, max(1.0, raw_c))
            else:
                c_i = max(1.0, raw_c)
            cur = float(theta[name])
            v_plus = int(round(min(max(cur + c_i * d, lo), hi)))
            v_minus = int(round(min(max(cur - c_i * d, lo), hi)))
            if v_plus == v_minus:
                step_dir = 1 if d > 0 else -1
                v_plus = int(min(max(round(cur) + step_dir, lo), hi))
                v_minus = int(min(max(round(cur) - step_dir, lo), hi))
            plus_opts[name] = v_plus
            minus_opts[name] = v_minus
        return {
            "schedule": schedule,
            "c_mult": c_mult,
            "k_claim": k,
            "ck_scale": round(ck_scale, 6),
            "delta": delta,
            "plus_opts": plus_opts,
            "minus_opts": minus_opts,
        }

    def _maybe_trigger_followup_locked(
        self, job_id: str, kind: str, final_status: str, cfg: dict[str, Any], summary: dict[str, Any], now: float
    ) -> str | None:
        """Atomically spawn a follow-up SPRT job on successful completion (strictly idempotent)."""
        if summary.get("spawned_job_id"):
            return str(summary["spawned_job_id"])
        fu = cfg.get("follow_up")
        if not isinstance(fu, dict):
            return None
        if kind == "sprt" and final_status != "H1_ACCEPTED":
            return None
        if kind == "spsa" and final_status != "COMPLETED":
            return None

        jrow = self.conn.execute("SELECT name, priority FROM jobs WHERE job_id=?", (job_id,)).fetchone()
        parent_name = str(jrow["name"]) if jrow else job_id
        parent_prio = int(jrow["priority"]) if jrow else 0
        child_prio = parent_prio + int(fu.get("priority_delta", 1))
        preset = str(fu.get("preset") or ("ltc" if kind == "sprt" else "stc"))
        child_name = fu.get("name") or f"{parent_name} -> {preset.upper()}"

        if kind == "sprt":
            child_spec: dict[str, Any] = {
                "name": child_name,
                "preset": preset,
                "rule": cfg["rule"],
                "base_kind": cfg.get("base_kind"),
                "base_ref": cfg["base_ref"],
                "base_commit": cfg.get("base_commit"),
                "base_allowed_sha256": cfg.get("base_allowed_sha256"),
                "cand_kind": cfg.get("cand_kind"),
                "cand_ref": cfg["cand_ref"],
                "cand_commit": cfg.get("cand_commit"),
                "cand_allowed_sha256": cfg.get("cand_allowed_sha256"),
                "base_opts": dict(cfg.get("base_opts") or {}),
                "cand_opts": dict(cfg.get("cand_opts") or {}),
                "mode": fu.get("mode") or cfg.get("mode") or "clock",
                "tc": fu.get("tc"),
                **({"nodestime": int(fu["nodestime"])} if int(fu.get("nodestime") or 0) > 0 else {}),
                "nodes": fu.get("nodes"),
                "movetime": fu.get("movetime"),
                "no_tc_scaling": cfg.get("no_tc_scaling", False),
                "threads": cfg.get("threads", 1),
                "hash_mb": cfg.get("hash_mb", 32),
                "no_nnue": not bool(cfg.get("use_nnue", True)),
                "nnue_sha256": cfg.get("nnue_sha256"),
                "nnue_black_sha256": cfg.get("nnue_black_sha256"),
                "nnue_white_sha256": cfg.get("nnue_white_sha256"),
                **({"cand_nnue_sha256": cfg.get("cand_nnue_sha256")} if cfg.get("cand_nnue_sha256") else {}),
                **(
                    {
                        "cand_nnue_black_sha256": cfg.get("cand_nnue_black_sha256"),
                        "cand_nnue_white_sha256": cfg.get("cand_nnue_white_sha256"),
                    }
                    if cfg.get("cand_nnue_black_sha256") and cfg.get("cand_nnue_white_sha256")
                    else {}
                ),
                "elo0": fu.get("elo0"),
                "elo1": fu.get("elo1"),
                "min_pairs": fu.get("min_pairs"),
                "max_pairs": fu.get("max_pairs"),
                "openings": fu.get("openings"),
                "seed": int(cfg.get("seed", 42)) + 1,
                "batch_size": cfg.get("batch_size", 2),
                "priority": child_prio,
                "lease_ttl_s": cfg.get("lease_ttl_s", DEFAULT_LEASE_TTL_S),
                "no_draw_adjudication": cfg.get("draw_adjudication") is None,
                "draw_adjudication": cfg.get("draw_adjudication"),
                "no_win_adjudication": cfg.get("win_adjudication") is None,
                "win_adjudication": cfg.get("win_adjudication"),
                **({"draining_policy": cfg["draining_policy"]} if cfg.get("draining_policy") else {}),
                "follow_up": fu.get("follow_up"),
                "parent_job_id": job_id,
            }
        else:
            # SPSA -> SPRT: promote converged Polyak-Ruppert tail average into cand_opts!
            avg_int = dict(summary.get("avg_tail_int") or summary.get("theta_int") or {})
            base_opts = dict(cfg.get("base_opts") or {})
            cand_opts = dict(base_opts)
            cand_opts.update(avg_int)
            child_spec = {
                "name": child_name,
                "preset": preset,
                "rule": cfg["rule"],
                "base_kind": cfg.get("engine_kind"),
                "base_ref": cfg["engine_ref"],
                "base_commit": cfg.get("engine_commit"),
                "base_allowed_sha256": cfg.get("engine_allowed_sha256"),
                "cand_kind": cfg.get("engine_kind"),
                "cand_ref": cfg["engine_ref"],
                "cand_commit": cfg.get("engine_commit"),
                "cand_allowed_sha256": cfg.get("engine_allowed_sha256"),
                "base_opts": base_opts,
                "cand_opts": cand_opts,
                "mode": fu.get("mode") or "clock",
                "tc": fu.get("tc"),
                **({"nodestime": int(fu["nodestime"])} if int(fu.get("nodestime") or 0) > 0 else {}),
                "nodes": fu.get("nodes"),
                "movetime": fu.get("movetime"),
                "no_tc_scaling": cfg.get("no_tc_scaling", False),
                "threads": cfg.get("threads", 1),
                "hash_mb": max(32, int(cfg.get("hash_mb", 32))),
                "no_nnue": not bool(cfg.get("use_nnue", True)),
                "nnue_sha256": cfg.get("nnue_sha256"),
                "nnue_black_sha256": cfg.get("nnue_black_sha256"),
                "nnue_white_sha256": cfg.get("nnue_white_sha256"),
                "elo0": fu.get("elo0"),
                "elo1": fu.get("elo1"),
                "min_pairs": fu.get("min_pairs"),
                "max_pairs": fu.get("max_pairs"),
                "openings": fu.get("openings"),
                "seed": int(cfg.get("seed", 42)) + 1,
                "batch_size": 2,
                "priority": child_prio,
                "lease_ttl_s": cfg.get("lease_ttl_s", DEFAULT_LEASE_TTL_S),
                "no_draw_adjudication": cfg.get("draw_adjudication") is None,
                "draw_adjudication": cfg.get("draw_adjudication"),
                "no_win_adjudication": cfg.get("win_adjudication") is None,
                "win_adjudication": cfg.get("win_adjudication"),
                **({"draining_policy": cfg["draining_policy"]} if cfg.get("draining_policy") else {}),
                "follow_up": fu.get("follow_up"),
                "parent_job_id": job_id,
            }

        self.conn.execute("SAVEPOINT followup_spawn")
        try:
            c_jid, c_name, c_prio, c_threads, c_cfg, c_sum, c_sched, _ = self._prepare_sprt_job(child_spec)
            self._insert_sprt_job_locked(c_jid, c_name, c_prio, c_threads, c_cfg, c_sum, c_sched, now)
            self.conn.execute("RELEASE SAVEPOINT followup_spawn")
        except Exception as exc:
            self.conn.execute("ROLLBACK TO SAVEPOINT followup_spawn")
            self.conn.execute("RELEASE SAVEPOINT followup_spawn")
            err_msg = f"{type(exc).__name__}: {exc}"
            summary["follow_up_error"] = err_msg
            self.conn.execute("UPDATE jobs SET summary_json=? WHERE job_id=?", (json.dumps(summary), job_id))
            self._queue_notification_locked(
                "FOLLOW_UP_FAILED",
                f"自动晋级失败: {parent_name} ({job_id})",
                f"父任务已正常完成，但创建下游 {preset.upper()} 任务失败: {err_msg}",
                {"parent_job_id": job_id, "preset": preset, "error": err_msg},
            )
            return None
        summary.pop("follow_up_error", None)
        summary["spawned_job_id"] = c_jid
        self.conn.execute("UPDATE jobs SET summary_json=? WHERE job_id=?", (json.dumps(summary), job_id))
        return c_jid

    def create_tournament_job(self, spec: dict[str, Any]) -> dict[str, Any]:
        raw_participants = spec.get("participants")
        if not isinstance(raw_participants, list) or len(raw_participants) < 2:
            raise ValueError("tournament requires a list of at least 2 participants")
        fmt = str(spec.get("format") or "round-robin").lower()
        if fmt not in ("round-robin", "gauntlet"):
            raise ValueError(f"unsupported tournament format: {fmt!r}")

        rule = mt.normalize_rule(spec.get("rule"), context="tournament rule")
        if rule != "freestyle" and not getattr(self, "_has_non_freestyle_trigger", False):
            raise RuntimeError("SQLite JSON1 support is required to create non-freestyle jobs")
        use_nnue = not bool(spec.get("no_nnue", False))
        reject_unresolved_cand_nnue_paths(spec, "tournament")
        if any(spec.get(k) is not None for k in ("cand_nnue_sha256", "cand_nnue_black_sha256", "cand_nnue_white_sha256")):
            raise ValueError("tournament jobs do not support cand_nnue_* (use SPRT for per-side NNUE comparison)")
        nnue_sha256, nnue_black_sha256, nnue_white_sha256 = normalize_job_nnue_pins(
            use_nnue,
            spec.get("nnue_sha256"),
            spec.get("nnue_black_sha256"),
            spec.get("nnue_white_sha256"),
        )

        participants: list[dict[str, Any]] = []
        seen_labels: set[str] = set()
        for idx, p in enumerate(raw_participants):
            if not isinstance(p, dict):
                raise ValueError(f"participant[{idx}] must be a JSON object")
            label = str(p["label"]).strip()
            if not label:
                raise ValueError(f"participant[{idx}]: label must be non-empty")
            if label in seen_labels:
                raise ValueError(f"duplicate participant label: {label!r}")
            seen_labels.add(label)
            ref = str(p["ref"]).strip()
            threads = _require_positive_int(1 if p.get("threads") is None else p["threads"], f"participant[{idx}] threads")
            clean_opts = sanitize_and_validate_threads(p.get("opts"), threads, f"participant[{idx}] {label!r}")
            reject_nnue_file_in_opts(clean_opts, f"participant[{idx}] {label!r}")
            mt.reject_nodestime_in_opts(clean_opts, f"participant[{idx}] {label!r}")
            p_kind, p_commit, p_allowed_sha = normalize_engine_spec(
                ref=ref,
                commit=p.get("commit"),
                kind=p.get("kind"),
                allowed_sha256=p.get("allowed_sha256"),
                context=f"participant[{idx}] {label!r}",
                repo_dir=self.repo_dir,
            )
            participants.append(
                {
                    "label": label,
                    "kind": p_kind,
                    "ref": ref,
                    "commit": p_commit,
                    "allowed_sha256": p_allowed_sha,
                    "threads": threads,
                    "opts": clean_opts,
                }
            )

        mode = str(spec.get("mode") or "clock")
        if mode not in ("clock", "movetime", "nodes"):
            raise ValueError(f"unsupported mode {mode!r}; expected 'clock', 'movetime', or 'nodes'")
        tc = str(spec.get("tc") or "10+0.1")
        if mode == "clock":
            mt.parse_tc(tc)
        nodestime = mt.parse_nodestime(spec.get("nodestime"), use_nnue=use_nnue, context="tournament nodestime")
        if nodestime > 0 and mode != "clock":
            raise ValueError(f"tournament nodestime={nodestime} requires mode='clock' (got mode={mode!r})")
        if nodestime > 0 and not getattr(self, "_has_nodestime_trigger", False):
            raise RuntimeError("SQLite JSON1 support is required to create nodestime jobs")
        pairs_per_matchup = _require_positive_int(
            50 if spec.get("pairs_per_matchup") is None else spec["pairs_per_matchup"], "pairs_per_matchup"
        )
        hash_mb = _require_positive_int(32 if spec.get("hash_mb") is None else spec["hash_mb"], "hash_mb")
        seed = int(spec.get("seed", 42))
        batch_size = _require_positive_int(2 if spec.get("batch_size") is None else spec["batch_size"], "batch_size")
        nodes = _require_positive_int(10000 if spec.get("nodes") is None else spec["nodes"], "nodes")
        movetime = _require_positive_int(250 if spec.get("movetime") is None else spec["movetime"], "movetime")
        watchdog_s = _require_finite_float(60.0 if spec.get("watchdog_s") is None else spec["watchdog_s"], "watchdog_s")
        if watchdog_s <= 0.0:
            raise ValueError(f"watchdog_s must be > 0, got {watchdog_s}")
        lease_ttl_s = _require_finite_float(
            DEFAULT_LEASE_TTL_S if spec.get("lease_ttl_s") is None else spec["lease_ttl_s"], "lease_ttl_s"
        )
        if lease_ttl_s < 30.0:
            raise ValueError(f"lease_ttl_s must be >= 30.0, got {lease_ttl_s}")
        draw_adj = None if spec.get("no_draw_adjudication") else mt.normalize_draw_adjudication(spec.get("draw_adjudication"))
        win_adj = None if spec.get("no_win_adjudication") else mt.normalize_win_adjudication(spec.get("win_adjudication"))
        if win_adj is not None and not getattr(self, "_has_win_adjudication_trigger", False):
            raise RuntimeError("SQLite JSON1 support is required to create win-adjudicated jobs")
        openings_spec = str(spec.get("openings") or "stc")
        openings_path = resolve_openings_file(openings_spec, rule=rule)
        all_single_thread = all(int(p["threads"]) == 1 for p in participants)
        scheduled, openings_sha256 = load_and_schedule_openings(
            openings_path,
            pairs_per_matchup,
            seed,
            mode,
            draw_adj,
            rule=rule,
            deterministic_cap=(mode == "clock" and nodestime > 0 and all_single_thread),
        )
        pairs_per_matchup = len(scheduled)

        matchups: list[dict[str, Any]] = []
        if fmt == "gauntlet":
            for j in range(1, len(participants)):
                matchups.append({"matchup_id": len(matchups), "p1": 0, "p2": j})
        else:
            for i in range(len(participants)):
                for j in range(i + 1, len(participants)):
                    matchups.append({"matchup_id": len(matchups), "p1": i, "p2": j})

        req_threads = max(int(p["threads"]) for p in participants)
        job_id = str(spec.get("job_id") or make_job_id("tour"))
        name = str(spec.get("name") or f"Tournament ({len(participants)} engines, {fmt})")
        cfg = {
            "format": fmt,
            "rule": rule,
            "participants": participants,
            "matchups": matchups,
            "pairs_per_matchup": pairs_per_matchup,
            "mode": mode,
            "tc": tc if mode == "clock" else None,
            **({"nodestime": nodestime} if nodestime > 0 else {}),
            "nodes": nodes,
            "movetime": movetime,
            "no_tc_scaling": bool(spec.get("no_tc_scaling", False)),
            **(
                {"reference_nps": int(mt.REFERENCE_NPS["nnue" if use_nnue else "classical"])}
                if mode == "clock" and nodestime == 0 and not bool(spec.get("no_tc_scaling", False))
                else {}
            ),
            "hash_mb": hash_mb,
            "use_nnue": use_nnue,
            "nnue_sha256": nnue_sha256,
            **(
                {"nnue_black_sha256": nnue_black_sha256, "nnue_white_sha256": nnue_white_sha256}
                if nnue_black_sha256 is not None and nnue_white_sha256 is not None
                else {}
            ),
            "seed": seed,
            "batch_size": batch_size,
            "watchdog_s": watchdog_s,
            "lease_ttl_s": lease_ttl_s,
            "openings_name": openings_path.name,
            "openings_sha256": openings_sha256,
            "draw_adjudication": draw_adj,
            "win_adjudication": win_adj,
            **(
                {"draining_policy": normalize_draining_policy(spec.get("draining_policy"))}
                if spec.get("draining_policy") not in (None, "")
                else {}
            ),
        }

        task_rows = []
        tidx = 0
        for p_idx in range(pairs_per_matchup):
            op = scheduled[p_idx]
            op_moves = json.dumps(op["moves"])
            for m in matchups:
                task_rows.append((job_id, tidx, m["matchup_id"], p_idx, op["id"], op_moves))
                tidx += 1

        empty_matchups = [
            {
                "matchup_id": m["matchup_id"],
                "p1": m["p1"],
                "p2": m["p2"],
                "p1_label": participants[m["p1"]]["label"],
                "p2_label": participants[m["p2"]]["label"],
                "pairs": 0,
                "games": 0,
                "p1_wins": 0,
                "draws": 0,
                "p2_wins": 0,
                "score": 0.5,
                "elo": 0.0,
                "elo_err95": 0.0,
                "pentanomial": [0, 0, 0, 0, 0],
            }
            for m in matchups
        ]
        summary = {"rankings": compute_bradley_terry(participants, empty_matchups), "matchups": empty_matchups}
        now = utc_now()

        with self._tx():
            self._ensure_job_id_not_deleted_locked(job_id)
            self.conn.execute(
                """
                INSERT INTO jobs (job_id, name, kind, status, priority, required_threads,
                                  created_at, config_json, summary_json)
                VALUES (?, ?, 'tournament', 'queued', ?, ?, ?, ?, ?)
                """,
                (job_id, name, int(spec.get("priority", 0)), req_threads, now, json.dumps(cfg), json.dumps(summary)),
            )
            self.conn.executemany(
                """
                INSERT INTO tasks (job_id, task_idx, matchup_id, pair_idx, opening_id, opening_moves_json, state)
                VALUES (?, ?, ?, ?, ?, ?, 'pending')
                """,
                task_rows,
            )
            self._set_meta_locked("fleet_idle_since", None)
            self._set_meta_locked("fleet_idle_notified", None)
        return {
            "job_id": job_id,
            "name": name,
            "kind": "tournament",
            "rule": rule,
            "total_tasks": len(task_rows),
            "draining_policy": self._effective_draining_policy(cfg),
        }

    # -- Lease Reclamation & Draining Finalization --

    def _count_unreconciled_leases_locked(self, job_id: str) -> tuple[int, int]:
        """Return (active_leased_tasks, unreconciled_task_leases) for `job_id`."""
        leased = self.conn.execute(
            "SELECT COUNT(*) AS c FROM tasks WHERE job_id=? AND state='leased'", (job_id,)
        ).fetchone()["c"]
        unreconciled = self.conn.execute(
            "SELECT COUNT(*) AS c FROM task_leases WHERE job_id=? AND state IN ('open', 'expired')",
            (job_id,),
        ).fetchone()["c"]
        return int(leased), int(unreconciled)

    def _finalize_draining_if_ready_locked(self, job_id: str, now: float) -> str:
        row = self.conn.execute(
            "SELECT name, kind, status, pending_decision, config_json, summary_json FROM jobs WHERE job_id=?",
            (job_id,),
        ).fetchone()
        if not row or row["status"] != "draining":
            return row["status"] if row else "CANCELLED"
        leased, unreconciled = self._count_unreconciled_leases_locked(job_id)
        if leased == 0 and unreconciled == 0:
            self._tick_job_active_time_locked(job_id, now, force_stop=True)
            final_st = row["pending_decision"] or "INCONCLUSIVE"
            self.conn.execute(
                "UPDATE jobs SET status=?, finished_at=? WHERE job_id=?",
                (final_st, now, job_id),
            )
            cfg = json.loads(row["config_json"])
            sm = json.loads(row["summary_json"])
            spawned = self._maybe_trigger_followup_locked(job_id, str(row["kind"]), final_st, cfg, sm, now)
            self._queue_job_terminal_notification_locked(job_id, str(row["name"]), str(row["kind"]), final_st, sm, spawned)
            self._update_fleet_idle_locked(now)
            return final_st
        return "draining"

    def _queue_job_terminal_notification_locked(
        self,
        job_id: str,
        name: str,
        kind: str,
        final_status: str,
        summary: dict[str, Any],
        spawned_job_id: str | None = None,
    ) -> None:
        if kind == "sprt":
            sp = summary.get("sprt") or {}
            detail = (
                f"Elo={sp.get('elo', 0.0):+.2f}±{sp.get('elo_err95', 0.0):.2f} "
                f"LLR={sp.get('llr', 0.0):+.3f} pairs={sp.get('pairs', 0)}"
            )
        elif kind == "spsa":
            detail = (
                f"updates={summary.get('updates_done', 0)}/{summary.get('total_batches', 0)} "
                f"pairs={summary.get('pairs_done', 0)}/{summary.get('total_pairs', 0)}"
            )
        else:
            detail = f"kind={kind}"
        if spawned_job_id:
            detail += f" | 已自动触发后续任务: {spawned_job_id}"
        self._queue_notification_locked(
            "JOB_FINISHED",
            f"任务结束 [{final_status}] {name} ({job_id})",
            detail,
            {
                "job_id": job_id,
                "name": name,
                "kind": kind,
                "status": final_status,
                "spawned_job_id": spawned_job_id,
            },
        )

    def _reclaim_expired_locked(self, now: float) -> None:
        # 1. Expired leases on running or paused jobs go back to 'pending' for re-dispatch, AND
        #    their historical `task_leases` entries transition from 'open' -> 'expired'
        #    so strict draining can NEVER finalize while an expired old lease remains unreconciled!
        #    Also reclaim leases belonging to dead/preempted workers whose heartbeat
        #    has been silent for > heartbeat_reclaim_s.
        if self.heartbeat_reclaim_s > 0.0:
            dead_cutoff = now - self.heartbeat_reclaim_s
            running_expired = self.conn.execute(
                """
                SELECT t.job_id, t.task_idx, t.lease_epoch, t.lease_expires_at, w.last_seen
                FROM tasks t
                JOIN jobs j ON j.job_id = t.job_id
                LEFT JOIN workers w ON w.worker_id = t.lease_worker
                WHERE t.state='leased' AND j.status IN ('running', 'paused')
                  AND (
                    t.lease_expires_at < ?
                    OR (w.worker_id IS NOT NULL AND w.last_seen < ?)
                  )
                """,
                (now, dead_cutoff),
            ).fetchall()
        else:
            dead_cutoff = 0.0
            running_expired = self.conn.execute(
                """
                SELECT job_id, task_idx, lease_epoch, lease_expires_at, NULL AS last_seen
                FROM tasks
                WHERE state='leased' AND lease_expires_at < ?
                  AND job_id IN (SELECT job_id FROM jobs WHERE status IN ('running', 'paused'))
                """,
                (now,),
            ).fetchall()
        if running_expired:
            stop_by_job: dict[str, float] = {}
            for r in running_expired:
                rjid = str(r["job_id"])
                cand_ends: list[float] = []
                if r["lease_expires_at"] is not None:
                    cand_ends.append(float(r["lease_expires_at"]))
                if self.heartbeat_reclaim_s > 0.0 and r["last_seen"] is not None:
                    cand_ends.append(float(r["last_seen"]) + self.heartbeat_reclaim_s)
                eff_end = min(cand_ends) if cand_ends else now
                eff_end = min(now, eff_end)
                prev = stop_by_job.get(rjid)
                stop_by_job[rjid] = eff_end if prev is None else max(prev, eff_end)
            self.conn.executemany(
                "UPDATE tasks SET state='pending', lease_worker=NULL, lease_expires_at=NULL "
                "WHERE job_id=? AND task_idx=? AND state='leased' AND lease_epoch=?",
                [(r["job_id"], r["task_idx"], r["lease_epoch"]) for r in running_expired],
            )
            self.conn.executemany(
                "UPDATE task_leases SET state='expired' "
                "WHERE job_id=? AND task_idx=? AND lease_epoch=? AND state='open'",
                [(r["job_id"], r["task_idx"], r["lease_epoch"]) for r in running_expired],
            )
            for rjid, stop_ts in stop_by_job.items():
                self._tick_job_active_time_locked(rjid, now, stop_at=stop_ts)

        # 2. Draining jobs:
        #    - 'strict' policy: fail closed (INVALID) if any in-flight lease expires OR if prior
        #      expired leases remain unreconciled past the draining reconciliation deadline.
        #    - 'elastic' policy: voluntary/preempted worker loss abandons dead leases cleanly so
        #      a completed SPRT/SPSA/tournament can finalize instead of discarding thousands of games
        #      (verified trusted engine faults & forfeits STILL always invalidate the job!).
        draining_jobs = self.conn.execute(
            "SELECT job_id, name, kind, config_json, summary_json, draining_since FROM jobs WHERE status='draining'"
        ).fetchall()
        for jrow in draining_jobs:
            jid = jrow["job_id"]
            jname = str(jrow["name"])
            jkind = str(jrow["kind"])
            cfg = json.loads(jrow["config_json"])
            policy = self._effective_draining_policy(cfg)
            lease_ttl = max(30.0, float(cfg.get("lease_ttl_s", DEFAULT_LEASE_TTL_S)))
            draining_since = float(jrow["draining_since"]) if jrow["draining_since"] is not None else now

            if policy == "elastic":
                elastic_abandoned = 0
                elastic_stop_ts: float | None = None
                if self.heartbeat_reclaim_s > 0.0:
                    dead_in_flight = self.conn.execute(
                        """
                        SELECT t.task_idx, t.lease_worker, t.lease_epoch, t.lease_expires_at, w.last_seen
                        FROM tasks t
                        LEFT JOIN workers w ON w.worker_id = t.lease_worker
                        WHERE t.job_id=? AND t.state='leased'
                          AND (
                            t.lease_expires_at < ?
                            OR (w.worker_id IS NOT NULL AND w.last_seen < ?)
                          )
                        ORDER BY t.task_idx ASC
                        """,
                        (jid, now, dead_cutoff),
                    ).fetchall()
                else:
                    dead_in_flight = self.conn.execute(
                        "SELECT task_idx, lease_worker, lease_epoch, lease_expires_at, NULL AS last_seen FROM tasks "
                        "WHERE job_id=? AND state='leased' AND lease_expires_at < ? "
                        "ORDER BY task_idx ASC",
                        (jid, now),
                    ).fetchall()
                if dead_in_flight:
                    for r in dead_in_flight:
                        cand_ends: list[float] = []
                        if r["lease_expires_at"] is not None:
                            cand_ends.append(float(r["lease_expires_at"]))
                        if self.heartbeat_reclaim_s > 0.0 and r["last_seen"] is not None:
                            cand_ends.append(float(r["last_seen"]) + self.heartbeat_reclaim_s)
                        eff_end = min(now, min(cand_ends)) if cand_ends else now
                        elastic_stop_ts = eff_end if elastic_stop_ts is None else max(elastic_stop_ts, eff_end)
                    self.conn.executemany(
                        "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                        "WHERE job_id=? AND task_idx=? AND state='leased' AND lease_epoch=?",
                        [(jid, r["task_idx"], r["lease_epoch"]) for r in dead_in_flight],
                    )
                    self.conn.executemany(
                        "UPDATE task_leases SET state='abandoned', settled_at=? "
                        "WHERE job_id=? AND task_idx=? AND lease_epoch=? AND state IN ('open', 'expired')",
                        [(now, jid, r["task_idx"], r["lease_epoch"]) for r in dead_in_flight],
                    )
                    elastic_abandoned += len(dead_in_flight)

                elastic_grace = min(lease_ttl, self.heartbeat_reclaim_s) if self.heartbeat_reclaim_s > 0.0 else lease_ttl
                if now >= draining_since + elastic_grace:
                    exp_to_abandon = self.conn.execute(
                        "SELECT task_idx, lease_epoch FROM task_leases "
                        "WHERE job_id=? AND state='expired'",
                        (jid,),
                    ).fetchall()
                    if exp_to_abandon and elastic_stop_ts is None:
                        elastic_stop_ts = min(now, draining_since + elastic_grace)
                elif self.heartbeat_reclaim_s > 0.0:
                    exp_to_abandon = self.conn.execute(
                        """
                        SELECT tl.task_idx, tl.lease_epoch
                        FROM task_leases tl
                        JOIN workers w ON w.worker_id = tl.worker_id
                        WHERE tl.job_id=? AND tl.state='expired' AND w.last_seen < ?
                        """,
                        (jid, dead_cutoff),
                    ).fetchall()
                else:
                    exp_to_abandon = []
                if exp_to_abandon:
                    self.conn.executemany(
                        "UPDATE task_leases SET state='abandoned', settled_at=? "
                        "WHERE job_id=? AND task_idx=? AND lease_epoch=? AND state='expired'",
                        [(now, jid, r["task_idx"], r["lease_epoch"]) for r in exp_to_abandon],
                    )
                    elastic_abandoned += len(exp_to_abandon)

                if elastic_abandoned > 0:
                    sm = json.loads(jrow["summary_json"])
                    sm["elastic_reclaimed_leases"] = int(sm.get("elastic_reclaimed_leases", 0)) + elastic_abandoned
                    self.conn.execute(
                        "UPDATE jobs SET summary_json=? WHERE job_id=?",
                        (json.dumps(sm), jid),
                    )
                    self._tick_job_active_time_locked(jid, now, stop_at=elastic_stop_ts)
                self._finalize_draining_if_ready_locked(jid, now)
                continue

            expired_rows = self.conn.execute(
                "SELECT task_idx, lease_worker, lease_epoch, lease_expires_at FROM tasks "
                "WHERE job_id=? AND state='leased' AND lease_expires_at < ? "
                "ORDER BY task_idx ASC",
                (jid, now),
            ).fetchall()
            if expired_rows:
                exp_ends = [float(r["lease_expires_at"]) for r in expired_rows if r["lease_expires_at"] is not None]
                strict_stop_ts = min(now, max(exp_ends)) if exp_ends else now
                self._tick_job_active_time_locked(jid, now, force_stop=True, stop_at=strict_stop_ts)
                self.conn.executemany(
                    "UPDATE task_leases SET state='expired' "
                    "WHERE job_id=? AND task_idx=? AND lease_epoch=? AND state='open'",
                    [(jid, r["task_idx"], r["lease_epoch"]) for r in expired_rows],
                )
                expired_desc = ", ".join(f"{r['task_idx']}({r['lease_worker']})" for r in expired_rows[:8])
                reason = f"in-flight draining lease expired unverified: tasks [{expired_desc}]"
                self.conn.execute(
                    "UPDATE jobs SET status='INVALID', fault_reason=?, finished_at=? WHERE job_id=?",
                    (reason, now, jid),
                )
                self.conn.execute(
                    "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                    "WHERE job_id=? AND state IN ('pending', 'leased')",
                    (jid,),
                )
                self._queue_job_terminal_notification_locked(jid, jname, jkind, "INVALID", {"fault_reason": reason})
                self._update_fleet_idle_locked(now)
                continue

            if now >= draining_since + lease_ttl:
                unrec_rows = self.conn.execute(
                    "SELECT task_idx, lease_epoch, worker_id FROM task_leases "
                    "WHERE job_id=? AND state='expired' ORDER BY task_idx ASC, lease_epoch ASC",
                    (jid,),
                ).fetchall()
                if unrec_rows:
                    self._tick_job_active_time_locked(
                        jid, now, force_stop=True, stop_at=min(now, draining_since + lease_ttl)
                    )
                    desc = ", ".join(f"{r['task_idx']}:e{r['lease_epoch']}({r['worker_id']})" for r in unrec_rows[:8])
                    reason = f"unreconciled expired lease(s) timed out during draining: [{desc}]"
                    self.conn.execute(
                        "UPDATE jobs SET status='INVALID', fault_reason=?, finished_at=? WHERE job_id=?",
                        (reason, now, jid),
                    )
                    self.conn.execute(
                        "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                        "WHERE job_id=? AND state IN ('pending', 'leased')",
                        (jid,),
                    )
                    self._queue_job_terminal_notification_locked(jid, jname, jkind, "INVALID", {"fault_reason": reason})
                    self._update_fleet_idle_locked(now)
                    continue

            self._finalize_draining_if_ready_locked(jid, now)

    @staticmethod
    def _worker_can_run_job(
        job_kind: str,
        cfg: dict[str, Any],
        *,
        worker_platform: str | None,
        has_nnue: bool | None,
        nnue_sha256: str | None,
        nnue_sha256s: list[str] | set[str] | None = None,
        local_bin_digests: dict[str, str] | None,
        worker_capabilities: list[str] | set[str] | None = None,
    ) -> bool:
        if find_forbidden_database_opts_in_job_cfg(job_kind, cfg):
            return False
        job_rule = mt.normalize_rule(cfg.get("rule"), context="job rule")
        has_dual_nnue = bool(
            (cfg.get("nnue_black_sha256") or "").strip()
            or (cfg.get("nnue_white_sha256") or "").strip()
            or (cfg.get("cand_nnue_black_sha256") or "").strip()
            or (cfg.get("cand_nnue_white_sha256") or "").strip()
        )
        has_cand_nnue = bool(
            (cfg.get("cand_nnue_sha256") or "").strip()
            or (cfg.get("cand_nnue_black_sha256") or "").strip()
            or (cfg.get("cand_nnue_white_sha256") or "").strip()
        )
        req_caps: list[str] = []
        rule_cap = required_capability_for_rule(job_rule)
        if rule_cap is not None:
            req_caps.append(rule_cap)
        if has_dual_nnue and "renju_rule" not in req_caps:
            req_caps.append("renju_rule")
        if has_cand_nnue:
            req_caps.append("cand_nnue")
        if (
            cfg.get("mode") == "clock"
            and not cfg.get("no_tc_scaling", False)
            and cfg.get("reference_nps") is not None
        ):
            req_caps.append("pinned_reference_nps")
        if int(cfg.get("nodestime") or 0) > 0:
            req_caps.append("nodestime")
        if job_kind == "spsa":
            req_caps.append("async_spsa")
        if cfg.get("win_adjudication") is not None:
            req_caps.append("win_adjudication")
        if req_caps:
            if not worker_capabilities or any(cap not in worker_capabilities for cap in req_caps):
                return False

        draw_adj = cfg.get("draw_adjudication")
        needs_draw_grace = (
            isinstance(draw_adj, dict)
            and int(draw_adj.get("grace_max_ply", draw_adj.get("max_ply", 0)))
            > int(draw_adj.get("max_ply", 0))
        )
        if needs_draw_grace and worker_capabilities is not None:
            if "draw_grace" not in worker_capabilities:
                return False

        if cfg.get("use_nnue", True):
            if has_nnue is False:
                return False
            req_shas = [
                s
                for s in (
                    (cfg.get("nnue_sha256") or "").strip().lower(),
                    (cfg.get("nnue_black_sha256") or "").strip().lower(),
                    (cfg.get("nnue_white_sha256") or "").strip().lower(),
                    (cfg.get("cand_nnue_sha256") or "").strip().lower(),
                    (cfg.get("cand_nnue_black_sha256") or "").strip().lower(),
                    (cfg.get("cand_nnue_white_sha256") or "").strip().lower(),
                )
                if s
            ]
            if req_shas and (
                has_dual_nnue or has_cand_nnue or has_nnue is not None or nnue_sha256 is not None or nnue_sha256s is not None
            ):
                worker_shas: set[str] = set()
                if nnue_sha256:
                    worker_shas.add(str(nnue_sha256).strip().lower())
                for item in nnue_sha256s or ():
                    if item:
                        worker_shas.add(str(item).strip().lower())
                if any(rs not in worker_shas for rs in req_shas):
                    return False

        if local_bin_digests is not None:
            engines: list[tuple[str, str, str, dict[str, list[str]] | None]] = []
            if job_kind == "sprt":
                engines.append((str(cfg.get("base_kind") or "git"), "base", str(cfg.get("base_ref") or ""), cfg.get("base_allowed_sha256")))
                engines.append((str(cfg.get("cand_kind") or "git"), "cand", str(cfg.get("cand_ref") or ""), cfg.get("cand_allowed_sha256")))
            elif job_kind == "spsa":
                engines.append((str(cfg.get("engine_kind") or "git"), "engine", str(cfg.get("engine_ref") or ""), cfg.get("engine_allowed_sha256")))
            else:
                for p in cfg.get("participants") or []:
                    engines.append((str(p.get("kind") or "git"), str(p["label"]), str(p["ref"]), p.get("allowed_sha256")))
            for ekind, label, ref, allowed_sha in engines:
                if ekind != "external":
                    continue
                digest = local_bin_digests.get(label) or local_bin_digests.get(ref)
                if not digest or not is_allowed_external_sha256(allowed_sha, digest, worker_platform):
                    return False
        return True

    def claim_tasks(
        self,
        worker_id: str,
        max_tasks: int,
        max_threads: int,
        *,
        worker_platform: str | None = None,
        has_nnue: bool | None = None,
        nnue_sha256: str | None = None,
        nnue_sha256s: list[str] | set[str] | None = None,
        local_bin_digests: dict[str, str] | None = None,
        skip_job_ids: list[str] | None = None,
        worker_capabilities: list[str] | set[str] | None = None,
        only_job_id: str | None = None,
        worker_slots: int | None = None,
        auth_contributor: str | None = None,
        auth_trust_level: str | None = None,
    ) -> dict[str, Any]:
        now = utc_now()
        max_tasks = max(1, min(64, int(max_tasks)))
        max_threads = max(1, int(max_threads))
        skip_set = {str(x) for x in (skip_job_ids or [])}
        only_jid = str(only_job_id).strip() if only_job_id else None

        with self._tx():
            self._reclaim_expired_locked(now)
            w_guard = self.conn.execute(
                "SELECT contributor, trust_level, consec_faults, capabilities_json FROM workers WHERE worker_id=?",
                (worker_id,),
            ).fetchone()
            if auth_contributor and w_guard is not None:
                prev_c = str(w_guard["contributor"] or "").strip()
                if prev_c and prev_c != auth_contributor:
                    raise PermissionError(
                        f"worker_id {worker_id!r} is bound to contributor {prev_c!r}, not {auth_contributor!r}"
                    )
            if w_guard is not None and worker_capabilities is not None and w_guard["capabilities_json"] is None:
                self.conn.execute(
                    "UPDATE workers SET capabilities_json=? WHERE worker_id=?",
                    (json.dumps(sorted({str(c) for c in worker_capabilities if c})), worker_id),
                )
            lease_trust = normalize_trust_level(
                auth_trust_level or (w_guard["trust_level"] if w_guard is not None else None),
                default="trusted",
            )
            lease_contrib = (
                auth_contributor
                or (str(w_guard["contributor"] or "").strip() if w_guard is not None else "")
                or worker_id
            )[:64]
            if (
                w_guard is not None
                and lease_trust == "community"
                and int(w_guard["consec_faults"] or 0) >= COMMUNITY_FAULT_QUARANTINE_THRESHOLD
            ):
                return {"job": None, "tasks": [], "quarantined": True}
            if only_jid:
                job_rows = self.conn.execute(
                    """
                    SELECT * FROM jobs
                    WHERE job_id = ? AND status IN ('running', 'queued') AND required_threads <= ?
                    """,
                    (only_jid, max_threads),
                ).fetchall()
            else:
                job_rows = self.conn.execute(
                    """
                    SELECT * FROM jobs
                    WHERE status IN ('running', 'queued') AND required_threads <= ?
                    ORDER BY CASE WHEN status='running' THEN 0 ELSE 1 END, priority DESC, created_at ASC
                    """,
                    (max_threads,),
                ).fetchall()

            for job in job_rows:
                jid = job["job_id"]
                if jid in skip_set:
                    continue
                cfg = json.loads(job["config_json"])
                bad_db_opts = find_forbidden_database_opts_in_job_cfg(job["kind"], cfg)
                if bad_db_opts:
                    reason = (
                        "cluster job carries forbidden database UCI option(s): "
                        + ", ".join(bad_db_opts[:5])
                    )
                    self.conn.execute(
                        "UPDATE jobs SET status='INVALID', fault_reason=?, finished_at=? WHERE job_id=?",
                        (reason, now, jid),
                    )
                    self.conn.execute(
                        "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                        "WHERE job_id=? AND state IN ('pending', 'leased')",
                        (jid,),
                    )
                    continue
                if not self._worker_can_run_job(
                    job["kind"],
                    cfg,
                    worker_platform=worker_platform,
                    has_nnue=has_nnue,
                    nnue_sha256=nnue_sha256,
                    nnue_sha256s=nnue_sha256s,
                    local_bin_digests=local_bin_digests,
                    worker_capabilities=worker_capabilities,
                ):
                    continue
                lease_ttl = max(30.0, float(cfg.get("lease_ttl_s", DEFAULT_LEASE_TTL_S)))
                req_threads = max(1, int(job["required_threads"]))
                batch_size = max(1, int(cfg.get("batch_size", 2)))
                if job["kind"] == "spsa":
                    slot_cap = max(1, int(worker_slots)) if worker_slots is not None else max_tasks
                    effective_limit = max(1, min(max_tasks, slot_cap, max_threads // req_threads))
                else:
                    effective_limit = max(1, min(max_tasks, (max_threads // req_threads) * batch_size))
                rows = self.conn.execute(
                    """
                    SELECT task_idx, matchup_id, pair_idx, opening_id, opening_moves_json, lease_epoch
                    FROM tasks
                    WHERE job_id=? AND state='pending'
                    ORDER BY task_idx ASC
                    LIMIT ?
                    """,
                    (jid, effective_limit),
                ).fetchall()
                if not rows:
                    continue

                if job["status"] == "queued":
                    self.conn.execute(
                        "UPDATE jobs SET status='running', started_at=COALESCE(started_at, ?) WHERE job_id=?",
                        (now, jid),
                    )
                claimed_tasks = []
                updates = []
                lease_log = []
                is_spsa = job["kind"] == "spsa"
                cur_summary = json.loads(job["summary_json"]) if is_spsa else None
                for r in rows:
                    next_epoch = int(r["lease_epoch"]) + 1
                    payload_str: str | None = None
                    if is_spsa:
                        assert cur_summary is not None
                        spsa_payload = self._build_spsa_task_payload(cfg, cur_summary, int(r["task_idx"]), next_epoch)
                        payload_str = json.dumps(spsa_payload)
                        updates.append((worker_id, next_epoch, now + lease_ttl, payload_str, jid, r["task_idx"]))
                        lease_log.append((jid, r["task_idx"], next_epoch, worker_id, now, "open", lease_trust, lease_contrib))
                        claimed_tasks.append(
                            {
                                "task_idx": r["task_idx"],
                                "lease_epoch": next_epoch,
                                "matchup_id": r["matchup_id"],
                                "pair_idx": r["pair_idx"],
                                "opening_id": r["opening_id"],
                                "spsa_openings": json.loads(r["opening_moves_json"]),
                                "spsa_payload": spsa_payload,
                            }
                        )
                    else:
                        updates.append((worker_id, next_epoch, now + lease_ttl, None, jid, r["task_idx"]))
                        lease_log.append((jid, r["task_idx"], next_epoch, worker_id, now, "open", lease_trust, lease_contrib))
                        claimed_tasks.append(
                            {
                                "task_idx": r["task_idx"],
                                "lease_epoch": next_epoch,
                                "matchup_id": r["matchup_id"],
                                "pair_idx": r["pair_idx"],
                                "opening_id": r["opening_id"],
                                "opening_moves": json.loads(r["opening_moves_json"]),
                            }
                        )
                self.conn.executemany(
                    """
                    UPDATE tasks
                    SET state='leased', lease_worker=?, lease_epoch=?, lease_expires_at=?, payload_json=?, attempts=attempts+1
                    WHERE job_id=? AND task_idx=? AND state='pending'
                    """,
                    updates,
                )
                self.conn.executemany(
                    """
                    INSERT OR REPLACE INTO task_leases
                        (job_id, task_idx, lease_epoch, worker_id, issued_at, state, settled_at, trust_level, contributor)
                    VALUES (?, ?, ?, ?, ?, ?, NULL, ?, ?)
                    """,
                    lease_log,
                )
                self._tick_job_active_time_locked(jid, now)
                return {
                    "job": {
                        "job_id": jid,
                        "name": job["name"],
                        "kind": job["kind"],
                        "config": cfg,
                    },
                    "tasks": claimed_tasks,
                }
        return {"job": None, "tasks": []}

    def release_tasks(
        self,
        worker_id: str,
        job_id: str | None = None,
        task_indices: list[Any] | None = None,
        *,
        auth_contributor: str | None = None,
    ) -> int:
        res = self.release_tasks_ex(
            worker_id=worker_id,
            job_id=job_id,
            task_indices=task_indices,
            auth_contributor=auth_contributor,
            only_if_paused=False,
        )
        return int(res["released"])

    def release_tasks_ex(
        self,
        worker_id: str,
        job_id: str | None = None,
        task_indices: list[Any] | None = None,
        *,
        auth_contributor: str | None = None,
        only_if_paused: bool = False,
    ) -> dict[str, Any]:
        now = utc_now()
        with self._tx():
            if auth_contributor:
                w_chk = self.conn.execute(
                    "SELECT contributor FROM workers WHERE worker_id=?", (worker_id,)
                ).fetchone()
                if w_chk is not None:
                    prev_c = str(w_chk["contributor"] or "").strip()
                    if prev_c and prev_c != auth_contributor:
                        raise PermissionError(
                            f"worker_id {worker_id!r} is bound to contributor {prev_c!r}, not {auth_contributor!r}"
                        )
            if only_if_paused:
                if not job_id:
                    raise ValueError("only_if_paused requires an explicit job_id")
                jchk = self.conn.execute("SELECT status FROM jobs WHERE job_id=?", (job_id,)).fetchone()
                cur_st = str(jchk["status"]) if jchk else "CANCELLED"
                if cur_st in ("draining", "running", "queued"):
                    # Atomic race guard (P1-02): another worker crossed the SPRT bound into draining
                    # (or admin resumed the job) before this pause-release arrived. Keep leases intact
                    # so this worker verifies them cleanly instead of failing strict draining!
                    return {"released": 0, "keep_tasks": True, "job_status": cur_st}
                if cur_st != "paused":
                    return {"released": 0, "keep_tasks": False, "job_status": cur_st}
            affected_draining_strict: set[str] = set()
            affected_draining_elastic: dict[str, int] = {}
            touched_jobs: set[str] = set()
            count = 0

            def release_one_job(jid: str, indices: list[Any] | None) -> int:
                jrow = self.conn.execute("SELECT status, config_json FROM jobs WHERE job_id=?", (jid,)).fetchone()
                is_draining = bool(jrow and jrow["status"] == "draining")
                jcfg = json.loads(jrow["config_json"]) if (jrow and jrow["config_json"]) else {}
                policy = self._effective_draining_policy(jcfg) if is_draining else "strict"
                target_state = "cancelled" if is_draining else "pending"
                released_keys: list[tuple[str, int, int]] = []
                if indices:
                    for item in indices:
                        if isinstance(item, (list, tuple)) and len(item) == 2:
                            tidx, ep = int(item[0]), int(item[1])
                            cur = self.conn.execute(
                                "UPDATE tasks SET state=?, lease_worker=NULL, lease_expires_at=NULL "
                                "WHERE job_id=? AND task_idx=? AND state='leased' AND lease_worker=? AND lease_epoch=?",
                                (target_state, jid, tidx, worker_id, ep),
                            )
                            if cur.rowcount == 1:
                                released_keys.append((jid, tidx, ep))
                        else:
                            tidx = int(item)
                            r0 = self.conn.execute(
                                "SELECT lease_epoch FROM tasks WHERE job_id=? AND task_idx=? AND state='leased' AND lease_worker=?",
                                (jid, tidx, worker_id),
                            ).fetchone()
                            if r0:
                                cur = self.conn.execute(
                                    "UPDATE tasks SET state=?, lease_worker=NULL, lease_expires_at=NULL "
                                    "WHERE job_id=? AND task_idx=? AND state='leased' AND lease_worker=?",
                                    (target_state, jid, tidx, worker_id),
                                )
                                if cur.rowcount == 1:
                                    released_keys.append((jid, tidx, int(r0["lease_epoch"])))
                else:
                    rlist = self.conn.execute(
                        "SELECT task_idx, lease_epoch FROM tasks WHERE job_id=? AND state='leased' AND lease_worker=?",
                        (jid, worker_id),
                    ).fetchall()
                    if rlist:
                        self.conn.execute(
                            "UPDATE tasks SET state=?, lease_worker=NULL, lease_expires_at=NULL "
                            "WHERE job_id=? AND state='leased' AND lease_worker=?",
                            (target_state, jid, worker_id),
                        )
                        released_keys.extend((jid, int(r["task_idx"]), int(r["lease_epoch"])) for r in rlist)
                if released_keys:
                    touched_jobs.add(jid)
                if released_keys and (not is_draining or policy == "elastic"):
                    # Clean unstarted/graceful release on running, paused, or elastic-draining settles open leases.
                    self.conn.executemany(
                        "UPDATE task_leases SET state='settled', settled_at=? "
                        "WHERE job_id=? AND task_idx=? AND lease_epoch=? AND state='open'",
                        [(now, j, t, e) for (j, t, e) in released_keys],
                    )
                if is_draining and released_keys:
                    if policy == "elastic":
                        affected_draining_elastic[jid] = affected_draining_elastic.get(jid, 0) + len(released_keys)
                    else:
                        affected_draining_strict.add(jid)
                return len(released_keys)

            if job_id:
                count = release_one_job(job_id, task_indices)
            else:
                jrows = self.conn.execute(
                    "SELECT DISTINCT job_id FROM tasks WHERE state='leased' AND lease_worker=?", (worker_id,)
                ).fetchall()
                for jr in jrows:
                    count += release_one_job(jr["job_id"], None)

            # Elastic draining: record cleanly released leases and finalize if no unreconciled leases remain.
            for jid, rel_n in affected_draining_elastic.items():
                srow = self.conn.execute("SELECT summary_json FROM jobs WHERE job_id=?", (jid,)).fetchone()
                if srow:
                    sm = json.loads(srow["summary_json"])
                    sm["elastic_reclaimed_leases"] = int(sm.get("elastic_reclaimed_leases", 0)) + rel_n
                    self.conn.execute("UPDATE jobs SET summary_json=? WHERE job_id=?", (json.dumps(sm), jid))
                self._finalize_draining_if_ready_locked(jid, now)

            # Strict draining fail-closed: an in-flight task released without a verified result during
            # draining cannot confirm fault-free completion, so NEVER publish H1/H0!
            for jid in affected_draining_strict:
                self._tick_job_active_time_locked(jid, now, force_stop=True)
                jmeta = self.conn.execute("SELECT name, kind FROM jobs WHERE job_id=?", (jid,)).fetchone()
                reason = f"in-flight draining task released unverified by worker {worker_id}"
                self.conn.execute(
                    "UPDATE jobs SET status='INVALID', fault_reason=?, finished_at=? WHERE job_id=?",
                    (reason, now, jid),
                )
                self.conn.execute(
                    "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                    "WHERE job_id=? AND state IN ('pending', 'leased')",
                    (jid,),
                )
                if jmeta:
                    self._queue_job_terminal_notification_locked(
                        jid, str(jmeta["name"]), str(jmeta["kind"]), "INVALID", {"fault_reason": reason}
                    )
            for jid in touched_jobs:
                if jid not in affected_draining_strict:
                    self._tick_job_active_time_locked(jid, now)
            if affected_draining_strict:
                self._update_fleet_idle_locked(now)
            final_job_st: str | None = None
            if job_id:
                jr_end = self.conn.execute("SELECT status FROM jobs WHERE job_id=?", (job_id,)).fetchone()
                final_job_st = str(jr_end["status"]) if jr_end else None
        self._flush_notifications()
        return {"released": count, "keep_tasks": False, "job_status": final_job_st}

    def pause_job(self, job_id: str) -> dict[str, Any]:
        now = utc_now()
        with self._tx():
            self._reclaim_expired_locked(now)
            row = self.conn.execute(
                "SELECT job_id, name, kind, status, paused_at FROM jobs WHERE job_id=?", (job_id,)
            ).fetchone()
            if not row:
                raise JobNotFoundError(f"job not found: {job_id}")
            st = str(row["status"])
            if st == "paused":
                return {"job_id": job_id, "status": "paused", "paused_at": utc_iso(row["paused_at"] or now)}
            if st not in ("running", "queued"):
                raise JobActiveError(f"cannot pause job {job_id!r} in status {st!r}")
            self._tick_job_active_time_locked(job_id, now, force_stop=True)
            self.conn.execute(
                "UPDATE jobs SET status='paused', paused_at=? WHERE job_id=?",
                (now, job_id),
            )
            self._update_fleet_idle_locked(now)
        self._flush_notifications()
        return {"job_id": job_id, "status": "paused", "paused_at": utc_iso(now)}

    def resume_job(self, job_id: str) -> dict[str, Any]:
        now = utc_now()
        with self._tx():
            self._reclaim_expired_locked(now)
            row = self.conn.execute(
                "SELECT job_id, name, kind, status, started_at FROM jobs WHERE job_id=?", (job_id,)
            ).fetchone()
            if not row:
                raise JobNotFoundError(f"job not found: {job_id}")
            st = str(row["status"])
            if st in ("running", "queued"):
                return {"job_id": job_id, "status": st}
            if st != "paused":
                raise JobActiveError(f"cannot resume job {job_id!r} in status {st!r}")
            done_cnt = int(
                self.conn.execute(
                    "SELECT COUNT(*) AS c FROM tasks WHERE job_id=? AND state='done'", (job_id,)
                ).fetchone()["c"]
            )
            target_st = "running" if (row["started_at"] is not None or done_cnt > 0) else "queued"
            self.conn.execute(
                "UPDATE jobs SET status=?, paused_at=NULL WHERE job_id=?",
                (target_st, job_id),
            )
            self._tick_job_active_time_locked(job_id, now)
            self._set_meta_locked("fleet_idle_since", None)
            self._set_meta_locked("fleet_idle_notified", None)
            self._update_fleet_idle_locked(now)
        self._flush_notifications()
        return {"job_id": job_id, "status": target_st}

    def cancel_job(self, job_id: str) -> dict[str, Any]:
        now = utc_now()
        with self._tx():
            row = self.conn.execute("SELECT name, kind, status FROM jobs WHERE job_id=?", (job_id,)).fetchone()
            if not row:
                raise JobNotFoundError(f"job not found: {job_id}")
            if row["status"] in ("running", "queued", "paused", "draining"):
                self._tick_job_active_time_locked(job_id, now, force_stop=True)
                self.conn.execute(
                    "UPDATE jobs SET status='CANCELLED', paused_at=NULL, finished_at=? WHERE job_id=?",
                    (now, job_id),
                )
                self.conn.execute(
                    "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                    "WHERE job_id=? AND state IN ('pending', 'leased')",
                    (job_id,),
                )
                self._queue_job_terminal_notification_locked(
                    job_id, str(row["name"]), str(row["kind"]), "CANCELLED", {}
                )
                self._update_fleet_idle_locked(now)
                return {"job_id": job_id, "status": "CANCELLED"}
            return {"job_id": job_id, "status": row["status"]}

    def delete_job(self, job_id: str) -> dict[str, Any]:
        if not isinstance(job_id, str) or not job_id or not job_id.strip():
            raise ValueError("job_id is required")
        jid = job_id
        now = utc_now()
        with self._tx():
            self._reclaim_expired_locked(now)
            row = self.conn.execute(
                "SELECT job_id, name, kind, status FROM jobs WHERE job_id=?", (jid,)
            ).fetchone()
            if not row:
                raise JobNotFoundError(f"job not found: {jid}")
            status = str(row["status"])
            if status in ("running", "queued", "paused", "draining"):
                raise JobActiveError(
                    f"job {jid!r} is still active (status={status}); "
                    "cancel it before deleting"
                )
            leased = int(
                self.conn.execute(
                    "SELECT COUNT(*) AS c FROM tasks WHERE job_id=? AND state='leased' "
                    "AND (lease_expires_at IS NULL OR lease_expires_at >= ?)",
                    (jid, now),
                ).fetchone()["c"]
            )
            if leased > 0:
                raise JobActiveError(
                    f"job {jid!r} still has {leased} active leased task(s); "
                    "wait for lease expiration before deleting"
                )
            self.conn.execute(
                "INSERT OR REPLACE INTO deleted_jobs (job_id, deleted_at) VALUES (?, ?)",
                (jid, now),
            )
            self.conn.execute("DELETE FROM tasks WHERE job_id=?", (jid,))
            self.conn.execute("DELETE FROM job_trajectory WHERE job_id=?", (jid,))
            self.conn.execute("DELETE FROM task_leases WHERE job_id=?", (jid,))
            self.conn.execute("DELETE FROM spsa_updates WHERE job_id=?", (jid,))
            self.conn.execute("DELETE FROM jobs WHERE job_id=?", (jid,))
            self.conn.execute("UPDATE workers SET current_job_id=NULL WHERE current_job_id=?", (jid,))
            remaining_jobs = int(self.conn.execute("SELECT COUNT(*) AS c FROM jobs").fetchone()["c"])
            if remaining_jobs == 0:
                self._set_meta_locked("fleet_idle_since", None)
                self._set_meta_locked("fleet_idle_notified", None)
            return {
                "deleted": True,
                "job_id": jid,
                "name": row["name"],
                "kind": row["kind"],
                "status": status,
            }

    def submit_results(
        self,
        worker_id: str,
        job_id: str,
        results: list[dict[str, Any]],
        *,
        auth_contributor: str | None = None,
        auth_trust_level: str | None = None,
    ) -> dict[str, Any]:
        if not isinstance(results, list):
            raise ValueError("results must be a list")
        now = utc_now()

        with self._tx():
            job = self.conn.execute("SELECT * FROM jobs WHERE job_id=?", (job_id,)).fetchone()
            if not job:
                raise JobNotFoundError(f"job not found: {job_id}")

            cfg = json.loads(job["config_json"])
            wrow = self.conn.execute(
                "SELECT platform, arch, contributor, trust_level, consec_faults, capabilities_json "
                "FROM workers WHERE worker_id=?",
                (worker_id,),
            ).fetchone()
            if auth_contributor and wrow is not None:
                prev_c = str(wrow["contributor"] or "").strip()
                if prev_c and prev_c != auth_contributor:
                    raise PermissionError(
                        f"worker_id {worker_id!r} is bound to contributor {prev_c!r}, not {auth_contributor!r}"
                    )
            worker_supports_pause = True
            if wrow is not None:
                caps_raw = wrow["capabilities_json"]
                if caps_raw is None:
                    worker_supports_pause = False
                else:
                    try:
                        w_caps_list = json.loads(caps_raw)
                        worker_supports_pause = isinstance(w_caps_list, list) and "pause_resume" in w_caps_list
                    except Exception:
                        worker_supports_pause = False
            registered_platform = f"{wrow['platform']}/{wrow['arch']}" if wrow else None
            fallback_trust = normalize_trust_level(
                auth_trust_level or (wrow["trust_level"] if wrow else None),
                default="trusted",
            )
            eff_draining_policy = self._effective_draining_policy(cfg)
            matchup_by_id = (
                {int(m["matchup_id"]): m for m in cfg.get("matchups", [])} if job["kind"] == "tournament" else {}
            )
            job_rule = mt.normalize_rule(cfg.get("rule"), context="job rule")
            use_nnue = bool(cfg.get("use_nnue", True))
            pinned_nnue_sha: str | None = cfg.get("nnue_sha256")
            pinned_nnue_black_sha: str | None = cfg.get("nnue_black_sha256")
            pinned_nnue_white_sha: str | None = cfg.get("nnue_white_sha256")
            pinned_cand_nnue_sha: str | None = cfg.get("cand_nnue_sha256")
            pinned_cand_nnue_black_sha: str | None = cfg.get("cand_nnue_black_sha256")
            pinned_cand_nnue_white_sha: str | None = cfg.get("cand_nnue_white_sha256")
            was_paused = job["status"] == "paused"
            job_active = job["status"] in ("running", "queued", "paused", "draining")

            # PASS 1 — Faults & forfeits have ABSOLUTE PRIORITY: inspect raw records BEFORE
            # strict non-fault schema validation so a malformed sibling record in the same
            # batch can NEVER mask or discard a verified engine crash / time forfeit!
            accepted = 0
            duplicates = 0
            rejected = 0
            fault_msg: str | None = None
            community_faults_inc = 0
            consec_events: list[tuple[int, str]] = []
            non_fault_raw: list[tuple[int, Any]] = []

            for orig_idx, raw_res in enumerate(results):
                has_valid_fault = (
                    isinstance(raw_res, dict)
                    and is_exact_int(raw_res.get("task_idx"))
                    and raw_res["task_idx"] >= 0
                    and is_exact_int(raw_res.get("lease_epoch"))
                    and raw_res["lease_epoch"] >= 1
                    and (
                        (isinstance(raw_res.get("fault"), str) and bool(raw_res["fault"].strip()))
                        or (isinstance(raw_res.get("forfeit"), str) and bool(raw_res["forfeit"].strip()))
                        or (isinstance(raw_res.get("forfeit"), dict) and bool(raw_res["forfeit"]))
                    )
                )
                if not has_valid_fault:
                    non_fault_raw.append((orig_idx, raw_res))
                    continue

                res = raw_res
                tidx = int(res["task_idx"])
                epoch = int(res["lease_epoch"])

                trow = self.conn.execute(
                    "SELECT state, lease_worker, lease_epoch FROM tasks WHERE job_id=? AND task_idx=?",
                    (job_id, tidx),
                ).fetchone()
                if not trow:
                    rejected += 1
                    continue

                is_current_lease = (
                    trow["state"] == "leased"
                    and trow["lease_worker"] == worker_id
                    and int(trow["lease_epoch"]) == epoch
                )
                is_same_done = (
                    trow["state"] == "done"
                    and trow["lease_worker"] == worker_id
                    and int(trow["lease_epoch"]) == epoch
                )
                lrow = self.conn.execute(
                    "SELECT state, trust_level FROM task_leases WHERE job_id=? AND task_idx=? AND lease_epoch=? AND worker_id=?",
                    (job_id, tidx, epoch, worker_id),
                ).fetchone()
                had_lease = is_current_lease or is_same_done or (lrow is not None)
                if not had_lease:
                    rejected += 1
                    continue

                if job["status"] in ("INVALID", "CANCELLED"):
                    duplicates += 1
                    continue

                # Idempotency (P1-04): a community fault already handled on this (job, task, epoch)
                # must NEVER double-count faults or re-evaluate against strict draining on spool retry!
                if lrow is not None and lrow["state"] == "community_faulted":
                    duplicates += 1
                    continue

                # Authoritative trust snapshot (P1-03): use the trust_level recorded on the lease
                # at claim time (conservatively defaulting to 'trusted' for legacy rows without snapshot)
                # so credential migration before spool replay can NEVER downgrade a trusted crash.
                lease_trust = (
                    normalize_trust_level(lrow["trust_level"], default="trusted")
                    if lrow is not None
                    else fallback_trust
                )

                # Community workers cannot single-handedly invalidate an active job on a local
                # crash/sleep/forfeit; isolate by requeuing the pair and counting consecutive worker faults
                # (strict draining still fails closed unless draining_policy == 'elastic').
                if lease_trust == "community" and (
                    job["status"] != "draining" or eff_draining_policy == "elastic"
                ):
                    self.conn.execute(
                        "UPDATE task_leases SET state='community_faulted', settled_at=? "
                        "WHERE job_id=? AND task_idx=? AND lease_epoch=?",
                        (now, job_id, tidx, epoch),
                    )
                    if is_current_lease and job["status"] in ("running", "queued", "paused"):
                        self.conn.execute(
                            "UPDATE tasks SET state='pending', lease_worker=NULL, lease_expires_at=NULL "
                            "WHERE job_id=? AND task_idx=? AND state='leased' AND lease_worker=? AND lease_epoch=?",
                            (job_id, tidx, worker_id, epoch),
                        )
                    elif is_current_lease and job["status"] == "draining":
                        self.conn.execute(
                            "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                            "WHERE job_id=? AND task_idx=? AND state='leased' AND lease_worker=? AND lease_epoch=?",
                            (job_id, tidx, worker_id, epoch),
                        )
                    community_faults_inc += 1
                    consec_events.append((orig_idx, "comm_fault"))
                    accepted += 1
                    continue

                self.conn.execute(
                    "UPDATE task_leases SET state='faulted', settled_at=? "
                    "WHERE job_id=? AND task_idx=? AND lease_epoch=?",
                    (now, job_id, tidx, epoch),
                )
                if is_current_lease and job_active:
                    stored = dict(res)
                    stored["worker_id"] = worker_id
                    self.conn.execute(
                        "UPDATE tasks SET state='done', lease_expires_at=NULL, result_json=?, completed_at=? "
                        "WHERE job_id=? AND task_idx=? AND state='leased' AND lease_worker=? AND lease_epoch=?",
                        (json.dumps(stored), now, job_id, tidx, worker_id, epoch),
                    )
                    tag = ""
                else:
                    tag = ", late"
                accepted += 1
                if fault_msg is None:
                    if isinstance(res.get("fault"), str) and res["fault"].strip():
                        fault_msg = f"pair {tidx} ({worker_id}, epoch={epoch}{tag}): {res['fault']}"
                    else:
                        fault_msg = f"pair {tidx} ({worker_id}, epoch={epoch}{tag}): time_forfeit {res['forfeit']}"

            if community_faults_inc > 0:
                self.conn.execute(
                    "UPDATE workers SET fault_count = fault_count + ?, last_seen=? WHERE worker_id=?",
                    (community_faults_inc, now, worker_id),
                )
                cur_sm = json.loads(job["summary_json"])
                cur_sm["community_faults"] = int(cur_sm.get("community_faults", 0)) + community_faults_inc
                self.conn.execute(
                    "UPDATE jobs SET summary_json=? WHERE job_id=?",
                    (json.dumps(cur_sm), job_id),
                )
                job = self.conn.execute("SELECT * FROM jobs WHERE job_id=?", (job_id,)).fetchone()

            if fault_msg is not None:
                self._tick_job_active_time_locked(job_id, now, force_stop=True)
                self.conn.execute(
                    "UPDATE jobs SET status='INVALID', paused_at=NULL, fault_reason=?, finished_at=? WHERE job_id=?",
                    (fault_msg, now, job_id),
                )
                self.conn.execute(
                    "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                    "WHERE job_id=? AND state IN ('pending', 'leased')",
                    (job_id,),
                )
                self.conn.execute(
                    "UPDATE workers SET pairs_done = pairs_done + ?, last_seen=? WHERE worker_id=?",
                    (accepted, now, worker_id),
                )
                self._queue_job_terminal_notification_locked(
                    job_id, str(job["name"]), str(job["kind"]), "INVALID", {"fault_reason": fault_msg}
                )
                self._update_fleet_idle_locked(now)
                return {
                    "accepted": accepted,
                    "duplicates": duplicates,
                    "rejected": rejected + len(non_fault_raw),
                    "job_status": "INVALID",
                }

            bad_db_opts = find_forbidden_database_opts_in_job_cfg(job["kind"], cfg)
            if bad_db_opts:
                if str(job["status"]) != "INVALID":
                    reason = (
                        "cluster job carries forbidden database UCI option(s): "
                        + ", ".join(bad_db_opts[:5])
                    )
                    self.conn.execute(
                        "UPDATE jobs SET status='INVALID', fault_reason=?, finished_at=? WHERE job_id=?",
                        (reason, now, job_id),
                    )
                    self.conn.execute(
                        "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                        "WHERE job_id=? AND state IN ('pending', 'leased')",
                        (job_id,),
                    )
                return {
                    "accepted": accepted,
                    "duplicates": duplicates,
                    "rejected": rejected + len(non_fault_raw),
                    "job_status": "INVALID",
                }

            # No verified fault/forfeit invalidated the job: strictly validate all remaining records atomically.
            if job["kind"] == "spsa":
                non_fault_items = [(oi, validate_spsa_result_record(r)) for oi, r in non_fault_raw]
            else:
                non_fault_items = [(oi, validate_task_result_record(r)) for oi, r in non_fault_raw]

            # PASS 2 — Non-fault results: verify ALL engine, pinned NNUE, rule, and task identities BEFORE writes!
            def verify_non_fault_identities(res: dict[str, Any], tidx: int, trow: sqlite3.Row) -> None:
                mid = int(trow["matchup_id"])
                exp_pair = int(trow["pair_idx"])
                exp_opening = str(trow["opening_id"])
                if job_rule != "freestyle":
                    for req_field in ("pair_idx", "matchup_id", "opening_id"):
                        if req_field not in res or res[req_field] is None:
                            raise ValueError(f"task {tidx}: {job_rule} result missing required field {req_field!r}")
                if res.get("pair_idx") is not None:
                    if not is_exact_int(res["pair_idx"]) or int(res["pair_idx"]) != exp_pair:
                        raise ValueError(f"task {tidx}: reported pair_idx={res.get('pair_idx')!r} != task pair_idx={exp_pair}")
                if res.get("matchup_id") is not None:
                    if not is_exact_int(res["matchup_id"]) or int(res["matchup_id"]) != mid:
                        raise ValueError(f"task {tidx}: reported matchup_id={res.get('matchup_id')!r} != task matchup_id={mid}")
                if res.get("opening_id") is not None:
                    if not isinstance(res["opening_id"], str) or res["opening_id"] != exp_opening:
                        raise ValueError(f"task {tidx}: reported opening_id={res.get('opening_id')!r} != task opening_id={exp_opening!r}")
                wplat = registered_platform or (
                    str(res["worker_platform"]).strip() if res.get("worker_platform") else None
                )
                if job["kind"] == "sprt":
                    verify_reported_engine_identity(
                        engine_kind=str(cfg.get("base_kind") or "git"),
                        pinned_commit=cfg.get("base_commit"),
                        allowed_sha256=cfg.get("base_allowed_sha256"),
                        label="base",
                        reported_source=res.get("base_source"),
                        reported_sha256=res.get("base_sha256"),
                        worker_platform=wplat,
                        context=f"task {tidx} base",
                    )
                    verify_reported_engine_identity(
                        engine_kind=str(cfg.get("cand_kind") or "git"),
                        pinned_commit=cfg.get("cand_commit"),
                        allowed_sha256=cfg.get("cand_allowed_sha256"),
                        label="cand",
                        reported_source=res.get("cand_source"),
                        reported_sha256=res.get("cand_sha256"),
                        worker_platform=wplat,
                        context=f"task {tidx} cand",
                    )
                elif job["kind"] == "spsa":
                    verify_reported_engine_identity(
                        engine_kind=str(cfg.get("engine_kind") or "git"),
                        pinned_commit=cfg.get("engine_commit"),
                        allowed_sha256=cfg.get("engine_allowed_sha256"),
                        label="engine",
                        reported_source=res.get("base_source"),
                        reported_sha256=res.get("base_sha256"),
                        worker_platform=wplat,
                        context=f"task {tidx} spsa base",
                    )
                    verify_reported_engine_identity(
                        engine_kind=str(cfg.get("engine_kind") or "git"),
                        pinned_commit=cfg.get("engine_commit"),
                        allowed_sha256=cfg.get("engine_allowed_sha256"),
                        label="engine",
                        reported_source=res.get("cand_source"),
                        reported_sha256=res.get("cand_sha256"),
                        worker_platform=wplat,
                        context=f"task {tidx} spsa cand",
                    )
                    exp_spsa_ops = json.loads(trow["opening_moves_json"])
                    if int(res["spsa_pairs"]) != len(exp_spsa_ops):
                        raise ValueError(
                            f"task {tidx}: reported spsa_pairs={res['spsa_pairs']} != scheduled batch pairs={len(exp_spsa_ops)}"
                        )
                elif job["kind"] == "tournament":
                    m = matchup_by_id[mid]
                    ps = cfg["participants"]
                    p_base = ps[int(m["p2"])]
                    p_cand = ps[int(m["p1"])]
                    verify_reported_engine_identity(
                        engine_kind=str(p_base.get("kind") or "git"),
                        pinned_commit=p_base.get("commit"),
                        allowed_sha256=p_base.get("allowed_sha256"),
                        label=str(p_base["label"]),
                        reported_source=res.get("base_source"),
                        reported_sha256=res.get("base_sha256"),
                        worker_platform=wplat,
                        context=f"task {tidx} participant {p_base['label']!r}",
                    )
                    verify_reported_engine_identity(
                        engine_kind=str(p_cand.get("kind") or "git"),
                        pinned_commit=p_cand.get("commit"),
                        allowed_sha256=p_cand.get("allowed_sha256"),
                        label=str(p_cand["label"]),
                        reported_source=res.get("cand_source"),
                        reported_sha256=res.get("cand_sha256"),
                        worker_platform=wplat,
                        context=f"task {tidx} participant {p_cand['label']!r}",
                    )
                verify_reported_nnue_identity(
                    use_nnue=use_nnue,
                    required_sha256=pinned_nnue_sha,
                    required_black_sha256=pinned_nnue_black_sha,
                    required_white_sha256=pinned_nnue_white_sha,
                    required_cand_sha256=pinned_cand_nnue_sha,
                    required_cand_black_sha256=pinned_cand_nnue_black_sha,
                    required_cand_white_sha256=pinned_cand_nnue_white_sha,
                    base_mode=res.get("base_nnue_mode"),
                    base_sha256=res.get("base_nnue_sha256"),
                    base_black_sha256=res.get("base_nnue_black_sha256"),
                    base_white_sha256=res.get("base_nnue_white_sha256"),
                    cand_mode=res.get("cand_nnue_mode"),
                    cand_sha256=res.get("cand_nnue_sha256"),
                    cand_black_sha256=res.get("cand_nnue_black_sha256"),
                    cand_white_sha256=res.get("cand_nnue_white_sha256"),
                    context=f"task {tidx} nnue",
                )
                verify_reported_rule_identity(
                    expected_rule=job_rule,
                    reported_rule=res.get("rule"),
                    context=f"task {tidx} rule",
                )
                verify_reported_win_adjudication_identity(
                    expected_win_adj=cfg.get("win_adjudication"),
                    reported_win_adj=res.get("win_adjudication"),
                    context=f"task {tidx} win_adjudication",
                )
                job_nodestime = int(cfg.get("nodestime") or 0)
                verify_reported_nodestime_identity(
                    expected_nodestime=job_nodestime,
                    res=res,
                    context=f"task {tidx}",
                )
                if (
                    job_nodestime == 0
                    and cfg.get("mode") == "clock"
                    and not cfg.get("no_tc_scaling", False)
                    and cfg.get("reference_nps") is not None
                ):
                    exp_ref_nps = int(cfg["reference_nps"])
                    got_ref_nps = res.get("reference_nps")
                    rep_epoch = int(res["lease_epoch"])
                    legacy_leases = cfg.get("legacy_in_flight_leases")
                    legacy_val = legacy_leases.get(str(tidx)) if isinstance(legacy_leases, dict) else None
                    is_legacy_lease = (
                        got_ref_nps is None
                        and (
                            legacy_val == rep_epoch
                            or (isinstance(legacy_val, list) and rep_epoch in legacy_val)
                        )
                    )
                    if not is_legacy_lease:
                        if not is_exact_int(got_ref_nps) or int(got_ref_nps) != exp_ref_nps:
                            raise ValueError(
                                f"task {tidx}: reported reference_nps={got_ref_nps!r} != job reference_nps={exp_ref_nps}"
                            )
                    rep_wnps = res.get("worker_nps")
                    rep_scale = res.get("tc_scale")
                    if is_legacy_lease:
                        if not is_exact_int(rep_wnps) or int(rep_wnps) <= 0:
                            raise ValueError(
                                f"task {tidx}: legacy in-flight scaled clock result missing positive worker_nps ({rep_wnps!r})"
                            )
                        if not isinstance(rep_scale, (int, float)) or isinstance(rep_scale, bool):
                            raise ValueError(
                                f"task {tidx}: legacy in-flight scaled clock result missing numeric tc_scale ({rep_scale!r})"
                            )
                    if is_exact_int(rep_wnps) and int(rep_wnps) > 0 and isinstance(rep_scale, (int, float)) and not isinstance(rep_scale, bool):
                        exp_scale = exp_ref_nps / int(rep_wnps)
                        if not math.isclose(float(rep_scale), exp_scale, rel_tol=1e-3, abs_tol=2e-4):
                            raise ValueError(
                                f"task {tidx}: reported tc_scale={rep_scale!r} inconsistent with "
                                f"reference_nps={exp_ref_nps}/worker_nps={rep_wnps} ({exp_scale:.4f})"
                            )

            to_apply: list[tuple[int, dict[str, Any], int, int]] = []
            reconciled_expired: list[tuple[int, int]] = []

            for orig_idx, res in non_fault_items:
                tidx = int(res["task_idx"])
                epoch = int(res["lease_epoch"])
                trow = self.conn.execute(
                    "SELECT state, lease_worker, lease_epoch, matchup_id, pair_idx, opening_id, opening_moves_json, payload_json FROM tasks WHERE job_id=? AND task_idx=?",
                    (job_id, tidx),
                ).fetchone()
                if not trow:
                    rejected += 1
                    continue

                is_current_lease = (
                    trow["state"] == "leased"
                    and trow["lease_worker"] == worker_id
                    and int(trow["lease_epoch"]) == epoch
                )
                is_same_done = (
                    trow["state"] == "done"
                    and trow["lease_worker"] == worker_id
                    and int(trow["lease_epoch"]) == epoch
                )

                if is_same_done:
                    duplicates += 1
                    continue

                if not job_active or not is_current_lease:
                    # Clean (fault-free) late result reconciling an expired lease
                    lrow = self.conn.execute(
                        "SELECT state FROM task_leases WHERE job_id=? AND task_idx=? AND lease_epoch=? AND worker_id=?",
                        (job_id, tidx, epoch, worker_id),
                    ).fetchone()
                    if lrow and lrow["state"] == "expired":
                        try:
                            verify_non_fault_identities(res, tidx, trow)
                            reconciled_expired.append((tidx, epoch))
                        except ValueError:
                            pass
                    rejected += 1
                    continue

                verify_non_fault_identities(res, tidx, trow)
                to_apply.append((orig_idx, res, tidx, epoch))

            applied_spsa: list[tuple[int, dict[str, Any]]] = []
            applied_non_fault_count = 0
            compute_sec_inc = 0.0
            job_threads_mult = max(1, int(job["required_threads"] or 1))
            for orig_idx, res, tidx, epoch in to_apply:
                stored = dict(res)
                stored["worker_id"] = worker_id
                cur = self.conn.execute(
                    """
                    UPDATE tasks
                    SET state='done', lease_expires_at=NULL, result_json=?, completed_at=?
                    WHERE job_id=? AND task_idx=? AND state='leased' AND lease_worker=? AND lease_epoch=?
                    """,
                    (json.dumps(stored), now, job_id, tidx, worker_id, epoch),
                )
                if cur.rowcount == 1:
                    accepted += 1
                    applied_non_fault_count += 1
                    consec_events.append((orig_idx, "clean"))
                    dur_val = stored.get("duration_s")
                    if isinstance(dur_val, (int, float)) and not isinstance(dur_val, bool) and math.isfinite(float(dur_val)):
                        compute_sec_inc += max(0.0, min(float(dur_val), 7200.0)) * job_threads_mult
                    if job["kind"] == "spsa":
                        applied_spsa.append((tidx, stored))
                    self.conn.execute(
                        "UPDATE task_leases SET state='settled', settled_at=? "
                        "WHERE job_id=? AND task_idx=? AND lease_epoch=?",
                        (now, job_id, tidx, epoch),
                    )
                else:
                    rejected += 1

            for tidx, epoch in reconciled_expired:
                self.conn.execute(
                    "UPDATE task_leases SET state='settled', settled_at=? "
                    "WHERE job_id=? AND task_idx=? AND lease_epoch=? AND state='expired'",
                    (now, job_id, tidx, epoch),
                )

            if applied_non_fault_count > 0:
                pairs_inc = sum(int(r.get("spsa_pairs", 1)) for _, r in applied_spsa) if job["kind"] == "spsa" else applied_non_fault_count
                self.conn.execute(
                    "UPDATE workers SET pairs_done = pairs_done + ?, compute_seconds = compute_seconds + ?, last_seen=? WHERE worker_id=?",
                    (pairs_inc, compute_sec_inc, now, worker_id),
                )

            if consec_events:
                cur_consec = int(wrow["consec_faults"] or 0) if wrow is not None else 0
                for _, ev_kind in sorted(consec_events, key=lambda x: x[0]):
                    if ev_kind == "clean":
                        cur_consec = 0
                    elif ev_kind == "comm_fault":
                        cur_consec += 1
                self.conn.execute(
                    "UPDATE workers SET consec_faults = ?, last_seen=? WHERE worker_id=?",
                    (cur_consec, now, worker_id),
                )

            new_status = job["status"]
            if job["kind"] == "sprt":
                if job["status"] == "draining":
                    new_status = self._finalize_draining_if_ready_locked(job_id, now)
                elif applied_non_fault_count > 0 and job_active:
                    new_status = self._advance_sprt_prefix_locked(
                        job_id, cfg, json.loads(job["summary_json"]), now, keep_paused=was_paused
                    )
            elif job["kind"] == "spsa":
                if job["status"] == "draining":
                    new_status = self._finalize_draining_if_ready_locked(job_id, now)
                elif applied_spsa and job_active:
                    new_status = self._apply_spsa_updates_locked(
                        job_id, str(job["name"]), cfg, json.loads(job["summary_json"]), applied_spsa, now, keep_paused=was_paused
                    )
            elif job["kind"] == "tournament":
                if job["status"] == "draining":
                    new_status = self._finalize_draining_if_ready_locked(job_id, now)
                elif applied_non_fault_count > 0 and job_active:
                    batch_has_anom = any(
                        isinstance(r, dict) and bool(r.get("anomalies")) for r in results
                    )
                    new_status = self._recompute_tournament_locked(
                        job_id,
                        cfg,
                        now,
                        prev_summary=json.loads(job["summary_json"]),
                        batch_has_anom=batch_has_anom,
                        keep_paused=was_paused,
                    )
            if new_status in ("running", "draining"):
                self._tick_job_active_time_locked(job_id, now)
            elif new_status in ("H1_ACCEPTED", "H0_REJECTED", "INCONCLUSIVE", "COMPLETED", "INVALID", "CANCELLED"):
                self._tick_job_active_time_locked(job_id, now, force_stop=True)

        self._flush_notifications()
        # Rolling-upgrade compatibility (P1-01): legacy workers without 'pause_resume' capability
        # treat any status other than ('running', 'draining') as permanently cancelled. Keep their
        # response status as 'running' while DB stays 'paused' so they never poison _cancel_jobs!
        reported_status = "running" if (new_status == "paused" and not worker_supports_pause) else new_status
        return {
            "accepted": accepted,
            "duplicates": duplicates,
            "rejected": rejected,
            "job_status": reported_status,
        }

    def _apply_spsa_updates_locked(
        self,
        job_id: str,
        job_name: str,
        cfg: dict[str, Any],
        summary: dict[str, Any],
        applied_items: list[tuple[int, dict[str, Any]]],
        now: float,
        *,
        keep_paused: bool = False,
    ) -> str:
        params = cfg["params"]
        theta: dict[str, float] = {p["name"]: float(summary["theta"][p["name"]]) for p in params}
        avg_sum: dict[str, float] = {p["name"]: float(summary.get("avg_tail_sum", {}).get(p["name"], 0.0)) for p in params}
        avg_sq_sum: dict[str, float] = {p["name"]: float(summary.get("avg_tail_sq_sum", {}).get(p["name"], 0.0)) for p in params}
        avg_cnt = int(summary.get("avg_tail_count", 0))
        updates_done = int(summary.get("updates_done", 0))
        pairs_done = int(summary.get("pairs_done", 0))
        tot_w = int(summary.get("total_wins", 0))
        tot_d = int(summary.get("total_draws", 0))
        tot_l = int(summary.get("total_losses", 0))
        total_batches = max(1, int(cfg["total_batches"]))
        tail_start = int(cfg.get("tail_start_update", max(1, int(round(total_batches * 0.75)))))
        schedule = str(cfg.get("schedule") or "legacy").strip().lower()
        c_mult = float(cfg.get("c_mult", 1.0))
        lr = float(cfg.get("lr", 0.20))
        r_end = float(cfg.get("r_end", 0.005))
        alpha_exp = float(cfg.get("alpha_exp", 0.602))
        gamma_exp = float(cfg.get("gamma_exp", 0.101))
        a_const = float(cfg.get("A", max(10.0, 0.1 * total_batches)))

        has_snr_accum = (
            isinstance(summary.get("sig_sum"), dict)
            and isinstance(summary.get("sig_sq_sum"), dict)
            and isinstance(summary.get("noise_var_sum"), dict)
        )
        if has_snr_accum:
            sig_sum: dict[str, float] = {p["name"]: float(summary["sig_sum"].get(p["name"], 0.0)) for p in params}
            sig_sq_sum: dict[str, float] = {p["name"]: float(summary["sig_sq_sum"].get(p["name"], 0.0)) for p in params}
            noise_var_sum: dict[str, float] = {p["name"]: float(summary["noise_var_sum"].get(p["name"], 0.0)) for p in params}
        else:
            sig_sum = {p["name"]: 0.0 for p in params}
            sig_sq_sum = {p["name"]: 0.0 for p in params}
            noise_var_sum = {p["name"]: 0.0 for p in params}
            # Backfill exact SNR accumulators when resuming a pre-upgrade SQLite job mid-run (P2-01).
            if updates_done > 0:
                hist_rows = self.conn.execute(
                    """
                    SELECT u.update_idx, u.wins, u.draws, u.losses, t.payload_json
                    FROM spsa_updates u
                    LEFT JOIN tasks t ON t.job_id = u.job_id AND t.task_idx = u.task_idx
                    WHERE u.job_id = ?
                    ORDER BY u.update_idx ASC
                    """,
                    (job_id,),
                ).fetchall()
                for hr in hist_rows:
                    h_upd = int(hr["update_idx"])
                    h_pl = json.loads(hr["payload_json"]) if hr["payload_json"] else {}
                    h_delta = h_pl.get("delta") or {}
                    h_w, h_d, h_l = int(hr["wins"]), int(hr["draws"]), int(hr["losses"])
                    h_net = float(h_w - h_l)
                    h_diff = h_net / float(max(1, h_w + h_d + h_l))
                    if schedule == "fishtest":
                        h_k = min(max(1, int(h_pl.get("k_claim") or h_upd)), total_batches)
                        h_ak = ((a_const + float(total_batches)) / (a_const + float(h_k))) ** alpha_exp
                        h_ck = max(1e-6, float(h_pl.get("ck_scale") or ((float(total_batches) / float(h_k)) ** gamma_exp)))
                        for p in params:
                            nm = p["name"]
                            d_i = float(h_delta.get(nm, 1.0))
                            if d_i == 0.0:
                                continue
                            sv = h_diff * d_i
                            sig_sum[nm] += sv
                            sig_sq_sum[nm] += sv * sv
                            g_i = r_end * (float(p["step"]) * c_mult) * (h_ak / h_ck)
                            noise_var_sum[nm] += (g_i * h_net) ** 2
                    else:
                        h_ak = ((a_const + 1.0) / (a_const + float(h_upd))) ** alpha_exp
                        for p in params:
                            nm = p["name"]
                            d_i = float(h_delta.get(nm, 1.0))
                            if d_i == 0.0:
                                continue
                            sv = h_diff * d_i
                            sig_sum[nm] += sv
                            sig_sq_sum[nm] += sv * sv
                            g_i = lr * float(p["step"]) * c_mult * h_ak
                            noise_var_sum[nm] += (g_i * h_diff) ** 2

        for tidx, res in applied_items:
            prow = self.conn.execute(
                "SELECT payload_json FROM tasks WHERE job_id=? AND task_idx=?", (job_id, tidx)
            ).fetchone()
            payload = json.loads(prow["payload_json"]) if (prow and prow["payload_json"]) else {}
            delta = payload.get("delta") or {}
            w = int(res["wins"])
            d = int(res["draws"])
            l = int(res["losses"])
            p_cnt = int(res["spsa_pairs"])
            tot_games = max(1, w + d + l)
            net_wins = float(w - l)
            diff = net_wins / float(tot_games)

            updates_done += 1
            pairs_done += p_cnt
            tot_w += w
            tot_d += d
            tot_l += l

            if schedule == "fishtest":
                # Use the claim-time iteration index k_claim for both c_k and a_k (matching Stockfish Fishtest).
                k_claim = int(payload.get("k_claim") or updates_done)
                k_eff = min(max(1, k_claim), total_batches)
                ak_scale = ((a_const + float(total_batches)) / (a_const + float(k_eff))) ** alpha_exp
                ck_denom = float(payload.get("ck_scale") or ((float(total_batches) / float(k_eff)) ** gamma_exp))
                ck_denom = max(1e-6, ck_denom)
                for p in params:
                    name = p["name"]
                    d_i = float(delta.get(name, 1.0))
                    if d_i == 0.0:
                        continue
                    c_end_i = float(p["step"]) * c_mult
                    gain_i = r_end * c_end_i * (ak_scale / ck_denom)
                    step_size = gain_i * net_wins / d_i
                    theta[name] = min(max(theta[name] + step_size, float(p["min"])), float(p["max"]))
                    sig_val = diff * d_i
                    sig_sum[name] += sig_val
                    sig_sq_sum[name] += sig_val * sig_val
                    noise_var_sum[name] += (gain_i * net_wins) ** 2
            else:
                ak_scale = ((a_const + 1.0) / (a_const + float(updates_done))) ** alpha_exp
                for p in params:
                    name = p["name"]
                    d_i = float(delta.get(name, 1.0))
                    if d_i == 0.0:
                        continue
                    gain_i = lr * float(p["step"]) * c_mult * ak_scale
                    step_size = gain_i * diff / d_i
                    theta[name] = min(max(theta[name] + step_size, float(p["min"])), float(p["max"]))
                    sig_val = diff * d_i
                    sig_sum[name] += sig_val
                    sig_sq_sum[name] += sig_val * sig_val
                    noise_var_sum[name] += (gain_i * diff) ** 2

            if updates_done >= tail_start:
                avg_cnt += 1
                for p in params:
                    name = p["name"]
                    v = theta[name]
                    avg_sum[name] += v
                    avg_sq_sum[name] += v * v

            theta_int = {p["name"]: int(round(theta[p["name"]])) for p in params}
            if avg_cnt > 0:
                avg_int = {p["name"]: int(round(avg_sum[p["name"]] / avg_cnt)) for p in params}
            else:
                avg_int = dict(theta_int)

            self.conn.execute(
                """
                INSERT OR REPLACE INTO spsa_updates
                    (job_id, update_idx, task_idx, completed_at, pairs, wins, draws, losses, diff, theta_json, avg_json)
                VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                """,
                (
                    job_id,
                    updates_done,
                    tidx,
                    now,
                    p_cnt,
                    w,
                    d,
                    l,
                    round(diff, 4),
                    json.dumps({p["name"]: round(theta[p["name"]], 3) for p in params}),
                    json.dumps(avg_int),
                ),
            )

        theta_int = {p["name"]: int(round(theta[p["name"]])) for p in params}
        std_tail: dict[str, float] = {}
        avg_mean: dict[str, float] = {}
        if avg_cnt > 0:
            avg_int = {}
            for p in params:
                name = p["name"]
                mean = avg_sum[name] / avg_cnt
                var = max(0.0, avg_sq_sum[name] / avg_cnt - mean * mean)
                avg_mean[name] = mean
                avg_int[name] = int(round(mean))
                std_tail[name] = round(math.sqrt(var), 2)
        else:
            avg_int = dict(theta_int)
            avg_mean = {p["name"]: theta[p["name"]] for p in params}
            std_tail = {p["name"]: 0.0 for p in params}

        param_stats: dict[str, dict[str, Any]] = {}
        elo_per_diff = 800.0 / math.log(10.0)  # ≈ 347.44 Elo per unit of (W-L)/N around 50%
        for p in params:
            name = p["name"]
            init_f = float(p["initial"])
            init_i = int(round(init_f))
            if updates_done >= 2:
                mean_sig = sig_sum[name] / float(updates_done)
                var_sig = max(0.0, (sig_sq_sum[name] - float(updates_done) * mean_sig * mean_sig) / float(updates_done - 1))
                se_sig = math.sqrt(var_sig / float(updates_done))
                if se_sig > 1e-12:
                    t_stat = mean_sig / se_sig
                elif abs(mean_sig) > 1e-12:
                    t_stat = math.copysign(99.99, mean_sig)
                else:
                    t_stat = 0.0
            elif updates_done == 1:
                mean_sig = sig_sum[name]
                se_sig = 0.0
                t_stat = 0.0
            else:
                mean_sig = 0.0
                se_sig = 0.0
                t_stat = 0.0
            rw_sigma = math.sqrt(max(0.0, noise_var_sum[name]))
            drift_z = ((avg_mean[name] - init_f) / rw_sigma) if rw_sigma > 0.0 else 0.0
            param_stats[name] = {
                "delta": int(avg_int[name] - init_i),
                "elo_signal": round(elo_per_diff * mean_sig, 2),
                "elo_err95": round(1.96 * elo_per_diff * se_sig, 2),
                "t_stat": round(t_stat, 2),
                "rw_sigma": round(rw_sigma, 2),
                "drift_z": round(drift_z, 2),
                "significant": bool(abs(t_stat) >= 1.5 or abs(drift_z) >= 1.5),
            }

        new_summary: dict[str, Any] = {
            **summary,
            "updates_done": updates_done,
            "total_batches": total_batches,
            "pairs_done": pairs_done,
            "total_pairs": int(cfg["total_pairs"]),
            "total_wins": tot_w,
            "total_draws": tot_d,
            "total_losses": tot_l,
            "theta": {p["name"]: round(theta[p["name"]], 4) for p in params},
            "theta_int": theta_int,
            "avg_tail_sum": avg_sum,
            "avg_tail_sq_sum": avg_sq_sum,
            "avg_tail_count": avg_cnt,
            "avg_tail_int": avg_int,
            "std_tail": std_tail,
            "sig_sum": sig_sum,
            "sig_sq_sum": sig_sq_sum,
            "noise_var_sum": noise_var_sum,
            "param_stats": param_stats,
            "spsa_schedule_applied_update": updates_done,
            "cpp_snippet": build_spsa_cpp_snippet(cfg["rule"], params, avg_int, param_stats),
        }

        if updates_done >= total_batches:
            self.conn.execute(
                "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                "WHERE job_id=? AND state='pending'",
                (job_id,),
            )
            in_flight, unreconciled = self._count_unreconciled_leases_locked(job_id)
            if in_flight > 0 or unreconciled > 0:
                self.conn.execute(
                    "UPDATE jobs SET status='draining', pending_decision='COMPLETED', "
                    "draining_since=COALESCE(draining_since, ?), summary_json=? WHERE job_id=?",
                    (now, json.dumps(new_summary), job_id),
                )
                return "draining"
            self.conn.execute(
                "UPDATE jobs SET status='COMPLETED', pending_decision='COMPLETED', summary_json=?, finished_at=? WHERE job_id=?",
                (json.dumps(new_summary), now, job_id),
            )
            spawned = self._maybe_trigger_followup_locked(job_id, "spsa", "COMPLETED", cfg, new_summary, now)
            self._queue_job_terminal_notification_locked(job_id, job_name, "spsa", "COMPLETED", new_summary, spawned)
            self._update_fleet_idle_locked(now)
            return "COMPLETED"

        next_st = "paused" if keep_paused else "running"
        self.conn.execute(
            "UPDATE jobs SET status=?, summary_json=? WHERE job_id=?",
            (next_st, json.dumps(new_summary), job_id),
        )
        return next_st

    def _advance_sprt_prefix_locked(
        self,
        job_id: str,
        cfg: dict[str, Any],
        summary: dict[str, Any],
        now: float,
        *,
        keep_paused: bool = False,
    ) -> str:
        """Incrementally advance scored SPRT prefix from persisted state in O(newly_completed)."""
        if summary.get("prefix_frozen"):
            return self._finalize_draining_if_ready_locked(job_id, now)

        old_prefix = int(summary.get("prefix_pairs", 0))
        prefix = old_prefix
        ptnml = list(summary.get("scored_pentanomial") or summary.get("sprt", {}).get("pentanomial") or [0, 0, 0, 0, 0])
        wins = int(summary.get("scored_wins", summary.get("sprt", {}).get("wins", 0)))
        draws = int(summary.get("scored_draws", summary.get("sprt", {}).get("draws", 0)))
        losses = int(summary.get("scored_losses", summary.get("sprt", {}).get("losses", 0)))
        anom_ev_counts = dict(summary.get("anomaly_event_counts") or {"high": 0, "warn": 0})
        saw_new_anom = False

        min_pairs = max(1, int(cfg.get("min_pairs", 20)))
        max_pairs = int(cfg["max_pairs"])
        new_traj: list[tuple[str, int, float, float, float]] = []
        decision: str | None = None
        last_stats = None

        # Stream lazily from the primary-key index (job_id, task_idx) and stop at
        # the very first gap so each submission reads O(newly_completed) rows.
        cur = self.conn.execute(
            "SELECT task_idx, state, result_json FROM tasks WHERE job_id=? AND task_idx >= ? ORDER BY task_idx ASC",
            (job_id, prefix),
        )
        try:
            for r in cur:
                if r["state"] != "done" or int(r["task_idx"]) != prefix:
                    break
                res = json.loads(r["result_json"])
                pb = int(res["pair_bin"])
                ptnml[pb] += 1
                wins += int(res["wins"])
                draws += int(res["draws"])
                losses += int(res["losses"])
                if isinstance(res.get("anomalies"), list):
                    for ev in res["anomalies"]:
                        sev = ev.get("severity") if isinstance(ev, dict) else None
                        if sev in ("high", "warn"):
                            anom_ev_counts[sev] = int(anom_ev_counts.get(sev, 0)) + 1
                            saw_new_anom = True
                prefix += 1

                last_stats = mt.compute_pentanomial_sprt(
                    ptnml, wins, draws, losses, cfg["elo0"], cfg["elo1"], cfg["alpha"], cfg["beta"]
                )
                new_traj.append(
                    (job_id, prefix, round(last_stats.llr, 4), round(last_stats.elo, 3), round(last_stats.elo_err95, 3))
                )
                if prefix >= min_pairs and last_stats.status in ("H1_ACCEPTED", "H0_REJECTED"):
                    decision = last_stats.status
                    break
        finally:
            cur.close()

        if not new_traj:
            return "paused" if keep_paused else "running"

        self.conn.executemany(
            "INSERT OR REPLACE INTO job_trajectory (job_id, prefix_pairs, llr, elo, elo_err95) VALUES (?, ?, ?, ?, ?)",
            new_traj,
        )
        assert last_stats is not None
        if decision is None and prefix >= max_pairs:
            if prefix >= min_pairs and last_stats.status in ("H1_ACCEPTED", "H0_REJECTED"):
                decision = last_stats.status
            else:
                decision = "INCONCLUSIVE"

        anom_summary = dict(summary.get("anomaly_summary") or {"high": 0, "warn": 0})
        anom_version = summary.get("anomaly_summary_version")
        if (
            decision is not None
            or saw_new_anom
            or anom_version != ANOMALY_SUMMARY_VERSION
            or (prefix // 50) > (old_prefix // 50)
        ):
            done_rows = self.conn.execute(
                "SELECT task_idx, matchup_id, pair_idx, opening_id, opening_moves_json, result_json "
                "FROM tasks WHERE job_id=? AND state='done'",
                (job_id,),
            ).fetchall()
            full_anoms = analyze_cluster_job_anomalies("sprt", cfg, summary, done_rows)
            anom_summary = {"high": full_anoms["high_count"], "warn": full_anoms["warn_count"]}

        new_summary = {
            "sprt": dataclasses.asdict(last_stats),
            "prefix_pairs": prefix,
            "prefix_frozen": decision is not None,
            "scored_pentanomial": ptnml,
            "scored_wins": wins,
            "scored_draws": draws,
            "scored_losses": losses,
            "anomaly_event_counts": anom_ev_counts,
            "anomaly_summary": anom_summary,
            "anomaly_summary_version": ANOMALY_SUMMARY_VERSION,
        }
        if int(summary.get("community_faults", 0)) > 0:
            new_summary["community_faults"] = int(summary["community_faults"])
        if int(summary.get("elastic_reclaimed_leases", 0)) > 0:
            new_summary["elastic_reclaimed_leases"] = int(summary["elastic_reclaimed_leases"])

        if decision is not None:
            # Stop dispatching new tasks immediately, and hold in 'draining' until EVERY
            # in-flight AND prior expired lease has been reconciled fault-free!
            self.conn.execute(
                "UPDATE tasks SET state='cancelled', lease_worker=NULL, lease_expires_at=NULL "
                "WHERE job_id=? AND state='pending'",
                (job_id,),
            )
            in_flight, unreconciled = self._count_unreconciled_leases_locked(job_id)
            if in_flight > 0 or unreconciled > 0:
                self.conn.execute(
                    "UPDATE jobs SET status='draining', pending_decision=?, draining_since=COALESCE(draining_since, ?), "
                    "summary_json=? WHERE job_id=?",
                    (decision, now, json.dumps(new_summary), job_id),
                )
                return "draining"
            self.conn.execute(
                "UPDATE jobs SET status=?, pending_decision=?, summary_json=?, finished_at=? WHERE job_id=?",
                (decision, decision, json.dumps(new_summary), now, job_id),
            )
            jname_row = self.conn.execute("SELECT name FROM jobs WHERE job_id=?", (job_id,)).fetchone()
            jname = str(jname_row["name"]) if jname_row else job_id
            spawned = self._maybe_trigger_followup_locked(job_id, "sprt", decision, cfg, new_summary, now)
            self._queue_job_terminal_notification_locked(job_id, jname, "sprt", decision, new_summary, spawned)
            self._update_fleet_idle_locked(now)
            return decision

        next_st = "paused" if keep_paused else "running"
        self.conn.execute(
            "UPDATE jobs SET status=?, summary_json=? WHERE job_id=?",
            (next_st, json.dumps(new_summary), job_id),
        )
        return next_st

    def _recompute_tournament_locked(
        self,
        job_id: str,
        cfg: dict[str, Any],
        now: float,
        *,
        prev_summary: dict[str, Any] | None = None,
        batch_has_anom: bool = False,
        keep_paused: bool = False,
    ) -> str:
        participants = cfg["participants"]
        matchup_defs = cfg["matchups"]
        agg: dict[int, dict[str, Any]] = {}
        for m in matchup_defs:
            mid = int(m["matchup_id"])
            agg[mid] = {
                "matchup_id": mid,
                "p1": int(m["p1"]),
                "p2": int(m["p2"]),
                "p1_label": participants[int(m["p1"])]["label"],
                "p2_label": participants[int(m["p2"])]["label"],
                "pairs": 0,
                "games": 0,
                "p1_wins": 0,
                "draws": 0,
                "p2_wins": 0,
                "pentanomial": [0, 0, 0, 0, 0],
            }

        rows = self.conn.execute(
            "SELECT task_idx, matchup_id, pair_idx, opening_id, opening_moves_json, state, result_json "
            "FROM tasks WHERE job_id=?",
            (job_id,),
        ).fetchall()
        total = len(rows)
        done = 0
        parsed_done_rows: list[dict[str, Any]] = []
        for r in rows:
            if r["state"] != "done":
                continue
            done += 1
            res = json.loads(r["result_json"])
            parsed_done_rows.append(
                {
                    "task_idx": r["task_idx"],
                    "matchup_id": r["matchup_id"],
                    "pair_idx": r["pair_idx"],
                    "opening_id": r["opening_id"],
                    "opening_moves_json": r["opening_moves_json"],
                    "result_json": res,
                }
            )
            m = agg[int(r["matchup_id"])]
            m["pairs"] += 1
            m["games"] += 2
            m["p1_wins"] += int(res["wins"])
            m["draws"] += int(res["draws"])
            m["p2_wins"] += int(res["losses"])
            m["pentanomial"][int(res["pair_bin"])] += 1

        matchups_out = []
        for mid in sorted(agg):
            m = agg[mid]
            st = mt.compute_pentanomial_sprt(
                m["pentanomial"], m["p1_wins"], m["draws"], m["p2_wins"], 0.0, 10.0
            )
            m["score"] = round(st.score, 6)
            m["elo"] = round(st.elo, 2)
            m["elo_err95"] = round(st.elo_err95, 2)
            matchups_out.append(m)

        rankings = compute_bradley_terry(participants, matchups_out)
        summary: dict[str, Any] = {"rankings": rankings, "matchups": matchups_out}
        if isinstance(prev_summary, dict):
            if int(prev_summary.get("community_faults", 0)) > 0:
                summary["community_faults"] = int(prev_summary["community_faults"])
            if int(prev_summary.get("elastic_reclaimed_leases", 0)) > 0:
                summary["elastic_reclaimed_leases"] = int(prev_summary["elastic_reclaimed_leases"])
        finished = total > 0 and done >= total
        prev_anom = prev_summary.get("anomaly_summary") if isinstance(prev_summary, dict) else None
        prev_anom_ver = prev_summary.get("anomaly_summary_version") if isinstance(prev_summary, dict) else None
        prev_checked = int(prev_summary.get("anomaly_checked_done", 0)) if isinstance(prev_summary, dict) else 0
        if (
            finished
            or batch_has_anom
            or prev_anom is None
            or prev_anom_ver != ANOMALY_SUMMARY_VERSION
            or (done // 50) > (prev_checked // 50)
        ):
            anoms = analyze_cluster_job_anomalies("tournament", cfg, summary, parsed_done_rows)
            summary["anomaly_summary"] = {"high": anoms["high_count"], "warn": anoms["warn_count"]}
            summary["anomaly_checked_done"] = done
        else:
            summary["anomaly_summary"] = dict(prev_anom)
            summary["anomaly_checked_done"] = prev_checked
        summary["anomaly_summary_version"] = ANOMALY_SUMMARY_VERSION
        if finished:
            in_flight, unreconciled = self._count_unreconciled_leases_locked(job_id)
            if in_flight > 0 or unreconciled > 0:
                self.conn.execute(
                    "UPDATE jobs SET status='draining', pending_decision='COMPLETED', "
                    "draining_since=COALESCE(draining_since, ?), summary_json=? WHERE job_id=?",
                    (now, json.dumps(summary), job_id),
                )
                return "draining"
            self.conn.execute(
                "UPDATE jobs SET status='COMPLETED', pending_decision='COMPLETED', summary_json=?, finished_at=? "
                "WHERE job_id=?",
                (json.dumps(summary), now, job_id),
            )
            jname_row = self.conn.execute("SELECT name FROM jobs WHERE job_id=?", (job_id,)).fetchone()
            jname = str(jname_row["name"]) if jname_row else job_id
            self._queue_job_terminal_notification_locked(job_id, jname, "tournament", "COMPLETED", summary)
            self._update_fleet_idle_locked(now)
            return "COMPLETED"
        next_st = "paused" if keep_paused else "running"
        self.conn.execute(
            "UPDATE jobs SET status=?, summary_json=? WHERE job_id=?",
            (next_st, json.dumps(summary), job_id),
        )
        return next_st

    # -- Read Views (Dashboard & CLI) --

    def _worker_breakdown_from_rows(
        self, rows: list[Any], w_names: dict[str, str]
    ) -> list[dict[str, Any]]:
        by_w: dict[str, dict[str, Any]] = {}
        for r in rows:
            rj = r["result_json"]
            res = json.loads(rj) if isinstance(rj, str) else rj
            if not isinstance(res, dict) or res.get("fault"):
                continue
            wid = str(res.get("worker_id") or "unknown")
            b = by_w.setdefault(
                wid,
                {
                    "worker_id": wid,
                    "worker_name": w_names.get(wid, wid),
                    "pairs": 0,
                    "wins": 0,
                    "draws": 0,
                    "losses": 0,
                    "nps_vals": [],
                    "tc_scales": [],
                    "db": [],
                    "dc": [],
                },
            )
            b["pairs"] += int(res.get("spsa_pairs") or 1)
            b["wins"] += int(res.get("wins", 0))
            b["draws"] += int(res.get("draws", 0))
            b["losses"] += int(res.get("losses", 0))
            if res.get("worker_nps"):
                b["nps_vals"].append(float(res["worker_nps"]))
            if res.get("tc_scale"):
                b["tc_scales"].append(float(res["tc_scale"]))
            if res.get("avg_depth_a") is not None:
                b["db"].append(float(res["avg_depth_a"]))
            if res.get("avg_depth_b") is not None:
                b["dc"].append(float(res["avg_depth_b"]))

        out = []
        for b in by_w.values():
            out.append(
                {
                    "worker_id": b["worker_id"],
                    "worker_name": b["worker_name"],
                    "pairs": b["pairs"],
                    "wins": b["wins"],
                    "draws": b["draws"],
                    "losses": b["losses"],
                    "median_nps": int(sum(b["nps_vals"]) / len(b["nps_vals"])) if b["nps_vals"] else 0,
                    "tc_scale": round(sum(b["tc_scales"]) / len(b["tc_scales"]), 4) if b["tc_scales"] else 1.0,
                    "avg_depth_base": round(sum(b["db"]) / len(b["db"]), 2) if b["db"] else None,
                    "avg_depth_cand": round(sum(b["dc"]) / len(b["dc"]), 2) if b["dc"] else None,
                }
            )
        out.sort(key=lambda x: (-x["pairs"], x["worker_name"]))
        return out

    @classmethod
    def _count_compatible_online_workers(
        cls,
        job_kind: str,
        cfg: dict[str, Any],
        required_threads: int,
        online_worker_rows: list[sqlite3.Row],
    ) -> int:
        req_t = max(1, int(required_threads))
        compat = 0
        for w in online_worker_rows:
            if (
                str(w["trust_level"] or "trusted") == "community"
                and int(w["consec_faults"] or 0) >= COMMUNITY_FAULT_QUARANTINE_THRESHOLD
            ):
                continue
            if int(w["max_threads"] or 1) < req_t:
                continue
            caps_raw = w["capabilities_json"]
            shas_raw = w["nnue_sha256s_json"]
            lbd_raw = w["local_bin_digests_json"]
            if caps_raw is not None or shas_raw is not None or lbd_raw is not None:
                try:
                    w_caps = json.loads(caps_raw) if caps_raw is not None else None
                except Exception:
                    w_caps = None
                try:
                    w_shas = json.loads(shas_raw) if shas_raw is not None else None
                except Exception:
                    w_shas = None
                try:
                    w_lbd = json.loads(lbd_raw) if lbd_raw is not None else None
                except Exception:
                    w_lbd = None
                w_plat = f"{w['platform']}/{w['arch']}"
                if not cls._worker_can_run_job(
                    job_kind,
                    cfg,
                    worker_platform=w_plat,
                    has_nnue=(bool(w_shas) if w_shas is not None else None),
                    nnue_sha256=(w_shas[0] if isinstance(w_shas, list) and w_shas else None),
                    nnue_sha256s=(w_shas if isinstance(w_shas, list) else None),
                    local_bin_digests=(w_lbd if isinstance(w_lbd, dict) else {}),
                    worker_capabilities=(w_caps if isinstance(w_caps, list) else None),
                ):
                    continue
            else:
                # Worker has no reported capability/binary metadata: still reject external-engine jobs
                # unless matching local_bin_digests were reported.
                if not cls._worker_can_run_job(
                    job_kind,
                    cfg,
                    worker_platform=f"{w['platform']}/{w['arch']}",
                    has_nnue=None,
                    nnue_sha256=None,
                    nnue_sha256s=None,
                    local_bin_digests={},
                    worker_capabilities=None,
                ):
                    continue
            compat += 1
        return compat

    @staticmethod
    def _classify_job_compute_state(
        status: str,
        active_leased: int,
        online_workers: int,
        compatible_online_workers: int,
    ) -> tuple[str, str | None]:
        if status == "paused":
            return "paused", "manual_pause"
        if status not in ("queued", "running", "draining"):
            return "terminal", None
        if active_leased > 0:
            return "active", None
        if online_workers == 0:
            return "waiting_cpu", "no_online_workers"
        if compatible_online_workers == 0:
            return "waiting_cpu", "no_compatible_workers"
        if status == "queued":
            return "queued", None
        return "active", None

    def get_overview(self) -> dict[str, Any]:
        now = utc_now()
        with self._tx():
            self._reclaim_expired_locked(now)
            w_rows = self.conn.execute("SELECT * FROM workers ORDER BY last_seen DESC").fetchall()
            leased_by_w = {
                str(r["lease_worker"]): int(r["c"])
                for r in self.conn.execute(
                    "SELECT lease_worker, COUNT(*) AS c FROM tasks "
                    "WHERE state='leased' AND lease_worker IS NOT NULL GROUP BY lease_worker"
                ).fetchall()
            }
            workers = []
            online_worker_rows: list[sqlite3.Row] = []
            contrib_agg: dict[str, dict[str, Any]] = {}
            online_w = busy_slots = total_slots = total_threads = 0
            for w in w_rows:
                wid = str(w["worker_id"])
                age = max(0.0, now - float(w["last_seen"]))
                leased_cnt = leased_by_w.get(wid, 0)
                contributor = (str(w["contributor"] or "").strip()) or str(w["name"])
                trust_level = str(w["trust_level"] or "trusted")
                fault_count = int(w["fault_count"] or 0)
                consec_faults = int(w["consec_faults"] or 0)
                compute_s = max(0.0, float(w["compute_seconds"] or 0.0))
                is_online = age <= DEFAULT_WORKER_STALE_S
                if is_online:
                    live_st = "busy" if int(w["busy_slots"]) > 0 else "online"
                    online_w += 1
                    busy_slots += int(w["busy_slots"])
                    total_slots += int(w["slots"])
                    total_threads += int(w["max_threads"])
                    online_worker_rows.append(w)
                elif age <= DEFAULT_WORKER_STALE_S * 4:
                    live_st = "stale"
                else:
                    live_st = "offline"
                quarantined = (
                    trust_level == "community" and consec_faults >= COMMUNITY_FAULT_QUARANTINE_THRESHOLD
                )
                workers.append(
                    {
                        "worker_id": wid,
                        "name": w["name"],
                        "contributor": contributor,
                        "trust_level": trust_level,
                        "fault_count": fault_count,
                        "consec_faults": consec_faults,
                        "quarantined": quarantined,
                        "platform": w["platform"],
                        "arch": w["arch"],
                        "isa": w["isa"],
                        "cpu_count": w["cpu_count"],
                        "max_threads": w["max_threads"],
                        "slots": w["slots"],
                        "busy_slots": w["busy_slots"] if is_online else 0,
                        "current_job_id": w["current_job_id"] if is_online else None,
                        "last_nps": w["last_nps"],
                        "pairs_done": w["pairs_done"],
                        "compute_seconds": round(compute_s, 1),
                        "age_s": round(age, 1),
                        "live_status": live_st,
                        "leased_tasks": leased_cnt,
                        "deletable": age > DEFAULT_WORKER_STALE_S and leased_cnt == 0,
                    }
                )
                cb = contrib_agg.setdefault(
                    contributor,
                    {
                        "contributor": contributor,
                        "online_workers": 0,
                        "total_workers": 0,
                        "online_slots": 0,
                        "busy_slots": 0,
                        "online_threads": 0,
                        "pairs_done": 0,
                        "compute_seconds": 0.0,
                        "last_seen": 0.0,
                    },
                )
                cb["total_workers"] += 1
                cb["pairs_done"] += int(w["pairs_done"] or 0)
                cb["compute_seconds"] += compute_s
                cb["last_seen"] = max(float(cb["last_seen"]), float(w["last_seen"]))
                if is_online:
                    cb["online_workers"] += 1
                    cb["online_slots"] += int(w["slots"])
                    cb["busy_slots"] += int(w["busy_slots"])
                    cb["online_threads"] += int(w["max_threads"])

            contributors = [
                {
                    "contributor": cb["contributor"],
                    "online_workers": cb["online_workers"],
                    "total_workers": cb["total_workers"],
                    "online_slots": cb["online_slots"],
                    "busy_slots": cb["busy_slots"],
                    "online_threads": cb["online_threads"],
                    "pairs_done": cb["pairs_done"],
                    "compute_seconds": round(cb["compute_seconds"], 1),
                    "age_s": round(max(0.0, now - float(cb["last_seen"])), 1),
                }
                for cb in contrib_agg.values()
            ]
            contributors.sort(key=lambda c: (-c["pairs_done"], -c["online_slots"], c["contributor"]))

            recent_non_spsa = int(
                self.conn.execute(
                    "SELECT COUNT(*) AS c FROM tasks t JOIN jobs j ON j.job_id=t.job_id "
                    "WHERE t.state='done' AND j.kind != 'spsa' AND t.completed_at >= ?",
                    (now - 300.0,),
                ).fetchone()["c"]
            )
            recent_spsa = int(
                self.conn.execute(
                    "SELECT COALESCE(SUM(pairs), 0) AS c FROM spsa_updates WHERE completed_at >= ?",
                    (now - 300.0,),
                ).fetchone()["c"]
            )
            recent_pairs = recent_non_spsa + recent_spsa
            total_non_spsa = int(
                self.conn.execute(
                    "SELECT COUNT(*) AS c FROM tasks t JOIN jobs j ON j.job_id=t.job_id "
                    "WHERE t.state='done' AND j.kind != 'spsa'"
                ).fetchone()["c"]
            )
            total_spsa = int(
                self.conn.execute(
                    "SELECT COALESCE(SUM(pairs), 0) AS c FROM spsa_updates"
                ).fetchone()["c"]
            )
            total_pairs_done = total_non_spsa + total_spsa

            tc_rows = self.conn.execute(
                "SELECT job_id, state, COUNT(*) AS c FROM tasks GROUP BY job_id, state"
            ).fetchall()
            tcounts: dict[str, dict[str, int]] = {}
            for r in tc_rows:
                tcounts.setdefault(r["job_id"], {})[r["state"]] = int(r["c"])
            active_leased_by_job = {
                str(r["job_id"]): int(r["c"])
                for r in self.conn.execute(
                    "SELECT job_id, COUNT(*) AS c FROM tasks "
                    "WHERE state='leased' AND (lease_expires_at IS NULL OR lease_expires_at >= ?) "
                    "GROUP BY job_id",
                    (now,),
                ).fetchall()
            }

            j_rows = self.conn.execute("SELECT * FROM jobs ORDER BY created_at DESC LIMIT 50").fetchall()
            jobs = []
            running_jobs = queued_jobs = paused_jobs = waiting_cpu_jobs = 0
            for j in j_rows:
                jid = j["job_id"]
                cfg = json.loads(j["config_json"])
                sm = json.loads(j["summary_json"])
                cs = tcounts.get(jid, {})
                done_t = cs.get("done", 0)
                leased_t = cs.get("leased", 0)
                active_leased_t = active_leased_by_job.get(jid, 0)
                total_t = sum(cs.values())
                if j["status"] in ("running", "draining"):
                    running_jobs += 1
                    active_s = self._tick_job_active_time_locked(jid, now)
                else:
                    active_s = max(0.0, float(j["active_seconds"] or 0.0))
                    if j["status"] == "queued":
                        queued_jobs += 1
                    elif j["status"] == "paused":
                        paused_jobs += 1
                compat_online = self._count_compatible_online_workers(
                    str(j["kind"]), cfg, int(j["required_threads"] or 1), online_worker_rows
                )
                compute_state, wait_reason = self._classify_job_compute_state(
                    str(j["status"]), active_leased_t, online_w, compat_online
                )
                if compute_state == "waiting_cpu":
                    waiting_cpu_jobs += 1
                if j["kind"] in ("sprt", "spsa"):
                    t_label = f"{cfg.get('threads', 1)}T"
                else:
                    ts = sorted({int(p.get("threads", 1)) for p in cfg["participants"]})
                    t_label = "/".join(f"{t}T" for t in ts)
                entry = {
                    "job_id": jid,
                    "name": j["name"],
                    "kind": j["kind"],
                    "rule": mt.normalize_rule(cfg.get("rule")),
                    "status": j["status"],
                    "compute_state": compute_state,
                    "wait_reason": wait_reason,
                    "compatible_online_workers": compat_online,
                    "draining_policy": self._effective_draining_policy(cfg),
                    "active_seconds": round(active_s, 1),
                    "paused_at": utc_iso(j["paused_at"]) if j["paused_at"] else None,
                    "budget_label": format_budget_label(cfg),
                    "threads_label": t_label,
                    "done_tasks": done_t,
                    "leased_tasks": leased_t,
                    "total_tasks": total_t,
                    "deletable": j["status"] not in ("running", "queued", "paused", "draining")
                    and active_leased_t == 0,
                    "created_at": utc_iso(j["created_at"]),
                    "anomaly_summary": sm.get("anomaly_summary"),
                    "parent_job_id": cfg.get("parent_job_id"),
                    "spawned_job_id": sm.get("spawned_job_id"),
                    "has_follow_up": bool(cfg.get("follow_up")),
                    "follow_up_preset": (
                        cfg["follow_up"].get("preset")
                        if isinstance(cfg.get("follow_up"), dict)
                        else None
                    ),
                }
                if j["kind"] == "sprt":
                    entry["sprt"] = sm.get("sprt")
                elif j["kind"] == "spsa":
                    p_cnt = len(cfg.get("params") or [])
                    entry["spsa"] = {
                        "updates_done": int(sm.get("updates_done", 0)),
                        "total_batches": int(sm.get("total_batches", cfg.get("total_batches", 0))),
                        "pairs_done": int(sm.get("pairs_done", 0)),
                        "total_pairs": int(sm.get("total_pairs", cfg.get("total_pairs", 0))),
                        "param_count": p_cnt,
                        "params_count": p_cnt,
                        "avg_tail_count": int(sm.get("avg_tail_count", 0)),
                    }
                else:
                    rks = sm.get("rankings") or []
                    entry["leader"] = rks[0] if rks else None
                jobs.append(entry)

            fleet = self._update_fleet_idle_locked(now)
            fleet["waiting_cpu_jobs"] = waiting_cpu_jobs
            fleet["paused_jobs"] = paused_jobs
            fleet["waiting_for_cpu"] = bool(waiting_cpu_jobs > 0)

        self._flush_notifications()
        return {
            "server_host": socket.gethostname(),
            "server_time": utc_iso(now),
            "python_version": platform.python_version(),
            "draining_policy": self.draining_policy,
            "weight_artifacts": self.list_weight_artifacts(),
            "fleet": fleet,
            "stats": {
                "online_workers": online_w,
                "total_workers": len(workers),
                "busy_slots": busy_slots,
                "total_slots": total_slots,
                "total_threads": total_threads,
                "pairs_per_min": round(recent_pairs / 5.0, 2),
                "running_jobs": running_jobs,
                "queued_jobs": queued_jobs,
                "paused_jobs": paused_jobs,
                "waiting_cpu_jobs": waiting_cpu_jobs,
                "total_contributors": len(contributors),
                "total_pairs_done": total_pairs_done,
            },
            "jobs": jobs,
            "workers": workers,
            "contributors": contributors,
        }

    def get_job_detail(self, job_id: str) -> dict[str, Any]:
        now = utc_now()
        with self._tx():
            self._reclaim_expired_locked(now)
            j = self.conn.execute("SELECT * FROM jobs WHERE job_id=?", (job_id,)).fetchone()
            if not j:
                raise JobNotFoundError(f"job not found: {job_id}")
            cfg = json.loads(j["config_json"])
            sm = json.loads(j["summary_json"])
            cs_rows = self.conn.execute(
                "SELECT state, COUNT(*) AS c FROM tasks WHERE job_id=? GROUP BY state", (job_id,)
            ).fetchall()
            cs = {r["state"]: int(r["c"]) for r in cs_rows}
            active_leased = int(
                self.conn.execute(
                    "SELECT COUNT(*) AS c FROM tasks WHERE job_id=? AND state='leased' "
                    "AND (lease_expires_at IS NULL OR lease_expires_at >= ?)",
                    (job_id, now),
                ).fetchone()["c"]
            )
            online_worker_rows = self.conn.execute(
                "SELECT * FROM workers WHERE last_seen >= ?",
                (now - DEFAULT_WORKER_STALE_S,),
            ).fetchall()
            compat_online = self._count_compatible_online_workers(
                str(j["kind"]), cfg, int(j["required_threads"] or 1), online_worker_rows
            )
            compute_state, wait_reason = self._classify_job_compute_state(
                str(j["status"]), active_leased, len(online_worker_rows), compat_online
            )
            active_s = (
                self._tick_job_active_time_locked(job_id, now)
                if j["status"] in ("running", "draining")
                else max(0.0, float(j["active_seconds"] or 0.0))
            )
            w_names = {
                r["worker_id"]: r["name"]
                for r in self.conn.execute("SELECT worker_id, name FROM workers").fetchall()
            }
            done_rows = self.conn.execute(
                "SELECT task_idx, matchup_id, pair_idx, opening_id, opening_moves_json, result_json "
                "FROM tasks WHERE job_id=? AND state='done'",
                (job_id,),
            ).fetchall()
            parsed_done_rows = [
                {
                    "task_idx": r["task_idx"],
                    "matchup_id": r["matchup_id"],
                    "pair_idx": r["pair_idx"],
                    "opening_id": r["opening_id"],
                    "opening_moves_json": r["opening_moves_json"],
                    "result_json": json.loads(r["result_json"]),
                }
                for r in done_rows
                if r["result_json"]
            ]
            if j["kind"] == "spsa":
                anomalies = {"high_count": 0, "warn_count": 0, "total_warnings": 0, "warnings": [], "game_events": []}
            else:
                anomalies = analyze_cluster_job_anomalies(
                    str(j["kind"]), cfg, sm, parsed_done_rows, worker_names=w_names
                )
            parent_jid = cfg.get("parent_job_id")
            spawned_jid = sm.get("spawned_job_id")
            parent_job_exists = (
                self.conn.execute("SELECT 1 FROM jobs WHERE job_id=?", (str(parent_jid),)).fetchone() is not None
                if parent_jid
                else None
            )
            spawned_job_exists = (
                self.conn.execute("SELECT 1 FROM jobs WHERE job_id=?", (str(spawned_jid),)).fetchone() is not None
                if spawned_jid
                else None
            )
            out: dict[str, Any] = {
                "job_id": job_id,
                "name": j["name"],
                "kind": j["kind"],
                "rule": mt.normalize_rule(cfg.get("rule")),
                "status": j["status"],
                "compute_state": compute_state,
                "wait_reason": wait_reason,
                "compatible_online_workers": compat_online,
                "draining_policy": self._effective_draining_policy(cfg),
                "active_seconds": round(active_s, 1),
                "paused_at": utc_iso(j["paused_at"]) if j["paused_at"] else None,
                "pending_decision": j["pending_decision"],
                "fault_reason": j["fault_reason"],
                "elastic_reclaimed_leases": int(sm.get("elastic_reclaimed_leases", 0)),
                "community_faults": int(sm.get("community_faults", 0)),
                "parent_job_id": parent_jid,
                "parent_job_exists": parent_job_exists,
                "spawned_job_id": spawned_jid,
                "spawned_job_exists": spawned_job_exists,
                "budget_label": format_budget_label(cfg),
                "draw_label": mt.format_draw_adjudication(cfg.get("draw_adjudication")),
                "win_label": mt.format_win_adjudication(cfg.get("win_adjudication")),
                "done_tasks": cs.get("done", 0),
                "leased_tasks": cs.get("leased", 0),
                "total_tasks": sum(cs.values()),
                "deletable": j["status"] not in ("running", "queued", "paused", "draining") and active_leased == 0,
                "created_at": utc_iso(j["created_at"]),
                "started_at": utc_iso(j["started_at"]) if j["started_at"] else None,
                "finished_at": utc_iso(j["finished_at"]) if j["finished_at"] else None,
                "config": cfg,
                "worker_breakdown": self._worker_breakdown_from_rows(parsed_done_rows, w_names),
                "anomalies": anomalies,
                "anomaly_summary": {"high": anomalies["high_count"], "warn": anomalies["warn_count"]},
            }
            if j["kind"] == "sprt":
                trows = self.conn.execute(
                    "SELECT prefix_pairs, llr, elo, elo_err95 FROM job_trajectory WHERE job_id=? ORDER BY prefix_pairs ASC",
                    (job_id,),
                ).fetchall()
                traj = [[r["prefix_pairs"], r["llr"], r["elo"], r["elo_err95"]] for r in trows]
                if len(traj) > 400:
                    step = max(1, len(traj) // 350)
                    traj = traj[::step] + ([traj[-1]] if traj[-1] != traj[::step][-1] else [])
                out["sprt"] = sm["sprt"]
                out["prefix_pairs"] = sm.get("prefix_pairs", 0)
                out["trajectory"] = traj
            elif j["kind"] == "spsa":
                urows = self.conn.execute(
                    "SELECT update_idx, pairs, wins, draws, losses, diff, theta_json, avg_json "
                    "FROM spsa_updates WHERE job_id=? ORDER BY update_idx ASC",
                    (job_id,),
                ).fetchall()
                spsa_traj = [
                    {
                        "k": int(r["update_idx"]),
                        "update": int(r["update_idx"]),
                        "diff": float(r["diff"]),
                        "theta": json.loads(r["theta_json"]),
                        "avg": json.loads(r["avg_json"]),
                    }
                    for r in urows
                ]
                if len(spsa_traj) > 250:
                    step = max(1, len(spsa_traj) // 220)
                    sampled = spsa_traj[::step]
                    if sampled[-1]["update"] != spsa_traj[-1]["update"]:
                        sampled.append(spsa_traj[-1])
                    spsa_traj = sampled
                out["spsa"] = sm
                out["spsa_trajectory"] = spsa_traj
            else:
                out["tournament"] = sm
            return out


# ---------------------------------------------------------------------------
# HTTP Coordinator Server
# ---------------------------------------------------------------------------

class ClusterHTTPServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True
    request_queue_size = 64

    def __init__(
        self,
        addr: tuple[str, int],
        store: ClusterStore,
        token: str | None,
        *,
        worker_token: str | None = None,
    ):
        self.store = store
        self.token = (token or "").strip()
        self.worker_token = (worker_token or "").strip()
        if not is_loopback_host(addr[0]) and not self.token:
            raise ValueError(
                f"Refusing to bind non-loopback host {addr[0]!r} without a Bearer token "
                "(--token or MOMOKU_CLUSTER_TOKEN)"
            )
        if self.worker_token and not self.token:
            raise ValueError(
                "--worker-token requires an admin --token (or MOMOKU_CLUSTER_TOKEN) "
                "so admin endpoints remain protected"
            )
        if self.worker_token and hmac.compare_digest(self.worker_token, self.token):
            raise ValueError("--worker-token must differ from admin --token")
        self.dashboard_html = DASHBOARD_TEMPLATE.read_text(encoding="utf-8")
        super().__init__(addr, ClusterRequestHandler)


class ClusterRequestHandler(BaseHTTPRequestHandler):
    server: ClusterHTTPServer  # type: ignore[assignment]

    def setup(self) -> None:
        try:
            self.request.settimeout(30.0)
        except Exception:
            pass
        super().setup()

    def log_message(self, fmt: str, *args: Any) -> None:
        if os.environ.get("DEBUG_CLUSTER") == "1":
            super().log_message(fmt, *args)

    def _send_json(self, code: int, data: Any) -> None:
        body = json.dumps(data, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def _send_html(self, html: str) -> None:
        body = html.encode("utf-8")
        self.send_response(HTTPStatus.OK)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-cache")
        self.end_headers()
        self.wfile.write(body)

    def _drain_small_body(self) -> None:
        # Drain small unread POST bodies before closing so Windows/TCP clients
        # reliably receive the 401/403 response instead of a socket RST (WinError 10053).
        try:
            length = int(self.headers.get("Content-Length", "0"))
            if 0 < length <= 65536:
                self.rfile.read(length)
        except Exception:
            pass

    def _authenticate(self, required_role: str = "admin") -> dict[str, Any] | None:
        admin_tok = self.server.token
        if not admin_tok:
            return {"role": "admin", "trust_level": "trusted", "contributor": None}
        auth = self.headers.get("Authorization", "")
        ctx: dict[str, Any] | None = None
        if auth.startswith("Bearer "):
            got = auth[7:].strip()
            if got:
                if hmac.compare_digest(got, admin_tok):
                    ctx = {"role": "admin", "trust_level": "trusted", "contributor": None}
                elif self.server.worker_token and hmac.compare_digest(got, self.server.worker_token):
                    ctx = {"role": "worker", "trust_level": "trusted", "contributor": None}
                else:
                    kinfo = self.server.store.authenticate_contributor_key(got)
                    if kinfo is not None:
                        ctx = {
                            "role": "worker",
                            "trust_level": kinfo["trust_level"],
                            "contributor": kinfo["contributor"],
                            "key_id": kinfo["key_id"],
                        }
        if ctx is None:
            self._drain_small_body()
            self._send_json(HTTPStatus.UNAUTHORIZED, {"error": "unauthorized: valid Bearer token required"})
            return None
        if required_role == "admin" and ctx["role"] != "admin":
            self._drain_small_body()
            self._send_json(HTTPStatus.FORBIDDEN, {"error": "forbidden: admin token required"})
            return None
        return ctx

    def _check_auth(self) -> bool:
        return self._authenticate("admin") is not None

    def _send_weight_artifact(self, sha256: str) -> None:
        info = self.server.store.get_weight_artifact(sha256)
        if not info:
            self._send_json(HTTPStatus.NOT_FOUND, {"error": f"weight artifact not found: {sha256}"})
            return
        p: Path = info["path"]
        try:
            size = int(p.stat().st_size)
            raw_fname = str(info["filename"])
            suffix = ".bin.lz4" if raw_fname.endswith(".bin.lz4") else ".bin"
            ascii_fname = "".join(ch if (ch.isascii() and (ch.isalnum() or ch in "._-")) else "_" for ch in raw_fname).strip("._")
            if not ascii_fname or not (ascii_fname.endswith(".bin.lz4") or ascii_fname.endswith(".bin")):
                ascii_fname = f"{info['sha256']}{suffix}"
            encoded_fname = urlparse.quote(raw_fname, safe="")
            self.send_response(HTTPStatus.OK)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(size))
            self.send_header("X-Content-SHA256", info["sha256"])
            self.send_header(
                "Content-Disposition",
                f'attachment; filename="{ascii_fname}"; filename*=UTF-8\'\'{encoded_fname}',
            )
            self.send_header("Cache-Control", "public, max-age=31536000, immutable")
            self.end_headers()
            with p.open("rb") as fh:
                while True:
                    chunk = fh.read(65536)
                    if not chunk:
                        break
                    self.wfile.write(chunk)
        except OSError as exc:
            self._send_json(HTTPStatus.INTERNAL_SERVER_ERROR, {"error": f"failed to read weight artifact: {exc}"})

    def _read_json(self) -> dict[str, Any]:
        raw_len = self.headers.get("Content-Length", "0")
        try:
            length = int(raw_len)
        except ValueError as exc:
            raise ValueError(f"invalid Content-Length: {raw_len!r}") from exc
        if length < 0:
            raise ValueError(f"negative Content-Length: {length}")
        if length > 8 * 1024 * 1024:
            raise ValueError("payload too large")
        raw = self.rfile.read(length) if length > 0 else b"{}"
        try:
            parsed = json.loads(raw.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as exc:
            raise ValueError(f"invalid JSON payload: {exc}") from exc
        if not isinstance(parsed, dict):
            raise ValueError(f"JSON payload must be an object, got {type(parsed).__name__}")
        return parsed

    def do_GET(self) -> None:
        parsed = urlparse.urlparse(self.path)
        path = parsed.path
        try:
            if path in ("/", "/index.html"):
                self._send_html(self.server.dashboard_html)
            elif path == "/api/health":
                self._send_json(
                    HTTPStatus.OK,
                    {
                        "ok": True,
                        "time": utc_iso(),
                        "protocol_version": COORDINATOR_PROTOCOL_VERSION,
                        "capabilities": list(COORDINATOR_CAPABILITIES),
                        "draining_policy": self.server.store.draining_policy,
                        "auth_roles_enabled": bool(self.server.worker_token),
                        "weight_artifacts_count": len(self.server.store.list_weight_artifacts()),
                    },
                )
            elif path == "/api/overview":
                self._send_json(HTTPStatus.OK, self.server.store.get_overview())
            elif path == "/api/keys":
                if self._authenticate("admin") is None:
                    return
                self._send_json(HTTPStatus.OK, {"keys": self.server.store.list_contributor_keys()})
            elif path == "/api/artifacts/weights":
                if self._authenticate("worker") is None:
                    return
                self._send_json(HTTPStatus.OK, {"weights": self.server.store.list_weight_artifacts()})
            elif path.startswith("/api/artifacts/weights/"):
                if self._authenticate("worker") is None:
                    return
                raw_sha = path[len("/api/artifacts/weights/"):]
                if not raw_sha or "/" in raw_sha:
                    self._send_json(HTTPStatus.NOT_FOUND, {"error": "not found"})
                else:
                    self._send_weight_artifact(urlparse.unquote(raw_sha))
            elif path.startswith("/api/jobs/"):
                jid = urlparse.unquote(path[len("/api/jobs/"):]).strip("/")
                self._send_json(HTTPStatus.OK, self.server.store.get_job_detail(jid))
            else:
                self._send_json(HTTPStatus.NOT_FOUND, {"error": "not found"})
        except JobNotFoundError as e:
            self._send_json(HTTPStatus.NOT_FOUND, {"error": str(e)})
        except Exception as e:
            self._send_json(HTTPStatus.INTERNAL_SERVER_ERROR, {"error": str(e)})

    def do_POST(self) -> None:
        parsed = urlparse.urlparse(self.path)
        path = parsed.path
        is_worker_route = path in (
            "/api/workers/heartbeat",
            "/api/tasks/claim",
            "/api/tasks/submit",
            "/api/tasks/release",
        )
        auth = self._authenticate("worker" if is_worker_route else "admin")
        if auth is None:
            return
        try:
            if path == "/api/artifacts/weights":
                raw_len = self.headers.get("Content-Length", "")
                try:
                    length = int(raw_len)
                except ValueError as exc:
                    raise ValueError(f"invalid Content-Length: {raw_len!r}") from exc
                if length <= 0:
                    raise ValueError("weight artifact upload requires positive Content-Length")
                if length > MAX_WEIGHT_ARTIFACT_BYTES:
                    self._send_json(
                        HTTPStatus.REQUEST_ENTITY_TOO_LARGE,
                        {"error": f"weight artifact exceeds max size ({MAX_WEIGHT_ARTIFACT_BYTES} bytes)"},
                    )
                    return
                chunks: list[bytes] = []
                remaining = length
                while remaining > 0:
                    chunk = self.rfile.read(min(remaining, 1024 * 1024))
                    if not chunk:
                        break
                    chunks.append(chunk)
                    remaining -= len(chunk)
                raw_bytes = b"".join(chunks)
                if len(raw_bytes) != length:
                    raise ValueError(f"truncated weight upload: expected {length} bytes, got {len(raw_bytes)}")
                qs = urlparse.parse_qs(parsed.query)
                raw_fname = self.headers.get("X-Weight-Filename") or (qs.get("filename", [""])[0])
                fname = urlparse.unquote(str(raw_fname))
                expected_sha = self.headers.get("X-Content-SHA256")
                out = self.server.store.register_weight_artifact(
                    filename=fname,
                    data=raw_bytes,
                    expected_sha256=expected_sha,
                )
                status = HTTPStatus.OK if out.get("already_present") else HTTPStatus.CREATED
                self._send_json(status, out)
                return

            payload = self._read_json()
            if path == "/api/jobs":
                kind = str(payload.get("kind") or "sprt")
                if kind == "sprt":
                    out = self.server.store.create_sprt_job(payload)
                elif kind == "spsa":
                    out = self.server.store.create_spsa_job(payload)
                elif kind == "tournament":
                    out = self.server.store.create_tournament_job(payload)
                else:
                    raise ValueError(f"unsupported job kind: {kind!r}")
                self._send_json(HTTPStatus.CREATED, out)
            elif path.startswith("/api/jobs/") and path.endswith("/pause"):
                jid = urlparse.unquote(path[len("/api/jobs/"):-len("/pause")]).strip("/")
                self._send_json(HTTPStatus.OK, self.server.store.pause_job(jid))
            elif path.startswith("/api/jobs/") and path.endswith("/resume"):
                jid = urlparse.unquote(path[len("/api/jobs/"):-len("/resume")]).strip("/")
                self._send_json(HTTPStatus.OK, self.server.store.resume_job(jid))
            elif path.startswith("/api/jobs/") and path.endswith("/cancel"):
                jid = urlparse.unquote(path[len("/api/jobs/"):-len("/cancel")]).strip("/")
                self._send_json(HTTPStatus.OK, self.server.store.cancel_job(jid))
            elif path.startswith("/api/jobs/") and path.endswith("/delete"):
                raw_jid = path[len("/api/jobs/"):-len("/delete")]
                if not raw_jid or "/" in raw_jid:
                    self._send_json(HTTPStatus.NOT_FOUND, {"error": "not found"})
                else:
                    jid = urlparse.unquote(raw_jid)
                    self._send_json(HTTPStatus.OK, self.server.store.delete_job(jid))
            elif path == "/api/keys":
                out = self.server.store.create_contributor_key(
                    contributor=str(payload.get("contributor") or ""),
                    trust_level=str(payload.get("trust_level") or "trusted"),
                )
                self._send_json(HTTPStatus.CREATED, out)
            elif path.startswith("/api/keys/") and path.endswith("/revoke"):
                raw_kid = path[len("/api/keys/"):-len("/revoke")]
                if not raw_kid or "/" in raw_kid:
                    self._send_json(HTTPStatus.NOT_FOUND, {"error": "not found"})
                else:
                    kid = urlparse.unquote(raw_kid)
                    self._send_json(HTTPStatus.OK, self.server.store.revoke_contributor_key(kid))
            elif path == "/api/workers/heartbeat":
                self._send_json(
                    HTTPStatus.OK,
                    self.server.store.upsert_worker_heartbeat(
                        payload,
                        auth_contributor=auth.get("contributor"),
                        auth_trust_level=auth.get("trust_level"),
                    ),
                )
            elif path == "/api/workers/prune":
                self._send_json(HTTPStatus.OK, self.server.store.prune_offline_workers())
            elif path.startswith("/api/workers/") and path.endswith("/delete"):
                raw_wid = path[len("/api/workers/"):-len("/delete")]
                if not raw_wid or "/" in raw_wid:
                    self._send_json(HTTPStatus.NOT_FOUND, {"error": "not found"})
                else:
                    wid = urlparse.unquote(raw_wid)
                    self._send_json(HTTPStatus.OK, self.server.store.delete_worker(wid))
            elif path == "/api/tasks/claim":
                raw_caps = payload.get("capabilities")
                worker_caps = [str(c) for c in raw_caps] if isinstance(raw_caps, list) else []
                raw_shas = payload.get("nnue_sha256s")
                worker_shas = [str(s) for s in raw_shas] if isinstance(raw_shas, list) else None
                out = self.server.store.claim_tasks(
                    worker_id=str(payload["worker_id"]),
                    max_tasks=int(payload.get("max_tasks", 2)),
                    max_threads=int(payload.get("max_threads", 1)),
                    worker_platform=payload.get("worker_platform"),
                    has_nnue=payload.get("has_nnue"),
                    nnue_sha256=payload.get("nnue_sha256"),
                    nnue_sha256s=worker_shas,
                    local_bin_digests=payload.get("local_bin_digests"),
                    skip_job_ids=payload.get("skip_job_ids"),
                    worker_capabilities=worker_caps,
                    only_job_id=payload.get("only_job_id"),
                    worker_slots=(int(payload["slots"]) if is_exact_int(payload.get("slots")) else None),
                    auth_contributor=auth.get("contributor"),
                    auth_trust_level=auth.get("trust_level"),
                )
                self._send_json(HTTPStatus.OK, out)
            elif path == "/api/tasks/submit":
                raw_results = payload.get("results", [])
                if not isinstance(raw_results, list):
                    raise ValueError("results must be a JSON array")
                out = self.server.store.submit_results(
                    worker_id=str(payload["worker_id"]),
                    job_id=str(payload["job_id"]),
                    results=raw_results,
                    auth_contributor=auth.get("contributor"),
                    auth_trust_level=auth.get("trust_level"),
                )
                self._send_json(HTTPStatus.OK, out)
            elif path == "/api/tasks/release":
                rel_out = self.server.store.release_tasks_ex(
                    worker_id=str(payload["worker_id"]),
                    job_id=payload.get("job_id"),
                    task_indices=payload.get("task_indices"),
                    auth_contributor=auth.get("contributor"),
                    only_if_paused=bool(payload.get("only_if_paused", False)),
                )
                self._send_json(HTTPStatus.OK, rel_out)
            else:
                self._send_json(HTTPStatus.NOT_FOUND, {"error": "not found"})
        except PermissionError as e:
            self._send_json(HTTPStatus.FORBIDDEN, {"error": str(e)})
        except (JobNotFoundError, WorkerNotFoundError, KeyNotFoundError) as e:
            self._send_json(HTTPStatus.NOT_FOUND, {"error": str(e)})
        except (ValueError, KeyError, TypeError, FileNotFoundError, WeightUploadDisabledError) as e:
            self._send_json(HTTPStatus.BAD_REQUEST, {"error": str(e)})
        except (sqlite3.IntegrityError, WorkerActiveError, JobActiveError) as e:
            self._send_json(HTTPStatus.CONFLICT, {"error": str(e)})
        except Exception as e:
            self._send_json(HTTPStatus.INTERNAL_SERVER_ERROR, {"error": str(e)})

    def do_DELETE(self) -> None:
        if self._authenticate("admin") is None:
            return
        parsed = urlparse.urlparse(self.path)
        path = parsed.path
        try:
            if path.startswith("/api/workers/"):
                raw_wid = path[len("/api/workers/"):]
                if not raw_wid or "/" in raw_wid:
                    self._send_json(HTTPStatus.NOT_FOUND, {"error": "not found"})
                    return
                wid = urlparse.unquote(raw_wid)
                self._send_json(HTTPStatus.OK, self.server.store.delete_worker(wid))
            elif path.startswith("/api/jobs/"):
                raw_jid = path[len("/api/jobs/"):]
                if not raw_jid or "/" in raw_jid:
                    self._send_json(HTTPStatus.NOT_FOUND, {"error": "not found"})
                    return
                jid = urlparse.unquote(raw_jid)
                self._send_json(HTTPStatus.OK, self.server.store.delete_job(jid))
            elif path.startswith("/api/keys/"):
                raw_kid = path[len("/api/keys/"):]
                if not raw_kid or "/" in raw_kid:
                    self._send_json(HTTPStatus.NOT_FOUND, {"error": "not found"})
                    return
                kid = urlparse.unquote(raw_kid)
                self._send_json(HTTPStatus.OK, self.server.store.revoke_contributor_key(kid))
            else:
                self._send_json(HTTPStatus.NOT_FOUND, {"error": "not found"})
        except (WorkerNotFoundError, JobNotFoundError, KeyNotFoundError) as e:
            self._send_json(HTTPStatus.NOT_FOUND, {"error": str(e)})
        except ValueError as e:
            self._send_json(HTTPStatus.BAD_REQUEST, {"error": str(e)})
        except (WorkerActiveError, JobActiveError) as e:
            self._send_json(HTTPStatus.CONFLICT, {"error": str(e)})
        except Exception as e:
            self._send_json(HTTPStatus.INTERNAL_SERVER_ERROR, {"error": str(e)})


# ---------------------------------------------------------------------------
# HTTP Client Helper
# ---------------------------------------------------------------------------

def http_json(
    server_url: str, path: str, method: str = "GET", payload: dict[str, Any] | None = None,
    token: str | None = None, timeout: float = 30.0
) -> dict[str, Any]:
    url = server_url.rstrip("/") + path
    data = json.dumps(payload).encode("utf-8") if payload is not None else None
    headers = {"Accept": "application/json"}
    if data is not None:
        headers["Content-Type"] = "application/json"
    if token:
        headers["Authorization"] = f"Bearer {token}"
    req = urlrequest.Request(url, data=data, headers=headers, method=method)
    try:
        with urlrequest.urlopen(req, timeout=timeout) as resp:
            return json.loads(resp.read().decode("utf-8"))
    except urlerror.HTTPError as e:
        body = e.read().decode("utf-8", errors="replace")
        raise HTTPClientError(e.code, f"{method} {path} failed ({e.code}): {body}", body) from e


def http_upload_weight(
    server_url: str,
    weight_path: Path,
    token: str | None = None,
    *,
    expected_sha256: str | None = None,
    timeout: float = 120.0,
) -> dict[str, Any]:
    """Upload a verified .bin/.bin.lz4 NNUE weight to Coordinator POST /api/artifacts/weights."""
    p = weight_path.expanduser().resolve()
    if not p.is_file():
        raise FileNotFoundError(f"NNUE weight file not found: {p}")
    size = int(p.stat().st_size)
    if size <= 0:
        raise ValueError(f"NNUE weight file is empty: {p}")
    if size > MAX_WEIGHT_ARTIFACT_BYTES:
        raise ValueError(f"NNUE weight file {p} exceeds max upload size ({MAX_WEIGHT_ARTIFACT_BYTES} bytes)")
    raw = p.read_bytes()
    sha = hashlib.sha256(raw).hexdigest().lower()
    if expected_sha256 is not None:
        exp = str(expected_sha256).strip().lower()
        if not SHA256_RE.fullmatch(exp):
            raise ValueError(f"invalid expected_sha256 for upload {p.name}: {expected_sha256!r}")
        if sha != exp:
            raise ValueError(
                f"NNUE weight file {p} changed before upload (pinned {exp}, actual {sha}); aborting job submission"
            )
    url = server_url.rstrip("/") + "/api/artifacts/weights"
    headers = {
        "Accept": "application/json",
        "Content-Type": "application/octet-stream",
        "Content-Length": str(len(raw)),
        "X-Weight-Filename": urlparse.quote(p.name, safe=""),
        "X-Content-SHA256": sha,
    }
    if token:
        headers["Authorization"] = f"Bearer {token}"
    req = urlrequest.Request(url, data=raw, headers=headers, method="POST")
    try:
        with urlrequest.urlopen(req, timeout=timeout) as resp:
            out = json.loads(resp.read().decode("utf-8"))
    except urlerror.HTTPError as e:
        body = e.read().decode("utf-8", errors="replace")
        raise HTTPClientError(e.code, f"POST /api/artifacts/weights failed ({e.code}): {body}", body) from e
    got_sha = str(out.get("sha256") or "").strip().lower()
    if got_sha != sha:
        raise RuntimeError(f"Coordinator returned unexpected sha256 {got_sha!r} for uploaded weight {p.name} ({sha})")
    return out


# ---------------------------------------------------------------------------
# Cross-Platform Worker Engine Builder & Runner
# ---------------------------------------------------------------------------

class WorkerEngineManager:
    """Resolves pinned git commits or local binaries into cached executables across Linux/Windows/macOS."""

    def __init__(
        self,
        repo_dir: Path,
        work_dir: Path,
        preset: str,
        local_bins: dict[str, Path],
        build_jobs: int,
        keep_builds: bool = False,
    ):
        self.repo_dir = repo_dir.resolve()
        self.work_dir = work_dir.resolve()
        self.work_dir.mkdir(parents=True, exist_ok=True)
        self.bin_cache_dir = self.work_dir / "bins"
        self.bin_cache_dir.mkdir(parents=True, exist_ok=True)
        self.preset = default_worker_preset() if preset == "auto" else preset
        self.local_bins = local_bins
        self.build_jobs = max(1, build_jobs)
        self.keep_builds = keep_builds
        self._build_lock = threading.Lock()
        self._commit_cache: dict[str, tuple[Path, str]] = {}

    def _build_worktree(self, wt: Path) -> Path:
        subprocess.run(["cmake", "--preset", self.preset], cwd=str(wt), check=True)
        subprocess.run(
            ["cmake", "--build", "--preset", f"{self.preset}-build", "-j", str(self.build_jobs)],
            cwd=str(wt), check=True,
        )
        return mt.built_engine_path(wt, self.preset)

    def resolve(
        self,
        ref: str,
        commit: str | None = None,
        label: str = "",
        *,
        engine_kind: str = "git",
        allowed_sha256: dict[str, list[str]] | None = None,
    ) -> tuple[Path, str, str]:
        """Return (binary_path, sha256, source_descriptor).

        Strictly separates `git` jobs (always built/cached by verified 40-char commit SHA,
        ignoring generic `--local-bin` overrides) from explicit `external` jobs (verified
        against platform-scoped `allowed_sha256` digests).
        """
        eff_kind = str(engine_kind or "git").strip().lower()
        with self._build_lock:
            if eff_kind == "external":
                p: Path | None = None
                if label and label in self.local_bins:
                    p = self.local_bins[label]
                elif ref in self.local_bins:
                    p = self.local_bins[ref]
                else:
                    direct = Path(ref)
                    if direct.is_file():
                        p = direct.resolve()
                if p is None or not p.is_file():
                    raise RuntimeError(
                        f"external engine {label or ref!r} not available; pass --local-bin {label or ref}=/path/to/bin"
                    )
                actual_sha = mt.sha256_file(p)
                worker_plat = f"{platform.system()}/{platform.machine()}"
                if not is_allowed_external_sha256(allowed_sha256, actual_sha, worker_plat):
                    raise RuntimeError(
                        f"external engine {label or ref!r} ({p}) sha256={actual_sha} is not allowed for {worker_plat}"
                    )
                tag = label or ref
                return p, actual_sha, f"external:{tag}:{actual_sha[:12]}"

            if eff_kind != "git":
                raise RuntimeError(f"unsupported engine_kind {eff_kind!r}")

            # Git-pinned engine: NEVER allow generic `--local-bin` overrides to hijack a commit!
            target_ref = (commit or ref).strip()
            sha = resolve_git_commit(target_ref, self.repo_dir, require_local_object=True)
            if not sha:
                subprocess.run(
                    ["git", "-C", str(self.repo_dir), "fetch", "--all", "--prune"],
                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False,
                )
                sha = resolve_git_commit(target_ref, self.repo_dir, require_local_object=True)
            if not sha and FULL_COMMIT_RE.fullmatch(target_ref):
                subprocess.run(
                    ["git", "-C", str(self.repo_dir), "fetch", "origin", target_ref],
                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False,
                )
                sha = resolve_git_commit(target_ref, self.repo_dir, require_local_object=True)
            if not sha:
                raise RuntimeError(
                    f"git commit {target_ref!r} not found in {self.repo_dir} even after git fetch"
                )
            if commit and sha != commit.lower():
                raise RuntimeError(f"resolved commit {sha} does not match pinned commit {commit}")

            ext = ".exe" if sys.platform == "win32" else ""
            safe_preset = re.sub(r"[^A-Za-z0-9_.-]+", "_", self.preset)
            cached = self.bin_cache_dir / f"momoku_{sha}_{safe_preset}{ext}"
            meta_path = self.bin_cache_dir / f"momoku_{sha}_{safe_preset}.meta.json"

            def _quarantine_cached(bin_file: Path, sidecar: Path) -> None:
                q_dir = self.bin_cache_dir / "quarantine"
                try:
                    q_dir.mkdir(parents=True, exist_ok=True)
                    if bin_file.is_file():
                        os.replace(bin_file, q_dir / f"{bin_file.name}.{time.time_ns()}.bad")
                except OSError:
                    try:
                        bin_file.unlink(missing_ok=True)
                    except OSError:
                        pass
                try:
                    sidecar.unlink(missing_ok=True)
                except OSError:
                    pass

            def _read_verified_sidecar(sidecar: Path) -> str | None:
                if not sidecar.is_file():
                    return None
                try:
                    m = json.loads(sidecar.read_text(encoding="utf-8"))
                except Exception:
                    return None
                if (
                    isinstance(m, dict)
                    and m.get("schema") == "momoku-git-bin-v1"
                    and str(m.get("commit") or "").lower() == sha
                    and m.get("preset") == self.preset
                    and isinstance(m.get("sha256"), str)
                    and SHA256_RE.fullmatch(m["sha256"])
                ):
                    return m["sha256"].lower()
                return None

            if sha in self._commit_cache:
                p_cached, h_cached = self._commit_cache[sha]
                sidecar_sha = _read_verified_sidecar(meta_path)
                if p_cached.is_file():
                    actual_cached = mt.sha256_file(p_cached).lower()
                    if actual_cached != h_cached.lower() or (sidecar_sha is not None and sidecar_sha != h_cached.lower()):
                        self._commit_cache.pop(sha, None)
                        _quarantine_cached(p_cached, meta_path)
                        raise RuntimeError(
                            f"cached git binary {p_cached} mutated on disk for {sha} "
                            f"({h_cached} -> {actual_cached}); quarantined"
                        )
                    return p_cached, h_cached, f"git:{sha}"
                self._commit_cache.pop(sha, None)

            if cached.is_file():
                expected_sha = _read_verified_sidecar(meta_path)
                if expected_sha is None:
                    # Refuse to trust an unattested cold-cache binary; quarantine and rebuild from git.
                    _quarantine_cached(cached, meta_path)
                else:
                    actual_sha = mt.sha256_file(cached).lower()
                    if actual_sha != expected_sha:
                        _quarantine_cached(cached, meta_path)
                        raise RuntimeError(
                            f"cold-cached git binary {cached} mutated on disk for {sha} "
                            f"({expected_sha} -> {actual_sha}); quarantined"
                        )
                    self._commit_cache[sha] = (cached, actual_sha)
                    return cached, actual_sha, f"git:{sha}"

            wt = self.work_dir / f"wt_{sha[:12]}_{safe_preset}"
            if wt.exists():
                subprocess.run(
                    ["git", "-C", str(self.repo_dir), "worktree", "remove", "--force", str(wt)],
                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False,
                )
                shutil.rmtree(wt, ignore_errors=True)
            subprocess.run(
                ["git", "-C", str(self.repo_dir), "worktree", "prune"],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False,
            )
            subprocess.run(
                ["git", "-C", str(self.repo_dir), "worktree", "add", "--detach", str(wt), sha],
                check=True, stdout=subprocess.DEVNULL,
            )
            try:
                built = self._build_worktree(wt)
                if not built or not built.is_file():
                    raise RuntimeError(f"built engine binary not found in {wt} for preset {self.preset}")
                tmp_dst = cached.with_suffix(cached.suffix + ".tmp")
                shutil.copy2(built, tmp_dst)
                os.replace(tmp_dst, cached)
            finally:
                if not self.keep_builds:
                    subprocess.run(
                        ["git", "-C", str(self.repo_dir), "worktree", "remove", "--force", str(wt)],
                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False,
                    )
                    shutil.rmtree(wt, ignore_errors=True)

            h = mt.sha256_file(cached).lower()
            meta_payload = {
                "schema": "momoku-git-bin-v1",
                "commit": sha,
                "preset": self.preset,
                "sha256": h,
                "size": cached.stat().st_size,
            }
            tmp_meta = meta_path.with_suffix(".json.tmp")
            tmp_meta.write_text(json.dumps(meta_payload, indent=2) + "\n", encoding="utf-8")
            os.replace(tmp_meta, meta_path)
            self._commit_cache[sha] = (cached, h)
            return cached, h, f"git:{sha}"


def summarize_game_telemetry(game: dict[str, Any]) -> tuple[float | None, int | None]:
    search = game.get("search") or []
    depths = [int(s["depth"]) for s in search if s.get("depth")]
    tot_nodes = sum(int(s.get("nodes") or 0) for s in search)
    tot_ms = sum(float(s.get("ms") or 0.0) for s in search)
    avg_d = round(sum(depths) / len(depths), 2) if depths else None
    avg_nps = int(tot_nodes * 1000.0 / tot_ms) if tot_ms > 0 and tot_nodes > 0 else None
    return avg_d, avg_nps


class ClusterWorker:
    def __init__(self, args: argparse.Namespace):
        self.server_url = args.server.rstrip("/")
        self.server_url_norm = normalize_server_url(self.server_url)
        self.server_key = hashlib.sha256(self.server_url_norm.encode("utf-8")).hexdigest()[:16]
        self.token = (
            args.token
            or os.environ.get("MOMOKU_CLUSTER_WORKER_TOKEN")
            or os.environ.get("MOMOKU_CLUSTER_TOKEN", "")
        )
        self.name = args.name or socket.gethostname()
        self.contributor = (getattr(args, "contributor", None) or "").strip() or self.name
        self.low_priority = bool(getattr(args, "low_priority", False))
        self.sync_weights = (
            bool(getattr(args, "sync_weights", False))
            or str(os.environ.get("MOMOKU_SYNC_WEIGHTS", "")).strip().lower() in ("1", "true", "yes", "on")
        )
        self._last_known_weight_count: int | None = None
        self._weights_need_sync = False
        self._last_weight_sync_mono = 0.0
        self.worker_id = args.worker_id or f"{self.name}-{hashlib.sha256(f'{self.name}-{os.getpid()}'.encode()).hexdigest()[:6]}"
        self.cpu_count = mt.available_cpus()
        self.max_threads = max(1, int(args.max_threads)) if args.max_threads else max(1, self.cpu_count // 2)
        self.slots = max(1, int(args.slots)) if args.slots else self.max_threads
        self.lease_ttl_s = float(args.lease_ttl)
        self.poll_s = float(args.poll)
        self.no_tc_scaling = bool(args.no_tc_scaling)
        self.work_dir = Path(args.work_dir).resolve()
        self.nnue_cache_dir = self.work_dir / "nnue_cache"
        # Isolate pending submit spool per normalized coordinator URL so switching
        # `--server` with the same `--work-dir` never replays results to another server!
        self.pending_dir = self.work_dir / "pending_submits" / self.server_key
        self.rejected_dir = self.pending_dir / "rejected"
        self.pending_dir.mkdir(parents=True, exist_ok=True)
        self._source_nnue_path: Path | None = None
        self.nnue_by_sha: dict[str, Path] = {}
        self.nnue_path: Path | None = None
        self.nnue_sha256: str | None = None
        raw_nnue_arg = getattr(args, "nnue", None)
        if raw_nnue_arg is None:
            raw_nnue_items: list[str] = []
        elif isinstance(raw_nnue_arg, (list, tuple)):
            raw_nnue_items = [str(x) for x in raw_nnue_arg]
        else:
            raw_nnue_items = [str(raw_nnue_arg)]
        raw_nnue_dirs = [str(d) for d in (getattr(args, "nnue_dir", None) or [])]
        raw_nnue_black = getattr(args, "nnue_black", None)
        raw_nnue_white = getattr(args, "nnue_white", None)
        if raw_nnue_black is not None or raw_nnue_white is not None:
            b_str = str(raw_nnue_black or "").strip()
            w_str = str(raw_nnue_white or "").strip()
            if not b_str or not w_str:
                raise ValueError("both --nnue-black and --nnue-white must be specified together and non-empty")
            raw_nnue_items.extend([b_str, w_str])

        explicit_classical = (
            bool(raw_nnue_items)
            and all(item.strip().lower() in CLASSICAL_NNUE_VALUES for item in raw_nnue_items)
            and not raw_nnue_dirs
        )
        source_nnue_paths: list[Path] = []
        if not explicit_classical:
            if raw_nnue_items or raw_nnue_dirs:
                for item in raw_nnue_items:
                    if item.strip().lower() in CLASSICAL_NNUE_VALUES:
                        raise ValueError(f"cannot combine classical sentinel {item!r} with NNUE weight paths")
                    p_nnue = Path(item).expanduser().resolve()
                    if not p_nnue.is_file():
                        raise FileNotFoundError(f"NNUE weight file not found: {p_nnue}")
                    if p_nnue not in source_nnue_paths:
                        source_nnue_paths.append(p_nnue)
                for raw_dir in raw_nnue_dirs:
                    d_path = Path(raw_dir).expanduser().resolve()
                    if not d_path.is_dir():
                        raise FileNotFoundError(f"NNUE weight directory not found: {d_path}")
                    found_in_dir = 0
                    for cand in sorted(d_path.iterdir()):
                        if cand.is_file() and (cand.name.endswith(".bin.lz4") or cand.name.endswith(".bin")):
                            rc = cand.resolve()
                            found_in_dir += 1
                            if rc not in source_nnue_paths:
                                source_nnue_paths.append(rc)
                    if found_in_dir == 0:
                        raise FileNotFoundError(f"no .bin/.bin.lz4 NNUE weights found in --nnue-dir: {d_path}")
            else:
                for rule_name in mt.SUPPORTED_RULES:
                    default_pair = mt.find_default_nnue_pair(rule_name)
                    if default_pair:
                        for p_pair in default_pair:
                            if p_pair.is_file() and p_pair not in source_nnue_paths:
                                source_nnue_paths.append(p_pair)
                    default_nnue = mt.find_default_nnue(rule_name)
                    if default_nnue and default_nnue.is_file() and default_nnue not in source_nnue_paths:
                        source_nnue_paths.append(default_nnue)
            for src_path in source_nnue_paths:
                staged_p, staged_sha = self._stage_verified_nnue(src_path)
                self.nnue_by_sha.setdefault(staged_sha, staged_p)
                if self.nnue_path is None:
                    self._source_nnue_path = src_path
                    self.nnue_path = staged_p
                    self.nnue_sha256 = staged_sha
        self.local_bins: dict[str, Path] = {}
        self.local_bin_digests: dict[str, str] = {}
        for spec in args.local_bin or []:
            if "=" not in spec:
                raise ValueError(f"--local-bin expects KEY=PATH, got {spec!r}")
            k, v = spec.split("=", 1)
            p = Path(v.strip()).expanduser().resolve()
            if not p.is_file():
                raise FileNotFoundError(f"local binary not found: {p}")
            key = k.strip()
            self.local_bins[key] = p
            self.local_bin_digests[key] = mt.sha256_file(p).lower()
        default_build_jobs = max(1, self.max_threads)
        build_jobs = max(1, int(args.build_jobs)) if args.build_jobs is not None else default_build_jobs
        self.engine_mgr = WorkerEngineManager(
            repo_dir=Path(args.repo),
            work_dir=self.work_dir,
            preset=args.preset,
            local_bins=self.local_bins,
            build_jobs=build_jobs,
            keep_builds=args.keep_builds,
        )
        self.isa = ""
        self.last_nps = 0
        self.capabilities: list[str] = [
            cap
            for cap in WORKER_CAPABILITIES
            if not (self.no_tc_scaling and cap == "pinned_reference_nps")
        ]
        self._nps_cache: dict[tuple[str, str, str, int], int] = {}
        self._state_lock = threading.Lock()
        self._stop_event = threading.Event()
        self._shutdown_abort_grace_s = 1.0
        self._cancel_jobs: set[str] = set()
        self._paused_jobs: set[str] = set()
        self._job_skip_until: dict[str, float] = {}
        self._job_skip_ttl_s = 120.0
        self._current_job_id: str | None = None
        self._busy_slots = 0
        # Active claimed / unacknowledged leases: set of (job_id, task_idx, lease_epoch)
        self._active_tasks: set[tuple[str, int, int]] = set()
        # Tasks already dispatched to worker threads (never released as cleanly unstarted on forced abort)
        self._started_tasks: set[tuple[str, int, int]] = set()
        # Keys persisted on disk awaiting coordinator acknowledgement: (job_id, task_idx, lease_epoch)
        self._spooled_keys: set[tuple[str, int, int]] = set()
        # In-memory unacknowledged results/faults (survives disk-full spool failures until server ack!)
        self._unacked_results: dict[tuple[str, int, int], tuple[str, dict[str, Any]]] = {}
        self._max_loops = args.max_loops
        self.idle_exit_s = max(0.0, float(getattr(args, "idle_exit_seconds", 0.0) or 0.0))
        self._idle_since: float | None = None
        self._coordinator_caps: set[str] | None = None
        self.clean_shutdown_marker = self.work_dir / "clean_shutdown.json"
        self._handle_legacy_flat_spool(adopt=bool(getattr(args, "adopt_legacy_spool", False)))
        self._reload_spool_index()

    def _stage_verified_nnue(self, src_path: Path, expected_sha256: str | None = None) -> tuple[Path, str]:
        """Stage a verified, digest-named immutable copy of `src_path` under `work_dir/nnue_cache/`."""
        src = src_path.expanduser().resolve()
        if not src.is_file():
            raise FileNotFoundError(f"NNUE weight file not found: {src}")
        actual_sha = mt.sha256_file(src).lower()
        if expected_sha256 and actual_sha != expected_sha256.lower():
            raise RuntimeError(
                f"NNUE weight sha256 mismatch for {src}: actual={actual_sha} != expected={expected_sha256.lower()}"
            )
        suffix = "".join(src.suffixes) or ".nnue"
        self.nnue_cache_dir.mkdir(parents=True, exist_ok=True)
        staged = self.nnue_cache_dir / f"{actual_sha}{suffix}"
        if staged.is_file() and mt.sha256_file(staged).lower() == actual_sha:
            return staged, actual_sha
        tmp = self.nnue_cache_dir / f"{actual_sha}.{os.getpid()}.{threading.get_ident()}.tmp"
        try:
            shutil.copyfile(src, tmp)
            copied_sha = mt.sha256_file(tmp).lower()
            if copied_sha != actual_sha:
                raise RuntimeError(f"NNUE weight {src} changed during staging ({actual_sha} -> {copied_sha})")
            os.replace(tmp, staged)
        finally:
            try:
                if tmp.exists():
                    tmp.unlink()
            except OSError:
                pass
        return staged, actual_sha

    def _handle_legacy_flat_spool(self, *, adopt: bool) -> None:
        """Detect pre-isolation flat `pending_submits/*.json` files; warn or adopt explicitly."""
        legacy_root = self.work_dir / "pending_submits"
        if not legacy_root.is_dir():
            return
        legacy_files = sorted(p for p in legacy_root.glob("*.json") if p.is_file())
        if not legacy_files:
            return
        if not adopt:
            print(
                f"[worker:{self.name}] WARNING: found {len(legacy_files)} legacy un-scoped spool file(s) "
                f"in {legacy_root} (created before per-server spool isolation). They will NOT be sent "
                f"automatically to avoid misrouting to the wrong coordinator. Re-run pointing at their "
                f"original coordinator with --adopt-legacy-spool to recover and retransmit them.",
                file=sys.stderr,
                flush=True,
            )
            return
        adopted = 0
        for p in legacy_files:
            try:
                data = json.loads(p.read_text(encoding="utf-8"))
                data["server_url"] = self.server_url_norm
                dst = self.pending_dir / p.name
                tmp = dst.with_suffix(".json.tmp")
                tmp.write_text(json.dumps(data), encoding="utf-8")
                os.replace(tmp, dst)
                p.unlink()
                adopted += 1
            except Exception as e:
                print(
                    f"[worker:{self.name}] failed to adopt legacy spool file {p}: {e}",
                    file=sys.stderr,
                    flush=True,
                )
        if adopted > 0:
            print(
                f"[worker:{self.name}] adopted {adopted} legacy spool file(s) into {self.pending_dir} "
                f"for {self.server_url_norm}",
                flush=True,
            )

    def _spool_path(self, jid: str, tidx: int, epoch: int) -> Path:
        safe_jid = re.sub(r"[^A-Za-z0-9_.-]+", "_", jid)
        return self.pending_dir / f"{safe_jid}__{tidx}__e{epoch}.json"

    def _read_spool_record(self, path: Path) -> tuple[str, str, dict[str, Any]] | None:
        data = json.loads(path.read_text(encoding="utf-8"))
        if data.get("server_url") and data["server_url"] != self.server_url_norm:
            return None
        result = data["result"]
        if not isinstance(result, dict):
            raise ValueError("spooled result is not a JSON object")
        tidx, epoch = result["task_idx"], result["lease_epoch"]
        if not is_exact_int(tidx) or tidx < 0 or not is_exact_int(epoch) or epoch < 1:
            raise ValueError("invalid task index or lease epoch")
        return str(data["job_id"]), str(data.get("worker_id") or self.worker_id), result

    def _reload_spool_index(self) -> None:
        if not self.pending_dir.is_dir():
            return
        for p in sorted(self.pending_dir.glob("*.json")):
            try:
                record = self._read_spool_record(p)
                if record is None:
                    continue
                jid, _, res = record
            except Exception:
                continue
            with self._state_lock:
                key = (jid, res["task_idx"], res["lease_epoch"])
                self._spooled_keys.add(key)
                self._active_tasks.add(key)

    def _save_pending_result(self, jid: str, res: dict[str, Any]) -> None:
        tidx = int(res["task_idx"])
        epoch = int(res["lease_epoch"])
        dst = self._spool_path(jid, tidx, epoch)
        tmp = dst.with_suffix(".json.tmp")
        tmp.write_text(
            json.dumps(
                {
                    "server_url": self.server_url_norm,
                    "job_id": jid,
                    "worker_id": self.worker_id,
                    "result": res,
                }
            ),
            encoding="utf-8",
        )
        os.replace(tmp, dst)
        with self._state_lock:
            self._spooled_keys.add((jid, tidx, epoch))
            self._active_tasks.add((jid, tidx, epoch))

    def _delete_pending_result(self, jid: str, tidx: int, epoch: int) -> None:
        dst = self._spool_path(jid, tidx, epoch)
        try:
            dst.unlink()
        except OSError:
            pass
        with self._state_lock:
            self._spooled_keys.discard((jid, tidx, epoch))
            self._unacked_results.pop((jid, tidx, epoch), None)
            self._active_tasks.discard((jid, tidx, epoch))

    def _quarantine_rejected_result(
        self,
        jid: str,
        submit_wid: str,
        item: dict[str, Any],
        status_code: int,
        reason: str,
        *,
        src_path: Path | None = None,
    ) -> bool:
        """Move a permanently rejected (HTTP 400/404) spool record into `pending_dir/rejected/`."""
        tidx_raw = item.get("task_idx")
        epoch_raw = item.get("lease_epoch")
        tidx = int(tidx_raw) if is_exact_int(tidx_raw) else -1
        epoch = int(epoch_raw) if is_exact_int(epoch_raw) else 0
        spool_file = src_path or (self._spool_path(jid, tidx, epoch) if tidx >= 0 and epoch >= 1 else None)
        try:
            self.rejected_dir.mkdir(parents=True, exist_ok=True)
            base_name = spool_file.name if spool_file is not None else f"{re.sub(r'[^A-Za-z0-9_.-]+', '_', jid)}__bad.json"
            q_dst = self.rejected_dir / base_name
            if src_path is not None:
                # A corrupt record cannot be reserialized. Preserve its original bytes.
                os.replace(src_path, q_dst)
            else:
                tmp = q_dst.with_suffix(".json.tmp")
                tmp.write_text(
                    json.dumps(
                        {
                            "server_url": self.server_url_norm,
                            "job_id": jid,
                            "worker_id": submit_wid,
                            "rejected_at": utc_iso(),
                            "status_code": int(status_code),
                            "error": reason,
                            "result": item,
                        },
                        ensure_ascii=False,
                    ),
                    encoding="utf-8",
                )
                os.replace(tmp, q_dst)
                if spool_file is not None:
                    spool_file.unlink(missing_ok=True)
            print(
                f"[worker:{self.name}] QUARANTINED permanently rejected record for {jid} "
                f"(HTTP {status_code}) -> {q_dst}: {reason}",
                file=sys.stderr,
                flush=True,
            )
        except OSError as exc:
            print(
                f"[worker:{self.name}] WARNING: failed to write quarantine record for {jid}: {exc}",
                file=sys.stderr,
                flush=True,
            )
            return False
        if tidx >= 0 and epoch >= 1:
            with self._state_lock:
                self._spooled_keys.discard((jid, tidx, epoch))
                self._unacked_results.pop((jid, tidx, epoch), None)
                self._active_tasks.discard((jid, tidx, epoch))
        return True

    def _drain_pending_spool(self, retries: int = 0, *, allow_when_stopping: bool = False) -> bool:
        """Retransmit all durably spooled and in-memory unacknowledged results bound to this coordinator."""
        by_key: dict[tuple[str, str], list[dict[str, Any]]] = {}
        seen_keys: set[tuple[str, int, int]] = set()
        all_ok = True
        if self.pending_dir.is_dir():
            for p in sorted(self.pending_dir.glob("*.json")):
                try:
                    record = self._read_spool_record(p)
                    if record is None:
                        continue
                    jid, wid, res = record
                except OSError as exc:
                    print(f"[worker:{self.name}] cannot read pending result {p}: {exc}", file=sys.stderr, flush=True)
                    all_ok = False
                    continue
                except (ValueError, KeyError, TypeError, AttributeError) as exc:
                    if not self._quarantine_rejected_result(
                        "corrupt-spool", self.worker_id, {"raw_file": p.name}, 400, f"corrupt spool JSON: {exc}", src_path=p
                    ):
                        all_ok = False
                    continue
                key = (jid, res["task_idx"], res["lease_epoch"])
                seen_keys.add(key)
                with self._state_lock:
                    self._spooled_keys.add(key)
                    self._active_tasks.add(key)
                by_key.setdefault((jid, wid), []).append(res)

        with self._state_lock:
            mem_items = list(self._unacked_results.items())
        for key, (wid, res) in mem_items:
            if key in seen_keys:
                continue
            jid, tidx, epoch = key
            seen_keys.add(key)
            with self._state_lock:
                self._active_tasks.add(key)
            by_key.setdefault((jid, wid), []).append(res)

        for (jid, wid), batch in by_key.items():
            if not self._flush_pending_submit(
                jid, batch, retries=retries, worker_id_override=wid, allow_when_stopping=allow_when_stopping
            ):
                all_ok = False
        return all_ok

    @staticmethod
    def _verify_binary_digest(bin_path: Path, expected_sha: str, context: str) -> None:
        if not expected_sha or not SHA256_RE.fullmatch(expected_sha):
            return
        if not bin_path.is_file():
            raise RuntimeError(f"{context}: engine binary missing on disk: {bin_path}")
        actual = mt.sha256_file(bin_path).lower()
        if actual != expected_sha.lower():
            raise RuntimeError(f"{context}: engine binary mutated on disk ({expected_sha} -> {actual})")

    def _probe_worker_nps(
        self,
        bin_path: Path,
        bin_sha: str,
        use_nnue: bool,
        load_concurrency: int,
        *,
        nnue_path: Path | None = None,
        nnue_sha256: str | None = None,
        nnue_black_path: Path | None = None,
        nnue_white_path: Path | None = None,
        nnue_black_sha256: str | None = None,
        nnue_white_sha256: str | None = None,
        rule: str = mt.DEFAULT_RULE,
    ) -> int:
        eff_rule = mt.normalize_rule(rule, context="NPS probe rule")
        is_dual = bool(use_nnue and nnue_black_path is not None and nnue_white_path is not None)
        can_cache = True
        if not use_nnue:
            nnue_key = "classical"
            nnue_arg: Path | None = None
        elif is_dual:
            eff_b_sha = (nnue_black_sha256 or "").strip().lower() or (
                mt.sha256_file(nnue_black_path).lower() if nnue_black_path and nnue_black_path.is_file() else ""
            )
            eff_w_sha = (nnue_white_sha256 or "").strip().lower() or (
                mt.sha256_file(nnue_white_path).lower() if nnue_white_path and nnue_white_path.is_file() else ""
            )
            can_cache = bool(eff_b_sha and eff_w_sha)
            nnue_key = f"pair:{eff_b_sha}:{eff_w_sha}" if can_cache else "pair:uncached"
            nnue_arg = None
        else:
            eff_path = nnue_path if nnue_path is not None else self.nnue_path
            eff_sha = nnue_sha256 if nnue_sha256 is not None else self.nnue_sha256
            nnue_key = eff_sha or "none"
            nnue_arg = eff_path
        key = (bin_sha, nnue_key, eff_rule, max(1, load_concurrency))
        if can_cache and key in self._nps_cache:
            return self._nps_cache[key]
        probe_kwargs: dict[str, Any] = {
            "concurrency": max(1, load_concurrency),
            "depth": mt.NPS_PROBE_DEPTH,
        }
        if eff_rule != "freestyle":
            probe_kwargs["rule"] = eff_rule
        if is_dual:
            probe_kwargs["nnue_black"] = nnue_black_path
            probe_kwargs["nnue_white"] = nnue_white_path
        probe = mt.measure_concurrent_nps(bin_path, nnue_arg, **probe_kwargs)
        median_nps = int(probe["median_nps"])
        if can_cache:
            self._nps_cache[key] = median_nps
        self.last_nps = median_nps
        if probe.get("nnue_info"):
            m = re.search(r"\(([^ )]+)", str(probe["nnue_info"]))
            if m:
                self.isa = m.group(1)
        return median_nps

    def _sync_weights_from_coordinator(self) -> int:
        """Opt-in (--sync-weights / MOMOKU_SYNC_WEIGHTS=1): fetch missing NNUE weights hosted by this Coordinator."""
        if not self.sync_weights:
            return 0
        self._last_weight_sync_mono = time.monotonic()
        try:
            manifest = http_json(self.server_url, "/api/artifacts/weights", "GET", None, self.token, timeout=15.0)
        except Exception as e:
            print(f"[worker:{self.name}] weight manifest check skipped: {e}", file=sys.stderr, flush=True)
            return 0
        items = manifest.get("weights") or []
        if not isinstance(items, list):
            return 0
        synced = 0
        had_download_error = False
        self.nnue_cache_dir.mkdir(parents=True, exist_ok=True)
        for item in items:
            if not isinstance(item, dict):
                continue
            sha = str(item.get("sha256") or "").strip().lower()
            fname = str(item.get("filename") or f"{sha}.bin.lz4")
            if not SHA256_RE.fullmatch(sha):
                continue
            with self._state_lock:
                existing = self.nnue_by_sha.get(sha)
            if existing is not None and existing.is_file():
                continue
            suffix = ".bin.lz4" if fname.endswith(".bin.lz4") else ".bin"
            dst = self.nnue_cache_dir / f"{sha}{suffix}"
            if dst.is_file() and mt.sha256_file(dst).lower() == sha:
                with self._state_lock:
                    self.nnue_by_sha[sha] = dst
                    if self.nnue_path is None:
                        self.nnue_path = dst
                        self.nnue_sha256 = sha
                synced += 1
                continue
            tmp_dst = self.nnue_cache_dir / f"{sha}.{os.getpid()}.{threading.get_ident()}.dl.tmp"
            url = self.server_url + f"/api/artifacts/weights/{urlparse.quote(sha)}"
            headers = {"Accept": "application/octet-stream"}
            if self.token:
                headers["Authorization"] = f"Bearer {self.token}"
            req = urlrequest.Request(url, headers=headers, method="GET")
            try:
                h = hashlib.sha256()
                with urlrequest.urlopen(req, timeout=120.0) as resp, tmp_dst.open("wb") as fh:
                    while True:
                        chunk = resp.read(65536)
                        if not chunk:
                            break
                        h.update(chunk)
                        fh.write(chunk)
                got_sha = h.hexdigest().lower()
                if got_sha != sha:
                    tmp_dst.unlink(missing_ok=True)
                    had_download_error = True
                    print(
                        f"[worker:{self.name}] weight sync SHA-256 mismatch for {fname}: expected {sha}, got {got_sha}",
                        file=sys.stderr,
                        flush=True,
                    )
                    continue
                os.replace(tmp_dst, dst)
                with self._state_lock:
                    self.nnue_by_sha[sha] = dst
                    if self.nnue_path is None:
                        self.nnue_path = dst
                        self.nnue_sha256 = sha
                synced += 1
                print(
                    f"[worker:{self.name}] synced verified weight {fname} ({sha[:12]}...)",
                    flush=True,
                )
            except Exception as e:
                tmp_dst.unlink(missing_ok=True)
                had_download_error = True
                print(f"[worker:{self.name}] failed to sync weight {fname}: {e}", file=sys.stderr, flush=True)
        with self._state_lock:
            if not had_download_error:
                self._last_known_weight_count = len(items)
                self._weights_need_sync = False
        return synced

    def _send_heartbeat(self) -> None:
        with self._state_lock:
            nnue_sha_list = (
                sorted(self.nnue_by_sha.keys())
                if self.nnue_by_sha
                else ([self.nnue_sha256] if self.nnue_sha256 else [])
            )
            payload = {
                "worker_id": self.worker_id,
                "name": self.name,
                "contributor": self.contributor,
                "platform": platform.system(),
                "arch": platform.machine(),
                "isa": self.isa or self.engine_mgr.preset,
                "cpu_count": self.cpu_count,
                "max_threads": self.max_threads,
                "slots": self.slots,
                "busy_slots": self._busy_slots,
                "current_job_id": self._current_job_id,
                "last_nps": self.last_nps,
                "lease_ttl_s": self.lease_ttl_s,
                "capabilities": list(self.capabilities),
                "has_nnue": bool(nnue_sha_list),
                "nnue_sha256s": nnue_sha_list,
                "local_bin_digests": dict(self.local_bin_digests),
                "active_tasks": [[j, t, ep] for (j, t, ep) in sorted(self._active_tasks)],
            }
        try:
            resp = http_json(self.server_url, "/api/workers/heartbeat", "POST", payload, self.token, timeout=15.0)
            paused_now = {str(j) for j in (resp.get("pause_jobs") or [])}
            with self._state_lock:
                for jid in resp.get("cancel_jobs") or []:
                    self._cancel_jobs.add(str(jid))
                    self._paused_jobs.discard(str(jid))
                for jid in paused_now:
                    self._paused_jobs.add(jid)
                if self._current_job_id and self._current_job_id not in paused_now:
                    self._paused_jobs.discard(self._current_job_id)
                w_cnt = resp.get("weight_artifacts_count")
                if self.sync_weights and isinstance(w_cnt, int) and not isinstance(w_cnt, bool):
                    if self._last_known_weight_count is not None and w_cnt != self._last_known_weight_count:
                        self._weights_need_sync = True
                    self._last_known_weight_count = w_cnt
        except Exception as e:
            print(f"[worker:{self.name}] heartbeat failed: {e}", file=sys.stderr, flush=True)

    def _refresh_coordinator_caps(self) -> set[str]:
        if self._coordinator_caps is not None:
            return self._coordinator_caps
        try:
            health = http_json(self.server_url, "/api/health", "GET", None, self.token, timeout=10.0)
            raw_caps = health.get("capabilities")
            if isinstance(raw_caps, list):
                self._coordinator_caps = {str(c) for c in raw_caps}
                return self._coordinator_caps
        except Exception:
            pass
        return set()

    def _has_pending_spool_or_unacked(self) -> tuple[int, int]:
        disk_cnt = 0
        if self.pending_dir.is_dir():
            for p in self.pending_dir.glob("*.json"):
                if p.is_file():
                    disk_cnt += 1
        with self._state_lock:
            mem_cnt = len(self._unacked_results)
        return disk_cnt, mem_cnt

    def _heartbeat_loop(self) -> None:
        while not self._stop_event.wait(DEFAULT_HEARTBEAT_S):
            self._send_heartbeat()

    def _should_drop_shutdown_abort(self, jid: str, exc: BaseException) -> bool:
        """Drop a clean SIGTERM/SIGINT/CTRL-C engine abort ONLY if worker shutdown or job cancel is active.

        Under systemd KillMode=control-group (or process-group SIGINT/SIGTERM), child engines can die
        microseconds before Python's main thread dispatches its signal handler and sets _stop_event.
        Wait briefly on _stop_event so a simultaneous shutdown never becomes a spurious job fault,
        while still faulting unprompted external kills when the worker itself is NOT stopping.
        """
        if not _is_shutdown_engine_abort(exc):
            return False
        with self._state_lock:
            if self._stop_event.is_set() or jid in self._cancel_jobs:
                return True
        if self._shutdown_abort_grace_s > 0.0 and self._stop_event.wait(self._shutdown_abort_grace_s):
            return True
        with self._state_lock:
            return self._stop_event.is_set() or jid in self._cancel_jobs

    def _play_one_task(
        self,
        job: dict[str, Any],
        task: dict[str, Any],
        bin_a: Path,
        sha_a: str,
        src_a: str,
        nnue_mode_a: str,
        nnue_sha_a: str | None,
        bin_b: Path,
        sha_b: str,
        src_b: str,
        nnue_mode_b: str,
        nnue_sha_b: str | None,
        opts_a: dict[str, str | int],
        opts_b: dict[str, str | int],
        tc_ms: tuple[float, float] | None,
        tc_scale: float,
        worker_nps: int,
        reference_nps: int | None = None,
        staged_nnue_path: Path | None = None,
        staged_nnue_black_path: Path | None = None,
        staged_nnue_white_path: Path | None = None,
        nnue_black_sha_a: str | None = None,
        nnue_white_sha_a: str | None = None,
        nnue_black_sha_b: str | None = None,
        nnue_white_sha_b: str | None = None,
        staged_cand_nnue_path: Path | None = None,
        staged_cand_nnue_black_path: Path | None = None,
        staged_cand_nnue_white_path: Path | None = None,
    ) -> dict[str, Any] | None:
        jid = job["job_id"]
        tidx = int(task["task_idx"])
        epoch = int(task["lease_epoch"])
        cfg = job["config"]
        with self._state_lock:
            if self._stop_event.is_set() or jid in self._cancel_jobs:
                return None
            self._busy_slots += 1
        t0 = time.monotonic()
        try:
            opening = {"id": task["opening_id"], "moves": task["opening_moves"]}
            mode = cfg["mode"]
            job_nodestime = int(cfg.get("nodestime") or 0)
            job_rule = mt.normalize_rule(cfg.get("rule"), context="job rule")
            watchdog = float(cfg.get("watchdog_s", 60.0))
            if tc_ms is not None:
                watchdog = max(watchdog, tc_ms[0] / 1000.0 * 1.5 + 30.0)
            if job_nodestime > 0:
                watchdog = max(watchdog, 300.0)
            self._verify_binary_digest(bin_a, sha_a, "pre-play base")
            if bin_b != bin_a or sha_b != sha_a:
                self._verify_binary_digest(bin_b, sha_b, "pre-play cand")
            pair = mt.play_opening_pair(
                pair_idx=int(task["pair_idx"]),
                opening=opening,
                base_bin=bin_a,
                cand_bin=bin_b,
                base_opts=opts_a,
                cand_opts=opts_b,
                mode=mode,
                nodes_budget=int(cfg.get("nodes", 10000)),
                movetime_ms=int(cfg.get("movetime", 250)),
                watchdog_s=watchdog,
                tc_ms=tc_ms,
                draw_adj=cfg.get("draw_adjudication"),
                rule=job_rule,
                win_adj=cfg.get("win_adjudication"),
                nodestime=job_nodestime,
            )
            self._verify_binary_digest(bin_a, sha_a, "post-play base")
            if bin_b != bin_a or sha_b != sha_a:
                self._verify_binary_digest(bin_b, sha_b, "post-play cand")
            if staged_nnue_path is not None and nnue_sha_a:
                post_sha = mt.sha256_file(staged_nnue_path).lower()
                if post_sha != nnue_sha_a.lower():
                    raise RuntimeError(
                        f"staged NNUE weight mutated during pair ({nnue_sha_a} -> {post_sha})"
                    )
            if staged_nnue_black_path is not None and nnue_black_sha_a:
                post_b_sha = mt.sha256_file(staged_nnue_black_path).lower()
                if post_b_sha != nnue_black_sha_a.lower():
                    raise RuntimeError(
                        f"staged black NNUE weight mutated during pair ({nnue_black_sha_a} -> {post_b_sha})"
                    )
            if staged_nnue_white_path is not None and nnue_white_sha_a:
                post_w_sha = mt.sha256_file(staged_nnue_white_path).lower()
                if post_w_sha != nnue_white_sha_a.lower():
                    raise RuntimeError(
                        f"staged white NNUE weight mutated during pair ({nnue_white_sha_a} -> {post_w_sha})"
                    )
            if staged_cand_nnue_path is not None and staged_cand_nnue_path != staged_nnue_path and nnue_sha_b:
                post_c_sha = mt.sha256_file(staged_cand_nnue_path).lower()
                if post_c_sha != nnue_sha_b.lower():
                    raise RuntimeError(
                        f"staged candidate NNUE weight mutated during pair ({nnue_sha_b} -> {post_c_sha})"
                    )
            if (
                staged_cand_nnue_black_path is not None
                and staged_cand_nnue_black_path != staged_nnue_black_path
                and nnue_black_sha_b
            ):
                post_cb_sha = mt.sha256_file(staged_cand_nnue_black_path).lower()
                if post_cb_sha != nnue_black_sha_b.lower():
                    raise RuntimeError(
                        f"staged candidate black NNUE weight mutated during pair ({nnue_black_sha_b} -> {post_cb_sha})"
                    )
            if (
                staged_cand_nnue_white_path is not None
                and staged_cand_nnue_white_path != staged_nnue_white_path
                and nnue_white_sha_b
            ):
                post_cw_sha = mt.sha256_file(staged_cand_nnue_white_path).lower()
                if post_cw_sha != nnue_white_sha_b.lower():
                    raise RuntimeError(
                        f"staged candidate white NNUE weight mutated during pair ({nnue_white_sha_b} -> {post_cw_sha})"
                    )
            g1, g2 = pair["game_cand_black"], pair["game_cand_white"]
            forfeit = g1.get("forfeit") or g2.get("forfeit")
            d1, n1 = summarize_game_telemetry(g1)
            d2, n2 = summarize_game_telemetry(g2)
            pair_anoms = mt.detect_pair_anomalies(pair, max_per_game=3, tc_ms=tc_ms)[:6]
            for ev in pair_anoms:
                if ev.get("severity") == "high":
                    print(
                        f"[worker:{self.name}] ! {mt.format_anomaly_event(ev)} (job={jid} task={tidx})",
                        flush=True,
                    )
            result_rec: dict[str, Any] = {
                "task_idx": tidx,
                "lease_epoch": epoch,
                "pair_idx": int(task["pair_idx"]),
                "matchup_id": int(task["matchup_id"]),
                "opening_id": task["opening_id"],
                "rule": job_rule,
                "pair_bin": int(pair["pair_bin"]),
                "wins": int(pair["cand_wins"]),
                "draws": int(pair["draws"]),
                "losses": int(pair["cand_losses"]),
                "plies_a": int(g1["plies"]),
                "plies_b": int(g2["plies"]),
                "end_a": g1["end"],
                "end_b": g2["end"],
                "winner_a": g1.get("winner"),
                "winner_b": g2.get("winner"),
                **({"win_adjudication": cfg.get("win_adjudication")} if cfg.get("win_adjudication") is not None else {}),
                "forfeit": forfeit,
                "avg_depth_a": d1,
                "avg_depth_b": d2,
                "avg_nps_a": n1,
                "avg_nps_b": n2,
                "duration_s": round(time.monotonic() - t0, 3),
                "tc_scale": round(tc_scale, 4),
                "worker_nps": worker_nps,
                **({"reference_nps": int(reference_nps)} if reference_nps is not None else {}),
                **({"nodestime": job_nodestime} if job_nodestime > 0 else {}),
                "base_sha256": sha_a,
                "cand_sha256": sha_b,
                "base_source": src_a,
                "cand_source": src_b,
                "base_nnue_mode": nnue_mode_a,
                "base_nnue_sha256": nnue_sha_a,
                "cand_nnue_mode": nnue_mode_b,
                "cand_nnue_sha256": nnue_sha_b,
                **(
                    {
                        "base_nnue_black_sha256": nnue_black_sha_a,
                        "base_nnue_white_sha256": nnue_white_sha_a,
                        "cand_nnue_black_sha256": nnue_black_sha_b,
                        "cand_nnue_white_sha256": nnue_white_sha_b,
                    }
                    if nnue_black_sha_a is not None or nnue_white_sha_a is not None
                    else {}
                ),
                "worker_platform": f"{platform.system()}/{platform.machine()}",
            }
            if pair_anoms:
                result_rec["anomalies"] = pair_anoms
                if any(ev.get("game") == "a" for ev in pair_anoms) and isinstance(g1.get("moves"), list):
                    result_rec["anomaly_moves_a"] = list(g1["moves"])
                if any(ev.get("game") == "b" for ev in pair_anoms) and isinstance(g2.get("moves"), list):
                    result_rec["anomaly_moves_b"] = list(g2["moves"])
            return result_rec
        except Exception as e:
            if self._should_drop_shutdown_abort(jid, e):
                return None
            err_txt = str(e).strip()
            fault_str = f"{type(e).__name__}: {err_txt}" if err_txt else type(e).__name__
            return {
                "task_idx": tidx,
                "lease_epoch": epoch,
                "pair_idx": int(task["pair_idx"]),
                "matchup_id": int(task["matchup_id"]),
                "fault": fault_str,
                "duration_s": round(time.monotonic() - t0, 3),
            }
        finally:
            with self._state_lock:
                self._busy_slots = max(0, self._busy_slots - 1)
                # Keep (jid, tidx, epoch) in self._active_tasks so heartbeats continue renewing
                # the lease until /api/tasks/submit confirms receipt!

    def _play_spsa_task(
        self,
        job: dict[str, Any],
        task: dict[str, Any],
        bin_a: Path,
        sha_a: str,
        src_a: str,
        nnue_mode_a: str,
        nnue_sha_a: str | None,
        base_opts: dict[str, str | int],
        tc_ms: tuple[float, float] | None,
        tc_scale: float,
        worker_nps: int,
        reference_nps: int | None = None,
        staged_nnue_path: Path | None = None,
        staged_nnue_black_path: Path | None = None,
        staged_nnue_white_path: Path | None = None,
        nnue_black_sha_a: str | None = None,
        nnue_white_sha_a: str | None = None,
    ) -> dict[str, Any] | None:
        jid = job["job_id"]
        tidx = int(task["task_idx"])
        epoch = int(task["lease_epoch"])
        cfg = job["config"]
        with self._state_lock:
            if self._stop_event.is_set() or jid in self._cancel_jobs:
                return None
            self._busy_slots += 1
        t0 = time.monotonic()
        try:
            spsa_openings = task.get("spsa_openings")
            spsa_payload = task.get("spsa_payload")
            if not isinstance(spsa_openings, list) or not spsa_openings:
                raise RuntimeError("SPSA task missing spsa_openings")
            if not isinstance(spsa_payload, dict):
                raise RuntimeError("SPSA task missing spsa_payload")
            plus_raw = spsa_payload.get("plus_opts")
            minus_raw = spsa_payload.get("minus_opts")
            if not isinstance(plus_raw, dict) or not isinstance(minus_raw, dict):
                raise RuntimeError("SPSA task payload missing plus_opts/minus_opts")

            plus_opts: dict[str, str | int] = dict(base_opts)
            minus_opts: dict[str, str | int] = dict(base_opts)
            for k, v in plus_raw.items():
                plus_opts[str(k)] = int(v)
            for k, v in minus_raw.items():
                minus_opts[str(k)] = int(v)

            mode = cfg["mode"]
            job_nodestime = int(cfg.get("nodestime") or 0)
            job_rule = mt.normalize_rule(cfg.get("rule"), context="job rule")
            watchdog = float(cfg.get("watchdog_s", 60.0))
            if tc_ms is not None:
                watchdog = max(watchdog, tc_ms[0] / 1000.0 * 1.5 + 30.0)
            if job_nodestime > 0:
                watchdog = max(watchdog, 300.0)

            self._verify_binary_digest(bin_a, sha_a, "pre-play spsa")
            total_wins = 0
            total_draws = 0
            total_losses = 0
            depths_a: list[float] = []
            depths_b: list[float] = []
            nps_a: list[float] = []
            nps_b: list[float] = []
            forfeit: Any = None
            base_pair_idx = int(task.get("pair_idx", 0))

            for offset, op in enumerate(spsa_openings):
                with self._state_lock:
                    if self._stop_event.is_set() or jid in self._cancel_jobs:
                        return None
                opening = {"id": str(op["id"]), "moves": list(op["moves"])}
                pair = mt.play_opening_pair(
                    pair_idx=base_pair_idx + offset,
                    opening=opening,
                    base_bin=bin_a,
                    cand_bin=bin_a,
                    base_opts=minus_opts,
                    cand_opts=plus_opts,
                    mode=mode,
                    nodes_budget=int(cfg.get("nodes", 20_000)),
                    movetime_ms=int(cfg.get("movetime", 150)),
                    watchdog_s=watchdog,
                    tc_ms=tc_ms,
                    draw_adj=cfg.get("draw_adjudication"),
                    rule=job_rule,
                    win_adj=cfg.get("win_adjudication"),
                    nodestime=job_nodestime,
                )
                g1, g2 = pair["game_cand_black"], pair["game_cand_white"]
                total_wins += int(pair["cand_wins"])
                total_draws += int(pair["draws"])
                total_losses += int(pair["cand_losses"])
                d1, n1 = summarize_game_telemetry(g1)
                d2, n2 = summarize_game_telemetry(g2)
                if d1 is not None:
                    depths_a.append(float(d1))
                if d2 is not None:
                    depths_b.append(float(d2))
                if n1 is not None:
                    nps_a.append(float(n1))
                if n2 is not None:
                    nps_b.append(float(n2))
                f_pair = g1.get("forfeit") or g2.get("forfeit")
                if f_pair:
                    forfeit = f_pair
                    break

            self._verify_binary_digest(bin_a, sha_a, "post-play spsa")
            if staged_nnue_path is not None and nnue_sha_a:
                post_sha = mt.sha256_file(staged_nnue_path).lower()
                if post_sha != nnue_sha_a.lower():
                    raise RuntimeError(
                        f"staged NNUE weight mutated during SPSA batch ({nnue_sha_a} -> {post_sha})"
                    )
            if staged_nnue_black_path is not None and nnue_black_sha_a:
                post_b_sha = mt.sha256_file(staged_nnue_black_path).lower()
                if post_b_sha != nnue_black_sha_a.lower():
                    raise RuntimeError(
                        f"staged black NNUE weight mutated during SPSA batch ({nnue_black_sha_a} -> {post_b_sha})"
                    )
            if staged_nnue_white_path is not None and nnue_white_sha_a:
                post_w_sha = mt.sha256_file(staged_nnue_white_path).lower()
                if post_w_sha != nnue_white_sha_a.lower():
                    raise RuntimeError(
                        f"staged white NNUE weight mutated during SPSA batch ({nnue_white_sha_a} -> {post_w_sha})"
                    )

            if forfeit:
                return {
                    "task_idx": tidx,
                    "lease_epoch": epoch,
                    "pair_idx": base_pair_idx,
                    "matchup_id": 0,
                    "opening_id": task["opening_id"],
                    "rule": job_rule,
                    "spsa_pairs": len(spsa_openings),
                    "wins": total_wins,
                    "draws": total_draws,
                    "losses": total_losses,
                    "forfeit": forfeit,
                    "duration_s": round(time.monotonic() - t0, 3),
                }

            return {
                "task_idx": tidx,
                "lease_epoch": epoch,
                "pair_idx": base_pair_idx,
                "matchup_id": 0,
                "opening_id": task["opening_id"],
                "rule": job_rule,
                "spsa_pairs": len(spsa_openings),
                "wins": total_wins,
                "draws": total_draws,
                "losses": total_losses,
                **({"win_adjudication": cfg.get("win_adjudication")} if cfg.get("win_adjudication") is not None else {}),
                "forfeit": None,
                "avg_depth_a": round(sum(depths_a) / len(depths_a), 2) if depths_a else None,
                "avg_depth_b": round(sum(depths_b) / len(depths_b), 2) if depths_b else None,
                "avg_nps_a": round(sum(nps_a) / len(nps_a), 1) if nps_a else None,
                "avg_nps_b": round(sum(nps_b) / len(nps_b), 1) if nps_b else None,
                "duration_s": round(time.monotonic() - t0, 3),
                "tc_scale": round(tc_scale, 4),
                "worker_nps": worker_nps,
                **({"reference_nps": int(reference_nps)} if reference_nps is not None else {}),
                **({"nodestime": job_nodestime} if job_nodestime > 0 else {}),
                "base_sha256": sha_a,
                "cand_sha256": sha_a,
                "base_source": src_a,
                "cand_source": src_a,
                "base_nnue_mode": nnue_mode_a,
                "base_nnue_sha256": nnue_sha_a,
                "cand_nnue_mode": nnue_mode_a,
                "cand_nnue_sha256": nnue_sha_a,
                **(
                    {
                        "base_nnue_black_sha256": nnue_black_sha_a,
                        "base_nnue_white_sha256": nnue_white_sha_a,
                        "cand_nnue_black_sha256": nnue_black_sha_a,
                        "cand_nnue_white_sha256": nnue_white_sha_a,
                    }
                    if nnue_black_sha_a is not None or nnue_white_sha_a is not None
                    else {}
                ),
                "worker_platform": f"{platform.system()}/{platform.machine()}",
            }
        except Exception as e:
            if self._should_drop_shutdown_abort(jid, e):
                return None
            err_txt = str(e).strip()
            fault_str = f"{type(e).__name__}: {err_txt}" if err_txt else type(e).__name__
            return {
                "task_idx": tidx,
                "lease_epoch": epoch,
                "pair_idx": int(task.get("pair_idx", 0)),
                "matchup_id": 0,
                "fault": fault_str,
                "duration_s": round(time.monotonic() - t0, 3),
            }
        finally:
            with self._state_lock:
                self._busy_slots = max(0, self._busy_slots - 1)

    def _flush_pending_submit(
        self,
        jid: str,
        pending_submit: list[dict[str, Any]],
        retries: int = 0,
        worker_id_override: str | None = None,
        allow_when_stopping: bool = False,
    ) -> bool:
        delays = getattr(self, "_submit_retry_delays", (0.5, 1.0, 2.0, 4.0, 8.0))
        submit_wid = worker_id_override or self.worker_id
        for attempt in range(retries + 1):
            if attempt > 0 and self._stop_event.is_set() and not allow_when_stopping:
                break
            try:
                resp = http_json(
                    self.server_url,
                    "/api/tasks/submit",
                    "POST",
                    {"worker_id": submit_wid, "job_id": jid, "results": pending_submit},
                    self.token,
                    timeout=30.0,
                )
                acked = [(int(r["task_idx"]), int(r["lease_epoch"])) for r in pending_submit]
                for tidx, epoch in acked:
                    self._delete_pending_result(jid, tidx, epoch)
                jst = resp.get("job_status")
                with self._state_lock:
                    if jst == "paused":
                        self._paused_jobs.add(jid)
                    elif jst in ("running", "draining"):
                        self._paused_jobs.discard(jid)
                    else:
                        self._paused_jobs.discard(jid)
                        self._cancel_jobs.add(jid)
                pending_submit.clear()
                return True
            except HTTPClientError as e:
                print(
                    f"[worker:{self.name}] submit rejected (HTTP {e.status_code}, attempt {attempt + 1}/{retries + 1}): {e}",
                    file=sys.stderr,
                    flush=True,
                )
                if e.status_code in (400, 404):
                    if len(pending_submit) > 1 and e.status_code == 400:
                        # Isolate malformed items so one bad record never head-of-line blocks valid sibling faults/results!
                        remaining: list[dict[str, Any]] = []
                        for item in list(pending_submit):
                            single = [item]
                            if not self._flush_pending_submit(
                                jid, single, retries=0, worker_id_override=worker_id_override
                            ):
                                remaining.append(item)
                        pending_submit[:] = remaining
                        return len(pending_submit) == 0

                    # Single permanently rejected record (or 404 deleted job):
                    # First notify the coordinator with an explicit lease fault (for 400) so an active job
                    # resolves its lease fail-closed immediately, then quarantine the bad file so unrelated
                    # queued jobs on this worker are never head-of-line blocked forever!
                    notified_ok = True
                    if e.status_code == 400:
                        for item in list(pending_submit):
                            tidx_v = item.get("task_idx")
                            ep_v = item.get("lease_epoch")
                            if is_exact_int(tidx_v) and tidx_v >= 0 and is_exact_int(ep_v) and ep_v >= 1:
                                err_snippet = (e.body or str(e)).strip()[:240]
                                synth_fault = {
                                    "task_idx": int(tidx_v),
                                    "lease_epoch": int(ep_v),
                                    "fault": f"unsubmittable spooled result (HTTP 400): {err_snippet}",
                                }
                                try:
                                    resp_f = http_json(
                                        self.server_url,
                                        "/api/tasks/submit",
                                        "POST",
                                        {"worker_id": submit_wid, "job_id": jid, "results": [synth_fault]},
                                        self.token,
                                        timeout=15.0,
                                    )
                                    jst_f = resp_f.get("job_status")
                                    with self._state_lock:
                                        if jst_f == "paused":
                                            self._paused_jobs.add(jid)
                                        elif jst_f in ("running", "draining"):
                                            self._paused_jobs.discard(jid)
                                        else:
                                            self._paused_jobs.discard(jid)
                                            self._cancel_jobs.add(jid)
                                except HTTPClientError as fe:
                                    if fe.status_code != 404:
                                        notified_ok = False
                                except Exception:
                                    notified_ok = False
                    if notified_ok:
                        pending_submit[:] = [
                            item for item in pending_submit
                            if not self._quarantine_rejected_result(jid, submit_wid, item, e.status_code, e.body or str(e))
                        ]
                        return not pending_submit
                    break
                if self._stop_event.is_set() and not allow_when_stopping:
                    break
                if attempt < retries:
                    delay = delays[min(attempt, len(delays) - 1)] if delays else 0.5
                    if allow_when_stopping:
                        time.sleep(min(delay, 1.0))
                    else:
                        self._stop_event.wait(delay)
            except Exception as e:
                print(
                    f"[worker:{self.name}] submit failed (attempt {attempt + 1}/{retries + 1}): {e}",
                    file=sys.stderr,
                    flush=True,
                )
                if self._stop_event.is_set() and not allow_when_stopping:
                    break
                if attempt < retries:
                    delay = delays[min(attempt, len(delays) - 1)] if delays else 0.5
                    if allow_when_stopping:
                        time.sleep(min(delay, 1.0))
                    else:
                        self._stop_event.wait(delay)
        return False

    def _execute_batch(self, job: dict[str, Any], tasks: list[dict[str, Any]]) -> None:
        jid = job["job_id"]
        cfg = job["config"]
        batch_keys: set[tuple[str, int, int]] = {
            (jid, int(t["task_idx"]), int(t["lease_epoch"])) for t in tasks
        }

        # Register active leases IMMEDIATELY after claim (before builds & NPS probe)
        # so heartbeats keep renewing them during long first-time compilations!
        with self._state_lock:
            self._current_job_id = jid
            self._active_tasks.update(batch_keys)
        self._send_heartbeat()

        completed_keys: set[tuple[str, int, int]] = set()
        started_keys: set[tuple[str, int, int]] = set()
        pending_submit: list[dict[str, Any]] = []
        setup_complete = False
        try:
            job_rule = mt.normalize_rule(cfg.get("rule"), context="job rule")
            use_nnue = bool(cfg.get("use_nnue", True))
            required_nnue_sha = (cfg.get("nnue_sha256") or "").strip().lower() or None
            required_black_sha = (cfg.get("nnue_black_sha256") or "").strip().lower() or None
            required_white_sha = (cfg.get("nnue_white_sha256") or "").strip().lower() or None
            required_cand_nnue_sha = (cfg.get("cand_nnue_sha256") or "").strip().lower() or None
            required_cand_black_sha = (cfg.get("cand_nnue_black_sha256") or "").strip().lower() or None
            required_cand_white_sha = (cfg.get("cand_nnue_white_sha256") or "").strip().lower() or None
            run_nnue_path: Path | None = None
            run_nnue_black_path: Path | None = None
            run_nnue_white_path: Path | None = None
            run_cand_nnue_path: Path | None = None
            run_cand_nnue_black_path: Path | None = None
            run_cand_nnue_white_path: Path | None = None
            eff_nnue_sha: str | None = None
            eff_nnue_black_sha: str | None = None
            eff_nnue_white_sha: str | None = None
            eff_cand_nnue_sha: str | None = None
            eff_cand_nnue_black_sha: str | None = None
            eff_cand_nnue_white_sha: str | None = None

            def resolve_worker_weight(req_sha: str, role_label: str) -> tuple[Path, str]:
                with self._state_lock:
                    cand_path = self.nnue_by_sha.get(req_sha)
                    if cand_path is None and self.nnue_sha256 == req_sha and self.nnue_path:
                        cand_path = self.nnue_path
                    have_snapshot = sorted(self.nnue_by_sha.keys()) or ([self.nnue_sha256] if self.nnue_sha256 else [])
                if not cand_path or not cand_path.is_file():
                    if not have_snapshot:
                        raise RuntimeError(
                            f"job requires {role_label} NNUE weight, but worker has no --nnue / --nnue-dir weights"
                        )
                    raise RuntimeError(
                        f"{role_label} NNUE weight sha256 mismatch: worker={have_snapshot} does not have job={req_sha}"
                    )
                return self._stage_verified_nnue(cand_path, expected_sha256=req_sha)

            if use_nnue:
                is_dual_nnue = bool(required_black_sha or required_white_sha)
                if is_dual_nnue:
                    if required_nnue_sha or not required_black_sha or not required_white_sha:
                        raise RuntimeError("malformed dual-weight NNUE job config")
                    run_nnue_black_path, eff_nnue_black_sha = resolve_worker_weight(required_black_sha, "black")
                    run_nnue_white_path, eff_nnue_white_sha = resolve_worker_weight(required_white_sha, "white")
                    if required_cand_black_sha or required_cand_white_sha:
                        if required_cand_nnue_sha or not required_cand_black_sha or not required_cand_white_sha:
                            raise RuntimeError("malformed dual-weight candidate NNUE job config")
                        run_cand_nnue_black_path, eff_cand_nnue_black_sha = resolve_worker_weight(
                            required_cand_black_sha, "cand_black"
                        )
                        run_cand_nnue_white_path, eff_cand_nnue_white_sha = resolve_worker_weight(
                            required_cand_white_sha, "cand_white"
                        )
                    else:
                        run_cand_nnue_black_path, eff_cand_nnue_black_sha = run_nnue_black_path, eff_nnue_black_sha
                        run_cand_nnue_white_path, eff_cand_nnue_white_sha = run_nnue_white_path, eff_nnue_white_sha
                else:
                    if not required_nnue_sha:
                        raise RuntimeError("NNUE job missing pinned nnue_sha256")
                    if required_cand_black_sha or required_cand_white_sha:
                        raise RuntimeError("malformed single-weight candidate NNUE job config")
                    run_nnue_path, eff_nnue_sha = resolve_worker_weight(required_nnue_sha, "single")
                    if required_cand_nnue_sha:
                        run_cand_nnue_path, eff_cand_nnue_sha = resolve_worker_weight(required_cand_nnue_sha, "cand")
                    else:
                        run_cand_nnue_path, eff_cand_nnue_sha = run_nnue_path, eff_nnue_sha
                eff_nnue_mode = "nnue"
            else:
                eff_nnue_mode = "classical"

            def build_common_opts(
                threads: int,
                extra: dict[str, Any] | None,
                ctx: str,
                *,
                nnue_path: Path | None = None,
                nnue_black_path: Path | None = None,
                nnue_white_path: Path | None = None,
            ) -> dict[str, str | int]:
                job_hash_mb = int(cfg.get("hash_mb", 32))
                clean_extra = sanitize_and_validate_threads(
                    extra,
                    threads,
                    ctx,
                    expected_hash_mb=job_hash_mb if job["kind"] == "sprt" else None,
                )
                reject_nnue_file_in_opts(clean_extra, ctx)
                opts: dict[str, str | int] = {
                    "Threads": threads,
                    "Hash": job_hash_mb,
                }
                # Set Rule BEFORE NNUE options so Engine::load_nnue / load_nnue_pair checks the target rule's mask.
                # Omit Rule for Freestyle to preserve compatibility with pre-PR#115 binaries.
                if job_rule != "freestyle":
                    opts["Rule"] = job_rule
                eff_b_path = nnue_black_path if nnue_black_path is not None else run_nnue_black_path
                eff_w_path = nnue_white_path if nnue_white_path is not None else run_nnue_white_path
                eff_s_path = nnue_path if nnue_path is not None else run_nnue_path
                if use_nnue and eff_b_path is not None and eff_w_path is not None:
                    opts["NNUEBlackFile"] = str(eff_b_path)
                    opts["NNUEWhiteFile"] = str(eff_w_path)
                else:
                    opts["NNUEFile"] = str(eff_s_path) if (use_nnue and eff_s_path) else "<internal>"
                opts.update(clean_extra)
                return opts

            resolved_matchups: dict[
                int,
                tuple[
                    Path, str, str, str, str | None,
                    Path, str, str, str, str | None,
                    dict[str, str | int], dict[str, str | int],
                ],
            ] = {}
            probe_bin: Path | None = None
            probe_sha = ""
            is_spsa = job["kind"] == "spsa"
            spsa_engine_bundle: tuple[Path, str, str, str, str | None, dict[str, str | int]] | None = None
            if job["kind"] == "sprt":
                job_threads = max(1, int(cfg.get("threads", 1)))
                base_opts = build_common_opts(
                    job_threads,
                    cfg.get("base_opts"),
                    "base_opts",
                    nnue_path=run_nnue_path,
                    nnue_black_path=run_nnue_black_path,
                    nnue_white_path=run_nnue_white_path,
                )
                cand_opts = build_common_opts(
                    job_threads,
                    cfg.get("cand_opts"),
                    "cand_opts",
                    nnue_path=run_cand_nnue_path,
                    nnue_black_path=run_cand_nnue_black_path,
                    nnue_white_path=run_cand_nnue_white_path,
                )
                base_bin, base_sha, base_src = self.engine_mgr.resolve(
                    cfg["base_ref"],
                    cfg.get("base_commit"),
                    "base",
                    engine_kind=str(cfg.get("base_kind") or "git"),
                    allowed_sha256=cfg.get("base_allowed_sha256"),
                )
                cand_bin, cand_sha, cand_src = self.engine_mgr.resolve(
                    cfg["cand_ref"],
                    cfg.get("cand_commit"),
                    "cand",
                    engine_kind=str(cfg.get("cand_kind") or "git"),
                    allowed_sha256=cfg.get("cand_allowed_sha256"),
                )
                resolved_matchups[0] = (
                    base_bin, base_sha, base_src, eff_nnue_mode, eff_nnue_sha,
                    cand_bin, cand_sha, cand_src, eff_nnue_mode, eff_cand_nnue_sha,
                    base_opts, cand_opts,
                )
                probe_bin, probe_sha = base_bin, base_sha
            elif is_spsa:
                job_threads = max(1, int(cfg.get("threads", 1)))
                engine_opts = build_common_opts(job_threads, cfg.get("base_opts"), "base_opts")
                eng_bin, eng_sha, eng_src = self.engine_mgr.resolve(
                    cfg["engine_ref"],
                    cfg.get("engine_commit"),
                    "engine",
                    engine_kind=str(cfg.get("engine_kind") or "git"),
                    allowed_sha256=cfg.get("engine_allowed_sha256"),
                )
                spsa_engine_bundle = (eng_bin, eng_sha, eng_src, eff_nnue_mode, eff_nnue_sha, engine_opts)
                probe_bin, probe_sha = eng_bin, eng_sha
            else:
                ps = cfg["participants"]
                job_threads = max(int(p.get("threads", 1)) for p in ps)
                p_opts = [
                    build_common_opts(int(p.get("threads", 1)), p.get("opts"), p["label"])
                    for p in ps
                ]
                p_bins = [
                    self.engine_mgr.resolve(
                        p["ref"],
                        p.get("commit"),
                        p["label"],
                        engine_kind=str(p.get("kind") or "git"),
                        allowed_sha256=p.get("allowed_sha256"),
                    )
                    for p in ps
                ]
                probe_bin, probe_sha, _ = p_bins[0]
                for m in cfg["matchups"]:
                    mid = int(m["matchup_id"])
                    i, j = int(m["p1"]), int(m["p2"])
                    resolved_matchups[mid] = (
                        p_bins[j][0], p_bins[j][1], p_bins[j][2], eff_nnue_mode, eff_nnue_sha,
                        p_bins[i][0], p_bins[i][1], p_bins[i][2], eff_nnue_mode, eff_nnue_sha,
                        p_opts[j], p_opts[i],
                    )

            active_slots = max(1, min(self.slots, self.max_threads // job_threads))
            probe_concurrency = max(1, active_slots * job_threads)

            tc_ms: tuple[float, float] | None = None
            tc_scale = 1.0
            worker_nps = 0
            eff_reference_nps: int | None = None
            job_nodestime = int(cfg.get("nodestime") or 0)
            if cfg["mode"] == "clock":
                base_ms, inc_ms = mt.parse_tc(cfg["tc"])
                if job_nodestime > 0:
                    probed_bins: set[Path] = set()
                    if is_spsa and spsa_engine_bundle is not None:
                        eb, _, _, _, _, eopts = spsa_engine_bundle
                        if not mt.supports_nodestime(eb, eopts, job_nodestime):
                            raise RuntimeError(
                                f"engine binary {eb} does not support UCI option nodestime={job_nodestime}"
                            )
                        probed_bins.add(eb)
                    else:
                        for ba, _, _, _, _, bb, _, _, _, _, oa, ob in resolved_matchups.values():
                            for b_path, b_opts in ((ba, oa), (bb, ob)):
                                if b_path not in probed_bins:
                                    if not mt.supports_nodestime(b_path, b_opts, job_nodestime):
                                        raise RuntimeError(
                                            f"engine binary {b_path} does not support UCI option nodestime={job_nodestime}"
                                        )
                                    probed_bins.add(b_path)
                    tc_scale = 1.0
                    tc_ms = (base_ms, inc_ms)
                else:
                    if not self.no_tc_scaling and not cfg.get("no_tc_scaling", False) and probe_bin is not None:
                        self._verify_binary_digest(probe_bin, probe_sha, "NPS probe")
                        worker_nps = self._probe_worker_nps(
                            probe_bin,
                            probe_sha,
                            use_nnue,
                            probe_concurrency,
                            nnue_path=run_nnue_path,
                            nnue_sha256=eff_nnue_sha,
                            nnue_black_path=run_nnue_black_path,
                            nnue_white_path=run_nnue_white_path,
                            nnue_black_sha256=eff_nnue_black_sha,
                            nnue_white_sha256=eff_nnue_white_sha,
                            rule=job_rule,
                        )
                        ref_nps = (
                            int(cfg["reference_nps"])
                            if cfg.get("reference_nps") is not None
                            else int(LEGACY_REFERENCE_NPS["nnue" if use_nnue else "classical"])
                        )
                        eff_reference_nps = ref_nps
                        tc_scale = ref_nps / max(1, worker_nps)
                    tc_ms = (base_ms * tc_scale, inc_ms * tc_scale)

            setup_complete = True

            # Bounded sliding-window dispatch + continuous slot replenishment:
            # - Only submit a task when a slot is free so cancelling mid-batch NEVER launches queued games.
            # - On multi-slot workers (active_slots > 1), replenish freed slots directly from the same job
            #   (`only_job_id`) whenever the local queue empties and there is no submit backpressure,
            #   eliminating the 20-35% batch-tail idle gap on 32-core burst spot instances!
            task_queue: collections.deque[dict[str, Any]] = collections.deque(tasks)
            exhausted_job = False
            coord_caps = self._refresh_coordinator_caps()
            replenish_enabled = (
                "only_job_id" in coord_caps
                and active_slots > 1
                and (self._max_loops is None or self._max_loops > 1)
            )
            nnue_sha_list = (
                sorted(self.nnue_by_sha.keys())
                if self.nnue_by_sha
                else ([self.nnue_sha256] if self.nnue_sha256 else [])
            )

            def replenish_for_job() -> None:
                nonlocal exhausted_job
                if exhausted_job or not replenish_enabled or pending_submit:
                    return
                with self._state_lock:
                    if self._stop_event.is_set() or jid in self._cancel_jobs or jid in self._paused_jobs:
                        return
                free_slots = max(0, active_slots - len(in_flight))
                if free_slots <= 0:
                    return
                # For async SPSA, claim only `free_slots` micro-batches so every new perturbation
                # reflects the Coordinator's freshest theta vector; for SPRT/tournament, prefetch up to 2x.
                need = min(free_slots if is_spsa else free_slots * 2, 64)
                try:
                    more = http_json(
                        self.server_url,
                        "/api/tasks/claim",
                        "POST",
                        {
                            "worker_id": self.worker_id,
                            "max_tasks": max(1, need),
                            "max_threads": self.max_threads,
                            "slots": free_slots,
                            "worker_platform": f"{platform.system()}/{platform.machine()}",
                            "has_nnue": bool(self.nnue_by_sha) or bool(self.nnue_path and self.nnue_path.is_file()),
                            "nnue_sha256": self.nnue_sha256,
                            "nnue_sha256s": nnue_sha_list,
                            "local_bin_digests": self.local_bin_digests,
                            "capabilities": list(self.capabilities),
                            "only_job_id": jid,
                        },
                        self.token,
                        timeout=15.0,
                    )
                except Exception:
                    return
                more_tasks = more.get("tasks") or []
                more_job = more.get("job")
                got_jid = more_job.get("job_id") if isinstance(more_job, dict) else None
                if not more_tasks or not got_jid:
                    exhausted_job = True
                    return
                if got_jid != jid:
                    # Defense-in-depth: if a legacy Coordinator ignored `only_job_id` and returned
                    # tasks for a different job, release those unstarted leases immediately!
                    foreign_items = [[int(t["task_idx"]), int(t["lease_epoch"])] for t in more_tasks]
                    try:
                        http_json(
                            self.server_url,
                            "/api/tasks/release",
                            "POST",
                            {"worker_id": self.worker_id, "job_id": got_jid, "task_indices": foreign_items},
                            self.token,
                            timeout=10.0,
                        )
                    except Exception:
                        pass
                    exhausted_job = True
                    return
                new_keys = {(jid, int(t["task_idx"]), int(t["lease_epoch"])) for t in more_tasks}
                batch_keys.update(new_keys)
                with self._state_lock:
                    self._active_tasks.update(new_keys)
                task_queue.extend(more_tasks)

            def release_unstarted_queue() -> str:
                """Atomically release unstarted prefetched tasks ONLY if job is still paused (P1-02).

                Returns:
                  - 'released': tasks were released (or queue was empty)
                  - 'keep_tasks': Coordinator signaled keep_tasks=True (raced into draining/resumed)
                  - 'error': transient transport failure; retain leases and let outer 1s loop retry
                """
                if not task_queue:
                    return "released"
                candidates: list[tuple[dict[str, Any], tuple[str, int, int]]] = []
                for qt in list(task_queue):
                    q_key = (jid, int(qt["task_idx"]), int(qt["lease_epoch"]))
                    if q_key in started_keys or q_key in completed_keys:
                        continue
                    with self._state_lock:
                        if q_key in self._spooled_keys or q_key in self._unacked_results:
                            continue
                    candidates.append((qt, q_key))
                if not candidates:
                    return "released"
                to_release = [[k[1], k[2]] for _, k in candidates]
                try:
                    resp = http_json(
                        self.server_url,
                        "/api/tasks/release",
                        "POST",
                        {
                            "worker_id": self.worker_id,
                            "job_id": jid,
                            "task_indices": to_release,
                            "only_if_paused": True,
                        },
                        self.token,
                        timeout=10.0,
                    )
                except Exception:
                    # Do NOT drop local tasks without coordinator confirmation; retry from outer loop.
                    return "error"
                if resp.get("keep_tasks"):
                    with self._state_lock:
                        self._paused_jobs.discard(jid)
                    return "keep_tasks"
                released_key_set = {k for _, k in candidates}
                remaining_q = collections.deque(
                    qt for qt in task_queue if (jid, int(qt["task_idx"]), int(qt["lease_epoch"])) not in released_key_set
                )
                task_queue.clear()
                task_queue.extend(remaining_q)
                with self._state_lock:
                    for q_key in released_key_set:
                        self._active_tasks.discard(q_key)
                for q_key in released_key_set:
                    batch_keys.discard(q_key)
                return "released"

            def record_completed_result(res: dict[str, Any]) -> None:
                key = (jid, int(res["task_idx"]), int(res["lease_epoch"]))
                completed_keys.add(key)
                # Retain completed result/fault in memory FIRST so even a disk-full spool failure
                # still attempts immediate coordinator reporting and NEVER releases the lease!
                with self._state_lock:
                    self._unacked_results[key] = (self.worker_id, res)
                    self._active_tasks.add(key)
                    self._started_tasks.discard(key)
                try:
                    self._save_pending_result(jid, res)
                except OSError as e:
                    print(
                        f"[worker:{self.name}] WARNING: failed to spool {jid} pair {key[1]} to disk ({e}); "
                        "retaining in memory and attempting direct coordinator submit",
                        file=sys.stderr,
                        flush=True,
                    )
                pending_submit.append(res)

            pool = concurrent.futures.ThreadPoolExecutor(max_workers=active_slots)
            in_flight: dict[concurrent.futures.Future[dict[str, Any] | None], tuple[str, int, int]] = {}
            force_aborted = False
            try:
                def fill_slots() -> None:
                    while len(in_flight) < active_slots:
                        with self._state_lock:
                            if self._stop_event.is_set() or jid in self._cancel_jobs:
                                return
                            paused_hit = jid in self._paused_jobs
                        if paused_hit:
                            rel_st = release_unstarted_queue()
                            if rel_st == "keep_tasks":
                                # Coordinator returned keep_tasks=True (raced into draining/resumed) -> keep filling!
                                continue
                            # 'released' or transient 'error' -> return to outer 1s wait loop (avoid busy-looping on network error)
                            return
                        if not task_queue:
                            replenish_for_job()
                            if not task_queue:
                                return
                        t = task_queue.popleft()
                        t_key = (jid, int(t["task_idx"]), int(t["lease_epoch"]))
                        started_keys.add(t_key)
                        with self._state_lock:
                            self._started_tasks.add(t_key)
                        if is_spsa:
                            assert spsa_engine_bundle is not None
                            eb, esha, esrc, ennm, enns, eopts = spsa_engine_bundle
                            fut = pool.submit(
                                self._play_spsa_task,
                                job, t,
                                eb, esha, esrc, ennm, enns,
                                eopts, tc_ms, tc_scale, worker_nps,
                                eff_reference_nps,
                                run_nnue_path if use_nnue else None,
                                run_nnue_black_path if use_nnue else None,
                                run_nnue_white_path if use_nnue else None,
                                eff_nnue_black_sha,
                                eff_nnue_white_sha,
                            )
                        else:
                            mid = int(t["matchup_id"])
                            ba, sa, srca, nnma, nnsa, bb, sb, srcb, nnmb, nnsb, oa, ob = resolved_matchups[mid]
                            fut = pool.submit(
                                self._play_one_task,
                                job, t,
                                ba, sa, srca, nnma, nnsa,
                                bb, sb, srcb, nnmb, nnsb,
                                oa, ob, tc_ms, tc_scale, worker_nps,
                                eff_reference_nps,
                                run_nnue_path if use_nnue else None,
                                run_nnue_black_path if use_nnue else None,
                                run_nnue_white_path if use_nnue else None,
                                eff_nnue_black_sha,
                                eff_nnue_white_sha,
                                eff_cand_nnue_black_sha if job["kind"] == "sprt" else eff_nnue_black_sha,
                                eff_cand_nnue_white_sha if job["kind"] == "sprt" else eff_nnue_white_sha,
                                run_cand_nnue_path if (use_nnue and job["kind"] == "sprt") else None,
                                run_cand_nnue_black_path if (use_nnue and job["kind"] == "sprt") else None,
                                run_cand_nnue_white_path if (use_nnue and job["kind"] == "sprt") else None,
                            )
                        in_flight[fut] = t_key

                fill_slots()
                while in_flight:
                    done_futs, _ = concurrent.futures.wait(
                        in_flight.keys(), timeout=1.0, return_when=concurrent.futures.FIRST_COMPLETED
                    )
                    with self._state_lock:
                        is_paused_now = jid in self._paused_jobs
                    if is_paused_now and task_queue:
                        # Release unstarted prefetched tasks BEFORE submitting completions so a
                        # completion that crosses the SPRT bound during pause never strands them in draining!
                        release_unstarted_queue()
                    for fut in done_futs:
                        f_key = in_flight.pop(fut)
                        res = fut.result()
                        if res is None:
                            # Clean shutdown/cancel abort returned None without result/fault -> allow release.
                            started_keys.discard(f_key)
                            with self._state_lock:
                                self._started_tasks.discard(f_key)
                            continue
                        record_completed_result(res)
                        if len(pending_submit) >= 1:
                            with self._state_lock:
                                paused_before_submit = jid in self._paused_jobs
                            if paused_before_submit and task_queue:
                                release_unstarted_queue()
                            self._flush_pending_submit(jid, pending_submit, retries=0)
                    fill_slots()
            except KeyboardInterrupt:
                force_aborted = True
                # Harvest any futures that already finished so results/faults are durably spooled!
                for fut, f_key in list(in_flight.items()):
                    if fut.done() and not fut.cancelled():
                        try:
                            res = fut.result()
                        except Exception:
                            res = None
                        if res is not None:
                            record_completed_result(res)
                raise
            finally:
                pool.shutdown(wait=not force_aborted, cancel_futures=force_aborted)

            if pending_submit:
                delays = getattr(self, "_submit_retry_delays", (0.5, 1.0, 2.0, 4.0, 8.0))
                if not self._flush_pending_submit(jid, pending_submit, retries=len(delays)):
                    raise RuntimeError(
                        f"failed to submit {len(pending_submit)} completed task(s) for {jid} after retries "
                        "(retained in spool/memory for retry)"
                    )
        except Exception:
            if not setup_complete and not completed_keys:
                with self._state_lock:
                    self._job_skip_until[jid] = time.monotonic() + self._job_skip_ttl_s
            raise
        finally:
            with self._state_lock:
                unstarted_leftover: list[list[int]] = []
                for key in sorted(batch_keys):
                    j, tidx, ep = key
                    if (
                        key in started_keys
                        or key in completed_keys
                        or key in self._spooled_keys
                        or key in self._unacked_results
                    ):
                        # Keep started/spooled/unconfirmed tasks out of unstarted release!
                        continue
                    unstarted_leftover.append([tidx, ep])
                    self._active_tasks.discard(key)
                self._current_job_id = None
                self._paused_jobs.discard(jid)
            if unstarted_leftover:
                try:
                    http_json(
                        self.server_url, "/api/tasks/release", "POST",
                        {"worker_id": self.worker_id, "job_id": jid, "task_indices": unstarted_leftover},
                        self.token, timeout=10.0,
                    )
                except Exception:
                    pass

    def run(self) -> None:
        try:
            self.clean_shutdown_marker.unlink(missing_ok=True)
        except OSError:
            pass
        prio_label = apply_low_process_priority() if self.low_priority else "normal"
        self._refresh_coordinator_caps()
        if self.sync_weights:
            self._sync_weights_from_coordinator()
        self._send_heartbeat()
        hb = threading.Thread(target=self._heartbeat_loop, daemon=True)
        hb.start()
        print(
            f"[worker:{self.name}] online id={self.worker_id} contributor={self.contributor} "
            f"platform={platform.system()}/{platform.machine()} preset={self.engine_mgr.preset} "
            f"max_threads={self.max_threads} slots={self.slots} priority={prio_label}",
            flush=True,
        )
        loops = 0
        try:
            while not self._stop_event.is_set():
                if self._max_loops is not None and loops >= self._max_loops:
                    break
                loops += 1

                # Always flush any durably spooled results before claiming new work!
                if not self._drain_pending_spool(retries=0):
                    self._stop_event.wait(self.poll_s)
                    continue

                now_mono = time.monotonic()
                with self._state_lock:
                    self._job_skip_until = {j: u for j, u in self._job_skip_until.items() if u > now_mono}
                    skip_ids = sorted(self._job_skip_until.keys())
                    need_w_sync = self.sync_weights and self._weights_need_sync
                if need_w_sync:
                    if self._sync_weights_from_coordinator() > 0:
                        self._send_heartbeat()

                with self._state_lock:
                    claim_nnue_shas = (
                        sorted(self.nnue_by_sha.keys())
                        if self.nnue_by_sha
                        else ([self.nnue_sha256] if self.nnue_sha256 else [])
                    )
                    claim_has_nnue = bool(claim_nnue_shas) or bool(self.nnue_path and self.nnue_path.is_file())
                    claim_nnue_sha = self.nnue_sha256

                try:
                    claim = http_json(
                        self.server_url,
                        "/api/tasks/claim",
                        "POST",
                        {
                            "worker_id": self.worker_id,
                            "max_tasks": max(1, min(self.slots * 2, 64)),
                            "max_threads": self.max_threads,
                            "slots": self.slots,
                            "worker_platform": f"{platform.system()}/{platform.machine()}",
                            "has_nnue": claim_has_nnue,
                            "nnue_sha256": claim_nnue_sha,
                            "nnue_sha256s": claim_nnue_shas,
                            "local_bin_digests": self.local_bin_digests,
                            "skip_job_ids": skip_ids,
                            "capabilities": list(self.capabilities),
                        },
                        self.token,
                        timeout=20.0,
                    )
                except Exception as e:
                    print(f"[worker:{self.name}] claim failed: {e}", file=sys.stderr, flush=True)
                    self._stop_event.wait(self.poll_s)
                    continue

                job = claim.get("job")
                tasks = claim.get("tasks") or []
                if not job or not tasks:
                    if self.sync_weights and (time.monotonic() - self._last_weight_sync_mono >= 30.0):
                        if self._sync_weights_from_coordinator() > 0:
                            self._send_heartbeat()
                            continue
                    if self.idle_exit_s > 0.0:
                        if self._idle_since is None:
                            self._idle_since = time.monotonic()
                        elif time.monotonic() - self._idle_since >= self.idle_exit_s:
                            print(
                                f"[worker:{self.name}] idle for >= {self.idle_exit_s:.0f}s with no pending jobs; exiting cleanly.",
                                flush=True,
                            )
                            break
                    self._stop_event.wait(self.poll_s)
                    continue

                self._idle_since = None
                with self._state_lock:
                    self._paused_jobs.discard(str(job["job_id"]))
                unit_lbl = "batch(es)" if job.get("kind") == "spsa" else "pair(s)"
                print(
                    f"[worker:{self.name}] claimed {len(tasks)} {unit_lbl} for {job['job_id']} ({job['name']})",
                    flush=True,
                )
                try:
                    self._execute_batch(job, tasks)
                except Exception as e:
                    print(f"[worker:{self.name}] batch error on {job['job_id']}: {e}", file=sys.stderr, flush=True)
                    self._stop_event.wait(self.poll_s)
        finally:
            self._stop_event.set()
            drained_ok = self._drain_pending_spool(retries=2, allow_when_stopping=True)
            # Release ONLY truly unstarted tasks; NEVER release started, spooled, or unconfirmed results!
            by_job_release: dict[str, list[list[int]]] = {}
            with self._state_lock:
                for (j, tidx, ep) in list(self._active_tasks):
                    if (
                        (j, tidx, ep) not in self._started_tasks
                        and (j, tidx, ep) not in self._spooled_keys
                        and (j, tidx, ep) not in self._unacked_results
                    ):
                        by_job_release.setdefault(j, []).append([tidx, ep])
            for jid, items in by_job_release.items():
                try:
                    http_json(
                        self.server_url, "/api/tasks/release", "POST",
                        {"worker_id": self.worker_id, "job_id": jid, "task_indices": items},
                        self.token, timeout=10.0,
                    )
                except Exception:
                    pass
            disk_pending, mem_pending = self._has_pending_spool_or_unacked()
            if drained_ok and disk_pending == 0 and mem_pending == 0:
                try:
                    self.work_dir.mkdir(parents=True, exist_ok=True)
                    tmp_m = self.clean_shutdown_marker.with_suffix(".json.tmp")
                    tmp_m.write_text(
                        json.dumps(
                            {
                                "clean": True,
                                "worker_id": self.worker_id,
                                "pid": os.getpid(),
                                "time": utc_iso(),
                                "pending_spool": 0,
                            }
                        ),
                        encoding="utf-8",
                    )
                    os.replace(tmp_m, self.clean_shutdown_marker)
                except OSError:
                    pass


# ---------------------------------------------------------------------------
# CLI Entrypoints
# ---------------------------------------------------------------------------

def cmd_server(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("MOMOKU_CLUSTER_TOKEN", "")
    worker_token = getattr(args, "worker_token", None) or os.environ.get("MOMOKU_CLUSTER_WORKER_TOKEN", "")
    if not is_loopback_host(args.host) and not token:
        raise SystemExit(
            f"Refusing to listen on non-loopback host {args.host!r} without --token or MOMOKU_CLUSTER_TOKEN."
        )
    webhook_url = (getattr(args, "notify_webhook", None) or os.environ.get("MOMOKU_CLUSTER_WEBHOOK", "")).strip()
    webhook_fmt = str(getattr(args, "notify_format", None) or os.environ.get("MOMOKU_CLUSTER_WEBHOOK_FORMAT", "generic")).strip().lower()
    notifier = ClusterNotifier(webhook_url, fmt=webhook_fmt) if webhook_url else None
    hb_reclaim_s = float(getattr(args, "heartbeat_reclaim_s", DEFAULT_HEARTBEAT_RECLAIM_S))
    draining_policy = normalize_draining_policy(getattr(args, "draining_policy", DEFAULT_DRAINING_POLICY))
    weights_dirs = [Path(d) for d in (getattr(args, "weights_dir", None) or [])]
    store = ClusterStore(
        Path(args.db),
        repo_dir=Path(args.repo),
        notifier=notifier,
        heartbeat_reclaim_s=hb_reclaim_s,
        draining_policy=draining_policy,
        weights_dirs=weights_dirs,
    )
    srv = ClusterHTTPServer((args.host, args.port), store, token, worker_token=worker_token or None)
    auth_desc = (
        "admin+worker"
        if (token and worker_token)
        else ("enabled" if token else "loopback-only")
    )
    print(
        f"[cluster] Coordinator listening on http://{args.host}:{args.port} "
        f"(db={args.db}, auth={auth_desc}, draining={draining_policy}, "
        f"hb_reclaim={hb_reclaim_s:.0f}s, weights={len(store.list_weight_artifacts())}, "
        f"webhook={'on:' + webhook_fmt if notifier else 'off'})",
        flush=True,
    )

    def _shutdown(_signum: int, _frame: Any) -> None:
        threading.Thread(target=srv.shutdown, daemon=True).start()

    for sig in (signal.SIGINT, signal.SIGTERM):
        try:
            signal.signal(sig, _shutdown)
        except Exception:
            pass
    try:
        srv.serve_forever()
    finally:
        store.close()
        if notifier is not None:
            notifier.close()
    return 0


def resolve_cli_nnue_pins(args: argparse.Namespace) -> tuple[str | None, str | None, str | None]:
    raw_single = getattr(args, "nnue", None)
    raw_single_sha = getattr(args, "nnue_sha256", None)
    raw_black = getattr(args, "nnue_black", None)
    raw_white = getattr(args, "nnue_white", None)
    raw_black_sha = getattr(args, "nnue_black_sha256", None)
    raw_white_sha = getattr(args, "nnue_white_sha256", None)

    has_any_single = bool(raw_single or raw_single_sha)
    has_any_black = bool(raw_black or raw_black_sha)
    has_any_white = bool(raw_white or raw_white_sha)
    has_any_dual = has_any_black or has_any_white

    if args.no_nnue:
        if has_any_single or has_any_dual:
            raise ValueError(
                "cannot combine --no-nnue with --nnue / --nnue-sha256 / --nnue-black / --nnue-white"
            )
        return None, None, None
    if has_any_single and has_any_dual:
        raise ValueError("cannot combine --nnue / --nnue-sha256 with --nnue-black / --nnue-white")
    if has_any_black != has_any_white:
        raise ValueError("both black (--nnue-black/--nnue-black-sha256) and white (--nnue-white/--nnue-white-sha256) must be specified together")

    def _resolve_one(path_val: Any, sha_val: Any, label: str) -> str:
        resolved_sha: str | None = None
        if sha_val:
            resolved_sha = str(sha_val).strip().lower()
            if not SHA256_RE.fullmatch(resolved_sha):
                raise ValueError(f"invalid {label} sha256: {sha_val!r}")
        if path_val:
            p = Path(str(path_val)).expanduser().resolve()
            if not p.is_file():
                raise FileNotFoundError(f"{label} NNUE weight file not found: {p}")
            file_sha = mt.sha256_file(p).lower()
            if resolved_sha is not None and file_sha != resolved_sha:
                raise ValueError(f"{label} NNUE file sha256 {file_sha} != pinned {resolved_sha}")
            return file_sha
        assert resolved_sha is not None
        return resolved_sha

    if has_any_dual:
        b_sha = _resolve_one(raw_black, raw_black_sha, "black")
        w_sha = _resolve_one(raw_white, raw_white_sha, "white")
        return normalize_job_nnue_pins(True, None, b_sha, w_sha)
    if has_any_single:
        s_sha = _resolve_one(raw_single, raw_single_sha, "single")
        return normalize_job_nnue_pins(True, s_sha)

    rule = mt.normalize_rule(getattr(args, "rule", mt.DEFAULT_RULE), context="--rule")
    def_single, def_black, def_white = mt.find_default_nnue_resolved(rule)
    if def_black is not None and def_white is not None:
        return None, mt.sha256_file(def_black).lower(), mt.sha256_file(def_white).lower()
    if def_single is not None and def_single.is_file():
        return mt.sha256_file(def_single).lower(), None, None
    env_hint = {
        "freestyle": "MOMOKU_NNUE_WEIGHT",
        "standard": "MOMOKU_NNUE_STANDARD_WEIGHT",
        "renju": "MOMOKU_NNUE_RENJU_BLACK_WEIGHT + MOMOKU_NNUE_RENJU_WHITE_WEIGHT (or MOMOKU_NNUE_RENJU_WEIGHT)",
    }[rule]
    raise ValueError(
        f"NNUE jobs ({rule}) require pinned weight digest(s) at submission: pass --nnue-sha256 / --nnue PATH "
        f"(or --nnue-black + --nnue-white), set {env_hint}, or pass --no-nnue for classical"
    )


def resolve_cli_cand_nnue_pins(
    args: argparse.Namespace,
    *,
    base_sha256: str | None,
    base_black_sha256: str | None,
    base_white_sha256: str | None,
) -> tuple[str | None, str | None, str | None]:
    """Resolve optional --cand-nnue* CLI flags into normalized candidate SHA-256 pin(s)."""
    raw_single = getattr(args, "cand_nnue", None)
    raw_single_sha = getattr(args, "cand_nnue_sha256", None)
    raw_black = getattr(args, "cand_nnue_black", None)
    raw_white = getattr(args, "cand_nnue_white", None)
    raw_black_sha = getattr(args, "cand_nnue_black_sha256", None)
    raw_white_sha = getattr(args, "cand_nnue_white_sha256", None)

    for flag_name, raw_val in (
        ("--cand-nnue", raw_single),
        ("--cand-nnue-sha256", raw_single_sha),
        ("--cand-nnue-black", raw_black),
        ("--cand-nnue-white", raw_white),
        ("--cand-nnue-black-sha256", raw_black_sha),
        ("--cand-nnue-white-sha256", raw_white_sha),
    ):
        if raw_val is not None and str(raw_val).strip() == "":
            raise ValueError(f"{flag_name} cannot be empty/blank")

    has_any_single = raw_single is not None or raw_single_sha is not None
    has_any_black = raw_black is not None or raw_black_sha is not None
    has_any_white = raw_white is not None or raw_white_sha is not None
    has_any_dual = has_any_black or has_any_white
    if not (has_any_single or has_any_dual):
        return None, None, None
    if getattr(args, "no_nnue", False):
        raise ValueError(
            "cannot combine --no-nnue with --cand-nnue / --cand-nnue-sha256 / --cand-nnue-black / --cand-nnue-white"
        )
    if has_any_single and has_any_dual:
        raise ValueError("cannot combine --cand-nnue / --cand-nnue-sha256 with --cand-nnue-black / --cand-nnue-white")
    if has_any_black != has_any_white:
        raise ValueError(
            "both candidate black (--cand-nnue-black/--cand-nnue-black-sha256) and "
            "white (--cand-nnue-white/--cand-nnue-white-sha256) must be specified together"
        )

    def _resolve_one(path_val: Any, sha_val: Any, label: str) -> str:
        resolved_sha: str | None = None
        if sha_val is not None:
            resolved_sha = str(sha_val).strip().lower()
            if not SHA256_RE.fullmatch(resolved_sha):
                raise ValueError(f"invalid {label} sha256: {sha_val!r}")
        if path_val is not None:
            p = Path(str(path_val)).expanduser().resolve()
            if not p.is_file():
                raise FileNotFoundError(f"{label} NNUE weight file not found: {p}")
            file_sha = mt.sha256_file(p).lower()
            if resolved_sha is not None and file_sha != resolved_sha:
                raise ValueError(f"{label} NNUE file sha256 {file_sha} != pinned {resolved_sha}")
            return file_sha
        assert resolved_sha is not None
        return resolved_sha

    if has_any_dual:
        cb = _resolve_one(raw_black, raw_black_sha, "cand_black")
        cw = _resolve_one(raw_white, raw_white_sha, "cand_white")
        return normalize_job_cand_nnue_pins(
            True,
            base_sha256=base_sha256,
            base_black_sha256=base_black_sha256,
            base_white_sha256=base_white_sha256,
            cand_nnue_black_sha256_raw=cb,
            cand_nnue_white_sha256_raw=cw,
        )
    cs = _resolve_one(raw_single, raw_single_sha, "cand")
    return normalize_job_cand_nnue_pins(
        True,
        base_sha256=base_sha256,
        base_black_sha256=base_black_sha256,
        base_white_sha256=base_white_sha256,
        cand_nnue_sha256_raw=cs,
    )


def verify_job_creation_cand_nnue(
    resp: dict[str, Any],
    cand_sha256: str | None,
    cand_black_sha256: str | None = None,
    cand_white_sha256: str | None = None,
) -> None:
    if cand_sha256:
        got = str(resp.get("cand_nnue_sha256") or "").strip().lower()
        if got != cand_sha256.lower():
            raise RuntimeError(
                f"Coordinator response did not confirm cand_nnue_sha256={cand_sha256!r} (got {got!r}); "
                "job may have been silently downgraded on an older Coordinator"
            )
    if cand_black_sha256 or cand_white_sha256:
        got_b = str(resp.get("cand_nnue_black_sha256") or "").strip().lower()
        got_w = str(resp.get("cand_nnue_white_sha256") or "").strip().lower()
        if got_b != (cand_black_sha256 or "").lower() or got_w != (cand_white_sha256 or "").lower():
            raise RuntimeError(
                f"Coordinator response did not confirm cand dual NNUE=({cand_black_sha256!r}, {cand_white_sha256!r}) "
                f"(got ({got_b!r}, {got_w!r}))"
            )


def _collect_cli_upload_weight_items(
    rule: str,
    ns: argparse.Namespace,
    *,
    base_sha256: str | None,
    base_black_sha256: str | None,
    base_white_sha256: str | None,
    cand_sha256: str | None = None,
    cand_black_sha256: str | None = None,
    cand_white_sha256: str | None = None,
) -> list[tuple[Path, str | None]]:
    """Collect local (path, expected_sha256) upload pairs consistently across submit-sprt and submit-batch."""
    if getattr(ns, "no_nnue", False):
        return []
    items: list[tuple[Path, str | None]] = []
    explicit_pairs = (
        ("nnue", base_sha256),
        ("nnue_black", base_black_sha256),
        ("nnue_white", base_white_sha256),
        ("cand_nnue", cand_sha256 or base_sha256),
        ("cand_nnue_black", cand_black_sha256 or base_black_sha256),
        ("cand_nnue_white", cand_white_sha256 or base_white_sha256),
    )
    for attr, pin_sha in explicit_pairs:
        val = getattr(ns, attr, None)
        if val is not None and str(val).strip() != "":
            items.append((Path(str(val)), pin_sha))
    has_explicit_base = any(
        getattr(ns, a, None) is not None and str(getattr(ns, a, "")).strip() != ""
        for a in ("nnue", "nnue_sha256", "nnue_black", "nnue_white", "nnue_black_sha256", "nnue_white_sha256")
    )
    if not has_explicit_base:
        def_s, def_b, def_w = mt.find_default_nnue_resolved(rule)
        if def_b is not None and def_w is not None and def_b.is_file() and def_w.is_file():
            items.append((def_b, base_black_sha256))
            items.append((def_w, base_white_sha256))
        elif def_s is not None and def_s.is_file():
            items.append((def_s, base_sha256))
    return items


def _upload_cli_weight_files(
    server_url: str,
    items: list[Path | tuple[Path, str | None]],
    token: str | None,
) -> list[dict[str, Any]]:
    seen_sha_by_path: dict[Path, str | None] = {}
    unique_items: list[tuple[Path, str | None]] = []
    for entry in items:
        if isinstance(entry, tuple):
            raw_p, exp_sha = entry
        else:
            raw_p, exp_sha = entry, None
        rp = raw_p.expanduser().resolve()
        norm_sha = exp_sha.strip().lower() if isinstance(exp_sha, str) and exp_sha.strip() else None
        if rp in seen_sha_by_path:
            prev_sha = seen_sha_by_path[rp]
            if prev_sha is not None and norm_sha is not None and prev_sha != norm_sha:
                raise ValueError(
                    f"NNUE weight file {rp} resolved to conflicting digests ({prev_sha} vs {norm_sha}); aborting upload"
                )
            if prev_sha is None and norm_sha is not None:
                seen_sha_by_path[rp] = norm_sha
                unique_items = [(p, norm_sha if p == rp else s) for p, s in unique_items]
            continue
        seen_sha_by_path[rp] = norm_sha
        unique_items.append((rp, norm_sha))
    if not unique_items:
        return []
    ensure_coordinator_supports_rule(server_url, mt.DEFAULT_RULE, token, extra_caps=("weight_upload",))
    uploaded: list[dict[str, Any]] = []
    for p, exp_sha in unique_items:
        res = http_upload_weight(server_url, p, token=token, expected_sha256=exp_sha)
        status_tag = "already present" if res.get("already_present") else "uploaded"
        print(
            f"[cluster] weight {status_tag}: {res.get('filename')} ({str(res.get('sha256') or '')[:12]}...)",
            file=sys.stderr,
            flush=True,
        )
        uploaded.append(res)
    return uploaded


def ensure_coordinator_supports_rule(
    server_url: str,
    rule: str,
    token: str | None,
    *,
    dual_nnue: bool = False,
    extra_caps: list[str] | tuple[str, ...] = (),
) -> None:
    """Fail fast before POST /api/jobs if an older Coordinator lacks required capabilities."""
    eff_rule = mt.normalize_rule(rule, context="--rule")
    req_caps: list[str] = []
    rule_cap = required_capability_for_rule(eff_rule)
    if rule_cap is not None:
        req_caps.append(rule_cap)
    if dual_nnue and "renju_rule" not in req_caps:
        req_caps.append("renju_rule")
    for c in extra_caps:
        if c and c not in req_caps:
            req_caps.append(c)
    if not req_caps:
        return
    health = http_json(server_url, "/api/health", "GET", None, token)
    caps = health.get("capabilities")
    proto_ver = health.get("protocol_version")
    missing = [c for c in req_caps if not isinstance(caps, list) or c not in caps]
    if (
        not isinstance(proto_ver, int)
        or isinstance(proto_ver, bool)
        or proto_ver < COORDINATOR_PROTOCOL_VERSION
        or missing
    ):
        raise RuntimeError(
            f"Coordinator at {server_url} does not advertise required capability {', '.join(missing)!r} "
            f"(protocol_version={proto_ver!r}, capabilities={caps!r}); "
            f"upgrade Coordinator before submitting {eff_rule}{' dual-NNUE' if dual_nnue else ''} jobs"
        )


def verify_job_creation_rule(resp: dict[str, Any], rule: str) -> None:
    eff_rule = mt.normalize_rule(rule, context="--rule")
    if eff_rule == "freestyle":
        return
    got = resp.get("rule")
    if str(got or "").strip().lower() != eff_rule:
        raise RuntimeError(
            f"Coordinator response did not confirm rule={eff_rule!r} (got {got!r}); "
            "job may have been silently downgraded on an older Coordinator"
        )


def verify_job_creation_draining_policy(resp: dict[str, Any], draining_policy: str | None) -> None:
    if not draining_policy:
        return
    expected = normalize_draining_policy(draining_policy)
    got = resp.get("draining_policy")
    if str(got or "").strip().lower() != expected:
        raise RuntimeError(
            f"Coordinator response did not confirm draining_policy={expected!r} (got {got!r}); "
            "job may have been silently downgraded on an older Coordinator"
        )


def _is_spsa_scope_eligible(
    entry: dict[str, Any],
    *,
    no_nnue: bool,
    mode: str = "clock",
    nnue_policy_disabled: bool = False,
) -> bool:
    scope = str(entry.get("scope") or "shared").strip().lower()
    group = str(entry.get("group") or entry.get("category") or "").strip().lower()
    if scope == "fixed":
        return False
    if scope == "clock" and str(mode or "").strip().lower() != "clock":
        return False
    if scope == "classical" and not no_nnue:
        return False
    if scope == "nnue" and no_nnue:
        return False
    if nnue_policy_disabled and group == "policy_lmr":
        return False
    return True


def _reject_ineligible_spsa_param(
    entry: dict[str, Any],
    *,
    no_nnue: bool,
    mode: str = "clock",
    nnue_policy_disabled: bool = False,
) -> None:
    scope = str(entry.get("scope") or "shared").strip().lower()
    group = str(entry.get("group") or entry.get("category") or "").strip().lower()
    name = entry.get("name")
    if scope == "fixed":
        raise ValueError(
            f"parameter {name!r} has scope='fixed' (non-tunable control/collinear/OS margin); "
            "pass explicit --param-spec Name=Init:Min:Max:Step only for deliberate manual ablations"
        )
    if scope == "clock" and str(mode or "").strip().lower() != "clock":
        raise ValueError(
            f"parameter {name!r} has scope='clock' (ignored in mode={mode!r}); "
            "pass --mode clock to tune clock time-management parameters"
        )
    if scope == "classical" and not no_nnue:
        raise ValueError(
            f"parameter {name!r} has scope='classical' (excluded from default NNUE SPSA); "
            "use --no-nnue for classical tuning or pass explicit --param-spec for manual ablations"
        )
    if scope == "nnue" and no_nnue:
        raise ValueError(
            f"parameter {name!r} has scope='nnue' (inactive with --no-nnue); "
            "enable NNUE or omit it from classical SPSA"
        )
    if nnue_policy_disabled and group == "policy_lmr":
        raise ValueError(
            f"parameter {name!r} belongs to group='policy_lmr' which is inactive when NNUEPolicyWeight=0"
        )


def _has_zero_nnue_policy_weight(opts: dict[str, Any] | None) -> bool:
    for k, v in (opts or {}).items():
        if str(k).strip().lower() == "nnuepolicyweight":
            try:
                return int(str(v).strip()) <= 0
            except ValueError:
                return False
    return False


def _resolve_spsa_cli_params(
    repo_dir: Path,
    rule: str,
    *,
    category: str | None = None,
    group: str | None = None,
    params_csv: str | None = None,
    param_specs: list[str] | None = None,
    no_nnue: bool = False,
    mode: str = "clock",
    base_opts: dict[str, Any] | None = None,
) -> list[dict[str, Any]]:
    selected: list[dict[str, Any]] = []
    by_name_idx: dict[str, int] = {}
    nnue_policy_disabled = _has_zero_nnue_policy_weight(base_opts)

    selectors_used = sum(bool(x) for x in (params_csv, group, category))
    if selectors_used > 1:
        raise ValueError("specify at most one of --params, --group, or --category (you may combine any with --param-spec)")

    if params_csv or group or category or not param_specs:
        catalog = load_tunable_params_from_source(repo_dir, rule=rule)
        cat_by_ci = {p["name"].lower(): p for p in catalog}
        if params_csv:
            wanted = [x.strip() for x in str(params_csv).split(",") if x.strip()]
            if not wanted:
                raise ValueError("--params must list at least one parameter name")
            for w in wanted:
                entry = cat_by_ci.get(w.lower())
                if entry is None:
                    raise ValueError(f"unknown tunable parameter {w!r} in src/search_params.h")
                _reject_ineligible_spsa_param(
                    entry, no_nnue=no_nnue, mode=mode, nnue_policy_disabled=nnue_policy_disabled
                )
                key = entry["name"].lower()
                if key not in by_name_idx:
                    by_name_idx[key] = len(selected)
                    selected.append(dict(entry))
        elif group:
            if not all(bool(p.get("_has_group_meta", False)) for p in catalog):
                raise ValueError(
                    "SPSA --group requires explicit tuneGroup/tuneScope metadata in src/search_params.h; "
                    "upgrade the catalog checkout or use --params / --param-spec"
                )
            wanted_groups = [x.strip().lower() for x in str(group).split(",") if x.strip()]
            if not wanted_groups:
                raise ValueError("--group must list at least one tune group name")
            known_groups = {str(p.get("group") or "").lower() for p in catalog}
            for wg in wanted_groups:
                if wg not in known_groups:
                    avail = sorted(g for g in known_groups if g != "fixed")
                    raise ValueError(f"unknown SPSA group {wg!r}; expected one of {avail}")
                matched_group = [e for e in catalog if str(e.get("group") or "").lower() == wg]
                eligible = [
                    e
                    for e in matched_group
                    if _is_spsa_scope_eligible(
                        e, no_nnue=no_nnue, mode=mode, nnue_policy_disabled=nnue_policy_disabled
                    )
                ]
                if not eligible:
                    _reject_ineligible_spsa_param(
                        matched_group[0], no_nnue=no_nnue, mode=mode, nnue_policy_disabled=nnue_policy_disabled
                    )
                for entry in eligible:
                    key = entry["name"].lower()
                    if key not in by_name_idx:
                        by_name_idx[key] = len(selected)
                        selected.append(dict(entry))
        elif category:
            cat_l = str(category).strip().lower()
            for entry in catalog:
                if not _is_spsa_scope_eligible(
                    entry, no_nnue=no_nnue, mode=mode, nnue_policy_disabled=nnue_policy_disabled
                ):
                    continue
                if cat_l == "all" or str(entry.get("category") or "").lower() == cat_l:
                    key = entry["name"].lower()
                    if key not in by_name_idx:
                        by_name_idx[key] = len(selected)
                        selected.append(dict(entry))
            if not selected:
                avail = sorted(
                    {
                        str(p.get("category") or "")
                        for p in catalog
                        if _is_spsa_scope_eligible(
                            p, no_nnue=no_nnue, mode=mode, nnue_policy_disabled=nnue_policy_disabled
                        )
                    }
                )
                raise ValueError(
                    f"no eligible SPSA params for category {category!r} in mode={mode!r}; expected 'all' or one of {avail}"
                )

    for raw_spec in param_specs or []:
        parsed = parse_param_spec(raw_spec)
        key = parsed["name"].lower()
        if key in by_name_idx:
            selected[by_name_idx[key]] = parsed
        else:
            by_name_idx[key] = len(selected)
            selected.append(parsed)

    return normalize_spsa_params(selected)


def cmd_submit_sprt(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("MOMOKU_CLUSTER_TOKEN", "")
    repo_dir = Path(args.repo)
    rule = mt.normalize_rule(getattr(args, "rule", mt.DEFAULT_RULE), context="--rule")
    nnue_sha256, nnue_black_sha256, nnue_white_sha256 = resolve_cli_nnue_pins(args)
    cand_nnue_sha256, cand_nnue_black_sha256, cand_nnue_white_sha256 = resolve_cli_cand_nnue_pins(
        args,
        base_sha256=nnue_sha256,
        base_black_sha256=nnue_black_sha256,
        base_white_sha256=nnue_white_sha256,
    )
    follow_up: dict[str, Any] | None = None
    if getattr(args, "auto_ltc", False):
        ltc_preset = str(getattr(args, "ltc_preset", None) or "ltc")
        follow_up = {
            "kind": "sprt",
            "preset": ltc_preset,
            "mode": "clock",
            "tc": getattr(args, "ltc_tc", None),
            "elo0": getattr(args, "ltc_elo0", None),
            "elo1": getattr(args, "ltc_elo1", None),
            "max_pairs": getattr(args, "ltc_max_pairs", None),
            "openings": getattr(args, "ltc_openings", None) or "ltc",
            "priority_delta": 1,
        }
    win_adj = mt.resolve_win_adjudication(args)
    nodestime = mt.parse_nodestime(getattr(args, "nodestime", 0), use_nnue=not bool(args.no_nnue), context="--nodestime")
    if nodestime > 0 and args.mode != "clock":
        raise ValueError(f"--nodestime={nodestime} requires --mode clock (got --mode {args.mode})")
    sprt_caps = []
    if nodestime > 0:
        sprt_caps.append("nodestime")
    elif args.mode == "clock" and not args.no_tc_scaling:
        sprt_caps.append("pinned_reference_nps")
    if follow_up is not None:
        sprt_caps.append("pipelines")
        if "pinned_reference_nps" not in sprt_caps:
            sprt_caps.append("pinned_reference_nps")
    if win_adj is not None:
        sprt_caps.append("win_adjudication")
    if cand_nnue_sha256 or cand_nnue_black_sha256 or cand_nnue_white_sha256:
        sprt_caps.append("cand_nnue")
    req_draining_policy = getattr(args, "draining_policy", None)
    if req_draining_policy:
        sprt_caps.append("elastic_draining")
    if getattr(args, "upload_weights", False):
        sprt_caps.append("weight_upload")
    ensure_coordinator_supports_rule(
        args.server,
        rule,
        token,
        dual_nnue=bool(nnue_black_sha256 or nnue_white_sha256 or cand_nnue_black_sha256 or cand_nnue_white_sha256),
        extra_caps=tuple(sprt_caps),
    )
    if getattr(args, "upload_weights", False) and not args.no_nnue:
        to_upload = _collect_cli_upload_weight_items(
            rule,
            args,
            base_sha256=nnue_sha256,
            base_black_sha256=nnue_black_sha256,
            base_white_sha256=nnue_white_sha256,
            cand_sha256=cand_nnue_sha256,
            cand_black_sha256=cand_nnue_black_sha256,
            cand_white_sha256=cand_nnue_white_sha256,
        )
        _upload_cli_weight_files(args.server, to_upload, token)
    base_allowed = normalize_allowed_sha256(args.base_sha256, "--base-sha256") if args.base_sha256 else None
    cand_allowed = normalize_allowed_sha256(args.cand_sha256, "--cand-sha256") if args.cand_sha256 else None
    base_kind, base_commit, base_allowed = normalize_engine_spec(
        ref=args.base_ref,
        commit=None,
        kind="external" if base_allowed else "git",
        allowed_sha256=base_allowed,
        context="--base-ref",
        repo_dir=repo_dir,
    )
    cand_kind, cand_commit, cand_allowed = normalize_engine_spec(
        ref=args.cand_ref,
        commit=None,
        kind="external" if cand_allowed else "git",
        allowed_sha256=cand_allowed,
        context="--cand-ref",
        repo_dir=repo_dir,
    )
    base_opts = sanitize_and_validate_threads(parse_kv_pairs(args.base_opt), args.threads, "--base-opt")
    cand_opts = sanitize_and_validate_threads(parse_kv_pairs(args.cand_opt), args.threads, "--cand-opt")
    reject_nnue_file_in_opts(base_opts, "--base-opt")
    reject_nnue_file_in_opts(cand_opts, "--cand-opt")
    mt.reject_nodestime_in_opts(base_opts, "--base-opt")
    mt.reject_nodestime_in_opts(cand_opts, "--cand-opt")
    draw_adj = mt.resolve_draw_adjudication(args)
    payload = {
        "kind": "sprt",
        "name": args.name,
        "preset": args.preset,
        "rule": rule,
        "base_kind": base_kind,
        "base_ref": args.base_ref,
        "base_commit": base_commit,
        "base_allowed_sha256": base_allowed,
        "cand_kind": cand_kind,
        "cand_ref": args.cand_ref,
        "cand_commit": cand_commit,
        "cand_allowed_sha256": cand_allowed,
        "base_opts": base_opts,
        "cand_opts": cand_opts,
        "mode": args.mode,
        "tc": args.tc,
        **({"nodestime": nodestime} if nodestime > 0 else {}),
        "nodes": args.nodes,
        "movetime": args.movetime,
        "no_tc_scaling": args.no_tc_scaling,
        "threads": args.threads,
        "hash_mb": args.hash_mb,
        "no_nnue": args.no_nnue,
        "nnue_sha256": nnue_sha256,
        "nnue_black_sha256": nnue_black_sha256,
        "nnue_white_sha256": nnue_white_sha256,
        **({"cand_nnue_sha256": cand_nnue_sha256} if cand_nnue_sha256 is not None else {}),
        **(
            {
                "cand_nnue_black_sha256": cand_nnue_black_sha256,
                "cand_nnue_white_sha256": cand_nnue_white_sha256,
            }
            if cand_nnue_black_sha256 is not None and cand_nnue_white_sha256 is not None
            else {}
        ),
        "elo0": args.elo0,
        "elo1": args.elo1,
        "alpha": args.alpha,
        "beta": args.beta,
        "min_pairs": args.min_pairs,
        "max_pairs": args.max_pairs,
        "seed": args.seed,
        "batch_size": args.batch_size,
        "priority": args.priority,
        "openings": args.openings,
        "lease_ttl_s": args.lease_ttl,
        "no_draw_adjudication": args.no_draw_adjudication,
        "draw_adjudication": draw_adj,
        "no_win_adjudication": args.no_win_adjudication,
        "win_adjudication": win_adj,
        **({"draining_policy": args.draining_policy} if getattr(args, "draining_policy", None) else {}),
        **({"follow_up": follow_up} if follow_up is not None else {}),
    }
    resp = http_json(args.server, "/api/jobs", "POST", payload, token)
    verify_job_creation_rule(resp, rule)
    verify_job_creation_draining_policy(resp, req_draining_policy)
    verify_job_creation_cand_nnue(resp, cand_nnue_sha256, cand_nnue_black_sha256, cand_nnue_white_sha256)
    print(json.dumps(resp, ensure_ascii=False, indent=2))
    return 0


def cmd_upload_weight(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("MOMOKU_CLUSTER_TOKEN", "")
    paths = [Path(p) for p in (args.nnue or [])]
    if not paths:
        raise ValueError("upload-weight requires at least one --nnue PATH")
    uploaded = _upload_cli_weight_files(args.server, paths, token)
    print(json.dumps({"uploaded": uploaded}, ensure_ascii=False, indent=2))
    return 0


def cmd_submit_spsa(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("MOMOKU_CLUSTER_TOKEN", "")
    repo_dir = Path(args.repo)
    rule = mt.normalize_rule(getattr(args, "rule", mt.DEFAULT_RULE), context="--rule")
    nnue_sha256, nnue_black_sha256, nnue_white_sha256 = resolve_cli_nnue_pins(args)

    ltc_fu: dict[str, Any] | None = None
    if getattr(args, "auto_ltc", False):
        ltc_fu = {
            "kind": "sprt",
            "preset": str(getattr(args, "ltc_preset", None) or "ltc"),
            "mode": "clock",
            "tc": getattr(args, "ltc_tc", None),
            "elo0": getattr(args, "ltc_elo0", None),
            "elo1": getattr(args, "ltc_elo1", None),
            "max_pairs": getattr(args, "ltc_max_pairs", None),
            "openings": getattr(args, "ltc_openings", None) or "ltc",
            "priority_delta": 1,
        }
    follow_up: dict[str, Any] | None = None
    if getattr(args, "auto_stc", False):
        follow_up = {
            "kind": "sprt",
            "preset": str(getattr(args, "stc_preset", None) or "stc"),
            "mode": "clock",
            "tc": getattr(args, "stc_tc", None),
            "elo0": getattr(args, "stc_elo0", None),
            "elo1": getattr(args, "stc_elo1", None),
            "max_pairs": getattr(args, "stc_max_pairs", None),
            "openings": getattr(args, "stc_openings", None) or "stc",
            "priority_delta": 1,
            **({"follow_up": ltc_fu} if ltc_fu is not None else {}),
        }
    elif ltc_fu is not None:
        follow_up = ltc_fu

    win_adj = mt.resolve_win_adjudication(args)
    nodestime = mt.parse_nodestime(getattr(args, "nodestime", 0), use_nnue=not bool(args.no_nnue), context="--nodestime")
    eff_mode = args.mode or ("clock" if (nodestime > 0 or args.tc) else "movetime")
    if nodestime > 0 and eff_mode != "clock":
        raise ValueError(f"--nodestime={nodestime} requires --mode clock (got --mode {eff_mode})")
    eff_tc = args.tc
    sched_input = {
        "schedule": getattr(args, "schedule", None),
        "c_mult": getattr(args, "c_mult", None),
        "r_end": getattr(args, "r_end", None),
        "lr": getattr(args, "lr", None),
    }
    schedule, c_mult, r_end, lr = normalize_spsa_schedule(sched_input, context="submit-spsa")
    extra_caps_list = ["async_spsa"]
    if schedule == "fishtest" or c_mult != 1.0 or r_end is not None:
        extra_caps_list.append("spsa_fishtest")
    if follow_up is not None:
        extra_caps_list.append("pipelines")
        if "pinned_reference_nps" not in extra_caps_list:
            extra_caps_list.append("pinned_reference_nps")
    if nodestime > 0:
        extra_caps_list.append("nodestime")
    elif eff_mode == "clock" and not args.no_tc_scaling and "pinned_reference_nps" not in extra_caps_list:
        extra_caps_list.append("pinned_reference_nps")
    if win_adj is not None:
        extra_caps_list.append("win_adjudication")
    req_draining_policy = getattr(args, "draining_policy", None)
    if req_draining_policy:
        extra_caps_list.append("elastic_draining")
    ensure_coordinator_supports_rule(
        args.server,
        rule,
        token,
        dual_nnue=bool(nnue_black_sha256 or nnue_white_sha256),
        extra_caps=tuple(extra_caps_list),
    )
    eng_allowed = normalize_allowed_sha256(args.engine_sha256, "--engine-sha256") if args.engine_sha256 else None
    eng_kind, eng_commit, eng_allowed = normalize_engine_spec(
        ref=args.engine_ref,
        commit=None,
        kind="external" if eng_allowed else "git",
        allowed_sha256=eng_allowed,
        context="--engine-ref",
        repo_dir=repo_dir,
    )
    base_opts = sanitize_and_validate_threads(parse_kv_pairs(args.base_opt), 1, "--base-opt")
    reject_nnue_file_in_opts(base_opts, "--base-opt")
    mt.reject_nodestime_in_opts(base_opts, "--base-opt")
    params = _resolve_spsa_cli_params(
        repo_dir,
        rule,
        category=args.category,
        group=args.group,
        params_csv=args.params,
        param_specs=args.param_spec,
        no_nnue=bool(args.no_nnue),
        mode=eff_mode,
        base_opts=base_opts,
    )
    draw_adj = mt.resolve_draw_adjudication(args)
    payload = {
        "kind": "spsa",
        "name": args.name,
        "rule": rule,
        "engine_kind": eng_kind,
        "engine_ref": args.engine_ref,
        "engine_commit": eng_commit,
        "engine_allowed_sha256": eng_allowed,
        "base_opts": base_opts,
        "params": params,
        "mode": eff_mode,
        "tc": eff_tc,
        **({"nodestime": nodestime} if nodestime > 0 else {}),
        "nodes": args.nodes,
        "movetime": args.movetime,
        "no_tc_scaling": args.no_tc_scaling,
        "threads": 1,
        "hash_mb": args.hash_mb,
        "no_nnue": args.no_nnue,
        "nnue_sha256": nnue_sha256,
        "nnue_black_sha256": nnue_black_sha256,
        "nnue_white_sha256": nnue_white_sha256,
        "pairs_per_batch": args.pairs_per_batch,
        "total_batches": args.total_batches,
        "total_pairs": args.total_pairs,
        **({"schedule": schedule} if (schedule == "fishtest" or c_mult != 1.0 or getattr(args, "schedule", None) is not None) else {}),
        **({"c_mult": c_mult} if c_mult != 1.0 or schedule == "fishtest" else {}),
        **({"r_end": r_end} if r_end is not None else {}),
        **({"lr": lr} if lr is not None else {}),
        "alpha_exp": args.alpha_exp,
        "gamma_exp": args.gamma_exp,
        "A": args.A,
        "tail_frac": args.tail_frac,
        "seed": args.seed,
        "batch_size": args.batch_size,
        "priority": args.priority,
        "openings": args.openings or "stc",
        "lease_ttl_s": args.lease_ttl,
        "no_draw_adjudication": args.no_draw_adjudication,
        "draw_adjudication": draw_adj,
        "no_win_adjudication": args.no_win_adjudication,
        "win_adjudication": win_adj,
        **({"draining_policy": args.draining_policy} if getattr(args, "draining_policy", None) else {}),
        **({"follow_up": follow_up} if follow_up is not None else {}),
    }
    resp = http_json(args.server, "/api/jobs", "POST", payload, token)
    verify_job_creation_rule(resp, rule)
    verify_job_creation_draining_policy(resp, req_draining_policy)
    print(json.dumps(resp, ensure_ascii=False, indent=2))
    return 0


def cmd_submit_batch(args: argparse.Namespace) -> int:
    """Validate and submit a JSON manifest of SPRT / SPSA / Tournament jobs in one shot."""
    token = args.token or os.environ.get("MOMOKU_CLUSTER_TOKEN", "")
    repo_dir = Path(args.repo)
    manifest_path = Path(args.manifest).expanduser().resolve()
    if not manifest_path.is_file():
        raise FileNotFoundError(f"batch manifest not found: {manifest_path}")
    raw = json.loads(manifest_path.read_text(encoding="utf-8"))
    if isinstance(raw, list):
        defaults: dict[str, Any] = {}
        raw_jobs = raw
    elif isinstance(raw, dict) and isinstance(raw.get("jobs"), list):
        defaults = dict(raw.get("defaults") or {})
        raw_jobs = raw["jobs"]
    else:
        raise ValueError("batch manifest must be a JSON list of jobs or an object with a 'jobs' list")
    if not raw_jobs:
        raise ValueError("batch manifest contains no jobs")

    prepared: list[tuple[str, dict[str, Any], bool, tuple[str, ...]]] = []
    batch_upload_items: list[tuple[Path, str | None]] = []
    for idx, entry in enumerate(raw_jobs):
        if not isinstance(entry, dict):
            raise ValueError(f"manifest jobs[{idx}] must be a JSON object")
        spec = dict(defaults)
        spec.update(entry)
        kind = str(spec.get("kind") or "sprt").strip().lower()
        if kind not in ("sprt", "spsa", "tournament"):
            raise ValueError(f"manifest jobs[{idx}]: unsupported kind {kind!r}")
        spec["kind"] = kind
        rule = mt.normalize_rule(spec.get("rule"), context=f"manifest jobs[{idx}].rule")
        spec["rule"] = rule

        # Strictly validate & resolve NNUE pins (same rules as resolve_cli_nnue_pins:
        # catches file/sha mismatch, dual-weight conflicts, and no_nnue conflicts).
        raw_nnue_paths = {
            k: spec.pop(k, None)
            for k in ("nnue", "nnue_black", "nnue_white", "cand_nnue", "cand_nnue_black", "cand_nnue_white")
        }
        nnue_ns = argparse.Namespace(
            rule=rule,
            no_nnue=bool(spec.get("no_nnue", False)),
            nnue=raw_nnue_paths["nnue"],
            nnue_sha256=spec.get("nnue_sha256"),
            nnue_black=raw_nnue_paths["nnue_black"],
            nnue_white=raw_nnue_paths["nnue_white"],
            nnue_black_sha256=spec.get("nnue_black_sha256"),
            nnue_white_sha256=spec.get("nnue_white_sha256"),
            cand_nnue=raw_nnue_paths["cand_nnue"],
            cand_nnue_sha256=spec.get("cand_nnue_sha256"),
            cand_nnue_black=raw_nnue_paths["cand_nnue_black"],
            cand_nnue_white=raw_nnue_paths["cand_nnue_white"],
            cand_nnue_black_sha256=spec.get("cand_nnue_black_sha256"),
            cand_nnue_white_sha256=spec.get("cand_nnue_white_sha256"),
        )
        s_sha, b_sha, w_sha = resolve_cli_nnue_pins(nnue_ns)
        spec["nnue_sha256"] = s_sha
        if b_sha is not None and w_sha is not None:
            spec["nnue_black_sha256"] = b_sha
            spec["nnue_white_sha256"] = w_sha
        else:
            spec.pop("nnue_black_sha256", None)
            spec.pop("nnue_white_sha256", None)

        cs_sha, cb_sha, cw_sha = resolve_cli_cand_nnue_pins(
            nnue_ns,
            base_sha256=s_sha,
            base_black_sha256=b_sha,
            base_white_sha256=w_sha,
        )
        if (cs_sha or cb_sha or cw_sha) and kind != "sprt":
            raise ValueError(f"manifest jobs[{idx}]: cand_nnue_* is only supported for 'sprt' jobs (got kind={kind!r})")
        if cs_sha is not None:
            spec["cand_nnue_sha256"] = cs_sha
        else:
            spec.pop("cand_nnue_sha256", None)
        if cb_sha is not None and cw_sha is not None:
            spec["cand_nnue_black_sha256"] = cb_sha
            spec["cand_nnue_white_sha256"] = cw_sha
        else:
            spec.pop("cand_nnue_black_sha256", None)
            spec.pop("cand_nnue_white_sha256", None)
        if getattr(args, "upload_weights", False) and not bool(spec.get("no_nnue", False)):
            batch_upload_items.extend(
                _collect_cli_upload_weight_items(
                    rule,
                    nnue_ns,
                    base_sha256=s_sha,
                    base_black_sha256=b_sha,
                    base_white_sha256=w_sha,
                    cand_sha256=cs_sha,
                    cand_black_sha256=cb_sha,
                    cand_white_sha256=cw_sha,
                )
            )

        batch_nodestime = mt.parse_nodestime(
            spec.get("nodestime"),
            use_nnue=not bool(spec.get("no_nnue", False)),
            context=f"manifest jobs[{idx}].nodestime",
        )
        if batch_nodestime > 0:
            spec["nodestime"] = batch_nodestime
            if spec.get("mode") is None:
                spec["mode"] = "clock"
        elif kind == "spsa" and spec.get("mode") is None and spec.get("tc"):
            spec["mode"] = "clock"

        if kind == "sprt":
            bk, bc, ba = normalize_engine_spec(
                ref=str(spec["base_ref"]),
                commit=spec.get("base_commit"),
                kind=spec.get("base_kind"),
                allowed_sha256=spec.get("base_allowed_sha256"),
                context=f"manifest jobs[{idx}].base",
                repo_dir=repo_dir,
            )
            ck, cc, ca = normalize_engine_spec(
                ref=str(spec["cand_ref"]),
                commit=spec.get("cand_commit"),
                kind=spec.get("cand_kind"),
                allowed_sha256=spec.get("cand_allowed_sha256"),
                context=f"manifest jobs[{idx}].cand",
                repo_dir=repo_dir,
            )
            spec.update(
                base_kind=bk,
                base_commit=bc,
                base_allowed_sha256=ba,
                cand_kind=ck,
                cand_commit=cc,
                cand_allowed_sha256=ca,
            )
        elif kind == "spsa":
            ek, ec, ea = normalize_engine_spec(
                ref=str(spec.get("engine_ref") or spec.get("base_ref") or ""),
                commit=spec.get("engine_commit") or spec.get("base_commit"),
                kind=spec.get("engine_kind") or spec.get("base_kind"),
                allowed_sha256=spec.get("engine_allowed_sha256") or spec.get("base_allowed_sha256"),
                context=f"manifest jobs[{idx}].engine",
                repo_dir=repo_dir,
            )
            spec.update(
                engine_kind=ek,
                engine_ref=str(spec.get("engine_ref") or spec.get("base_ref")),
                engine_commit=ec,
                engine_allowed_sha256=ea,
            )
            if isinstance(spec.get("params"), list) and spec["params"] and isinstance(spec["params"][0], dict):
                spec["params"] = normalize_spsa_params(spec["params"])
            else:
                p_csv = (
                    ",".join(str(x) for x in spec["params"])
                    if isinstance(spec.get("params"), list)
                    else spec.get("params")
                )
                spec["params"] = _resolve_spsa_cli_params(
                    repo_dir,
                    rule,
                    category=spec.pop("category", None),
                    group=spec.pop("group", None),
                    params_csv=p_csv,
                    param_specs=spec.pop("param_specs", None),
                    no_nnue=bool(spec.get("no_nnue", False)),
                    mode=str(spec.get("mode") or "movetime"),
                    base_opts=spec.get("base_opts") if isinstance(spec.get("base_opts"), dict) else None,
                )
        elif kind == "tournament":
            ps_out = []
            for p_idx, p in enumerate(spec.get("participants") or []):
                p_copy = dict(p)
                pk, pc, pa = normalize_engine_spec(
                    ref=str(p_copy["ref"]),
                    commit=p_copy.get("commit"),
                    kind=p_copy.get("kind"),
                    allowed_sha256=p_copy.get("allowed_sha256"),
                    context=f"manifest jobs[{idx}].participants[{p_idx}]",
                    repo_dir=repo_dir,
                )
                p_copy.update(kind=pk, commit=pc, allowed_sha256=pa)
                ps_out.append(p_copy)
            spec["participants"] = ps_out

        dual_nnue = bool(
            spec.get("nnue_black_sha256")
            or spec.get("nnue_white_sha256")
            or spec.get("cand_nnue_black_sha256")
            or spec.get("cand_nnue_white_sha256")
        )
        extra_caps: list[str] = []
        if spec.get("cand_nnue_sha256") or spec.get("cand_nnue_black_sha256") or spec.get("cand_nnue_white_sha256"):
            extra_caps.append("cand_nnue")
        if kind == "spsa":
            extra_caps.append("async_spsa")
            eff_sched, eff_cm, eff_r_end, _ = normalize_spsa_schedule(spec, context=f"manifest jobs[{idx}]")
            if eff_sched == "fishtest" or eff_r_end is not None or eff_cm != 1.0:
                extra_caps.append("spsa_fishtest")
        if spec.get("follow_up") is not None:
            extra_caps.append("pipelines")
            spec["follow_up"] = _normalize_and_collect_followup_caps(
                spec["follow_up"],
                use_nnue=not bool(spec.get("no_nnue", False)),
                parent_no_tc_scaling=bool(spec.get("no_tc_scaling", False)),
                context=f"manifest jobs[{idx}].follow_up",
                extra_caps=extra_caps,
            )
        eff_mode = str(spec.get("mode") or ("movetime" if kind == "spsa" else "clock")).strip().lower()
        if batch_nodestime > 0:
            if eff_mode != "clock":
                raise ValueError(f"manifest jobs[{idx}]: nodestime={batch_nodestime} requires mode='clock'")
            if "nodestime" not in extra_caps:
                extra_caps.append("nodestime")
        elif eff_mode == "clock" and not bool(spec.get("no_tc_scaling", False)):
            if "pinned_reference_nps" not in extra_caps:
                extra_caps.append("pinned_reference_nps")
        if not bool(spec.get("no_win_adjudication", False)) and spec.get("win_adjudication") is not None:
            mt.normalize_win_adjudication(spec.get("win_adjudication"))
            extra_caps.append("win_adjudication")
        if spec.get("draining_policy") not in (None, ""):
            spec["draining_policy"] = normalize_draining_policy(spec.get("draining_policy"))
            extra_caps.append("elastic_draining")
        prepared.append((rule, spec, dual_nnue, tuple(extra_caps)))

    if getattr(args, "dry_run", False):
        print(json.dumps({"dry_run": True, "count": len(prepared), "jobs": [p[1] for p in prepared]}, ensure_ascii=False, indent=2))
        return 0

    # Verify coordinator capabilities upfront before creating any jobs.
    checked_pairs: set[tuple[str, bool, tuple[str, ...]]] = set()
    for rule, _, dual_nnue, extra_caps in prepared:
        key = (rule, dual_nnue, extra_caps)
        if key not in checked_pairs:
            ensure_coordinator_supports_rule(args.server, rule, token, dual_nnue=dual_nnue, extra_caps=extra_caps)
            checked_pairs.add(key)

    if getattr(args, "upload_weights", False) and batch_upload_items:
        _upload_cli_weight_files(args.server, batch_upload_items, token)

    submitted: list[dict[str, Any]] = []
    for rule, spec, _, _ in prepared:
        resp = http_json(args.server, "/api/jobs", "POST", spec, token)
        verify_job_creation_rule(resp, rule)
        verify_job_creation_draining_policy(resp, spec.get("draining_policy"))
        verify_job_creation_cand_nnue(
            resp,
            spec.get("cand_nnue_sha256"),
            spec.get("cand_nnue_black_sha256"),
            spec.get("cand_nnue_white_sha256"),
        )
        submitted.append(resp)
    print(json.dumps({"submitted": len(submitted), "jobs": submitted}, ensure_ascii=False, indent=2))
    return 0


def cmd_submit_tournament(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("MOMOKU_CLUSTER_TOKEN", "")
    repo_dir = Path(args.repo)
    rule = mt.normalize_rule(getattr(args, "rule", mt.DEFAULT_RULE), context="--rule")
    nnue_sha256, nnue_black_sha256, nnue_white_sha256 = resolve_cli_nnue_pins(args)
    win_adj = mt.resolve_win_adjudication(args)
    nodestime = mt.parse_nodestime(getattr(args, "nodestime", 0), use_nnue=not bool(args.no_nnue), context="--nodestime")
    if nodestime > 0 and args.mode != "clock":
        raise ValueError(f"--nodestime={nodestime} requires --mode clock (got --mode {args.mode})")
    tour_caps = []
    if nodestime > 0:
        tour_caps.append("nodestime")
    elif args.mode == "clock" and not args.no_tc_scaling:
        tour_caps.append("pinned_reference_nps")
    if win_adj is not None:
        tour_caps.append("win_adjudication")
    req_draining_policy = getattr(args, "draining_policy", None)
    if req_draining_policy:
        tour_caps.append("elastic_draining")
    ensure_coordinator_supports_rule(
        args.server,
        rule,
        token,
        dual_nnue=bool(nnue_black_sha256 or nnue_white_sha256),
        extra_caps=tuple(tour_caps),
    )
    participants = []
    for s in args.participant:
        p = parse_participant_spec(s)
        reject_nnue_file_in_opts(p.get("opts"), f"participant {p['label']!r}")
        mt.reject_nodestime_in_opts(p.get("opts"), f"participant {p['label']!r}")
        p_kind, p_commit, p_allowed = normalize_engine_spec(
            ref=p["ref"],
            commit=p.get("commit"),
            kind=p.get("kind"),
            allowed_sha256=p.get("allowed_sha256"),
            context=f"participant {p['label']!r}",
            repo_dir=repo_dir,
        )
        p["kind"] = p_kind
        p["commit"] = p_commit
        p["allowed_sha256"] = p_allowed
        participants.append(p)
    draw_adj = mt.resolve_draw_adjudication(args)
    payload = {
        "kind": "tournament",
        "name": args.name,
        "format": args.format,
        "rule": rule,
        "participants": participants,
        "pairs_per_matchup": args.pairs_per_matchup,
        "mode": args.mode,
        "tc": args.tc,
        **({"nodestime": nodestime} if nodestime > 0 else {}),
        "nodes": args.nodes,
        "movetime": args.movetime,
        "no_tc_scaling": args.no_tc_scaling,
        "hash_mb": args.hash_mb,
        "no_nnue": args.no_nnue,
        "nnue_sha256": nnue_sha256,
        "nnue_black_sha256": nnue_black_sha256,
        "nnue_white_sha256": nnue_white_sha256,
        "seed": args.seed,
        "batch_size": args.batch_size,
        "priority": args.priority,
        "openings": args.openings,
        "lease_ttl_s": args.lease_ttl,
        "no_draw_adjudication": args.no_draw_adjudication,
        "draw_adjudication": draw_adj,
        "no_win_adjudication": args.no_win_adjudication,
        "win_adjudication": win_adj,
        **({"draining_policy": args.draining_policy} if getattr(args, "draining_policy", None) else {}),
    }
    resp = http_json(args.server, "/api/jobs", "POST", payload, token)
    verify_job_creation_rule(resp, rule)
    verify_job_creation_draining_policy(resp, req_draining_policy)
    print(json.dumps(resp, ensure_ascii=False, indent=2))
    return 0


def cmd_worker(args: argparse.Namespace) -> int:
    worker = ClusterWorker(args)
    sig_count = {"n": 0}

    def _stop(_signum: int, _frame: Any) -> None:
        sig_count["n"] += 1
        if sig_count["n"] == 1:
            print(
                f"\n[worker:{worker.name}] graceful shutdown requested: finishing in-flight pair(s) "
                "and releasing unstarted tasks (press Ctrl+C again to exit immediately)...",
                file=sys.stderr,
                flush=True,
            )
            worker._stop_event.set()
        else:
            print(f"\n[worker:{worker.name}] immediate exit requested.", file=sys.stderr, flush=True)
            raise KeyboardInterrupt

    for sig in (signal.SIGINT, signal.SIGTERM):
        try:
            signal.signal(sig, _stop)
        except Exception:
            pass
    try:
        worker.run()
    except KeyboardInterrupt:
        try:
            sys.stdout.flush()
            sys.stderr.flush()
        except Exception:
            pass
        if sig_count["n"] >= 2:
            # Forced 2nd Ctrl+C (P2-08): worker.run() finally block has already spooled finished
            # results and released unstarted tasks; exit immediately instead of blocking on engine threads.
            os._exit(130)
        return 130
    return 0


def cmd_status(args: argparse.Namespace) -> int:
    if args.job_id:
        data = http_json(args.server, f"/api/jobs/{urlparse.quote(args.job_id)}")
    else:
        data = http_json(args.server, "/api/overview")
    print(json.dumps(data, ensure_ascii=False, indent=2))
    return 0


def cmd_pause(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("MOMOKU_CLUSTER_TOKEN", "")
    data = http_json(args.server, f"/api/jobs/{urlparse.quote(args.job_id)}/pause", "POST", {}, token)
    print(json.dumps(data, ensure_ascii=False, indent=2))
    return 0


def cmd_resume(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("MOMOKU_CLUSTER_TOKEN", "")
    data = http_json(args.server, f"/api/jobs/{urlparse.quote(args.job_id)}/resume", "POST", {}, token)
    print(json.dumps(data, ensure_ascii=False, indent=2))
    return 0


def cmd_create_key(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("MOMOKU_CLUSTER_TOKEN", "")
    payload = {
        "contributor": args.contributor,
        "trust_level": args.trust_level,
    }
    data = http_json(args.server, "/api/keys", "POST", payload, token)
    print(json.dumps(data, ensure_ascii=False, indent=2))
    return 0


def cmd_list_keys(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("MOMOKU_CLUSTER_TOKEN", "")
    data = http_json(args.server, "/api/keys", "GET", None, token)
    print(json.dumps(data, ensure_ascii=False, indent=2))
    return 0


def cmd_revoke_key(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("MOMOKU_CLUSTER_TOKEN", "")
    kid_q = urlparse.quote(args.key_id, safe="")
    data = http_json(args.server, f"/api/keys/{kid_q}/revoke", "POST", {}, token)
    print(json.dumps(data, ensure_ascii=False, indent=2))
    return 0


def cmd_cancel(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("MOMOKU_CLUSTER_TOKEN", "")
    data = http_json(args.server, f"/api/jobs/{urlparse.quote(args.job_id)}/cancel", "POST", {}, token)
    print(json.dumps(data, ensure_ascii=False, indent=2))
    return 0


def cmd_delete_job(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("MOMOKU_CLUSTER_TOKEN", "")
    jid_q = urlparse.quote(args.job_id, safe="")
    data = http_json(args.server, f"/api/jobs/{jid_q}", "DELETE", None, token)
    print(json.dumps(data, ensure_ascii=False, indent=2))
    return 0


def cmd_remove_worker(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("MOMOKU_CLUSTER_TOKEN", "")
    if args.offline:
        data = http_json(args.server, "/api/workers/prune", "POST", {}, token)
    else:
        wid_q = urlparse.quote(args.worker_id, safe="")
        data = http_json(args.server, f"/api/workers/{wid_q}", "DELETE", None, token)
    print(json.dumps(data, ensure_ascii=False, indent=2))
    return 0


def cmd_anomalies(args: argparse.Namespace) -> int:
    """Inspect tactical & statistical anomaly warnings from a live coordinator or offline SQLite DB."""
    reports: list[dict[str, Any]] = []
    if args.db:
        db_uri = Path(args.db).expanduser().resolve().as_uri() + "?mode=ro"
        conn = sqlite3.connect(db_uri, uri=True)
        conn.row_factory = sqlite3.Row
        try:
            w_names = {
                str(r["worker_id"]): str(r["name"])
                for r in conn.execute("SELECT worker_id, name FROM workers").fetchall()
            }
            if args.job_id:
                jrows = conn.execute("SELECT * FROM jobs WHERE job_id=?", (args.job_id,)).fetchall()
                if not jrows:
                    raise SystemExit(f"job not found: {args.job_id}")
            else:
                jrows = conn.execute("SELECT * FROM jobs ORDER BY created_at DESC LIMIT 50").fetchall()
            for j in jrows:
                jid = str(j["job_id"])
                cfg = json.loads(j["config_json"])
                sm = json.loads(j["summary_json"])
                done_rows = conn.execute(
                    "SELECT task_idx, matchup_id, pair_idx, opening_id, opening_moves_json, result_json "
                    "FROM tasks WHERE job_id=? AND state='done'",
                    (jid,),
                ).fetchall()
                if not done_rows and not args.job_id:
                    continue
                anoms = analyze_cluster_job_anomalies(
                    str(j["kind"]), cfg, sm, done_rows, worker_names=w_names
                )
                reports.append(
                    {
                        "job_id": jid,
                        "name": j["name"],
                        "kind": j["kind"],
                        "rule": mt.normalize_rule(cfg.get("rule")),
                        "status": j["status"],
                        "done_tasks": len(done_rows),
                        "anomalies": anoms,
                    }
                )
        finally:
            conn.close()
    else:
        if args.job_id:
            d = http_json(args.server, f"/api/jobs/{urlparse.quote(args.job_id)}")
            reports.append(
                {
                    "job_id": d["job_id"],
                    "name": d["name"],
                    "kind": d["kind"],
                    "rule": d.get("rule") or mt.DEFAULT_RULE,
                    "status": d["status"],
                    "done_tasks": d.get("done_tasks", 0),
                    "anomalies": d.get("anomalies") or {"high_count": 0, "warn_count": 0, "total_warnings": 0, "warnings": [], "game_events": []},
                }
            )
        else:
            ov = http_json(args.server, "/api/overview")
            for j in ov.get("jobs") or []:
                d = http_json(args.server, f"/api/jobs/{urlparse.quote(j['job_id'])}")
                reports.append(
                    {
                        "job_id": d["job_id"],
                        "name": d["name"],
                        "kind": d["kind"],
                        "rule": d.get("rule") or mt.DEFAULT_RULE,
                        "status": d["status"],
                        "done_tasks": d.get("done_tasks", 0),
                        "anomalies": d.get("anomalies") or {"high_count": 0, "warn_count": 0, "total_warnings": 0, "warnings": [], "game_events": []},
                    }
                )

    if args.json:
        print(json.dumps(reports[0] if args.job_id else reports, ensure_ascii=False, indent=2))
        return 0

    any_warn = False
    for r in reports:
        a = r["anomalies"]
        if not args.job_id and a.get("total_warnings", 0) == 0:
            continue
        any_warn = any_warn or a.get("total_warnings", 0) > 0
        rule_tag = f" [{r['rule']}]" if r.get("rule") and r["rule"] != mt.DEFAULT_RULE else ""
        print(
            f"\n[{r['kind'].upper()}]{rule_tag} {r['job_id']} · {r['name']} ({r['status']}, {r['done_tasks']} pairs) "
            f"=> {a['high_count']} high, {a['warn_count']} warn"
        )
        if not a.get("warnings"):
            print("  (no anomaly warnings)")
        for w in a.get("warnings", []):
            print(f"  [{w['severity'].upper():>4}] {w['code']:<20} {w['detail']}")
        for ev in a.get("game_events", [])[:8]:
            print(f"    -> {mt.format_anomaly_event(ev)}")
    if not any_warn and not args.job_id:
        print(f"Checked {len(reports)} job(s): no anomaly warnings found.")
    return 0


def add_common_match_args(p: argparse.ArgumentParser) -> None:
    p.add_argument("--server", required=True, help="Coordinator URL, e.g. http://127.0.0.1:8765 or https://cluster.example.com")
    p.add_argument("--token", default=None, help="Bearer token (or MOMOKU_CLUSTER_TOKEN)")
    p.add_argument("--repo", default=str(REPO_ROOT), help="Local git repository used to pin refs to full commits")
    p.add_argument("--name", default=None, help="Human-readable job name")
    p.add_argument("--rule", choices=mt.SUPPORTED_RULES, default=mt.DEFAULT_RULE, help="Game rule (freestyle, standard, or renju)")
    p.add_argument("--mode", choices=("clock", "movetime", "nodes"), default="clock")
    p.add_argument("--tc", default=None, help="Nominal clock BASE+INC in seconds, e.g. 10+0.1 or 60+0.6")
    p.add_argument(
        "--nodestime",
        default="0",
        help="Stockfish-style nodes-as-time for --mode clock: N nodes per virtual ms (1..10000), 'auto' (450 NNUE / 1280 classical), or 0 for real wall-clock",
    )
    p.add_argument("--nodes", type=int, default=None, help="Node budget per move in --mode nodes (default: preset or 10000)")
    p.add_argument("--movetime", type=int, default=None, help="Milliseconds per move in --mode movetime (default: preset or 250)")
    p.add_argument("--no-tc-scaling", action="store_true")
    p.add_argument("--hash-mb", type=int, default=32)
    p.add_argument("--no-nnue", action="store_true")
    p.add_argument("--nnue", default=None, help="Path to single Mix9SVQ weight file to hash and pin as nnue_sha256")
    p.add_argument("--nnue-sha256", default=None, help="Required single NNUE weight SHA-256 (auto-derived from --nnue / env)")
    p.add_argument("--nnue-black", default=None, help="Path to Black Mix9SVQ weight file (for Renju dual-weight jobs)")
    p.add_argument("--nnue-white", default=None, help="Path to White Mix9SVQ weight file (for Renju dual-weight jobs)")
    p.add_argument("--nnue-black-sha256", default=None, help="Required Black NNUE weight SHA-256 (paired with --nnue-white-sha256)")
    p.add_argument("--nnue-white-sha256", default=None, help="Required White NNUE weight SHA-256 (paired with --nnue-black-sha256)")
    p.add_argument(
        "--openings",
        default=None,
        help=(
            "'stc', 'ltc', 'stc_standard', 'ltc_standard', 'stc_renju', 'ltc_renju', "
            "'stc_uho', 'ltc_uho', 'stc_uho_freestyle', 'ltc_uho_freestyle', "
            "'stc_uho_renju', 'ltc_uho_renju', or path on coordinator"
        ),
    )
    p.add_argument("--seed", type=int, default=42)
    p.add_argument("--batch-size", type=int, default=2)
    p.add_argument("--priority", type=int, default=0)
    p.add_argument("--lease-ttl", type=float, default=DEFAULT_LEASE_TTL_S)
    p.add_argument("--no-draw-adjudication", action="store_true")
    p.add_argument("--draw-min-ply", type=int, default=mt.DEFAULT_DRAW_ADJUDICATION["min_ply"])
    p.add_argument("--draw-consec-plies", type=int, default=mt.DEFAULT_DRAW_ADJUDICATION["consec_plies"])
    p.add_argument("--draw-max-cp", type=int, default=mt.DEFAULT_DRAW_ADJUDICATION["max_cp"])
    p.add_argument("--draw-max-ply", type=int, default=mt.DEFAULT_DRAW_ADJUDICATION["max_ply"])
    p.add_argument(
        "--draw-grace-cp",
        type=int,
        default=mt.DEFAULT_DRAW_ADJUDICATION["grace_cp"],
        help=(
            "Defer ply-cap draw when confirmed |score| >= this cp threshold up to --draw-grace-max-ply "
            f"(default: {mt.DEFAULT_DRAW_ADJUDICATION['grace_cp']}; 0 disables non-mate eval grace)"
        ),
    )
    p.add_argument(
        "--draw-grace-max-ply",
        type=int,
        default=None,
        help=(
            "Hard ply ceiling for non-mate decisive grace deferral "
            f"(default: min(225, max({mt.DEFAULT_DRAW_ADJUDICATION['grace_max_ply']}, --draw-max-ply + 40)); "
            "set equal to --draw-max-ply to disable all ply-cap grace)"
        ),
    )
    p.add_argument("--no-win-adjudication", action="store_true")
    p.add_argument("--win-min-ply", type=int, default=mt.DEFAULT_WIN_ADJUDICATION["min_ply"])
    p.add_argument("--win-consec-plies", type=int, default=mt.DEFAULT_WIN_ADJUDICATION["consec_plies"])
    p.add_argument("--win-min-cp", type=int, default=mt.DEFAULT_WIN_ADJUDICATION["min_cp"])
    p.add_argument(
        "--win-mate-consec-plies",
        type=int,
        default=mt.DEFAULT_WIN_ADJUDICATION["mate_consec_plies"],
    )
    p.add_argument(
        "--draining-policy",
        choices=VALID_DRAINING_POLICIES,
        default=None,
        help="Override Coordinator draining policy for this job ('strict' fail-closed vs 'elastic' volunteer-safe)",
    )


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Momoku cross-platform distributed evaluation & tournament cluster")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_srv = sub.add_parser("server", help="Run Coordinator HTTP API + live web dashboard")
    p_srv.add_argument("--host", default="127.0.0.1", help="Bind address (default: 127.0.0.1; non-loopback requires token)")
    p_srv.add_argument("--port", type=int, default=8765)
    p_srv.add_argument("--db", default=str(REPO_ROOT / "build" / "cluster" / "cluster.db"))
    p_srv.add_argument("--repo", default=str(REPO_ROOT), help="Local git repository used to pin submitted git refs")
    p_srv.add_argument("--token", default=None, help="Admin Bearer token (or MOMOKU_CLUSTER_TOKEN; required on non-loopback)")
    p_srv.add_argument(
        "--worker-token",
        default=None,
        help="Optional shared worker-only Bearer token (or MOMOKU_CLUSTER_WORKER_TOKEN; cannot invoke admin endpoints)",
    )
    p_srv.add_argument(
        "--draining-policy",
        choices=VALID_DRAINING_POLICIES,
        default=DEFAULT_DRAINING_POLICY,
        help="Default draining policy: 'strict' (fail-closed) or 'elastic' (volunteer/spot disconnect tolerant)",
    )
    p_srv.add_argument(
        "--weights-dir",
        action="append",
        default=[],
        help="Optional directory of verified .bin/.bin.lz4 NNUE weights to serve to authenticated workers (repeatable)",
    )
    p_srv.add_argument("--notify-webhook", default=None, help="Optional webhook URL (or MOMOKU_CLUSTER_WEBHOOK) for JOB_FINISHED / FLEET_ALL_IDLE alerts")
    p_srv.add_argument("--notify-format", choices=("generic", "feishu", "dingtalk"), default="generic", help="Webhook payload format (default: generic)")
    p_srv.add_argument(
        "--heartbeat-reclaim-s",
        type=float,
        default=DEFAULT_HEARTBEAT_RECLAIM_S,
        help=f"Fast-reclaim running-job leases of unresponsive workers silent for > N seconds (0 disables; default: {DEFAULT_HEARTBEAT_RECLAIM_S:.0f})",
    )
    p_srv.set_defaults(func=cmd_server)

    p_sprt = sub.add_parser("submit-sprt", help="Submit a distributed Pentanomial SPRT job")
    add_common_match_args(p_sprt)
    p_sprt.add_argument("--preset", choices=tuple(mt.PRESETS.keys()), default="stc")
    p_sprt.add_argument("--base-ref", required=True, help="Git ref/commit (or external label with --base-sha256)")
    p_sprt.add_argument("--cand-ref", required=True, help="Git ref/commit (or external label with --cand-sha256)")
    p_sprt.add_argument(
        "--base-sha256",
        action="append",
        default=[],
        help="Explicit external base binary digest '[Platform/Arch=]SHA256' (marks base as external)",
    )
    p_sprt.add_argument(
        "--cand-sha256",
        action="append",
        default=[],
        help="Explicit external cand binary digest '[Platform/Arch=]SHA256' (marks cand as external)",
    )
    p_sprt.add_argument("--base-opt", action="append", default=[], help="Extra base UCI option KEY=VALUE")
    p_sprt.add_argument("--cand-opt", action="append", default=[], help="Extra cand UCI option KEY=VALUE")
    p_sprt.add_argument("--cand-nnue", default=None, help="Optional candidate Mix9SVQ weight file for per-side NNUE SPRT")
    p_sprt.add_argument("--cand-nnue-sha256", default=None, help="Optional candidate single NNUE weight SHA-256")
    p_sprt.add_argument("--cand-nnue-black", default=None, help="Optional candidate Black Mix9SVQ weight file (paired with --cand-nnue-white)")
    p_sprt.add_argument("--cand-nnue-white", default=None, help="Optional candidate White Mix9SVQ weight file (paired with --cand-nnue-black)")
    p_sprt.add_argument("--cand-nnue-black-sha256", default=None, help="Optional candidate Black NNUE weight SHA-256")
    p_sprt.add_argument("--cand-nnue-white-sha256", default=None, help="Optional candidate White NNUE weight SHA-256")
    p_sprt.add_argument(
        "--upload-weights",
        action="store_true",
        help="Upload local --nnue / --cand-nnue weight files to Coordinator POST /api/artifacts/weights before submitting",
    )
    p_sprt.add_argument("--threads", type=int, default=1, help="Threads per engine (supports >1 for SMP testing)")
    p_sprt.add_argument("--elo0", type=float, default=None)
    p_sprt.add_argument("--elo1", type=float, default=None)
    p_sprt.add_argument("--alpha", type=float, default=0.05)
    p_sprt.add_argument("--beta", type=float, default=0.05)
    p_sprt.add_argument("--min-pairs", type=int, default=20)
    p_sprt.add_argument("--max-pairs", type=int, default=None)
    p_sprt.add_argument("--auto-ltc", action="store_true", help="Automatically enqueue a Held-out LTC SPRT if this SPRT finishes H1_ACCEPTED")
    p_sprt.add_argument("--ltc-preset", choices=tuple(mt.PRESETS.keys()), default="ltc")
    p_sprt.add_argument("--ltc-tc", default=None)
    p_sprt.add_argument("--ltc-elo0", type=float, default=None)
    p_sprt.add_argument("--ltc-elo1", type=float, default=None)
    p_sprt.add_argument("--ltc-max-pairs", type=int, default=None)
    p_sprt.add_argument(
        "--ltc-openings",
        default="ltc",
        help="Opening book for auto-promoted LTC SPRT (independent of --openings; e.g. pass 'ltc_uho' for UHO pipelines)",
    )
    p_sprt.set_defaults(func=cmd_submit_sprt)

    p_spsa = sub.add_parser("submit-spsa", help="Submit a distributed asynchronous SPSA parameter tuning job")
    add_common_match_args(p_spsa)
    p_spsa.set_defaults(mode=None, movetime=150, hash_mb=16, batch_size=1, openings="stc")
    p_spsa.add_argument("--engine-ref", required=True, help="Git ref/commit (or external label with --engine-sha256)")
    p_spsa.add_argument(
        "--engine-sha256",
        action="append",
        default=[],
        help="Explicit external engine binary digest '[Platform/Arch=]SHA256'",
    )
    p_spsa.add_argument("--base-opt", action="append", default=[], help="Fixed UCI option KEY=VALUE applied to both +/- perturbations")
    p_spsa.add_argument(
        "--group",
        default=None,
        help="Orthogonal SPSA tuneGroup from src/search_params.h (comma-separated: policy_lmr, forward_pruning, singular, ordering, time, aspiration, scale, discrete, classical)",
    )
    p_spsa.add_argument("--category", default=None, help="Legacy parameter category from src/search_params.h (pruning, ordering, nnue, aspiration, time, all; excludes fixed/inactive scopes)")
    p_spsa.add_argument("--params", default=None, help="Comma-separated parameter names from src/search_params.h")
    p_spsa.add_argument("--param-spec", action="append", default=[], help="Explicit parameter spec 'Name=Init:Min:Max:Step' (repeatable)")
    p_spsa.add_argument("--pairs-per-batch", type=int, default=2, help="Opening pairs played per async SPSA micro-batch (default: 2)")
    p_spsa.add_argument("--total-batches", type=int, default=2000, help="Total async SPSA update micro-batches (default: 2000)")
    p_spsa.add_argument("--total-pairs", type=int, default=None, help="Alternative to --total-batches: total opening pairs")
    p_spsa.add_argument(
        "--schedule",
        choices=("fishtest", "legacy"),
        default=None,
        help="SPSA schedule: 'fishtest' (default when --lr omitted: c_end=step*c_mult at k=N, r_end on W-L) or 'legacy' (auto-inferred when only --lr is given)",
    )
    p_spsa.add_argument("--c-mult", type=float, default=None, help="Multiplier applied to each parameter's step/c_end (default: 1.0)")
    p_spsa.add_argument("--r-end", type=float, default=None, help="Fishtest SPSA r_end learning rate on net wins (W-L) (default: 0.005 in fishtest schedule)")
    p_spsa.add_argument("--lr", type=float, default=None, help="Legacy SPSA learning rate multiplier on diff (legacy schedule only; default: 0.20)")
    p_spsa.add_argument("--alpha-exp", type=float, default=0.602, help="SPSA step-size decay exponent alpha (default: 0.602)")
    p_spsa.add_argument("--gamma-exp", type=float, default=0.101, help="SPSA perturbation decay exponent gamma (default: 0.101)")
    p_spsa.add_argument("--A", type=float, default=None, help="SPSA stability constant A (default: max(10, 0.1 * total_batches))")
    p_spsa.add_argument("--tail-frac", type=float, default=0.25, help="Polyak-Ruppert tail averaging fraction in (0, 1] (default: 0.25)")
    p_spsa.add_argument("--auto-stc", action="store_true", help="Automatically promote converged Polyak-Ruppert params to an STC SPRT on completion")
    p_spsa.add_argument("--stc-preset", choices=tuple(mt.PRESETS.keys()), default="stc")
    p_spsa.add_argument("--stc-tc", default=None)
    p_spsa.add_argument("--stc-elo0", type=float, default=None)
    p_spsa.add_argument("--stc-elo1", type=float, default=None)
    p_spsa.add_argument("--stc-max-pairs", type=int, default=None)
    p_spsa.add_argument(
        "--stc-openings",
        default="stc",
        help="Opening book for auto-promoted STC SPRT (independent of --openings; e.g. pass 'stc_uho' for UHO pipelines)",
    )
    p_spsa.add_argument("--auto-ltc", action="store_true", help="Chain Held-out LTC SPRT after STC passes (or directly after SPSA if --auto-stc omitted)")
    p_spsa.add_argument("--ltc-preset", choices=tuple(mt.PRESETS.keys()), default="ltc")
    p_spsa.add_argument("--ltc-tc", default=None)
    p_spsa.add_argument("--ltc-elo0", type=float, default=None)
    p_spsa.add_argument("--ltc-elo1", type=float, default=None)
    p_spsa.add_argument("--ltc-max-pairs", type=int, default=None)
    p_spsa.add_argument(
        "--ltc-openings",
        default="ltc",
        help="Opening book for auto-promoted LTC SPRT (independent of --openings; e.g. pass 'ltc_uho' for UHO pipelines)",
    )
    p_spsa.set_defaults(func=cmd_submit_spsa)

    p_batch = sub.add_parser("submit-batch", help="Submit a queued JSON manifest of SPRT / SPSA / Tournament jobs")
    p_batch.add_argument("--server", required=True, help="Coordinator URL")
    p_batch.add_argument("--token", default=None, help="Bearer token (or MOMOKU_CLUSTER_TOKEN)")
    p_batch.add_argument("--repo", default=str(REPO_ROOT), help="Local git repository for commit pinning & SearchParams lookup")
    p_batch.add_argument("--manifest", required=True, help="Path to JSON batch manifest file")
    p_batch.add_argument("--dry-run", action="store_true", help="Validate and print resolved job payloads without submitting")
    p_batch.add_argument(
        "--upload-weights",
        action="store_true",
        help="Upload local NNUE weight files referenced in the manifest before submitting",
    )
    p_batch.set_defaults(func=cmd_submit_batch)

    p_uw = sub.add_parser("upload-weight", help="Upload verified .bin/.bin.lz4 NNUE weight file(s) to Coordinator --weights-dir")
    p_uw.add_argument("--server", required=True, help="Coordinator URL")
    p_uw.add_argument("--token", default=None, help="Admin Bearer token (or MOMOKU_CLUSTER_TOKEN)")
    p_uw.add_argument("--nnue", action="append", required=True, help="Path to local .bin/.bin.lz4 weight file (repeatable)")
    p_uw.set_defaults(func=cmd_upload_weight)

    p_tour = sub.add_parser("submit-tournament", help="Submit a distributed multi-version tournament")
    add_common_match_args(p_tour)
    p_tour.add_argument("--format", choices=("round-robin", "gauntlet"), default="round-robin")
    p_tour.add_argument(
        "--participant",
        action="append",
        required=True,
        help="Participant spec 'label|git_ref[|Threads=4,Key=Val]' (repeatable, >= 2)",
    )
    p_tour.add_argument("--pairs-per-matchup", type=int, default=50)
    p_tour.set_defaults(func=cmd_submit_tournament)

    p_w = sub.add_parser("worker", help="Run a cross-platform compute worker node")
    p_w.add_argument("--server", required=True)
    p_w.add_argument("--token", default=None, help="Worker or contributor Bearer token (or MOMOKU_CLUSTER_WORKER_TOKEN / MOMOKU_CLUSTER_TOKEN)")
    p_w.add_argument("--name", default=None, help="Display name of this node")
    p_w.add_argument("--contributor", default=None, help="Contributor handle for leaderboard attribution (default: --name)")
    p_w.add_argument("--worker-id", default=None)
    p_w.add_argument("--repo", default=str(REPO_ROOT), help="Local Momoku git repository")
    p_w.add_argument("--work-dir", default=str(REPO_ROOT / "build" / "cluster-worker"))
    p_w.add_argument("--preset", default="auto", help="CMake preset (default: auto -> native on Win, linux-native on Linux)")
    p_w.add_argument("--nnue", action="append", default=None, help="Path to local Mix9SVQ weight (repeatable for multi-rule clusters; '<internal>' disables NNUE)")
    p_w.add_argument("--nnue-black", default=None, help="Path to local Black Mix9SVQ weight (paired with --nnue-white)")
    p_w.add_argument("--nnue-white", default=None, help="Path to local White Mix9SVQ weight (paired with --nnue-black)")
    p_w.add_argument("--nnue-dir", action="append", default=[], help="Directory containing Mix9SVQ .bin/.bin.lz4 weights to stage on this worker (repeatable)")
    p_w.add_argument(
        "--sync-weights",
        action="store_true",
        help="Opt-in: download missing SHA-256-verified NNUE weights hosted by this Coordinator (--weights-dir)",
    )
    p_w.add_argument(
        "--low-priority",
        action="store_true",
        help="Run worker at reduced OS process priority (BELOW_NORMAL on Windows, nice+10 on POSIX) for desktop friendliness",
    )
    p_w.add_argument("--local-bin", action="append", default=[], help="Override 'label_or_ref=/path/to/engine'")
    p_w.add_argument("--max-threads", type=int, default=None, help="Usable CPU threads budget (default: nproc//2)")
    p_w.add_argument("--slots", type=int, default=None, help="Max concurrent 1T pairs (default: max-threads)")
    p_w.add_argument("--build-jobs", type=int, default=None)
    p_w.add_argument("--lease-ttl", type=float, default=DEFAULT_LEASE_TTL_S)
    p_w.add_argument("--poll", type=float, default=3.0)
    p_w.add_argument(
        "--idle-exit-seconds",
        type=float,
        default=0.0,
        help="Exit cleanly after remaining continuously idle with no claimable jobs for N seconds (0 disables)",
    )
    p_w.add_argument("--no-tc-scaling", action="store_true")
    p_w.add_argument("--keep-builds", action="store_true")
    p_w.add_argument(
        "--adopt-legacy-spool",
        action="store_true",
        help="Explicitly adopt pre-isolation flat pending_submits/*.json files onto this --server",
    )
    p_w.add_argument("--max-loops", type=int, default=None, help=argparse.SUPPRESS)
    p_w.set_defaults(func=cmd_worker)

    p_st = sub.add_parser("status", help="Inspect cluster overview or a single job")
    p_st.add_argument("--server", required=True)
    p_st.add_argument("--job-id", default=None)
    p_st.set_defaults(func=cmd_status)

    p_pause = sub.add_parser("pause", help="Pause a queued or running job without discarding completed progress")
    p_pause.add_argument("--server", required=True)
    p_pause.add_argument("--token", default=None)
    p_pause.add_argument("--job-id", required=True)
    p_pause.set_defaults(func=cmd_pause)

    p_resume = sub.add_parser("resume", help="Resume a paused job so available workers immediately continue")
    p_resume.add_argument("--server", required=True)
    p_resume.add_argument("--token", default=None)
    p_resume.add_argument("--job-id", required=True)
    p_resume.set_defaults(func=cmd_resume)

    p_can = sub.add_parser("cancel", help="Cancel a queued, running, paused, or draining job")
    p_can.add_argument("--server", required=True)
    p_can.add_argument("--token", default=None)
    p_can.add_argument("--job-id", required=True)
    p_can.set_defaults(func=cmd_cancel)

    p_ckey = sub.add_parser("create-key", help="Issue a revocable worker-only contributor key (token displayed once)")
    p_ckey.add_argument("--server", required=True)
    p_ckey.add_argument("--token", default=None)
    p_ckey.add_argument("--contributor", required=True, help="Contributor handle bound to this key")
    p_ckey.add_argument("--trust-level", choices=VALID_TRUST_LEVELS, default="trusted", help="Worker trust level ('trusted' or 'community')")
    p_ckey.set_defaults(func=cmd_create_key)

    p_lkey = sub.add_parser("list-keys", help="List issued contributor keys (requires admin token)")
    p_lkey.add_argument("--server", required=True)
    p_lkey.add_argument("--token", default=None)
    p_lkey.set_defaults(func=cmd_list_keys)

    p_rkey = sub.add_parser("revoke-key", help="Revoke a contributor key immediately")
    p_rkey.add_argument("--server", required=True)
    p_rkey.add_argument("--token", default=None)
    p_rkey.add_argument("--key-id", required=True)
    p_rkey.set_defaults(func=cmd_revoke_key)

    p_delj = sub.add_parser("delete-job", help="Delete a finished or cancelled job record")
    p_delj.add_argument("--server", required=True)
    p_delj.add_argument("--token", default=None)
    p_delj.add_argument("--job-id", required=True, help="Terminal job_id to delete")
    p_delj.set_defaults(func=cmd_delete_job)

    p_rmw = sub.add_parser("remove-worker", help="Delete an offline/stale worker record (or prune all offline workers)")
    p_rmw.add_argument("--server", required=True)
    p_rmw.add_argument("--token", default=None)
    rmw_grp = p_rmw.add_mutually_exclusive_group(required=True)
    rmw_grp.add_argument("--worker-id", default=None, help="Single offline/stale worker_id to delete")
    rmw_grp.add_argument("--offline", action="store_true", help="Prune all offline/stale workers with no active leases")
    p_rmw.set_defaults(func=cmd_remove_worker)

    p_an = sub.add_parser("anomalies", help="Inspect tactical & statistical anomaly warnings for SPRT / tournament jobs")
    an_src = p_an.add_mutually_exclusive_group(required=True)
    an_src.add_argument("--server", default=None, help="Coordinator URL, e.g. http://127.0.0.1:8765")
    an_src.add_argument("--db", default=None, help="Read-only local SQLite cluster.db path for offline audit")
    p_an.add_argument("--job-id", default=None, help="Inspect a specific job (omit to scan recent jobs)")
    p_an.add_argument("--json", action="store_true", help="Emit machine-readable JSON output")
    p_an.set_defaults(func=cmd_anomalies)

    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    raise SystemExit(main())
